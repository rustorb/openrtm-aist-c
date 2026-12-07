// Default values for TypeCodes in CDR (typecode_default.h).
//
// Written from the CDR rules of CORBA 3.x Part 2, 9.3 (TypeCode and value
// encodings); it uses no ORB.
//
// SPDX-License-Identifier: LGPL-2.1-or-later
#include "typecode_default.h"

#include <map>
#include <stdexcept>

namespace rtmc {
namespace tc {
namespace {

struct Error : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// Where a TypeCode's bytes are read: the start of the encapsulation that
// alignment counts from, and its byte order.
struct Ctx {
  std::size_t base;
  bool little;
};

class Generator {
 public:
  Generator(const uint8_t* buf, std::size_t len, bool little,
            std::vector<uint8_t>& out)
      : m_buf(buf), m_len(len), m_little(little), m_out(out) {}

  void run(Info& info) {
    Ctx top{0, m_little};
    std::size_t end = typecode(0, top, 0, true, &info);
    if (end != m_len) {
      throw Error("trailing bytes after the TypeCode (" +
                  std::to_string(m_len - end) + ")");
    }
  }

 private:
  // ---- reading the TypeCode ----

  std::size_t align(std::size_t pos, std::size_t n, const Ctx& c) const {
    std::size_t rel = pos - c.base;
    return c.base + (rel + n - 1) / n * n;
  }

  uint64_t read_uint(std::size_t& pos, std::size_t n, const Ctx& c) const {
    pos = align(pos, n, c);
    if (pos + n > m_len || pos + n < pos) { throw Error("TypeCode is truncated"); }
    uint64_t v = 0;
    for (std::size_t i = 0; i < n; ++i) {
      uint64_t b = m_buf[pos + i];
      v |= b << (8 * (c.little ? i : n - 1 - i));
    }
    pos += n;
    return v;
  }
  uint32_t ulong(std::size_t& pos, const Ctx& c) const {
    return static_cast<uint32_t>(read_uint(pos, 4, c));
  }

  std::string skip_string(std::size_t& pos, const Ctx& c) const {
    uint32_t n = ulong(pos, c);
    if (n == 0 || pos + n > m_len) { throw Error("bad string in TypeCode"); }
    if (m_buf[pos + n - 1] != 0) { throw Error("string in TypeCode is not NUL-terminated"); }
    std::string s(reinterpret_cast<const char*>(m_buf + pos), n - 1);
    pos += n;
    return s;
  }

  // Opens an encapsulation at pos: returns its context and sets end.
  Ctx encapsulation(std::size_t& pos, const Ctx& c, std::size_t& end) const {
    uint32_t n = ulong(pos, c);
    if (n == 0 || pos + n > m_len) { throw Error("bad encapsulation in TypeCode"); }
    end = pos + n;
    Ctx inner{pos, m_buf[pos] != 0};
    if (m_buf[pos] > 1) { throw Error("bad byte order in TypeCode encapsulation"); }
    pos += 1;
    return inner;
  }

  // ---- writing the value ----

  void put(uint64_t v, std::size_t n) {
    while (m_out.size() % n != 0) { m_out.push_back(0); }
    for (std::size_t i = 0; i < n; ++i) {
      m_out.push_back(static_cast<uint8_t>(v >> (8 * (m_little ? i : n - 1 - i))));
    }
  }

