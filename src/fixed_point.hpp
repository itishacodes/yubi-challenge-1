// fixed_point.hpp — Decimal128: deterministic 128-bit scaled fixed-point arithmetic.
//
//   value = raw / 10^12      (raw is a signed __int128)
//
// * Exact addition / subtraction (overflow-checked with __builtin_*_overflow).
// * Multiplication and division use a 256-bit intermediate product, so no
//   precision is lost before the single final rounding step.
// * Every rounding step is round-half-to-even (banker's rounding) and is
//   implemented with pure integer arithmetic — independent of the FPU mode.
// * Any result that does not fit in 127 bits throws FixedPointOverflow.
#pragma once

#include <cmath>
#include <compare>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace yubi {

using i128 = __int128;
using u128 = unsigned __int128;

class FixedPointOverflow : public std::overflow_error {
 public:
  using std::overflow_error::overflow_error;
};

namespace detail {

inline constexpr i128 kI128Max = static_cast<i128>(~static_cast<u128>(0) >> 1);
inline constexpr i128 kI128Min = -kI128Max - 1;
inline constexpr u128 kMask64 = 0xFFFFFFFFFFFFFFFFULL;

constexpr u128 uabs(i128 v) noexcept {
  return v < 0 ? static_cast<u128>(0) - static_cast<u128>(v) : static_cast<u128>(v);
}

constexpr i128 pow10_i128(int n) noexcept {
  i128 r = 1;
  for (int i = 0; i < n; ++i) r *= 10;
  return r;
}

struct U256 {
  u128 hi;
  u128 lo;
};

// Full 128x128 -> 256-bit unsigned product (schoolbook on 64-bit limbs).
constexpr U256 mul_u128(u128 a, u128 b) noexcept {
  const u128 a0 = a & kMask64, a1 = a >> 64;
  const u128 b0 = b & kMask64, b1 = b >> 64;
  const u128 p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
  const u128 mid = (p00 >> 64) + (p01 & kMask64) + (p10 & kMask64);  // < 3 * 2^64
  return U256{p11 + (p01 >> 64) + (p10 >> 64) + (mid >> 64), (p00 & kMask64) | (mid << 64)};
}

// Rounds a non-negative quotient half-to-even given the remainder classification.
constexpr u128 round_half_even(u128 q, bool rem_gt_half, bool rem_eq_half) {
  if (rem_gt_half || (rem_eq_half && (q & 1))) {
    if (q == ~static_cast<u128>(0)) throw FixedPointOverflow("Decimal128: rounding overflow");
    ++q;
  }
  return q;
}

// 256-bit / 64-bit division with half-even rounding. Result must fit in 128 bits.
constexpr u128 div_round_u256_u64(U256 n, uint64_t d) {
  if (d == 0) throw std::domain_error("Decimal128: division by zero");
  const uint64_t limbs[4] = {static_cast<uint64_t>(n.hi >> 64), static_cast<uint64_t>(n.hi),
                             static_cast<uint64_t>(n.lo >> 64), static_cast<uint64_t>(n.lo)};
  uint64_t q[4] = {0, 0, 0, 0};
  u128 rem = 0;
  for (int i = 0; i < 4; ++i) {
    const u128 cur = (rem << 64) | limbs[i];
    q[i] = static_cast<uint64_t>(cur / d);
    rem = cur % d;
  }
  if (q[0] != 0 || q[1] != 0) throw FixedPointOverflow("Decimal128: quotient exceeds 128 bits");
  const u128 quot = (static_cast<u128>(q[2]) << 64) | q[3];
  const u128 other = static_cast<u128>(d) - rem;  // compare rem against d/2 without overflow
  return round_half_even(quot, rem > other, rem == other);
}

// 256-bit / 128-bit division with half-even rounding (binary long division).
constexpr u128 div_round_u256_u128(U256 n, u128 d) {
  if (d == 0) throw std::domain_error("Decimal128: division by zero");
  u128 quot = 0, rem = 0;
  if (n.hi == 0) {
    quot = n.lo / d;
    rem = n.lo % d;
  } else {
    if (n.hi >= d) throw FixedPointOverflow("Decimal128: quotient exceeds 128 bits");
    rem = n.hi;
    for (int i = 127; i >= 0; --i) {
      const bool carry = (rem >> 127) != 0;
      rem = (rem << 1) | ((n.lo >> i) & 1);
      quot <<= 1;
      if (carry || rem >= d) {
        rem -= d;  // modular arithmetic yields the exact remainder even when carry is set
        quot |= 1;
      }
    }
  }
  const u128 other = d - rem;
  return round_half_even(quot, rem > other, rem == other);
}

constexpr i128 apply_sign(u128 mag, bool negative) {
  if (mag > static_cast<u128>(kI128Max)) throw FixedPointOverflow("Decimal128: result out of range");
  return negative ? -static_cast<i128>(mag) : static_cast<i128>(mag);
}

// Signed integer division, rounded half-to-even.
constexpr i128 div_round_i128(i128 n, i128 d) {
  if (d == 0) throw std::domain_error("Decimal128: division by zero");
  const bool neg = (n < 0) != (d < 0);
  const u128 un = uabs(n), ud = uabs(d);
  const u128 q = un / ud, r = un % ud, other = ud - r;
  return apply_sign(round_half_even(q, r > other, r == other), neg);
}

inline std::string u128_to_string(u128 v) {
  if (v == 0) return "0";
  char buf[48];
  int pos = 47;
  buf[pos] = '\0';
  while (v != 0) {
    buf[--pos] = static_cast<char>('0' + static_cast<int>(v % 10));
    v /= 10;
  }
  return std::string(buf + pos);
}

}  // namespace detail

