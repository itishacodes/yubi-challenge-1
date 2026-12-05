#include "fixed_point.hpp"
#include "test_framework.hpp"

using yubi::Decimal128;
using yubi::FixedPointOverflow;

namespace {
Decimal128 D(const char* s) { return Decimal128::parse(s); }
}  // namespace

TEST(exact_decimal_addition_and_subtraction) {
  CHECK(D("0.1") + D("0.2") == D("0.3"));  // the classic binary-float failure
  CHECK(D("1000000000.000000000001") - D("0.000000000001") == D("1000000000"));
  CHECK(D("-5.25") + D("5.25") == Decimal128{});
  Decimal128 acc{};
  for (int i = 0; i < 1000000; ++i) acc += D("0.000001");
  CHECK(acc == D("1"));  // a million exact cents-of-a-cent, zero drift
}

TEST(parse_and_format_round_trip) {
  CHECK(D("123.456").to_string(3) == "123.456");
  CHECK(D("-0.000000000001").to_string() == "-0.000000000001");
  CHECK(D("7").to_string(2) == "7.00");
  CHECK(D("+42.5").raw() == static_cast<yubi::i128>(42500000000000LL));
  CHECK_THROWS(D("abc"));
  CHECK_THROWS(D("1.2.3"));
  CHECK_THROWS(D(""));
}

TEST(bankers_rounding_on_parse_beyond_12dp) {
  CHECK(D("0.0000000000005") == Decimal128{});                     // tie -> even (0)
  CHECK(D("0.0000000000015") == Decimal128::from_raw(2));          // tie -> even (2)
  CHECK(D("0.0000000000025") == Decimal128::from_raw(2));          // tie -> even (2)
  CHECK(D("0.00000000000250001") == Decimal128::from_raw(3));      // above tie -> up
  CHECK(D("-0.0000000000015") == Decimal128::from_raw(-2));
}

TEST(bankers_rounding_round_to_and_to_string) {
  CHECK(D("2.5").round_to(0) == D("2"));
  CHECK(D("3.5").round_to(0) == D("4"));
  CHECK(D("-2.5").round_to(0) == D("-2"));
  CHECK(D("-3.5").round_to(0) == D("-4"));
  CHECK(D("1.005").round_to(2) == D("1.00"));
  CHECK(D("1.015").round_to(2) == D("1.02"));
  CHECK(D("1.0151").round_to(2) == D("1.02"));
  CHECK(D("0.125").to_string(2) == "0.12");
  CHECK(D("0.135").to_string(2) == "0.14");
}

TEST(multiplication_exact_and_rounded_half_even) {
  CHECK(D("1.5") * D("2") == D("3"));
  CHECK(D("-1.25") * D("0.2") == D("-0.25"));
  // 0.000001 * 0.0000005 = 5e-13 -> tie at 12 dp -> rounds to even (0)
  CHECK(D("0.000001") * D("0.0000005") == Decimal128{});
  CHECK(D("0.000001") * D("0.0000015") == Decimal128::from_raw(2));  // 1.5e-12 -> 2e-12
  // Large operands exercise the 256-bit intermediate product.
  CHECK(D("10000000000000") * D("10000000000000") == D("100000000000000000000000000"));
  CHECK(D("123456789.123456789") * D("987654321.987654321") == D("121932631356500531.347203169112635269").round_to(12));
}

TEST(division_half_even_and_256bit_path) {
  CHECK(D("1") / D("3") == D("0.333333333333"));
  CHECK(D("2") / D("3") == D("0.666666666667"));
  CHECK(D("-2") / D("3") == D("-0.666666666667"));
  CHECK(D("1") / D("8") == D("0.125"));
  CHECK(D("0.000000000001") / D("2") == Decimal128{});                 // 0.5 ulp tie -> even
  CHECK(D("0.000000000003") / D("2") == Decimal128::from_raw(2));      // 1.5 ulp tie -> 2
  CHECK(D("100000000000000000000") / D("0.5") == D("200000000000000000000"));  // a*1e12 needs >128 bits
  CHECK_THROWS(D("1") / Decimal128{});
}

TEST(mul_div_single_rounding) {
  CHECK(D("100").mul_div(1, 3) == D("33.333333333333"));
  CHECK(D("7.25").mul_div(181, 360) == D("3.645138888889"));
  CHECK(D("1").mul_div(-1, 8) == D("-0.125"));
}

TEST(overflow_detection) {
  const Decimal128 maxv = Decimal128::from_raw(yubi::detail::kI128Max);
  const Decimal128 minv = Decimal128::from_raw(yubi::detail::kI128Min);
  const Decimal128 ulp = Decimal128::from_raw(1);
  CHECK_THROWS(maxv + ulp);
  CHECK_THROWS(minv - ulp);
  CHECK_THROWS(-minv);
  CHECK_THROWS(maxv * D("2"));
  CHECK_THROWS(D("100000000000000000000000") * D("100000000000000000000000"));
  CHECK_THROWS(maxv / D("0.5"));
  CHECK_THROWS(D("999999999999999999999999999999"));  // > 1.7e26 integer part
  CHECK_THROWS(Decimal128::from_ld(1e40L));
  CHECK(maxv - ulp + ulp == maxv);
}

TEST(from_long_double_is_deterministic_half_even) {
  CHECK(Decimal128::from_ld(0.5L) == D("0.5"));
  CHECK(Decimal128::from_ld(-1.25L) == D("-1.25"));
  CHECK(Decimal128::from_ld(0.0078125L) == D("0.0078125"));  // 2^-7, exactly representable
  CHECK(Decimal128::from_ld(1.0L / 3.0L) == D("0.333333333333"));
  CHECK_THROWS(Decimal128::from_ld(std::nanl("")));
  CHECK_THROWS(Decimal128::from_ld(HUGE_VALL));
}

TEST(property_add_sub_inverse_and_commutativity) {
  tf::Rng rng(42);
  for (int i = 0; i < 20000; ++i) {
    const Decimal128 a = Decimal128::from_raw(static_cast<yubi::i128>(rng.range(-(1LL << 62), 1LL << 62)) * 1000);
    const Decimal128 b = Decimal128::from_raw(static_cast<yubi::i128>(rng.range(-(1LL << 62), 1LL << 62)) * 7);
    CHECK((a + b) - b == a);
    CHECK(a + b == b + a);
    CHECK(a * b == b * a);
    if (!b.is_zero()) {
      const Decimal128 q = a / b;  // |q*b - a| <= |b|/2 ulp
      const Decimal128 back = q * b;
      CHECK((back - a).abs() <= b.abs().mul_div(1, Decimal128::kScale) + Decimal128::from_raw(1));
    }
  }
}

TF_MAIN("fixed_point")
