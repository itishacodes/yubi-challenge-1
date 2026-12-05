#include "engine.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <unordered_map>

namespace yubi {
namespace {

std::string_view trim(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '"')) s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '"')) s.remove_suffix(1);
  return s;
}

std::vector<std::string> split_csv(const std::string& line) {
  std::vector<std::string> out;
  size_t start = 0;
  while (true) {
    const size_t pos = line.find(',', start);
    out.emplace_back(trim(std::string_view(line).substr(start, pos == std::string::npos ? std::string::npos : pos - start)));
    if (pos == std::string::npos) break;
    start = pos + 1;
  }
  return out;
}

long double to_ld(const std::string& s, const char* field) {
  if (s.empty()) throw std::invalid_argument(std::string("missing numeric field ") + field);
  char* end = nullptr;
  const long double v = std::strtold(s.c_str(), &end);
  if (end == s.c_str() || *end != '\0' || !std::isfinite(v)) {
    throw std::invalid_argument(std::string("bad numeric field ") + field + "='" + s + "'");
  }
  return v;
}

struct CsvTable {
  std::unordered_map<std::string, size_t> col;
  std::vector<std::vector<std::string>> rows;
  std::vector<size_t> line_no;

  const std::string& get(size_t r, const char* name) const {
    static const std::string kEmpty;
    const auto it = col.find(name);
    if (it == col.end() || it->second >= rows[r].size()) return kEmpty;
    return rows[r][it->second];
  }
  void require(std::initializer_list<const char*> names, const std::string& path) const {
    for (const char* n : names) {
      if (!col.count(n)) throw std::runtime_error(path + ": missing required column '" + n + "'");
    }
  }
};

CsvTable read_csv(const std::string& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open " + path);
  CsvTable t;
  std::string line;
  size_t n = 0;
  bool header = true;
  while (std::getline(in, line)) {
    ++n;
    const std::string_view tv = trim(line);
    if (tv.empty() || tv.front() == '#') continue;
    auto cells = split_csv(line);
    if (header) {
      for (size_t i = 0; i < cells.size(); ++i) t.col[cells[i]] = i;
      header = false;
    } else {
      t.rows.push_back(std::move(cells));
      t.line_no.push_back(n);
    }
  }
  return t;
}

// SplitMix64: tiny, fast, fully deterministic PRNG for synthetic portfolios.
struct SplitMix64 {
  uint64_t s;
  uint64_t next() {
    uint64_t z = (s += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
  }
  int64_t range(int64_t lo, int64_t hi) {  // inclusive
    return lo + static_cast<int64_t>(next() % static_cast<uint64_t>(hi - lo + 1));
  }
  double unit() { return static_cast<double>(next() >> 11) * 0x1.0p-53; }
};

Decimal128 checked(long double v, const char* what) {
  if (!std::isfinite(v)) throw std::domain_error(std::string("non-finite output: ") + what);
  return Decimal128::from_ld(v);
}

void fnv_mix(uint64_t& h, const void* data, size_t len) {
  const auto* p = static_cast<const unsigned char*>(data);
  for (size_t i = 0; i < len; ++i) {
    h ^= p[i];
    h *= 0x100000001B3ULL;
  }
}

std::string json_escape(const std::string& s) {
  std::string o;
  for (char c : s) {
    if (c == '"' || c == '\\') o.push_back('\\');
    if (static_cast<unsigned char>(c) >= 0x20) o.push_back(c);
  }
  return o;
}

}  // namespace

long double YieldCurve::at(long double tenor) const {
  if (points.empty()) throw std::runtime_error("curve " + id + " has no points");
  if (tenor <= points.front().first) return points.front().second;
  if (tenor >= points.back().first) return points.back().second;
  const auto it = std::lower_bound(points.begin(), points.end(), tenor,
                                   [](const auto& p, long double t) { return p.first < t; });
  const auto& hi = *it;
  const auto& lo = *(it - 1);
  const long double w = (tenor - lo.first) / (hi.first - lo.first);
  return lo.second + w * (hi.second - lo.second);
}

CurveSet load_curves_csv(const std::string& path) {
  const CsvTable t = read_csv(path);
  t.require({"curve_id", "tenor_years", "yield"}, path);
  CurveSet cs;
  for (size_t r = 0; r < t.rows.size(); ++r) {
    const std::string& id = t.get(r, "curve_id");
    YieldCurve& c = cs[id];
    c.id = id;
    c.points.emplace_back(to_ld(t.get(r, "tenor_years"), "tenor_years"), to_ld(t.get(r, "yield"), "yield"));
  }
  for (auto& [id, c] : cs) std::sort(c.points.begin(), c.points.end());
  return cs;
}

