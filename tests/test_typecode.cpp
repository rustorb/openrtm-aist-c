// Unit test of rtmc::tc::change_exception_id (src/typecode_default.cpp):
// an exception's any CDR with and without the repository id at the start
// of its value, the members realigned.
//
// SPDX-License-Identifier: LGPL-2.1-or-later
#include "typecode_default.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_failed = 0;
#define CHECK(c)                                                    \
  do {                                                              \
    if (!(c)) {                                                     \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, \
                   __LINE__, #c);                                   \
      ++g_failed;                                                   \
    }                                                               \
  } while (0)

// CDR, aligned from the start of the buffer.
struct Cdr {
  bool little;
  std::vector<uint8_t> b;
  void pad(std::size_t n) { while (b.size() % n != 0) { b.push_back(0); } }
  void u(uint64_t v, std::size_t n) {
    pad(n);
    for (std::size_t i = 0; i < n; ++i) {
      b.push_back(static_cast<uint8_t>(v >> (8 * (little ? i : n - 1 - i))));
    }
  }
  void str(const std::string& s) {
    u(s.size() + 1, 4);
    b.insert(b.end(), s.begin(), s.end());
    b.push_back(0);
  }
  void encap(const Cdr& inner) {
    u(inner.b.size(), 4);
    b.insert(b.end(), inner.b.begin(), inner.b.end());
  }
};

using namespace rtmc::tc;

// exception E { octet o; double d; string s; sequence<short> q;
//               union U switch (long) { case 1: char c; case 2: double x; } un;
//               char last; };
std::vector<uint8_t> typecode(bool little) {
  Cdr seq{little};
  seq.u(little, 1);
  seq.u(tk_short, 4);
  seq.u(0, 4);  // bound

  Cdr uni{little};
  uni.u(little, 1);
  uni.str("IDL:T/U:1.0");
  uni.str("U");
  uni.u(tk_long, 4);
  uni.u(0xffffffffu, 4);  // no default
  uni.u(2, 4);
  uni.u(1, 4); uni.str("c"); uni.u(tk_char, 4);
  uni.u(2, 4); uni.str("x"); uni.u(tk_double, 4);

  Cdr e{little};
  e.u(little, 1);
  e.str("IDL:T/E:1.0");
  e.str("E");
  e.u(6, 4);
  e.str("o"); e.u(tk_octet, 4);
  e.str("d"); e.u(tk_double, 4);
  e.str("s"); e.u(tk_string, 4); e.u(0, 4);
  e.str("q"); e.u(tk_sequence, 4); e.encap(seq);
  e.str("un"); e.u(tk_union, 4); e.encap(uni);
  e.str("last"); e.u(tk_char, 4);

  Cdr tc{little};
  tc.u(tk_except, 4);
  tc.encap(e);
  return tc.b;
}

std::vector<uint8_t> any(bool little, bool with_id, uint32_t branch) {
  Cdr a{little};
  a.b = typecode(little);
  if (with_id) { a.str("IDL:T/E:1.0"); }
  a.u(0x7f, 1);
  a.u(0x4009'21fb'5444'2d18ull, 8);
  a.str("hello");
  a.u(3, 4); a.u(1, 2); a.u(2, 2); a.u(3, 2);
  a.u(branch, 4);
  if (branch == 1) { a.u('z', 1); }
  if (branch == 2) { a.u(0x3ff0'0000'0000'0000ull, 8); }
  a.u('!', 1);
  return a.b;
}

void round_trip(bool little, uint32_t branch) {
  const auto with = any(little, true, branch);
  const auto without = any(little, false, branch);
  std::vector<uint8_t> out;
  bool changed = false;
  std::string error;
  CHECK(change_exception_id(with.data(), with.size(), little, IdChange::drop,
                            out, changed, error));
  CHECK(changed && out == without);
  out.clear();
  CHECK(change_exception_id(without.data(), without.size(), little,
                            IdChange::add, out, changed, error));
  CHECK(changed && out == with);
}

}  // namespace

int main() {
  for (bool little : {true, false}) {
    for (uint32_t branch : {1u, 2u, 3u}) { round_trip(little, branch); }
  }

  // Not an exception: untouched.
  Cdr l{true};
  l.u(tk_long, 4);
  l.u(42, 4);
  std::vector<uint8_t> out;
  bool changed = true;
  std::string error;
  CHECK(change_exception_id(l.b.data(), l.b.size(), true, IdChange::drop, out,
                            changed, error));
  CHECK(!changed && out.empty());

  // Truncated: refused.
  auto cut = any(true, true, 2);
  cut.pop_back();
  CHECK(!change_exception_id(cut.data(), cut.size(), true, IdChange::drop, out,
                             changed, error));
  CHECK(!error.empty());

  if (g_failed != 0) {
    std::fprintf(stderr, "%d check(s) failed\n", g_failed);
    return 1;
  }
  std::puts("typecode: ok");
  return 0;
}
