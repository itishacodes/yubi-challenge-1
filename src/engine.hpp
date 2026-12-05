// engine.hpp — high-throughput batch valuation engine, curve handling and CSV/JSON I/O.
#pragma once

#include <cstdint>
#include <iosfwd>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "pricer.hpp"

namespace yubi {

// Piecewise-linear spot/benchmark curve on tenor (years); flat extrapolation.
struct YieldCurve {
  std::string id;
  std::vector<std::pair<long double, long double>> points;  // (tenor_years, yield), sorted
  long double at(long double tenor) const;
};

using CurveSet = std::map<std::string, YieldCurve>;

struct BondRecord {
  BondSpec spec;
  std::string issuer;
  std::string currency;
  std::string curve_id;
  long double spread_bps = 0;
  std::optional<Decimal128> market_clean;  // per 100; when present YTM is implied from it
  DemandModel demand_model = DemandModel::SemiElasticYield;
  long double demand_param = 0;
  long double base_demand = 0;
  long double rate_vol_bps = 100;  // normal short-rate volatility for the call-option lattice (bp/yr)
};

struct ValuationResult {
  std::string id;
  bool ok = false;
  std::string error;
  bool from_market_price = false;
  Decimal128 input_yield;  // curve + spread (model yield)
  Decimal128 ytm;          // solved yield-to-maturity
  Decimal128 ytw;          // yield-to-worst over maturity + every live call (== ytm for bullets)
  std::string workout_date;  // redemption date of the worst scenario
  Decimal128 workout_price;  // redemption price of the worst scenario (per 100)
  int live_calls = 0;
  bool ytm_capped = false;
  Decimal128 call_option;    // issuer call option value on the Ho-Lee lattice (per 100; 0 for bullets)
  Decimal128 callable_tree;  // option-adjusted callable dirty price = straight dirty - call_option
  int tree_steps = 0;
  int holiday_coverage_year = 0;  // >0: a rolled payment falls after this last year of the exchange holiday file  // maturity yield beyond +500% (only possible when a call is the workout)
  Decimal128 clean;        // per 100
  Decimal128 dirty;        // per 100
  Decimal128 accrued;      // per 100
  Decimal128 accrued_position;  // currency, on face
  Decimal128 macaulay, modified, convexity;
  Decimal128 dv01;              // currency per 1bp on the position face
  Decimal128 elasticity, elasticity_fd;
  Decimal128 demand_qty, revenue;
  Decimal128 dq_m50, dq_m10, dq_p10, dq_p50;          // fractional demand shift
  Decimal128 drev_m50, drev_m10, drev_p10, drev_p50;  // revenue impact (currency)
  std::string next_pay_date;  // business-day adjusted on the bond's calendar
  int solver_iterations = 0;
  int cashflows = 0;
  long double roundtrip_error = 0;  // |ytw - input_yield| when priced from the curve
};

CurveSet load_curves_csv(const std::string& path);
std::vector<BondRecord> load_bonds_csv(const std::string& path);

ValuationResult value_bond(const BondRecord& bond, const CurveSet& curves);

// Work-partitioned parallel valuation: workers claim fixed-size chunks through a single
// relaxed atomic cursor (lock-free) and write into pre-sized, index-addressed slots, so
// the output order is identical to the input order regardless of thread scheduling.
// If `latencies_ns` is non-null it receives the per-bond wall-clock latency.
std::vector<ValuationResult> value_batch(const std::vector<BondRecord>& bonds, const CurveSet& curves,
                                         unsigned threads, std::vector<uint32_t>* latencies_ns = nullptr);

// Deterministic synthetic portfolios. `adversarial` widens to 0-40% coupons, 1 day to
// 50 years, leap-day/month-end dates, all stubs/conventions and yields in [-5%, +50%].
std::vector<BondRecord> generate_bonds(size_t n, uint64_t seed, bool adversarial,
                                       const std::vector<std::string>& curve_ids);

// FNV-1a 64-bit fingerprint over every numeric output (bitwise determinism check).
uint64_t fingerprint(const std::vector<ValuationResult>& results);

struct InvariantReport {
  size_t bonds = 0, identity_fail = 0, roundtrip_fail = 0, monotonic_fail = 0,
         elasticity_fail = 0, nonfinite_fail = 0, valuation_errors = 0, ytw_fail = 0, tree_fail = 0, callable = 0,
         holiday_warnings = 0;
  bool deterministic = true;
  bool passed() const {
    return identity_fail + roundtrip_fail + monotonic_fail + elasticity_fail + nonfinite_fail + ytw_fail + tree_fail +
               valuation_errors == 0 && deterministic;
  }
};

InvariantReport verify_invariants(const std::vector<BondRecord>& bonds, const std::vector<ValuationResult>& results,
                                  const CurveSet& curves, unsigned threads);

struct BenchRow {
  unsigned threads = 1;
  size_t bonds = 0;
  double wall_s = 0, p50_us = 0, p95_us = 0, p99_us = 0, max_us = 0, bonds_per_sec = 0;
  size_t errors = 0;
};

// Self-contained printable HTML report (valuation table, invariant results, benchmark).
void write_html(const std::string& path, const std::vector<ValuationResult>& results,
                const std::vector<BondRecord>& bonds, const InvariantReport* invariants,
                const std::vector<BenchRow>& bench, const std::string& environment);

void print_table(std::ostream& os, const std::vector<ValuationResult>& results, const std::vector<BondRecord>& bonds);
void write_json(const std::string& path, const std::vector<ValuationResult>& results);
void write_csv(const std::string& path, const std::vector<ValuationResult>& results);

}  // namespace yubi
