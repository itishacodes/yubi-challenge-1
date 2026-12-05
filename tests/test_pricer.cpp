#include <cmath>
#include <cstdio>

#include "engine.hpp"
#include "pricer.hpp"
#include "test_framework.hpp"

using namespace yubi;

namespace {
Date d(const char* s) { return Date::parse(s); }
Decimal128 D(const char* s) { return Decimal128::parse(s); }

BondSpec bond(const char* issue, const char* mat, const char* settle, const char* cpn, Frequency f, DayCount dc) {
  BondSpec b;
  b.id = "T";
  b.issue = d(issue);
  b.maturity = d(mat);
  b.settlement = d(settle);
  b.coupon_rate = D(cpn);
  b.frequency = f;
  b.day_count = dc;
  return b;
}
constexpr DayCount kAllDc[] = {DayCount::Thirty360US, DayCount::Thirty360EU, DayCount::Act360, DayCount::Act365F,
                               DayCount::ActActICMA};
constexpr Frequency kAllFreq[] = {Frequency::Annual, Frequency::SemiAnnual, Frequency::Quarterly, Frequency::Monthly};
}  // namespace

TEST(textbook_price_annual_bond) {
  // 5% annual, 3y, priced at 6% on a coupon date.
  const PricingContext ctx = prepare(bond("2021-06-15", "2027-06-15", "2024-06-15", "0.05", Frequency::Annual, DayCount::ActActICMA));
  const long double expected = 5 / 1.06L + 5 / (1.06L * 1.06L) + 105 / (1.06L * 1.06L * 1.06L);
  CHECK_NEAR(dirty_price(ctx, 0.06L).to_ld(), expected, 1e-11L);
  CHECK_NEAR(price_derivs(ctx, 0.06L).price, expected, 1e-15L);
}

TEST(par_bond_theorem_all_conventions) {
  for (DayCount dc : kAllDc)
    for (Frequency f : kAllFreq)
      for (const char* c : {"0.03", "0.0725", "0.12", "0.40"}) {
        const PricingContext ctx = prepare(bond("2020-06-15", "2040-06-15", "2022-06-15", c, f, dc));
        CHECK(ctx.accrued.is_zero());
        const Decimal128 clean = dirty_price(ctx, D(c).to_ld()) - ctx.accrued;
        CHECK_NEAR(clean.to_ld(), 100.0L, 1e-9L);
      }
}

TEST(dirty_equals_clean_plus_accrued_every_day) {
  CurveSet cs;
  cs["FLAT"] = YieldCurve{"FLAT", {{1.0L, 0.065L}}};
  for (DayCount dc : kAllDc)
    for (int day = 0; day < 400; day += 3) {
      BondRecord r;
      r.spec = bond("2023-11-30", "2033-05-31", "2024-01-01", "0.0675", Frequency::SemiAnnual, dc);
      r.spec.settlement = d("2024-01-01").add_days(day);
      r.curve_id = "FLAT";
      const ValuationResult v = value_bond(r, cs);
      REQUIRE(v.ok);
      CHECK((v.dirty - (v.clean + v.accrued)).abs() <= Decimal128::from_raw(10));
      CHECK(v.accrued >= Decimal128{});
    }
}

TEST(strict_price_yield_monotonicity) {
  for (Frequency f : kAllFreq) {
    const PricingContext ctx = prepare(bond("2020-03-01", "2055-01-15", "2025-06-16", "0.08", f, DayCount::ActActICMA));
    long double prev_ld = INFINITY;
    Decimal128 prev_dec = Decimal128::from_int(1000000);
    for (int bp = -500; bp <= 5000; bp += 5) {
      const long double y = bp * 1e-4L;
      const long double p = price_derivs(ctx, y).price;
      const Decimal128 pd = dirty_price(ctx, y);
      CHECK(p < prev_ld);
      CHECK(pd < prev_dec);
      prev_ld = p;
      prev_dec = pd;
    }
  }
}

