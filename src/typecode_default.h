// Default values for TypeCodes in CDR, without an ORB.
//
// librtmc gets the types of an interface as TypeCode CDR. The C++ mapping
// has no portable way to turn TypeCode bytes into a CORBA::TypeCode, but
// every ORB reads an any from CDR, and an any carries a TypeCode. So the
// TypeCode is followed by a default value of its type (zeros, empty
// strings and sequences, the first union branch) to make the CDR of an
// any, which OpenRTM's CORBA_CdrMemoryStream reads into a CORBA::Any of
// that type. Its value never matters: the ORB replaces it.
//
// SPDX-License-Identifier: LGPL-2.1-or-later
#ifndef RTMC_TYPECODE_DEFAULT_H
#define RTMC_TYPECODE_DEFAULT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rtmc {
namespace tc {

// TCKind values.
enum Kind : uint32_t {
  tk_null = 0, tk_void = 1, tk_short = 2, tk_long = 3, tk_ushort = 4,
  tk_ulong = 5, tk_float = 6, tk_double = 7, tk_boolean = 8, tk_char = 9,
  tk_octet = 10, tk_any = 11, tk_TypeCode = 12, tk_Principal = 13,
  tk_objref = 14, tk_struct = 15, tk_union = 16, tk_enum = 17,
  tk_string = 18, tk_sequence = 19, tk_array = 20, tk_alias = 21,
  tk_except = 22, tk_longlong = 23, tk_ulonglong = 24, tk_longdouble = 25,
  tk_wchar = 26, tk_wstring = 27, tk_fixed = 28, tk_value = 29,
  tk_value_box = 30, tk_native = 31, tk_abstract_interface = 32,
  tk_local_interface = 33
};

constexpr uint32_t kIndirection = 0xffffffffu;

struct Info {
  uint32_t kind{0};          // of the outer TypeCode, aliases not resolved
  uint32_t resolved_kind{0}; // with aliases resolved
  bool has_objref{false};    // an object reference (or abstract) inside
};

// Appends to `out` (which already holds the TypeCode `tc`, from offset 0,
// as the start of the any) a default value of that type in the given byte
// order. False, with `error`, for TypeCode bytes that cannot be read.
bool append_default_value(const uint8_t* tc, std::size_t len, bool little,
                          std::vector<uint8_t>& out, Info& info,
                          std::string& error);

// What change_exception_id does to the repository id at the start of an
// exception's value.
enum class IdChange { keep, drop, add };

// The CDR of an any (a TypeCode, then a value, from offset 0) whose
// TypeCode is an exception's, with the repository id at the start of the
// value dropped or added, the members realigned. Values of the types any,
// TypeCode and value types are refused. For any other TypeCode `changed`
// stays false and `out` is untouched. False, with `error`, for bytes that
// cannot be read.
bool change_exception_id(const uint8_t* any, std::size_t len, bool little,
                         IdChange id, std::vector<uint8_t>& out, bool& changed,
                         std::string& error);

}  // namespace tc
}  // namespace rtmc

#endif