std::vector<BondRecord> load_bonds_csv(const std::string& path) {
  const CsvTable t = read_csv(path);
  t.require({"bond_id", "face_value", "coupon_rate", "frequency", "day_count", "issue_date", "maturity_date",
             "settlement_date", "curve_id"},
            path);
  std::vector<BondRecord> out;
  out.reserve(t.rows.size());
  for (size_t r = 0; r < t.rows.size(); ++r) {
    try {
      BondRecord b;
      BondSpec& s = b.spec;
      s.id = t.get(r, "bond_id");
      s.face = Decimal128::parse(t.get(r, "face_value"));
      s.coupon_rate = Decimal128::parse(t.get(r, "coupon_rate"));
      s.frequency = parse_frequency(t.get(r, "frequency"));
      s.day_count = parse_day_count(t.get(r, "day_count"));
      s.roll = t.get(r, "roll").empty() ? Roll::Unadjusted : parse_roll(t.get(r, "roll"));
      s.stub = parse_stub(t.get(r, "stub"));
      s.calendar = parse_calendar(t.get(r, "calendar"));
      // call_schedule: "YYYY-MM-DD@price;YYYY-MM-DD@price" (price per 100 face)
      const std::string& cs = t.get(r, "call_schedule");
      for (size_t pos = 0; pos < cs.size();) {
        const size_t semi = std::min(cs.find(';', pos), cs.size());
        const std::string item(trim(std::string_view(cs).substr(pos, semi - pos)));
        if (!item.empty()) {
          const size_t at = item.find('@');
          if (at == std::string::npos) throw std::invalid_argument("call_schedule entry needs date@price: " + item);
          s.calls.push_back(CallOption{Date::parse(item.substr(0, at)), Decimal128::parse(item.substr(at + 1))});
        }
        pos = semi + 1;
      }
      s.issue = Date::parse(t.get(r, "issue_date"));
      s.maturity = Date::parse(t.get(r, "maturity_date"));
      s.settlement = Date::parse(t.get(r, "settlement_date"));
      b.issuer = t.get(r, "issuer");
      b.currency = t.get(r, "currency");
      b.curve_id = t.get(r, "curve_id");
      if (!t.get(r, "spread_bps").empty()) b.spread_bps = to_ld(t.get(r, "spread_bps"), "spread_bps");
      if (!t.get(r, "market_clean_price").empty()) b.market_clean = Decimal128::parse(t.get(r, "market_clean_price"));
      b.demand_model = parse_demand_model(t.get(r, "demand_model"));
      if (!t.get(r, "demand_param").empty()) b.demand_param = to_ld(t.get(r, "demand_param"), "demand_param");
      if (!t.get(r, "rate_vol_bps").empty()) b.rate_vol_bps = to_ld(t.get(r, "rate_vol_bps"), "rate_vol_bps");
      if (b.rate_vol_bps < 0) throw std::invalid_argument("rate_vol_bps must be >= 0");
      b.base_demand = t.get(r, "base_demand").empty() ? s.face.to_ld() : to_ld(t.get(r, "base_demand"), "base_demand");
      out.push_back(std::move(b));
    } catch (const std::exception& e) {
      throw std::runtime_error(path + ":" + std::to_string(t.line_no[r]) + ": " + e.what());
    }
  }
  return out;
}