TEST(ytm_round_trip_minus5_to_plus50_percent) {
  for (DayCount dc : kAllDc)
    for (Frequency f : {Frequency::Zero, Frequency::Annual, Frequency::SemiAnnual, Frequency::Monthly}) {
      const PricingContext ctx = prepare(bond("2019-02-28", "2049-08-31", "2024-02-29", "0.0625", f, dc));
      for (int bp = -500; bp <= 5000; bp += 25) {
        const long double y = bp * 1e-4L;
        const YtmResult r = solve_ytm(ctx, price_derivs(ctx, y).price, 0.05L);
        REQUIRE(r.converged);
        CHECK_NEAR(r.yield, y, 1e-10L);
      }
    }
}

TEST(ytm_from_decimal_ledger_price) {
  const PricingContext ctx = prepare(bond("2021-09-15", "2031-09-15", "2025-06-16", "0.0718", Frequency::SemiAnnual, DayCount::Thirty360US));
  for (int bp = -200; bp <= 2500; bp += 50) {
    const long double y = bp * 1e-4L;
    const YtmResult r = solve_ytm(ctx, dirty_price(ctx, y).to_ld(), 0.0L);
    REQUIRE(r.converged);
    CHECK_NEAR(r.yield, y, 1e-10L);
  }
}

TEST(solver_never_diverges_on_extreme_inputs) {
  const PricingContext ctx = prepare(bond("2024-01-01", "2074-01-01", "2024-01-02", "0.40", Frequency::Monthly, DayCount::Act365F));
  // Far-off guesses at both ends of the bracket where the derivative flatlines.
  for (long double guess : {-0.49L, 4.99L, 100.0L, static_cast<long double>(NAN)}) {
    const YtmResult r = solve_ytm(ctx, price_derivs(ctx, 4.5L).price, guess);
    CHECK(r.converged);
    CHECK_NEAR(r.yield, 4.5L, 1e-10L);
    CHECK(r.iterations < 200);
  }
  const YtmResult bad = solve_ytm(ctx, 1e30L, 0.05L);  // unattainable price
  CHECK(!bad.converged);
  CHECK(!bad.error.empty());
  const YtmResult neg = solve_ytm(ctx, -1.0L, 0.05L);
  CHECK(!neg.converged);
}

TEST(duration_convexity_dv01_vs_finite_differences) {
  for (DayCount dc : kAllDc) {
    const PricingContext ctx = prepare(bond("2022-05-31", "2042-11-30", "2025-06-16", "0.055", Frequency::SemiAnnual, dc));
    const long double y = 0.061L, h = 1e-5L;
    const long double p = price_derivs(ctx, y).price, pu = price_derivs(ctx, y + h).price, pdn = price_derivs(ctx, y - h).price;
    const RiskMetrics r = risk_metrics(ctx, y);
    CHECK_NEAR(r.modified, -(pu - pdn) / (2 * h * p), 1e-7L);
    CHECK_NEAR(r.convexity, (pu + pdn - 2 * p) / (h * h * p), 1e-3L);
    CHECK_NEAR(r.macaulay, r.modified * (1 + y / 2), 1e-15L);
    const long double dv01_fd = (price_derivs(ctx, y - 1e-4L).price - price_derivs(ctx, y + 1e-4L).price) / 2;
    CHECK_NEAR(r.dv01, dv01_fd, 1e-6L);
  }
  // Zero-coupon: Macaulay duration equals time to maturity in compounding years.
  const PricingContext z = prepare(bond("2020-01-15", "2035-01-15", "2025-01-15", "0", Frequency::Zero, DayCount::ActActICMA));
  CHECK_NEAR(risk_metrics(z, 0.07L).macaulay, 10.0L, 1e-15L);
}

