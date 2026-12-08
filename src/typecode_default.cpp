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

  // Where the TypeCode at the start of the buffer ends, and its kind.
  std::size_t scan(Info& info) {
    Ctx top{0, m_little};
    return typecode(0, top, 0, false, &info);
  }

  // Copies the value after the TypeCode (which ends at tc_end and is
  // already in the output) into the output, realigned, dropping or adding
  // the repository id at the start of an exception's value.
  void copy(std::size_t tc_end, IdChange id) {
    Ctx top{0, m_little};
    m_copy = true;
    m_src = tc_end;
    m_id = id;
    typecode(0, top, 0, true, nullptr);
    if (m_src != m_len) {
      throw Error("trailing bytes after the value (" +
                  std::to_string(m_len - m_src) + ")");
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

  // A value of n bytes: zero, or copied from the source.
  uint64_t val(std::size_t n) {
    uint64_t v = m_copy ? read_uint(m_src, n, m_vctx) : 0;
    put(v, n);
    return v;
  }
  // n bytes as they are, unaligned (the contents of strings and the like).
  void raw(std::size_t n) {
    if (m_src + n > m_len || m_src + n < m_src) { throw Error("value is truncated"); }
    m_out.insert(m_out.end(), m_buf + m_src, m_buf + m_src + n);
    m_src += n;
  }
  // A count, then that many bytes.
  void counted() {
    raw(static_cast<std::size_t>(val(4)));
  }
  void put_string(const std::string& s) {
    put(s.size() + 1, 4);
    for (char ch : s) { put(static_cast<uint8_t>(ch), 1); }
    put(0, 1);
  }
  void no_copy(const char* what) {
    if (m_copy) { throw Error(std::string(what) + " is not supported here"); }
  }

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
        if (write) { val(2); }
        return pos;
      case tk_long: case tk_ulong: case tk_float:
        if (write) { val(4); }
        return pos;
      case tk_double: case tk_longlong: case tk_ulonglong:
        if (write) { val(8); }
        return pos;
      case tk_longdouble:
        if (write) { val(8); val(8); }
        return pos;
      case tk_boolean: case tk_char: case tk_octet:
        if (write) { val(1); }
        return pos;
      case tk_wchar:
        // GIOP 1.2: an octet length, then the bytes (UTF-16, a 0 BOM-less).
        if (write) {
          if (m_copy) { raw(static_cast<std::size_t>(val(1))); }
          else { put(2, 1); put(0, 1); put(0, 1); }
        }
        return pos;
      case tk_any:
        // An any holding tk_null.
        if (write) { no_copy("an any"); put(tk_null, 4); }
        return pos;
      case tk_TypeCode:
        if (write) { no_copy("a TypeCode"); put(tk_null, 4); }
        return pos;
      case tk_Principal:
        if (write) { if (m_copy) { counted(); } else { put(0, 4); } }
        return pos;
      case tk_string:
        ulong(pos, c);  // bound
        if (write) { if (m_copy) { counted(); } else { put(1, 4); put(0, 1); } }
        return pos;
      case tk_wstring:
        ulong(pos, c);  // bound
        // GIOP 1.2: length in octets, no NUL
        if (write) { if (m_copy) { counted(); } else { put(0, 4); } }
        return pos;
      case tk_fixed: {
        uint32_t digits = static_cast<uint32_t>(read_uint(pos, 2, c));
        read_uint(pos, 2, c);  // scale
        if (digits > 31) { throw Error("bad fixed digits in TypeCode"); }
        if (write) {
          if (m_copy) { raw(digits / 2 + 1); }
          else {
            for (uint32_t i = 0; i < digits / 2; ++i) { put(0, 1); }
            put(0x0c, 1);  // zero, positive
          }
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
          if (m_copy) {
            if (kind == tk_abstract_interface && val(1) != 1) {
              no_copy("a value in an abstract interface");
            }
            counted();  // type_id
            uint64_t profiles = val(4);
            for (uint64_t i = 0; i < profiles; ++i) {
              val(4);     // tag
              counted();  // profile data
            }
          } else {
            if (kind == tk_abstract_interface) {
              put(1, 1);  // the object reference branch
            }
            put(1, 4); put(0, 1);  // nil IOR: type_id ""
            put(0, 4);             // no profiles
          }
        }
        break;
      case tk_struct: case tk_except: {
        std::string id = skip_string(p, e);
        skip_string(p, e);
        if (write && kind == tk_except) {
          // An exception's value starts with its repository id.
          if (!m_copy || m_id == IdChange::add) {
            put_string(id);
          } else if (m_id == IdChange::drop) {
            uint32_t n = static_cast<uint32_t>(read_uint(m_src, 4, m_vctx));
            if (m_src + n > m_len || m_src + n < m_src) { throw Error("value is truncated"); }
            m_src += n;
          } else {
            counted();
          }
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
        struct Member { uint64_t label; bool is_default; std::size_t tc; };
        std::vector<Member> members;
        for (uint32_t i = 0; i < n; ++i) {
          bool is_default = static_cast<int32_t>(i) == default_index;
          // The label of the default member is an octet 0.
          uint64_t label = read_uint(p, is_default ? 1 : size, e);
          skip_string(p, e);
          members.push_back(Member{label, is_default, p});
          Info sub;
          p = typecode(p, e, depth + 1, false, &sub);
          if (info != nullptr && sub.has_objref) { info->has_objref = true; }
        }
        if (write) {
          const Member* take = nullptr;
          if (m_copy) {
            uint64_t d = val(size);
            for (const auto& m : members) {
              if (!m.is_default && m.label == d) { take = &m; break; }
            }
            if (take == nullptr && default_index >= 0 &&
                static_cast<uint32_t>(default_index) < n) {
              take = &members[static_cast<std::size_t>(default_index)];
            }
          } else {
            for (std::size_t i = 0; i < members.size(); ++i) {
              if (!members[i].is_default || i + 1 == members.size()) {
                take = &members[i];
                break;
              }
            }
            // No member: only the discriminator.
            put(take != nullptr && !take->is_default ? take->label : 0, size);
          }
          if (take != nullptr) { typecode(take->tc, e, depth + 1, true, nullptr); }
        }
        break;
      }
      case tk_enum: {
        skip_string(p, e);
        skip_string(p, e);
        uint32_t n = ulong(p, e);
        for (uint32_t i = 0; i < n; ++i) { skip_string(p, e); }
        if (write) { val(4); }
        break;
      }
      case tk_sequence: {
        const std::size_t content = p;
        Info sub;
        p = typecode(p, e, depth + 1, false, &sub);
        ulong(p, e);  // bound
        if (info != nullptr && sub.has_objref) { info->has_objref = true; }
        if (write) {
          uint64_t count = val(4);
          if (count > m_len) { throw Error("sequence length exceeds the value"); }
          for (uint64_t i = 0; i < count; ++i) {
            typecode(content, e, depth + 1, true, nullptr);
          }
        }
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
        if (write) { no_copy("a value type"); put(0, 4); }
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
  // Copying a value (copy()): where it is read from, in the stream's order.
  bool m_copy{false};
  std::size_t m_src{0};
  Ctx m_vctx{0, m_little};
  IdChange m_id{IdChange::keep};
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

bool change_exception_id(const uint8_t* any, std::size_t len, bool little,
                         IdChange id, std::vector<uint8_t>& out, bool& changed,
                         std::string& error) {
  changed = false;
  try {
    if (any == nullptr || len < 4) { throw Error("any is too short"); }
    std::vector<uint8_t> scratch;
    Info info;
    std::size_t end = Generator(any, len, little, scratch).scan(info);
    if (info.kind != tk_except || id == IdChange::keep) { return true; }
    out.assign(any, any + end);
    Generator(any, len, little, out).copy(end, id);
    changed = true;
    return true;
  } catch (const std::exception& e) {
    error = e.what();
    return false;
  }
}

}  // namespace tc
}  // namespace rtmc