ValuationResult value_bond(const BondRecord& bond, const CurveSet& curves) {
  ValuationResult r;
  r.id = bond.spec.id;
  try {
    const BondSpec& spec = bond.spec;
    const PricingContext ctx = prepare(spec);
    const auto cit = curves.find(bond.curve_id);
    if (cit == curves.end()) throw std::invalid_argument("unknown curve '" + bond.curve_id + "'");
    const long double tenor = static_cast<long double>(spec.maturity - spec.settlement) / 365.25L;
    const long double y_bench = cit->second.at(tenor);
    const long double y_model = y_bench + bond.spread_bps * 1e-4L;
    r.input_yield = checked(y_model, "model yield");

    // Redemption scenarios: maturity plus every call still live after settlement.
    std::vector<PricingContext> scen;
    std::vector<CallOption> scen_call;
    scen.reserve(1 + spec.calls.size());
    scen.push_back(ctx);
    scen_call.push_back(CallOption{spec.maturity, Decimal128::from_int(100)});
    for (const CallOption& c : spec.calls) {
      if (spec.settlement < c.date && c.date < spec.maturity) {
        scen.push_back(prepare_to_call(spec, c));
        scen_call.push_back(c);
      }
    }
    r.live_calls = static_cast<int>(scen.size()) - 1;

    Decimal128 dirty;
    if (bond.market_clean) {
      dirty = *bond.market_clean + ctx.accrued;
      r.from_market_price = true;
    } else {
      // Price-to-worst: the issuer exercises whichever redemption is cheapest for it.
      dirty = dirty_price(scen[0], y_model);
      for (size_t i = 1; i < scen.size(); ++i) dirty = std::min(dirty, dirty_price(scen[i], y_model));
    }
    const long double target = dirty.to_ld();
    // Deliberately start the curve path from the coupon rate so the solver does real work.
    const long double guess = bond.market_clean ? y_model : spec.coupon_rate.to_ld();
    size_t worst = 0;
    long double ytm = kYieldHi, ytw = 0;
    bool have_worst = false;
    int iterations = 0;
    for (size_t i = 0; i < scen.size(); ++i) {
      const YtmResult sol = solve_ytm(scen[i], target, guess);
      iterations += sol.iterations;
      if (!sol.converged) {
        // A redemption whose implied yield exceeds +500% can never be the worst case: skip it.
        if (sol.above_range && scen.size() > 1) {
          if (i == 0) r.ytm_capped = true;
          continue;
        }
        throw std::runtime_error("YTM: " + sol.error);
      }
      if (i == 0) ytm = sol.yield;
      if (!have_worst || sol.yield < ytw) { ytw = sol.yield; worst = i; have_worst = true; }
    }
    if (!have_worst) throw std::runtime_error("YTM: no redemption scenario attainable");
    if (!bond.market_clean) r.roundtrip_error = std::fabs(ytw - y_model);
    const PricingContext& wctx = scen[worst];
    const long double y = ytw;
    r.ytw = checked(ytw, "ytw");
    r.workout_date = scen_call[worst].date.to_string();
    r.workout_price = scen_call[worst].price;

    const RiskMetrics risk = risk_metrics(wctx, y);
    DemandSpec ds;
    ds.model = bond.demand_model;
    ds.param = bond.demand_param;
    ds.base_quantity = bond.base_demand > 0 ? bond.base_demand : spec.face.to_ld();
    ds.benchmark_yield = y_bench;
    ds.reference_price = price_derivs(wctx, y_model).price;  // iso-elastic anchor: fair value at curve + spread
    const DemandResult dm = demand_analytics(wctx, y, ds);

    const long double face = spec.face.to_ld();
    r.ytm = checked(ytm, "ytm");
    r.dirty = dirty;
    r.accrued = ctx.accrued;
    r.clean = dirty - ctx.accrued;
    r.accrued_position = (ctx.accrued * spec.face).mul_div(1, 100);
    r.macaulay = checked(risk.macaulay, "macaulay");
    r.modified = checked(risk.modified, "modified");
    r.convexity = checked(risk.convexity, "convexity");
    r.dv01 = checked(risk.dv01 * face / 100.0L, "dv01");
    r.elasticity = checked(dm.elasticity, "elasticity");
    r.elasticity_fd = checked(dm.elasticity_fd, "elasticity_fd");
    r.demand_qty = checked(dm.quantity, "demand");
    r.revenue = checked(dm.revenue, "revenue");
    r.dq_m50 = checked(dm.shocks[0].dq_frac, "dq");
    r.dq_m10 = checked(dm.shocks[1].dq_frac, "dq");
    r.dq_p10 = checked(dm.shocks[2].dq_frac, "dq");
    r.dq_p50 = checked(dm.shocks[3].dq_frac, "dq");
    r.drev_m50 = checked(dm.shocks[0].revenue_change, "drev");
    r.drev_m10 = checked(dm.shocks[1].revenue_change, "drev");
    r.drev_p10 = checked(dm.shocks[2].revenue_change, "drev");
    r.drev_p50 = checked(dm.shocks[3].revenue_change, "drev");
    r.next_pay_date = ctx.flows.front().pay_date.to_string();
    // Issuer call option on a short-rate lattice (flat curve at the pricing yield: curve + spread,
    // or the implied YTM for market-quoted bonds). Bullets carry no option.
    if (r.live_calls > 0) {
      const std::vector<PricingContext> ladders(scen.begin() + 1, scen.end());
      const std::vector<CallOption> terms(scen_call.begin() + 1, scen_call.end());
      const long double y_tree = bond.market_clean ? (r.ytm_capped ? ytw : ytm) : y_model;
      const CallTreeResult tr = call_option_tree(ctx, ladders, terms, y_tree, bond.rate_vol_bps * 1e-4L);
      r.call_option = checked(tr.option, "call option");
      r.callable_tree = checked(price_derivs(ctx, y_tree).price - tr.option, "callable tree price");
      r.tree_steps = tr.steps;
    } else {
      r.callable_tree = checked(price_derivs(ctx, bond.market_clean ? ytm : y_model).price, "straight price");  // no option
    }
    if (spec.roll != Roll::Unadjusted) {
      const int covered = holiday_file_last_year(spec.calendar);
      if (covered > 0 && ctx.flows.back().pay_date.year() > covered) r.holiday_coverage_year = covered;
    }
    r.solver_iterations = iterations;
    r.cashflows = static_cast<int>(wctx.flows.size());
    r.ok = true;
  } catch (const std::exception& e) {
    r.ok = false;
    r.error = e.what();
  }
  return r;
}

std::vector<ValuationResult> value_batch(const std::vector<BondRecord>& bonds, const CurveSet& curves,
                                         unsigned threads, std::vector<uint32_t>* latencies_ns) {
  const size_t n = bonds.size();
  std::vector<ValuationResult> out(n);
  if (latencies_ns) latencies_ns->assign(n, 0);
  if (threads == 0) threads = std::max(1u, std::thread::hardware_concurrency());
  constexpr size_t kChunk = 64;
  threads = static_cast<unsigned>(std::min<size_t>(threads, std::max<size_t>(1, (n + kChunk - 1) / kChunk)));

  std::atomic<size_t> cursor{0};
  auto worker = [&]() {
    for (;;) {
      const size_t begin = cursor.fetch_add(kChunk, std::memory_order_relaxed);
      if (begin >= n) return;
      const size_t end = std::min(n, begin + kChunk);
      for (size_t i = begin; i < end; ++i) {
        if (latencies_ns) {
          const auto t0 = std::chrono::steady_clock::now();
          out[i] = value_bond(bonds[i], curves);
          const auto t1 = std::chrono::steady_clock::now();
          (*latencies_ns)[i] = static_cast<uint32_t>(
              std::min<int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count(), UINT32_MAX));
        } else {
          out[i] = value_bond(bonds[i], curves);
        }
      }
    }
  };
  {
    std::vector<std::jthread> pool;
    pool.reserve(threads > 0 ? threads - 1 : 0);
    for (unsigned t = 1; t < threads; ++t) pool.emplace_back(worker);
    worker();
  }  // jthreads join here
  return out;
}

