// test_framework.hpp — zero-dependency unit / property test harness (no network, no GoogleTest).
//
//   TEST(name) { CHECK(cond); CHECK_NEAR(a, b, tol); REQUIRE(cond); CHECK_THROWS(expr); }
//   TF_MAIN("suite")
#pragma once

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

namespace tf {

struct TestCase {
  const char* name;
  void (*fn)();
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> r;
  return r;
}

struct Registrar {
  Registrar(const char* name, void (*fn)()) { registry().push_back({name, fn}); }
};

struct State {
  long checks = 0;
  long failures = 0;
  int reported_in_test = 0;
};

inline State& state() {
  static State s;
  return s;
}

struct RequireFailure {};

inline void fail(const char* file, int line, const std::string& msg) {
  ++state().failures;
  if (++state().reported_in_test <= 10) std::printf("    FAIL %s:%d: %s\n", file, line, msg.c_str());
}

inline std::string num(long double v) {
  char b[64];
  std::snprintf(b, sizeof b, "%.15Lg", v);
  return b;
}

// Deterministic property-test generator.
struct Rng {
  uint64_t s;
  explicit Rng(uint64_t seed) : s(seed) {}
  uint64_t next() {
    uint64_t z = (s += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
  }
  int64_t range(int64_t lo, int64_t hi) { return lo + static_cast<int64_t>(next() % static_cast<uint64_t>(hi - lo + 1)); }
  long double uniform(long double lo, long double hi) {
    return lo + (hi - lo) * static_cast<long double>(next() >> 11) * 0x1.0p-53L;
  }
};

inline int run_all(const char* suite) {
  int failed_tests = 0;
  const auto t0 = std::chrono::steady_clock::now();
  std::printf("[suite] %s: %zu tests\n", suite, registry().size());
  for (const TestCase& tc : registry()) {
    const long before = state().failures;
    state().reported_in_test = 0;
    const auto s = std::chrono::steady_clock::now();
    try {
      tc.fn();
    } catch (const RequireFailure&) {
    } catch (const std::exception& e) {
      fail(__FILE__, __LINE__, std::string("uncaught exception: ") + e.what());
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - s).count();
    const bool ok = state().failures == before;
    if (!ok) ++failed_tests;
    std::printf("  [%s] %-58s %9.2f ms\n", ok ? " OK " : "FAIL", tc.name, ms);
  }
  const double total = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  std::printf("[suite] %s: %zu tests, %ld checks, %d failed tests, %ld failed checks (%.1f ms)\n", suite,
              registry().size(), state().checks, failed_tests, state().failures, total);
  return failed_tests == 0 ? 0 : 1;
}

}  // namespace tf

#define TEST(name)                                              \
  static void name();                                           \
  static const ::tf::Registrar name##_registrar(#name, &name);  \
  static void name()

#define CHECK(cond)                                                     \
  do {                                                                  \
    ++::tf::state().checks;                                             \
    if (!(cond)) ::tf::fail(__FILE__, __LINE__, "CHECK(" #cond ")");    \
  } while (0)

#define CHECK_MSG(cond, msg)                                                          \
  do {                                                                                \
    ++::tf::state().checks;                                                           \
    if (!(cond)) ::tf::fail(__FILE__, __LINE__, std::string("CHECK(" #cond ") ") + (msg)); \
  } while (0)

#define CHECK_NEAR(a, b, tol)                                                                       \
  do {                                                                                              \
    ++::tf::state().checks;                                                                         \
    const long double tf_a_ = static_cast<long double>(a), tf_b_ = static_cast<long double>(b);    \
    if (!(std::fabs(tf_a_ - tf_b_) <= static_cast<long double>(tol)))                               \
      ::tf::fail(__FILE__, __LINE__, "CHECK_NEAR(" #a ", " #b ") " + ::tf::num(tf_a_) + " vs " +   \
                                         ::tf::num(tf_b_) + " tol " + ::tf::num(tol));              \
  } while (0)

#define REQUIRE(cond)                                                     \
  do {                                                                    \
    ++::tf::state().checks;                                               \
    if (!(cond)) {                                                        \
      ::tf::fail(__FILE__, __LINE__, "REQUIRE(" #cond ")");               \
      throw ::tf::RequireFailure{};                                       \
    }                                                                     \
  } while (0)

#define CHECK_THROWS(expr)                                                         \
  do {                                                                             \
    ++::tf::state().checks;                                                        \
    bool tf_thrown_ = false;                                                       \
    try { (void)(expr); } catch (...) { tf_thrown_ = true; }                       \
    if (!tf_thrown_) ::tf::fail(__FILE__, __LINE__, "CHECK_THROWS(" #expr ")");   \
  } while (0)

#define TF_MAIN(suite) \
  int main() { return ::tf::run_all(suite); }