TEST(demand_elasticity_law_and_finite_difference) {
  const PricingContext ctx = prepare(bond("2021-03-15", "2036-03-15", "2025-06-16", "0.068", Frequency::SemiAnnual, DayCount::ActActICMA));
  for (DemandModel m : {DemandModel::IsoElastic, DemandModel::SemiElasticYield}) {
    for (long double param : {0.5L, 1.5L, 4.0L, 25.0L}) {
      DemandSpec ds;
      ds.model = m;
      ds.param = param;
      ds.base_quantity = 5e7L;
      ds.benchmark_yield = 0.065L;
      ds.reference_price = price_derivs(ctx, 0.065L).price;
      const DemandResult r = demand_analytics(ctx, 0.07L, ds);
      CHECK(r.elasticity <= 0.0L);
      CHECK_NEAR(r.elasticity, r.elasticity_fd, 1e-6L * std::max(1.0L, std::fabs(r.elasticity)));
      if (m == DemandModel::IsoElastic) CHECK_NEAR(r.elasticity, -param, 1e-15L);
      else CHECK_NEAR(r.elasticity, -param / risk_metrics(ctx, 0.07L).modified, 1e-12L);
      // Law of demand: a higher price (lower yield shock) never raises quantity demanded.
      CHECK(r.shocks[0].quantity <= r.quantity);  // -50bp -> price up
      CHECK(r.shocks[1].quantity <= r.quantity);
      CHECK(r.shocks[2].quantity >= r.quantity);  // +10bp -> price down
      CHECK(r.shocks[3].quantity >= r.quantity);
      CHECK(r.shocks[0].dq_frac <= r.shocks[1].dq_frac);
    }
  }
}

TEST(market_price_path_preserves_quote_exactly) {
  CurveSet cs;
  cs["FLAT"] = YieldCurve{"FLAT", {{1.0L, 0.07L}}};
  BondRecord r;
  r.spec = bond("2023-02-28", "2033-02-28", "2025-06-16", "0.0726", Frequency::SemiAnnual, DayCount::Thirty360US);
  r.curve_id = "FLAT";
  r.market_clean = D("101.375");
  const ValuationResult v = value_bond(r, cs);
  REQUIRE(v.ok);
  CHECK(v.clean == D("101.375"));
  CHECK(v.from_market_price);
  const PricingContext ctx = prepare(r.spec);
  CHECK_NEAR(price_derivs(ctx, v.ytm.to_ld()).price, v.dirty.to_ld(), 1e-9L);
}

TEST(invalid_term_sheets_are_rejected) {
  CHECK_THROWS(prepare(bond("2025-01-01", "2030-01-01", "2024-01-01", "0.05", Frequency::Annual, DayCount::Act360)));
  CHECK_THROWS(prepare(bond("2020-01-01", "2024-01-01", "2024-01-01", "0.05", Frequency::Annual, DayCount::Act360)));
  CHECK_THROWS(prepare(bond("2020-01-01", "2030-01-01", "2024-01-01", "-0.01", Frequency::Annual, DayCount::Act360)));
}

TEST(regression_30e360_zero_day_final_period_is_still_yield_sensitive) {
  // Mar 30 -> Mar 31 is 0 days under 30E/360 but one real day: the discount exponent must be > 0.
  const PricingContext ctx = prepare(bond("2023-05-08", "2029-03-31", "2029-03-30", "0.189", Frequency::Monthly, DayCount::Thirty360EU));
  REQUIRE(ctx.flows.size() == 1);
  CHECK(ctx.flows[0].t > 0.0L);
  CHECK(ctx.accrued == D("18.9").mul_div(32, 360));  // accrual still 30E/360: Feb 28 -> Mar 30 = 32 days
  const YtmResult r = solve_ytm(ctx, price_derivs(ctx, 0.4655L).price, 0.05L);
  CHECK(r.converged);
  CHECK_NEAR(r.yield, 0.4655L, 1e-10L);
}

TEST(callable_truncates_cash_flows_at_call_date) {
  BondSpec b = bond("2020-06-15", "2035-06-15", "2025-06-16", "0.08", Frequency::SemiAnnual, DayCount::Thirty360US);
  const PricingContext full = prepare(b);
  const PricingContext called = prepare_to_call(b, CallOption{d("2028-06-15"), D("101.5")});
  REQUIRE(called.flows.size() == 6);  // Dec-25 ... Jun-28
  CHECK(called.flows.back().accrual_end == d("2028-06-15"));
  CHECK(called.flows.back().amount == D("4") + D("101.5"));  // last coupon + call price
  CHECK(full.flows.size() == 20);
  CHECK(called.accrued == full.accrued);
  // A call between coupon dates pays the partial coupon accrued up to the call.
  const PricingContext mid = prepare_to_call(b, CallOption{d("2028-09-15"), D("100")});
  CHECK(mid.flows.back().amount == D("8").mul_div(90, 360) + D("100"));
  CHECK_THROWS(prepare_to_call(b, CallOption{d("2024-01-01"), D("100")}));
  CHECK_THROWS(prepare_to_call(b, CallOption{d("2036-01-01"), D("100")}));
}