std::vector<BondRecord> generate_bonds(size_t n, uint64_t seed, bool adversarial,
                                       const std::vector<std::string>& curve_ids) {
  if (curve_ids.empty()) throw std::invalid_argument("generate_bonds: no curves");
  SplitMix64 rng{seed};
  std::vector<BondRecord> out;
  out.reserve(n);
  static constexpr Frequency kFreq[5] = {Frequency::Zero, Frequency::Annual, Frequency::SemiAnnual,
                                         Frequency::Quarterly, Frequency::Monthly};
  static constexpr int64_t kFaceReal[4] = {100, 1000, 1000000, 10000000};
  static constexpr int64_t kFaceAdv[4] = {1, 100, 1000000, 1000000000};
  const Date leap_day = Date::from_ymd(2024, 2, 29);
  for (size_t i = 0; i < n; ++i) {
    BondRecord b;
    BondSpec& s = b.spec;
    char id[32];
    std::snprintf(id, sizeof id, "%s%07zu", adversarial ? "ADV" : "SYN", i);
    s.id = id;
    if (adversarial) {
      s.frequency = kFreq[rng.range(0, 4)];
    } else {
      const double u = rng.unit();
      s.frequency = u < 0.10 ? Frequency::Zero : u < 0.30 ? Frequency::Annual : u < 0.80 ? Frequency::SemiAnnual
                  : u < 0.95 ? Frequency::Quarterly : Frequency::Monthly;
    }
    s.day_count = static_cast<DayCount>(rng.range(0, 4));
    s.roll = static_cast<Roll>(rng.range(0, 2));
    s.calendar = static_cast<Calendar>(rng.range(0, 3));
    s.stub = adversarial ? static_cast<StubType>(rng.range(0, 3))
                         : (rng.unit() < 0.7 ? StubType::ShortFront : static_cast<StubType>(rng.range(1, 3)));

    if (adversarial) {
      s.settlement = rng.unit() < 0.15 ? leap_day : Date::from_ymd(2020, 1, 1).add_days(static_cast<int32_t>(rng.range(0, 4017)));
      s.issue = rng.unit() < 0.10 ? s.settlement : s.settlement.add_days(-static_cast<int32_t>(rng.range(1, 3650)));
      if (rng.unit() < 0.05) s.issue = Date::from_ymd(2024, 2, 29);
      if (s.settlement < s.issue) s.issue = s.settlement;
      const double u = rng.unit();
      const int32_t days = u < 0.25 ? static_cast<int32_t>(rng.range(1, 60)) : static_cast<int32_t>(rng.range(1, 18262));
      s.maturity = s.settlement.add_days(days);
      if (rng.unit() < 0.10) {  // snap to month-end (EOM schedules, Feb 28/29)
        Date eom = add_months(Date::from_ymd(s.maturity.year(), s.maturity.month(), 1), 1, false).add_days(-1);
        if (s.settlement < eom) s.maturity = eom;
      }
      s.coupon_rate = s.frequency == Frequency::Zero ? Decimal128{} : Decimal128::from_raw(static_cast<i128>(rng.range(0, 4000)) * 100000000);
      s.face = Decimal128::from_int(kFaceAdv[rng.range(0, 3)]);
      b.curve_id = curve_ids[0];
      b.spread_bps = static_cast<long double>(rng.range(-500, 5000));
    } else {
      s.settlement = Date::from_ymd(2025, 1, 1).add_days(static_cast<int32_t>(rng.range(0, 364)));
      s.issue = s.settlement.add_days(-static_cast<int32_t>(rng.range(0, 3650)));
      s.maturity = s.settlement.add_days(static_cast<int32_t>(rng.range(180, 30 * 365)));
      s.coupon_rate = s.frequency == Frequency::Zero ? Decimal128{} : Decimal128::from_raw(static_cast<i128>(rng.range(50, 1200)) * 100000000);
      s.face = Decimal128::from_int(kFaceReal[rng.range(0, 3)]);
      b.curve_id = curve_ids[static_cast<size_t>(rng.range(0, static_cast<int64_t>(curve_ids.size()) - 1))];
      b.spread_bps = static_cast<long double>(rng.range(0, 300));
    }
    if (!(s.issue < s.maturity)) s.issue = s.maturity.add_days(-1);
    {  // independent stream so call schedules do not perturb the rest of the portfolio
      SplitMix64 crng{seed ^ (0xC0FFEEULL + i * 0x9E3779B97F4A7C15ULL)};
      const int32_t life = s.maturity - s.settlement;
      if (life > 3 && crng.unit() < (adversarial ? 0.25 : 0.15)) {
        const int ncalls = static_cast<int>(crng.range(1, 3));
        for (int c = 0; c < ncalls; ++c) {
          const Date cd = s.settlement.add_days(static_cast<int32_t>(crng.range(1, life - 1)));
          s.calls.push_back(CallOption{cd, Decimal128::from_raw(static_cast<i128>(crng.range(10000, 10500)) * 10000000000LL)});
        }
      }
    }
    b.demand_model = (i % 2 == 0) ? DemandModel::SemiElasticYield : DemandModel::IsoElastic;
    b.demand_param = b.demand_model == DemandModel::IsoElastic ? 0.5L + static_cast<long double>(rng.range(0, 450)) / 100.0L
                                                               : 5.0L + static_cast<long double>(rng.range(0, 4500)) / 100.0L;
    b.base_demand = s.face.to_ld();
    out.push_back(std::move(b));
  }
  return out;
}