  // Reads the TypeCode at pos. With write, appends a default value of it.
  // Returns where the TypeCode ends.
  std::size_t typecode(std::size_t pos, const Ctx& c, int depth, bool write,
                       Info* info) {
    if (depth > 64) { throw Error("TypeCode nests too deeply"); }
    const std::size_t start = align(pos, 4, c);
    m_starts.emplace(start, c);
    uint32_t kind = ulong(pos, c);
    if (info != nullptr) {
      info->kind = kind;
      info->resolved_kind = kind;
    }
    switch (kind) {
      case tk_null: case tk_void:
        return pos;
      case tk_short: case tk_ushort:
        if (write) { put(0, 2); }
        return pos;
      case tk_long: case tk_ulong: case tk_float:
        if (write) { put(0, 4); }
        return pos;
      case tk_double: case tk_longlong: case tk_ulonglong:
        if (write) { put(0, 8); }
        return pos;
      case tk_longdouble:
        if (write) { put(0, 8); put(0, 8); }
        return pos;
      case tk_boolean: case tk_char: case tk_octet:
        if (write) { put(0, 1); }
        return pos;
      case tk_wchar:
        // GIOP 1.2: an octet length, then the bytes (UTF-16, a 0 BOM-less).
        if (write) { put(2, 1); put(0, 1); put(0, 1); }
        return pos;
      case tk_any:
        // An any holding tk_null.
        if (write) { put(tk_null, 4); }
        return pos;
      case tk_TypeCode:
        if (write) { put(tk_null, 4); }
        return pos;
      case tk_Principal:
        if (write) { put(0, 4); }
        return pos;
      case tk_string:
        ulong(pos, c);  // bound
        if (write) { put(1, 4); put(0, 1); }
        return pos;
      case tk_wstring:
        ulong(pos, c);  // bound
        if (write) { put(0, 4); }  // GIOP 1.2: length in octets, no NUL
        return pos;
      case tk_fixed: {
        uint32_t digits = static_cast<uint32_t>(read_uint(pos, 2, c));
        read_uint(pos, 2, c);  // scale
        if (digits > 31) { throw Error("bad fixed digits in TypeCode"); }
        if (write) {
          for (uint32_t i = 0; i < digits / 2; ++i) { put(0, 1); }
          put(0x0c, 1);  // zero, positive
        }
        return pos;
      }
      case kIndirection: {
        std::size_t at = align(pos, 4, c);
        int32_t offset = static_cast<int32_t>(ulong(pos, c));
        std::size_t target = static_cast<std::size_t>(
            static_cast<std::ptrdiff_t>(at) + offset);
        auto it = m_starts.find(target);
        if (offset >= 0 || it == m_starts.end()) {
          throw Error("bad TypeCode indirection");
        }
        Info sub;
        typecode(target, it->second, depth + 1, write, &sub);
        if (info != nullptr) { *info = sub; }
        return pos;
      }
      default:
        break;
    }

    // The kinds with an encapsulation.
    std::size_t end = 0;
    Ctx e = encapsulation(pos, c, end);
    std::size_t p = pos;
    switch (kind) {
      case tk_objref: case tk_abstract_interface: case tk_local_interface:
      case tk_native:
        skip_string(p, e);  // id
        skip_string(p, e);  // name
        if (info != nullptr) { info->has_objref = true; }
        if (write) {
          if (kind == tk_native) { throw Error("tk_native has no value"); }
          if (kind == tk_abstract_interface) {
            put(1, 1);  // the object reference branch
          }
          put(1, 4); put(0, 1);  // nil IOR: type_id ""
          put(0, 4);             // no profiles
        }
        break;
      case tk_struct: case tk_except: {
        std::string id = skip_string(p, e);
        skip_string(p, e);
        if (write && kind == tk_except) {
          // An exception's value starts with its repository id.
          put(id.size() + 1, 4);
          for (char ch : id) { put(static_cast<uint8_t>(ch), 1); }
          put(0, 1);
        }
        uint32_t n = ulong(p, e);
        for (uint32_t i = 0; i < n; ++i) {
          skip_string(p, e);
          Info sub;
          p = typecode(p, e, depth + 1, write, &sub);
          if (info != nullptr && sub.has_objref) { info->has_objref = true; }
        }
        break;
      }
      case tk_union: {
        skip_string(p, e);
        skip_string(p, e);
        Info disc;
        p = typecode(p, e, depth + 1, false, &disc);
        int32_t default_index = static_cast<int32_t>(ulong(p, e));
        uint32_t n = ulong(p, e);
        std::size_t size = disc_size(disc.resolved_kind);
        bool written = false;
        for (uint32_t i = 0; i < n; ++i) {
          bool is_default = static_cast<int32_t>(i) == default_index;
          // The label of the default member is an octet 0.
          uint64_t label = read_uint(p, is_default ? 1 : size, e);
          skip_string(p, e);
          bool take = write && !written && (!is_default || i + 1 == n);
          if (take) {
            put(is_default ? 0 : label, size);
          }
          Info sub;
          p = typecode(p, e, depth + 1, take, &sub);
          if (take) { written = true; }
          if (info != nullptr && sub.has_objref) { info->has_objref = true; }
        }
        if (write && !written) {
          // No member: only the discriminator.
          put(0, size);
        }
        break;
      }
      case tk_enum: {
        skip_string(p, e);
        skip_string(p, e);
        uint32_t n = ulong(p, e);
        for (uint32_t i = 0; i < n; ++i) { skip_string(p, e); }
        if (write) { put(0, 4); }
        break;
      }
      case tk_sequence: {
        Info sub;
        p = typecode(p, e, depth + 1, false, &sub);
        ulong(p, e);  // bound
        if (info != nullptr && sub.has_objref) { info->has_objref = true; }
        if (write) { put(0, 4); }
        break;
      }
      case tk_array: {
        const std::size_t content = p;
        Info sub;
        p = typecode(p, e, depth + 1, false, &sub);
        uint32_t length = ulong(p, e);
        if (length > (1u << 20)) { throw Error("array in TypeCode is too long"); }
        if (info != nullptr && sub.has_objref) { info->has_objref = true; }
        if (write) {
          for (uint32_t i = 0; i < length; ++i) {
            typecode(content, e, depth + 1, true, nullptr);
          }
        }
        break;
      }
      case tk_alias: {
        skip_string(p, e);
        skip_string(p, e);
        Info sub;
        p = typecode(p, e, depth + 1, write, &sub);
        if (info != nullptr) {
          info->resolved_kind = sub.resolved_kind;
          info->has_objref = sub.has_objref;
        }
        break;
      }
      case tk_value: case tk_value_box:
        // A null value (value tag 0); its members are not looked at.
        if (write) { put(0, 4); }
        p = end;
        break;
      default:
        throw Error("unknown TypeCode kind " + std::to_string(kind));
    }
    if (p > end) { throw Error("TypeCode encapsulation is too short"); }
    return end;
  }

  static std::size_t disc_size(uint32_t kind) {
    switch (kind) {
      case tk_short: case tk_ushort: return 2;
      case tk_long: case tk_ulong: case tk_enum: return 4;
      case tk_longlong: case tk_ulonglong: return 8;
      case tk_boolean: case tk_char: case tk_octet: return 1;
      default: throw Error("bad union discriminator kind " + std::to_string(kind));
    }
  }

  const uint8_t* m_buf;
  std::size_t m_len;
  bool m_little;
  std::vector<uint8_t>& m_out;
  std::map<std::size_t, Ctx> m_starts;  // TypeCodes read, for indirections
};

}  // namespace

bool append_default_value(const uint8_t* tc, std::size_t len, bool little,
                          std::vector<uint8_t>& out, Info& info,
                          std::string& error) {
  try {
    if (tc == nullptr || len < 4) { throw Error("TypeCode is too short"); }
    Generator g(tc, len, little, out);
    g.run(info);
    return true;
  } catch (const std::exception& e) {
    error = e.what();
    return false;
  }
}

}  // namespace tc
}  // namespace rtmc