class Decimal128 {
 public:
  static constexpr int kDigits = 12;
  static constexpr int64_t kScale = 1'000'000'000'000LL;

  constexpr Decimal128() noexcept = default;

  static constexpr Decimal128 from_raw(i128 raw) noexcept {
    Decimal128 d;
    d.raw_ = raw;
    return d;
  }
  static constexpr Decimal128 from_int(int64_t v) noexcept {
    return from_raw(static_cast<i128>(v) * kScale);
  }

  // Deterministic conversion from extended precision: scale, then round half-to-even
  // using explicit integer logic (does not depend on the current FPU rounding mode).
  static Decimal128 from_ld(long double v) {
    if (!std::isfinite(v)) throw std::domain_error("Decimal128: non-finite input");
    const long double s = v * static_cast<long double>(kScale);
    if (std::fabs(s) >= 1.0e38L) throw FixedPointOverflow("Decimal128: from_ld out of range");
    const long double fl = std::floor(s);
    const long double frac = s - fl;
    i128 r = static_cast<i128>(fl);
    if (frac > 0.5L || (frac == 0.5L && (r & 1) != 0)) ++r;
    return from_raw(r);
  }

  // Exact decimal string parser ("-123.456"). Digits beyond 12 dp are rounded half-to-even.
  static Decimal128 parse(std::string_view s) {
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    bool neg = false;
    if (i < s.size() && (s[i] == '-' || s[i] == '+')) neg = (s[i++] == '-');
    u128 ip = 0, fp = 0;
    int fdigits = 0, ndigits = 0;
    bool past_half_seen = false;
    int guard = -1;  // first digit beyond 12 dp
    const u128 ip_limit = static_cast<u128>(detail::kI128Max / kScale);
    for (; i < s.size() && s[i] >= '0' && s[i] <= '9'; ++i, ++ndigits) {
      ip = ip * 10 + static_cast<u128>(s[i] - '0');
      if (ip > ip_limit) throw FixedPointOverflow("Decimal128: parse overflow");
    }
    if (i < s.size() && s[i] == '.') {
      ++i;
      for (; i < s.size() && s[i] >= '0' && s[i] <= '9'; ++i, ++ndigits) {
        const int dgt = s[i] - '0';
        if (fdigits < kDigits) {
          fp = fp * 10 + static_cast<u128>(dgt);
          ++fdigits;
        } else if (guard < 0) {
          guard = dgt;
        } else if (dgt != 0) {
          past_half_seen = true;
        }
      }
    }
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r')) ++i;
    if (ndigits == 0 || i != s.size()) {
      throw std::invalid_argument("Decimal128: malformed number '" + std::string(s) + "'");
    }
    for (int k = fdigits; k < kDigits; ++k) fp *= 10;
    u128 mag = ip * static_cast<u128>(kScale) + fp;
    if (guard >= 0) mag = detail::round_half_even(mag, guard > 5 || (guard == 5 && past_half_seen),
                                                  guard == 5 && !past_half_seen);
    return from_raw(detail::apply_sign(mag, neg));
  }