uint64_t fingerprint(const std::vector<ValuationResult>& results) {
  uint64_t h = 0xCBF29CE484222325ULL;
  for (const ValuationResult& r : results) {
    fnv_mix(h, r.id.data(), r.id.size());
    const unsigned char ok = r.ok ? 1 : 0;
    fnv_mix(h, &ok, 1);
    const Decimal128* fields[] = {&r.input_yield, &r.ytm, &r.ytw, &r.workout_price, &r.clean, &r.dirty, &r.accrued, &r.accrued_position,
                                  &r.macaulay, &r.modified, &r.convexity, &r.dv01, &r.elasticity, &r.elasticity_fd,
                                  &r.demand_qty, &r.revenue, &r.dq_m50, &r.dq_m10, &r.dq_p10, &r.dq_p50,
                                  &r.drev_m50, &r.drev_m10, &r.drev_p10, &r.drev_p50,
                                  &r.call_option, &r.callable_tree};
    for (const Decimal128* f : fields) {
      const i128 raw = f->raw();
      fnv_mix(h, &raw, sizeof raw);
    }
    fnv_mix(h, &r.solver_iterations, sizeof r.solver_iterations);
  }
  return h;
}

InvariantReport verify_invariants(const std::vector<BondRecord>& bonds, const std::vector<ValuationResult>& results,
                                  const CurveSet& curves, unsigned threads) {
  InvariantReport rep;
  rep.bonds = bonds.size();
  const Decimal128 identity_tol = Decimal128::from_raw(10);  // 1e-11
  for (size_t i = 0; i < bonds.size(); ++i) {
    const ValuationResult& r = results[i];
    if (!r.ok) {
      if (r.error.find("non-finite") != std::string::npos) ++rep.nonfinite_fail;
      else ++rep.valuation_errors;
      continue;
    }
    if ((r.dirty - (r.clean + r.accrued)).abs() > identity_tol) ++rep.identity_fail;
    if (r.live_calls > 0) ++rep.callable;
    if (r.ytw > r.ytm) ++rep.ytw_fail;  // yield-to-worst can never exceed yield-to-maturity
    if (r.holiday_coverage_year > 0) ++rep.holiday_warnings;
    // Lattice: option >= 0, and the issuer's optimal (stochastic) exercise is never worth less to it
    // than the best fixed call date, so callable_tree <= price-to-worst (double-precision lattice: 1e-9 relative).
    if (r.call_option < Decimal128{} ||
        (!r.from_market_price && r.live_calls > 0 &&
         r.callable_tree.to_ld() > r.dirty.to_ld() + 1e-9L * std::max(100.0L, r.dirty.to_ld()))) {
      ++rep.tree_fail;
    }

    const PricingContext ctx = prepare(bonds[i].spec);
    const long double y = r.ytm.to_ld();
    const PriceDerivs pd = price_derivs(ctx, y);
    if (!r.from_market_price) {
      // Round-trip is measured on the workout scenario (yield-to-worst == model yield).
      // 1e-10, widened only by the Decimal128 price quantum when |dP/dy| is tiny.
      const long double quantum = static_cast<long double>(ctx.flows.size() + 1) * 1e-12L / std::fabs(pd.d1);
      if (r.roundtrip_error > std::max(1e-10L, quantum)) ++rep.roundtrip_fail;
    }
    const long double f = static_cast<long double>(ctx.comp_freq);
    const long double lo = y - 1e-4L, hi = y + 1e-4L;
    if (1.0L + lo / f > 0.0L) {
      const bool ld_ok = price_derivs(ctx, lo).price > pd.price && pd.price > price_derivs(ctx, hi).price;
      const bool dec_ok = dirty_price(ctx, lo) > dirty_price(ctx, y) && dirty_price(ctx, y) > dirty_price(ctx, hi);
      if (!ld_ok || !dec_ok) ++rep.monotonic_fail;
    }
    const long double e = r.elasticity.to_ld(), efd = r.elasticity_fd.to_ld();
    if (e > 0.0L || std::fabs(e - efd) > 1e-6L * std::max(1.0L, std::fabs(e))) ++rep.elasticity_fail;
  }
  const unsigned alt = threads == 1 ? 4u : 1u;
  rep.deterministic = fingerprint(value_batch(bonds, curves, alt)) == fingerprint(results);
  return rep;
}

void print_table(std::ostream& os, const std::vector<ValuationResult>& results, const std::vector<BondRecord>& bonds) {
  char line[512];
  std::snprintf(line, sizeof line, "%-16s %-12s %-10s %4s %12s %12s %10s %10s %10s %8s %9s %14s %9s %9s %3s\n",
                "BOND", "DAYCOUNT", "FREQ", "SRC", "CLEAN", "DIRTY", "ACCRUED", "YTM%", "YTW%", "MODDUR", "CONVEX",
                "DV01(pos)", "ELAST", "dQ+10bp%", "IT");
  os << line << std::string(165, '-') << '\n';
  for (size_t i = 0; i < results.size(); ++i) {
    const ValuationResult& r = results[i];
    const BondSpec& s = bonds[i].spec;
    if (!r.ok) {
      std::snprintf(line, sizeof line, "%-16s ERROR: %s\n", r.id.c_str(), r.error.c_str());
      os << line;
      continue;
    }
    const std::string ytm_pct = r.ytm.mul_div(100, 1).to_string(6);
    const std::string dq_pct = r.dq_p10.mul_div(100, 1).to_string(4);
    const std::string ytw_pct = r.ytw.mul_div(100, 1).to_string(6);
    std::snprintf(line, sizeof line, "%-16s %-12s %-10s %4s %12s %12s %10s %10s %10s %8s %9s %14s %9s %9s %3d\n",
                  r.id.c_str(), to_string(s.day_count), to_string(s.frequency), r.from_market_price ? "MKT" : "CRV",
                  r.clean.to_string(6).c_str(), r.dirty.to_string(6).c_str(), r.accrued.to_string(6).c_str(),
                  ytm_pct.c_str(), ytw_pct.c_str(), r.modified.to_string(4).c_str(), r.convexity.to_string(3).c_str(),
                  r.dv01.to_string(2).c_str(), r.elasticity.to_string(4).c_str(), dq_pct.c_str(), r.solver_iterations);
    os << line;
  }
}

