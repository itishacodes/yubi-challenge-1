#include <cmath>
#include <thread>

#include "engine.hpp"
#include "test_framework.hpp"

using namespace yubi;

namespace {
constexpr size_t kN = 10000;

CurveSet flat_zero() {
  CurveSet cs;
  cs["FLAT0"] = YieldCurve{"FLAT0", {{1.0L, 0.0L}}};  // yield = spread: -5% .. +50%
  return cs;
}

const std::vector<BondRecord>& adversarial_bonds() {
  static const std::vector<BondRecord> b = generate_bonds(kN, 0xADBEEFULL, true, {"FLAT0"});
  return b;
}
}  // namespace

TEST(adversarial_portfolio_covers_edge_cases) {
  const auto& bonds = adversarial_bonds();
  size_t leap = 0, zero = 0, short_mat = 0, long_mat = 0, neg_y = 0, high_cpn = 0, stubs[4] = {0, 0, 0, 0};
  for (const auto& b : bonds) {
    leap += b.spec.settlement == Date::from_ymd(2024, 2, 29) || b.spec.issue == Date::from_ymd(2024, 2, 29);
    zero += b.spec.frequency == Frequency::Zero;
    short_mat += (b.spec.maturity - b.spec.settlement) <= 30;
    long_mat += (b.spec.maturity - b.spec.settlement) >= 45 * 365;
    neg_y += b.spread_bps < 0;
    high_cpn += b.spec.coupon_rate >= Decimal128::parse("0.35");
    ++stubs[static_cast<int>(b.spec.stub)];
  }
  std::printf("    coverage: leap=%zu zero=%zu <=30d=%zu >=45y=%zu negY=%zu cpn>=35%%=%zu stubs=%zu/%zu/%zu/%zu\n", leap,
              zero, short_mat, long_mat, neg_y, high_cpn, stubs[0], stubs[1], stubs[2], stubs[3]);
  CHECK(bonds.size() == kN);
  CHECK(leap > 500);
  CHECK(zero > 1000);
  CHECK(short_mat > 1000);
  CHECK(long_mat > 50);
  CHECK(neg_y > 500);
  CHECK(high_cpn > 500);
  for (size_t s : stubs) CHECK(s > 1000);
}

TEST(adversarial_all_invariants_hold) {
  const CurveSet cs = flat_zero();
  const auto& bonds = adversarial_bonds();
  const auto results = value_batch(bonds, cs, 0);
  size_t errors = 0;
  for (const auto& r : results) {
    if (!r.ok) {
      if (++errors <= 5) std::printf("    error %s: %s\n", r.id.c_str(), r.error.c_str());
    }
  }
  CHECK(errors == 0);
  const InvariantReport rep = verify_invariants(bonds, results, cs, std::thread::hardware_concurrency());
  std::printf("    identity=%zu roundtrip=%zu monotonic=%zu elasticity=%zu nonfinite=%zu errors=%zu det=%d\n",
              rep.identity_fail, rep.roundtrip_fail, rep.monotonic_fail, rep.elasticity_fail, rep.nonfinite_fail,
              rep.valuation_errors, rep.deterministic ? 1 : 0);
  std::printf("    callable bonds=%zu ytw<=ytm failures=%zu lattice failures=%zu holiday warnings=%zu\n", rep.callable, rep.ytw_fail, rep.tree_fail, rep.holiday_warnings);
  CHECK(rep.callable > 1000);
  CHECK(rep.passed());
}

TEST(adversarial_strict_ytm_round_trip_1e_10) {
  tf::Rng rng(7);
  const auto& bonds = adversarial_bonds();
  long double worst = 0;
  for (const auto& b : bonds) {
    const PricingContext ctx = prepare(b.spec);
    const long double y = rng.uniform(-0.05L, 0.50L);
    const PriceDerivs pd = price_derivs(ctx, y);
    CHECK(std::isfinite(pd.price) && std::isfinite(pd.d1) && std::isfinite(pd.d2));
    const YtmResult r = solve_ytm(ctx, pd.price, rng.uniform(-0.4L, 4.9L));
    CHECK(r.converged);
    worst = std::max(worst, std::fabs(r.yield - y));
    CHECK_NEAR(r.yield, y, 1e-10L);
  }
  std::printf("    worst |y_solved - y| = %.3Le\n", worst);
}

TEST(bitwise_determinism_and_input_order_across_thread_counts) {
  const CurveSet cs = flat_zero();
  const auto& bonds = adversarial_bonds();
  const unsigned hw = std::max(2u, std::thread::hardware_concurrency());
  const auto r1 = value_batch(bonds, cs, 1);
  const auto r2 = value_batch(bonds, cs, hw);
  const auto r3 = value_batch(bonds, cs, 3);
  const uint64_t f1 = fingerprint(r1), f2 = fingerprint(r2), f3 = fingerprint(r3);
  std::printf("    fingerprints 1t=%016llx %ut=%016llx 3t=%016llx\n", static_cast<unsigned long long>(f1), hw,
              static_cast<unsigned long long>(f2), static_cast<unsigned long long>(f3));
  CHECK(f1 == f2);
  CHECK(f2 == f3);
  for (size_t i = 0; i < bonds.size(); ++i) CHECK(r2[i].id == bonds[i].spec.id);
}

TF_MAIN("adversarial")