TEST(yield_to_worst_premium_and_discount_bonds) {
  CurveSet cs;
  cs["FLAT"] = YieldCurve{"FLAT", {{1.0L, 0.05L}}};
  BondRecord r;
  r.curve_id = "FLAT";
  // Premium bond (8% coupon, 5% yield): the issuer calls at the first date, so YTW < YTM.
  r.spec = bond("2020-06-15", "2035-06-15", "2025-06-16", "0.08", Frequency::SemiAnnual, DayCount::Thirty360US);
  r.spec.calls = {CallOption{d("2027-06-15"), D("101")}, CallOption{d("2030-06-15"), D("100")}};
  ValuationResult v = value_bond(r, cs);
  REQUIRE(v.ok);
  CHECK(v.live_calls == 2);
  CHECK(v.ytw < v.ytm);
  CHECK(v.workout_date == "2027-06-15");
  CHECK_NEAR(v.ytw.to_ld(), 0.05L, 1e-10L);  // price-to-worst at the model yield round-trips to it
  // Price-to-worst is no higher than every individual scenario price.
  const long double ptw = v.dirty.to_ld();
  CHECK(ptw <= price_derivs(prepare(r.spec), 0.05L).price + 1e-9L);
  for (const CallOption& c : r.spec.calls) CHECK(ptw <= price_derivs(prepare_to_call(r.spec, c), 0.05L).price + 1e-9L);

  // Discount bond (2% coupon, 5% yield): calling at par is never worse than maturity -> workout = maturity.
  r.spec.coupon_rate = D("0.02");
  r.spec.calls = {CallOption{d("2027-06-15"), D("100")}};
  v = value_bond(r, cs);
  REQUIRE(v.ok);
  CHECK(v.workout_date == "2035-06-15");
  CHECK(v.ytw == v.ytm);

  // Expired calls are ignored.
  r.spec.calls = {CallOption{d("2024-06-15"), D("100")}};
  v = value_bond(r, cs);
  CHECK(v.live_calls == 0);
}

namespace {
struct Callable {
  BondSpec spec;
  PricingContext mat;
  std::vector<PricingContext> ladders;
  std::vector<CallOption> calls;
};
Callable premium_callable(const char* cpn) {
  Callable c;
  c.spec = bond("2020-06-15", "2035-06-15", "2025-06-16", cpn, Frequency::SemiAnnual, DayCount::Thirty360US);
  c.calls = {CallOption{d("2027-06-15"), D("101")}, CallOption{d("2028-09-15"), D("100.5")}, CallOption{d("2030-06-15"), D("100")}};
  c.mat = prepare(c.spec);
  for (const CallOption& o : c.calls) c.ladders.push_back(prepare_to_call(c.spec, o));
  return c;
}
}  // namespace

TEST(call_tree_without_calls_reprices_the_straight_bond) {
  const PricingContext ctx = prepare(bond("2021-03-10", "2041-03-10", "2025-07-01", "0.065", Frequency::SemiAnnual, DayCount::ActActICMA));
  for (long double y : {-0.01L, 0.0L, 0.03L, 0.075L, 0.20L}) {
    const CallTreeResult t0 = call_option_tree(ctx, {}, {}, y, 0.0L);
    CHECK_NEAR(t0.straight, price_derivs(ctx, y).price, 1e-9L);  // zero vol: exact flat-forward lattice
    CHECK(t0.option == 0.0L);
    const CallTreeResult t1 = call_option_tree(ctx, {}, {}, y, 0.01L);
    CHECK(t1.option == 0.0L);                                    // no call -> no option
    CHECK_NEAR(t1.straight, price_derivs(ctx, y).price, 1e-9L);  // every flow repriced exactly (lambda)
  }
}

TEST(call_tree_zero_vol_equals_price_to_worst) {
  for (const char* cpn : {"0.03", "0.05", "0.08", "0.12"}) {
    const Callable c = premium_callable(cpn);
    long double ptw = price_derivs(c.mat, 0.05L).price;
    for (const PricingContext& l : c.ladders) ptw = std::min(ptw, price_derivs(l, 0.05L).price);
    const CallTreeResult t = call_option_tree(c.mat, c.ladders, c.calls, 0.05L, 0.0L);
    CHECK_NEAR(t.callable, ptw, 1e-9L);  // deterministic rates: optimal stopping = best fixed call date
  }
}