namespace {
std::string html_escape(const std::string& s) {
  std::string o;
  for (char c : s) {
    switch (c) {
      case '<': o += "&lt;"; break;
      case '>': o += "&gt;"; break;
      case '&': o += "&amp;"; break;
      case '"': o += "&quot;"; break;
      default: o.push_back(c);
    }
  }
  return o;
}
}  // namespace

void write_html(const std::string& path, const std::vector<ValuationResult>& results,
                const std::vector<BondRecord>& bonds, const InvariantReport* inv,
                const std::vector<BenchRow>& bench, const std::string& environment) {
  std::ofstream out(path);
  if (!out) throw std::runtime_error("cannot write " + path);
  size_t ok = 0;
  for (const auto& r : results) ok += r.ok ? 1 : 0;
  out << R"(<!doctype html><html lang="en"><head><meta charset="utf-8">
<title>Yubi Bond Pricing Engine - Valuation Report</title>
<style>
@page { size: A4 landscape; margin: 10mm; }
body { font-family: "DejaVu Sans", Helvetica, Arial, sans-serif; color: #111; margin: 24px; font-size: 12px; }
h1 { font-size: 20px; margin: 0 0 4px; } h2 { font-size: 15px; margin: 22px 0 8px; border-bottom: 2px solid #111; padding-bottom: 3px; }
.meta { color: #444; margin-bottom: 12px; } .meta b { color: #111; }
table { border-collapse: collapse; width: 100%; } th, td { padding: 3px 6px; border-bottom: 1px solid #ddd; text-align: right; white-space: nowrap; }
th { background: #f2f2f2; border-bottom: 2px solid #999; font-size: 11px; } td.l, th.l { text-align: left; }
tr:nth-child(even) td { background: #fafafa; } .pass { color: #0a7d32; font-weight: 700; } .fail { color: #b00020; font-weight: 700; }
.cards { display: flex; gap: 12px; flex-wrap: wrap; } .card { border: 1px solid #ccc; padding: 8px 12px; min-width: 150px; }
.card .v { font-size: 18px; font-weight: 700; } .card .k { color: #555; font-size: 11px; text-transform: uppercase; letter-spacing: .04em; }
.small { font-size: 10px; color: #555; } tr { page-break-inside: avoid; } .valuation { font-size: 10.5px; }
@media print { body { margin: 0; } .noprint { display: none; } h2 { page-break-after: avoid; } }
</style></head><body>
<h1>High-Precision Bond Pricing Engine &mdash; Valuation Report</h1>
<div class="meta">Problem 1 &middot; Itisha Maheshwari &middot; VIT Bhopal University | 23BCE10851 &middot; <b>Decimal128</b> (__int128, scale 1e12, round-half-even) &middot; prices per 100 face</div>
<div class="meta">)" << html_escape(environment) << R"(</div>
<div class="noprint small">Tip: use your browser's Print &rarr; Save as PDF (landscape) for a handout.</div>
<div class="cards">)";
  const char* status = inv ? (inv->passed() ? "PASS" : "FAIL") : "not run";
  out << "<div class=\"card\"><div class=\"k\">Bonds valued</div><div class=\"v\">" << ok << " / " << results.size() << "</div></div>";
  out << "<div class=\"card\"><div class=\"k\">Invariants</div><div class=\"v " << (inv && inv->passed() ? "pass" : "fail") << "\">" << status << "</div></div>";
  if (!bench.empty()) {
    const BenchRow& b = bench.back();
    char buf[256];
    std::snprintf(buf, sizeof buf, "<div class=\"card\"><div class=\"k\">Throughput (%u thr)</div><div class=\"v\">%.0f bonds/s</div></div>"
                  "<div class=\"card\"><div class=\"k\">p50 / p99 latency</div><div class=\"v\">%.1f / %.1f &micro;s</div></div>",
                  b.threads, b.bonds_per_sec, b.p50_us, b.p99_us);
    out << buf;
  }
  out << "</div>\n";

  if (inv) {
    auto row = [&](const char* name, const char* tol, size_t fails) {
      out << "<tr><td class=\"l\">" << name << "</td><td class=\"l\">" << tol << "</td><td>" << fails << "</td><td class=\""
          << (fails ? "fail\">FAIL" : "pass\">PASS") << "</td></tr>\n";
    };
    out << "<h2>Invariant verification (" << inv->bonds << " bonds, " << inv->callable << " callable)</h2>\n"
        << "<table><tr><th class=\"l\">Invariant</th><th class=\"l\">Tolerance</th><th>Failures</th><th>Result</th></tr>\n";
    row("Dirty = Clean + Accrued", "&le; 1e-11", inv->identity_fail);
    row("YTM / YTW round-trip from model price", "&le; 1e-10", inv->roundtrip_fail);
    row("Strict price-yield monotonicity", "P(y-1bp) &gt; P(y) &gt; P(y+1bp)", inv->monotonic_fail);
    row("Demand law &epsilon; &le; 0 and analytic = finite difference", "&le; 1e-6 (relative)", inv->elasticity_fail);
    row("Yield-to-worst &le; yield-to-maturity", "exact", inv->ytw_fail);
    row("Call option &ge; 0 and lattice callable price &le; price-to-worst", "&le; 1e-9 relative", inv->tree_fail);
    row("No NaN / Inf / overflow", "none", inv->nonfinite_fail);
    row("Valuation errors", "none", inv->valuation_errors);
    out << "<tr><td class=\"l\">Bitwise determinism (alternate thread count)</td><td class=\"l\">identical FNV-1a</td><td>-</td><td class=\""
        << (inv->deterministic ? "pass\">PASS" : "fail\">FAIL") << "</td></tr></table>\n";
  }

  if (!bench.empty()) {
    out << "<h2>Throughput benchmark (" << bench.back().bonds << " synthetic bonds, full pipeline per bond)</h2>\n"
        << "<table><tr><th>Threads</th><th>Wall (s)</th><th>p50 (&micro;s)</th><th>p95 (&micro;s)</th><th>p99 (&micro;s)</th>"
           "<th>Max (&micro;s)</th><th>Bonds/sec</th><th>Errors</th></tr>\n";
    for (const BenchRow& b : bench) {
      char buf[512];
      std::snprintf(buf, sizeof buf, "<tr><td>%u</td><td>%.3f</td><td>%.2f</td><td>%.2f</td><td>%.2f</td><td>%.2f</td><td>%.0f</td><td>%zu</td></tr>\n",
                    b.threads, b.wall_s, b.p50_us, b.p95_us, b.p99_us, b.max_us, b.bonds_per_sec, b.errors);
      out << buf;
    }
    out << "</table>\n";
  }

  out << "<h2>Valuations</h2>\n<table class=\"valuation\"><tr><th class=\"l\">Bond</th><th class=\"l\">Issuer</th><th class=\"l\">Conv.</th>"
         "<th class=\"l\">Freq</th><th class=\"l\">Cal</th><th>Src</th><th>Clean</th><th>Dirty</th><th>Accrued</th><th>YTM %</th><th>YTW %</th>"
         "<th class=\"l\">Workout</th><th>Call opt.</th><th>Mod dur</th><th>Convexity</th><th>DV01 (pos)</th><th>&epsilon;<sub>d</sub></th><th>&Delta;Q +10bp %</th></tr>\n";
  for (size_t i = 0; i < results.size(); ++i) {
    const ValuationResult& r = results[i];
    const BondSpec& s = bonds[i].spec;
    out << "<tr><td class=\"l\">" << html_escape(r.id) << "</td><td class=\"l\">" << html_escape(bonds[i].issuer) << "</td><td class=\"l\">"
        << to_string(s.day_count) << "</td><td class=\"l\">" << to_string(s.frequency) << "</td><td class=\"l\">" << to_string(s.calendar) << "</td>";
    if (!r.ok) {
      out << "<td colspan=\"13\" class=\"l fail\">" << html_escape(r.error) << "</td></tr>\n";
      continue;
    }
    out << "<td>" << (r.from_market_price ? "MKT" : "CRV") << "</td><td>" << r.clean.to_string(6) << "</td><td>" << r.dirty.to_string(6)
        << "</td><td>" << r.accrued.to_string(6) << "</td><td>" << r.ytm.mul_div(100, 1).to_string(4) << "</td><td>"
        << r.ytw.mul_div(100, 1).to_string(4) << "</td><td class=\"l\">" << r.workout_date
        << (r.workout_date != s.maturity.to_string() ? " (call)" : "") << (r.holiday_coverage_year > 0 ? " &#9888;" : "")
        << "</td><td>" << (r.live_calls > 0 ? r.call_option.to_string(4) : std::string("-")) << "</td><td>" << r.modified.to_string(4) << "</td><td>" << r.convexity.to_string(2)
        << "</td><td>" << r.dv01.to_string(2) << "</td><td>" << r.elasticity.to_string(4) << "</td><td>"
        << r.dq_p10.mul_div(100, 1).to_string(4) << "</td></tr>\n";
  }
  out << "</table>\n";
  {  // holiday-file coverage warnings
    std::vector<std::string> warn;
    int year = 0;
    for (size_t i = 0; i < results.size(); ++i) {
      if (results[i].holiday_coverage_year > 0) {
        warn.push_back(html_escape(results[i].id) + " (" + to_string(bonds[i].spec.calendar) + ", to " + bonds[i].spec.maturity.to_string() + ")");
        year = results[i].holiday_coverage_year;
      }
    }
    if (!warn.empty()) {
      out << "<h2>Holiday-file coverage warnings (" << warn.size() << " bonds)</h2>\n<p class=\"small\">&#9888; These bonds roll payment dates past "
          << year << ", the last year in the exchange holiday file. Moving festivals after that are unknown, so later rolls use the rule-based "
             "holidays only. Add the next exchange circular to <code>data/holidays.csv</code> when it is published.</p><p class=\"small\">";
      for (size_t i = 0; i < warn.size(); ++i) out << (i ? ", " : "") << warn[i];
      out << "</p>\n";
    }
  }
  out << "<p class=\"small\">CRV = priced from interpolated curve + spread (price-to-worst for callables); MKT = yields implied from the quoted clean price. "
         "YTW = minimum yield over maturity and every live call; risk and demand analytics use the workout scenario. "
         "Call opt. = issuer call option on a Ho-Lee binomial lattice (normal rate vol, default 100 bp/yr). "
         "DV01 is per position face. Generated by bond_engine.</p>\n</body></html>\n";
}

void write_json(const std::string& path, const std::vector<ValuationResult>& results) {
  std::ofstream out(path);
  if (!out) throw std::runtime_error("cannot write " + path);
  out << "{\n  \"engine\": \"yubi-bond-engine\",\n  \"precision\": \"Decimal128 (__int128, scale 1e12, half-even)\",\n"
      << "  \"price_basis\": \"per 100 face\",\n  \"results\": [\n";
  for (size_t i = 0; i < results.size(); ++i) {
    const ValuationResult& r = results[i];
    out << "    {\"bond_id\": \"" << json_escape(r.id) << "\", \"ok\": " << (r.ok ? "true" : "false");
    if (!r.ok) {
      out << ", \"error\": \"" << json_escape(r.error) << "\"}";
    } else {
      out << ", \"source\": \"" << (r.from_market_price ? "market_price" : "curve") << "\""
          << ", \"model_yield\": " << r.input_yield.to_string() << ", \"ytm\": " << r.ytm.to_string()
          << ", \"ytw\": " << r.ytw.to_string() << ", \"workout_date\": \"" << r.workout_date
          << "\", \"workout_price\": " << r.workout_price.to_string(6) << ", \"live_calls\": " << r.live_calls
          << ", \"ytm_capped\": " << (r.ytm_capped ? "true" : "false")
          << ", \"call_option_value\": " << r.call_option.to_string(8) << ", \"callable_price_tree\": " << r.callable_tree.to_string(8)
          << ", \"tree_steps\": " << r.tree_steps << ", \"holiday_file_covers_through\": "
          << (r.holiday_coverage_year > 0 ? std::to_string(r.holiday_coverage_year) : std::string("null"))
          << ", \"clean_price\": " << r.clean.to_string() << ", \"dirty_price\": " << r.dirty.to_string()
          << ", \"accrued_interest\": " << r.accrued.to_string()
          << ", \"accrued_position\": " << r.accrued_position.to_string(6)
          << ", \"macaulay_duration\": " << r.macaulay.to_string(10)
          << ", \"modified_duration\": " << r.modified.to_string(10)
          << ", \"convexity\": " << r.convexity.to_string(10) << ", \"dv01_position\": " << r.dv01.to_string(6)
          << ", \"demand\": {\"elasticity\": " << r.elasticity.to_string(10)
          << ", \"elasticity_finite_diff\": " << r.elasticity_fd.to_string(10)
          << ", \"quantity\": " << r.demand_qty.to_string(4) << ", \"revenue\": " << r.revenue.to_string(4)
          << ", \"shocks\": [{\"bps\": -50, \"dq\": " << r.dq_m50.to_string(10) << ", \"drevenue\": " << r.drev_m50.to_string(4)
          << "}, {\"bps\": -10, \"dq\": " << r.dq_m10.to_string(10) << ", \"drevenue\": " << r.drev_m10.to_string(4)
          << "}, {\"bps\": 10, \"dq\": " << r.dq_p10.to_string(10) << ", \"drevenue\": " << r.drev_p10.to_string(4)
          << "}, {\"bps\": 50, \"dq\": " << r.dq_p50.to_string(10) << ", \"drevenue\": " << r.drev_p50.to_string(4)
          << "}]}, \"next_payment_date\": \"" << r.next_pay_date << "\", \"solver_iterations\": " << r.solver_iterations << ", \"cashflows\": " << r.cashflows << "}";
    }
    out << (i + 1 < results.size() ? ",\n" : "\n");
  }
  out << "  ]\n}\n";
}

void write_csv(const std::string& path, const std::vector<ValuationResult>& results) {
  std::ofstream out(path);
  if (!out) throw std::runtime_error("cannot write " + path);
  out << "bond_id,ok,source,ytm,ytw,workout_date,clean_price,dirty_price,accrued_interest,macaulay_duration,modified_duration,"
         "convexity,dv01_position,elasticity,dq_minus50bp,dq_minus10bp,dq_plus10bp,dq_plus50bp,call_option_value,holiday_file_covers_through,error\n";
  for (const ValuationResult& r : results) {
    out << r.id << ',' << (r.ok ? "1" : "0") << ',' << (r.from_market_price ? "market" : "curve") << ','
        << r.ytm.to_string() << ',' << r.ytw.to_string() << ',' << r.workout_date << ',' << r.clean.to_string() << ',' << r.dirty.to_string() << ','
        << r.accrued.to_string() << ',' << r.macaulay.to_string(10) << ',' << r.modified.to_string(10) << ','
        << r.convexity.to_string(10) << ',' << r.dv01.to_string(6) << ',' << r.elasticity.to_string(10) << ','
        << r.dq_m50.to_string(10) << ',' << r.dq_m10.to_string(10) << ',' << r.dq_p10.to_string(10) << ','
        << r.dq_p50.to_string(10) << ',' << r.call_option.to_string(8) << ','
        << (r.holiday_coverage_year > 0 ? std::to_string(r.holiday_coverage_year) : std::string()) << ',' << r.error << '\n';
  }
}

}  // namespace yubi