  constexpr i128 raw() const noexcept { return raw_; }
  long double to_ld() const noexcept {
    return static_cast<long double>(raw_) / static_cast<long double>(kScale);
  }
  double to_double() const noexcept { return static_cast<double>(to_ld()); }
  constexpr bool is_zero() const noexcept { return raw_ == 0; }

  // Round to `dp` decimal places (0..12), half-to-even.
  Decimal128 round_to(int dp) const {
    if (dp >= kDigits) return *this;
    if (dp < 0) dp = 0;
    const i128 unit = detail::pow10_i128(kDigits - dp);
    const i128 q = detail::div_round_i128(raw_, unit);
    i128 r;
    if (__builtin_mul_overflow(q, unit, &r)) throw FixedPointOverflow("Decimal128: round overflow");
    return from_raw(r);
  }

  std::string to_string(int dp = kDigits) const {
    if (dp > kDigits) dp = kDigits;
    if (dp < 0) dp = 0;
    const i128 v = detail::div_round_i128(raw_, detail::pow10_i128(kDigits - dp));
    std::string digits = detail::u128_to_string(detail::uabs(v));
    if (static_cast<int>(digits.size()) <= dp) digits.insert(0, static_cast<size_t>(dp + 1) - digits.size(), '0');
    if (dp > 0) digits.insert(digits.size() - static_cast<size_t>(dp), 1, '.');
    return (v < 0 ? "-" : "") + digits;
  }

  // (this * num) / den with exactly one half-even rounding.
  Decimal128 mul_div(int64_t num, int64_t den) const {
    if (den == 0) throw std::domain_error("Decimal128: division by zero");
    const bool neg = ((raw_ < 0) != (num < 0)) != (den < 0);
    const detail::U256 p = detail::mul_u128(detail::uabs(raw_), detail::uabs(num));
    const u128 q = detail::div_round_u256_u64(p, static_cast<uint64_t>(detail::uabs(den)));
    return from_raw(detail::apply_sign(q, neg));
  }

  Decimal128 abs() const {
    if (raw_ == detail::kI128Min) throw FixedPointOverflow("Decimal128: abs overflow");
    return from_raw(raw_ < 0 ? -raw_ : raw_);
  }

  friend Decimal128 operator+(Decimal128 a, Decimal128 b) {
    i128 r;
    if (__builtin_add_overflow(a.raw_, b.raw_, &r)) throw FixedPointOverflow("Decimal128: addition overflow");
    return from_raw(r);
  }
  friend Decimal128 operator-(Decimal128 a, Decimal128 b) {
    i128 r;
    if (__builtin_sub_overflow(a.raw_, b.raw_, &r)) throw FixedPointOverflow("Decimal128: subtraction overflow");
    return from_raw(r);
  }
  friend Decimal128 operator-(Decimal128 a) {
    if (a.raw_ == detail::kI128Min) throw FixedPointOverflow("Decimal128: negation overflow");
    return from_raw(-a.raw_);
  }
  friend Decimal128 operator*(Decimal128 a, Decimal128 b) {
    const bool neg = (a.raw_ < 0) != (b.raw_ < 0);
    const detail::U256 p = detail::mul_u128(detail::uabs(a.raw_), detail::uabs(b.raw_));
    return from_raw(detail::apply_sign(detail::div_round_u256_u64(p, static_cast<uint64_t>(kScale)), neg));
  }
  friend Decimal128 operator/(Decimal128 a, Decimal128 b) {
    if (b.raw_ == 0) throw std::domain_error("Decimal128: division by zero");
    const bool neg = (a.raw_ < 0) != (b.raw_ < 0);
    const detail::U256 n = detail::mul_u128(detail::uabs(a.raw_), static_cast<u128>(kScale));
    return from_raw(detail::apply_sign(detail::div_round_u256_u128(n, detail::uabs(b.raw_)), neg));
  }
  Decimal128& operator+=(Decimal128 o) { return *this = *this + o; }
  Decimal128& operator-=(Decimal128 o) { return *this = *this - o; }

  friend constexpr bool operator==(Decimal128 a, Decimal128 b) noexcept { return a.raw_ == b.raw_; }
  friend constexpr std::strong_ordering operator<=>(Decimal128 a, Decimal128 b) noexcept {
    if (a.raw_ < b.raw_) return std::strong_ordering::less;
    if (a.raw_ > b.raw_) return std::strong_ordering::greater;
    return std::strong_ordering::equal;
  }

 private:
  i128 raw_ = 0;
};

}  // namespace yubi