TEST(call_option_value_positive_bounded_and_increasing_in_vol) {
  const Callable c = premium_callable("0.08");
  long double ptw = price_derivs(c.mat, 0.05L).price;
  for (const PricingContext& l : c.ladders) ptw = std::min(ptw, price_derivs(l, 0.05L).price);
  long double prev = -1;
  for (long double vol : {0.0025L, 0.005L, 0.01L, 0.02L, 0.04L}) {
    const CallTreeResult t = call_option_tree(c.mat, c.ladders, c.calls, 0.05L, vol);
    CHECK(t.option > 0.0L);
    CHECK(t.option > prev);                 // more rate volatility -> more valuable call
    CHECK(t.callable <= ptw + 1e-9L);       // optimal exercise is worth at least the best fixed date
    CHECK(t.callable <= t.straight);
    CHECK(t.callable <= 101.0L + 4.0L + 1e-9L + 100.0L);  // sanity: bounded
    prev = t.option;
  }
  // Deep discount bond: the call is far out of the money -> option close to zero.
  const Callable cheap = premium_callable("0.01");
  const long double cheap_opt = call_option_tree(cheap.mat, cheap.ladders, cheap.calls, 0.05L, 0.01L).option;
  std::printf("    option(8%%) = %.6Lf  option(1%%) = %.6Lf per 100\n", call_option_tree(c.mat, c.ladders, c.calls, 0.05L, 0.01L).option, cheap_opt);
  CHECK(cheap_opt >= 0.0L);
  CHECK(cheap_opt < 0.5L);
  CHECK_THROWS(call_option_tree(c.mat, c.ladders, c.calls, 0.05L, -0.01L));
}

TEST(value_bond_reports_lattice_call_option) {
  CurveSet cs;
  cs["FLAT"] = YieldCurve{"FLAT", {{1.0L, 0.05L}}};
  BondRecord r;
  r.curve_id = "FLAT";
  const Callable c = premium_callable("0.08");
  r.spec = c.spec;
  r.spec.calls = c.calls;
  ValuationResult v = value_bond(r, cs);
  REQUIRE(v.ok);
  CHECK(v.call_option > Decimal128{});
  CHECK(v.callable_tree.to_ld() <= v.dirty.to_ld() + 1e-9L);
  CHECK(v.tree_steps >= 24);
  r.rate_vol_bps = 300;
  const ValuationResult hi = value_bond(r, cs);
  CHECK(hi.call_option > v.call_option);
  r.spec.calls.clear();
  v = value_bond(r, cs);
  CHECK(v.call_option == Decimal128{});
  CHECK(v.tree_steps == 0);
}

TEST(holiday_file_coverage_warning) {
  CurveSet cs;
  cs["FLAT"] = YieldCurve{"FLAT", {{1.0L, 0.07L}}};
  BondRecord r;
  r.curve_id = "FLAT";
  r.spec = bond("2024-04-08", "2031-04-08", "2025-06-16", "0.0725", Frequency::SemiAnnual, DayCount::Thirty360US);
  r.spec.calendar = Calendar::IN;
  r.spec.roll = Roll::Following;
  clear_custom_holidays();
  CHECK(value_bond(r, cs).holiday_coverage_year == 0);  // no file loaded: nothing to warn about
  add_holiday(Calendar::IN, d("2026-11-10"));
  CHECK(value_bond(r, cs).holiday_coverage_year == 2026);  // pays until 2031, list ends 2026
  r.spec.roll = Roll::Unadjusted;
  CHECK(value_bond(r, cs).holiday_coverage_year == 0);  // unadjusted dates never roll
  r.spec.roll = Roll::Following;
  r.spec.maturity = d("2026-10-08");
  CHECK(value_bond(r, cs).holiday_coverage_year == 0);  // fully inside the covered years
  r.spec.calendar = Calendar::US;
  r.spec.maturity = d("2031-04-08");
  CHECK(value_bond(r, cs).holiday_coverage_year == 0);  // US list empty: rule-based calendar is complete
  clear_custom_holidays();
}

TF_MAIN("pricer")
