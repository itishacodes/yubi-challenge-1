#include "pricer.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace yubi {
namespace {

// The only places where the engine leaves Decimal128: extended-precision transcendentals
// (80-bit x87 on x86-64, IEEE binary128 on AArch64). Results are deterministic for a
// given binary and are rounded half-to-even back into Decimal128 by the callers.
inline long double xexp(long double x) { return std::exp(x); }
inline long double xlog1p(long double x) { return std::log1p(x); }

}  // namespace

namespace {

PricingContext prepare_impl(const BondSpec& spec, Date redemption, Decimal128 redemption_amount) {
  if (spec.settlement < spec.issue) throw std::invalid_argument("settlement precedes issue date");
  if (!(spec.settlement < spec.maturity)) throw std::invalid_argument("bond has matured at settlement");
  if (spec.coupon_rate < Decimal128{}) throw std::invalid_argument("negative coupon rate");
  if (!(spec.settlement < redemption) || spec.maturity < redemption) {
    throw std::invalid_argument("redemption date must lie in (settlement, maturity]");
  }

  PricingContext ctx;
  ctx.schedule = build_schedule(spec.issue, spec.maturity, spec.frequency, spec.stub, spec.roll, spec.day_count,
                                spec.calendar);
  ctx.comp_freq = ctx.schedule.periods_per_year;
  ctx.settlement = spec.settlement;
  const auto& periods = ctx.schedule.periods;

  size_t k = 0;  // current period: start <= settlement < end
  while (k < periods.size() && !(spec.settlement < periods[k].end)) ++k;
  if (k == periods.size()) throw std::invalid_argument("settlement beyond final coupon period");
  ctx.current_period = k;

  const Decimal128 hundred = Decimal128::from_int(100);
  const Decimal128 notional_rate = hundred * spec.coupon_rate;  // annual coupon per 100 face
  const bool zero = spec.frequency == Frequency::Zero;
  ctx.accrued = zero ? Decimal128{}
                     : accrual_amount(ctx.schedule, periods[k], periods[k].start, spec.settlement, notional_rate);

  ctx.flows.reserve(periods.size() - k);
  long double t = 0.0L;
  for (size_t j = k; j < periods.size(); ++j) {
    const Period& p = periods[j];
    const bool last = !(p.end < redemption);  // redemption falls inside (or at the end of) this period
    const Date end = last ? redemption : p.end;
    const Date from = j == k ? spec.settlement : p.start;
    t += period_fraction(ctx.schedule, p, from, end);
    Decimal128 amount{};
    if (!zero) {
      amount = (p.regular && end == p.end) ? notional_rate.mul_div(1, ctx.comp_freq)
                                           : accrual_amount(ctx.schedule, p, p.start, end, notional_rate);
    }
    const Date pay = end == p.end ? p.pay : adjust(end, spec.roll, spec.calendar);
    if (last) amount += redemption_amount;
    ctx.flows.push_back(CashFlow{end, pay, amount, amount.to_ld(), t, j > k && p.regular && end == p.end});
    if (last) break;
  }
  return ctx;
}

}  // namespace

PricingContext prepare(const BondSpec& spec) { return prepare_impl(spec, spec.maturity, Decimal128::from_int(100)); }

PricingContext prepare_to_call(const BondSpec& spec, const CallOption& call) {
  if (!(call.date < spec.maturity)) throw std::invalid_argument("call date must precede maturity");
  if (call.price <= Decimal128{}) throw std::invalid_argument("call price must be positive");
  return prepare_impl(spec, call.date, call.price);
}

PriceDerivs price_derivs(const PricingContext& ctx, long double y) {
  const long double f = static_cast<long double>(ctx.comp_freq);
  const long double base = 1.0L + y / f;
  if (!(base > 0.0L)) throw std::domain_error("yield below -100% per period");
  const long double lb = xlog1p(y / f);
  const long double inv_fb = 1.0L / (f * base);
  // expl() costs ~400ns on x87, so regular periods reuse the previous discount factor
  // times the one-period factor v^-1 (relative drift < 1e-16 over 600 periods).
  const long double v_inv = xexp(-lb);
  long double df = 1.0L;
  PriceDerivs r;
  for (const CashFlow& cf : ctx.flows) {
    df = cf.unit_step ? df * v_inv : xexp(-cf.t * lb);
    const long double pv = cf.amount_ld * df;
    r.price += pv;
    r.d1 -= cf.t * pv;
    r.d2 += cf.t * (cf.t + 1.0L) * pv;
  }
  r.d1 *= inv_fb;
  r.d2 *= inv_fb * inv_fb;
  return r;
}

Decimal128 dirty_price(const PricingContext& ctx, long double y) {
  const long double f = static_cast<long double>(ctx.comp_freq);
  if (!(1.0L + y / f > 0.0L)) throw std::domain_error("yield below -100% per period");
  const long double lb = xlog1p(y / f);
  const long double v_inv = xexp(-lb);
  long double df = 1.0L;
  Decimal128 total{};
  for (const CashFlow& cf : ctx.flows) {
    df = cf.unit_step ? df * v_inv : xexp(-cf.t * lb);
    total += Decimal128::from_ld(cf.amount_ld * df);  // one rounding per discounted cash flow
  }
  return total;
}

YtmResult solve_ytm(const PricingContext& ctx, long double target, long double guess) {
  YtmResult res;
  constexpr int kMaxIter = 200;
  constexpr long double kXTol = 1e-15L;
  if (!std::isfinite(target) || target <= 0.0L) {
    res.error = "target price must be positive and finite";
    return res;
  }
  // f(y) = P(y) - target is strictly decreasing: keep f(a) > 0 > f(b).
  long double a = kYieldLo, b = kYieldHi;
  long double fa = price_derivs(ctx, a).price - target;
  long double fb = price_derivs(ctx, b).price - target;
  if (fa == 0.0L) { res.yield = a; res.converged = true; return res; }
  if (fb == 0.0L) { res.yield = b; res.converged = true; return res; }
  if (fa < 0.0L || fb > 0.0L) {
    res.above_range = fb > 0.0L;
    res.error = "target price outside attainable range for y in [-50%, 500%]";
    return res;
  }

  long double x = std::isfinite(guess) && guess > a && guess < b ? guess : 0.05L;
  PriceDerivs pd = price_derivs(ctx, x);
  long double fx = pd.price - target;
  long double xp = a, fp = fa;  // previous iterate (for inverse quadratic interpolation)
  long double step_prev = b - a;
  int stall = 0;
  bool last_fallback = false;

  for (int it = 1; it <= kMaxIter; ++it) {
    res.iterations = it;
    if (fx == 0.0L) break;
    const long double width_before = b - a;
    if (fx > 0.0L) { a = x; fa = fx; } else { b = x; fb = fx; }
    // Only interpolation steps count towards a stall (Newton is judged by its own test).
    if (last_fallback) stall = (b - a) > 0.5L * width_before ? stall + 1 : 0;

    long double xn = 0.0L;
    bool newton_ok = false;
    if (pd.d1 < 0.0L && std::isfinite(pd.d1)) {
      xn = x - fx / pd.d1;
      // Accept only if inside the bracket and contracting at least 2x vs the previous step.
      newton_ok = xn > a && xn < b && std::fabs(2.0L * fx) <= std::fabs(step_prev * pd.d1);
    }
    last_fallback = !newton_ok;
    if (newton_ok) {
      ++res.newton_steps;
    } else {
      ++res.fallback_steps;
      // Brent-style: inverse quadratic interpolation through (a, b, previous), else secant.
      long double s;
      if (fa != fb && fa != fp && fb != fp && xp > a && xp < b) {
        s = a * fb * fp / ((fa - fb) * (fa - fp)) + b * fa * fp / ((fb - fa) * (fb - fp)) +
            xp * fa * fb / ((fp - fa) * (fp - fb));
      } else {
        s = b - fb * (b - a) / (fb - fa);
      }
      const long double margin = 0.05L * (b - a);
      if (!std::isfinite(s) || s <= a + margin || s >= b - margin || stall >= 2) {
        s = 0.5L * (a + b);  // guaranteed contraction
        stall = 0;
      }
      xn = s;
    }
    const long double step = xn - x;
    xp = x;
    fp = fx;
    step_prev = step;
    x = xn;
    pd = price_derivs(ctx, x);
    fx = pd.price - target;
    if (std::fabs(step) <= kXTol * (1.0L + std::fabs(x)) || (b - a) <= kXTol) {
      res.iterations = it;
      break;
    }
  }
  res.yield = x;
  res.converged = std::isfinite(x) && std::fabs(fx) <= 1e-9L * (1.0L + target);
  if (!res.converged) res.error = "solver failed to converge";
  return res;
}

RiskMetrics risk_metrics(const PricingContext& ctx, long double y) {
  const PriceDerivs pd = price_derivs(ctx, y);
  const long double f = static_cast<long double>(ctx.comp_freq);
  RiskMetrics r;
  if (pd.price <= 0.0L) return r;
  r.modified = -pd.d1 / pd.price;
  r.macaulay = r.modified * (1.0L + y / f);
  r.convexity = pd.d2 / pd.price;
  r.dv01 = -pd.d1 * 1e-4L;
  return r;
}

CallTreeResult call_option_tree(const PricingContext& mat, const std::vector<PricingContext>& call_ladders,
                                const std::vector<CallOption>& calls, long double y, long double sigma, int max_steps) {
  if (call_ladders.size() != calls.size()) throw std::invalid_argument("call ladders / call terms size mismatch");
  if (mat.flows.empty()) throw std::invalid_argument("no cash flows");
  if (!(sigma >= 0.0L) || !std::isfinite(sigma)) throw std::invalid_argument("rate volatility must be >= 0");
  const double f = static_cast<double>(mat.comp_freq);
  if (!(1.0L + y / mat.comp_freq > 0.0L)) throw std::domain_error("yield below -100% per period");
  const double rho = f * std::log1p(static_cast<double>(y) / f);  // continuously-compounded equivalent

  struct Event { double t; double amount; bool call; int step; double lambda; };
  std::vector<Event> ev;
  ev.reserve(mat.flows.size() + calls.size());
  for (const CashFlow& cf : mat.flows) ev.push_back({static_cast<double>(cf.t) / f, static_cast<double>(cf.amount_ld), false, 0, 1.0});
  for (size_t i = 0; i < calls.size(); ++i) {
    const CashFlow& last = call_ladders[i].flows.back();
    // On a coupon date the coupon is paid either way (it is a regular flow); between coupon dates
    // the issuer also pays the partial coupon accrued up to the call.
    bool on_coupon = false;
    for (const CashFlow& cf : mat.flows) on_coupon = on_coupon || cf.accrual_end == last.accrual_end;
    const long double k = calls[i].price.to_ld();
    const long double ai = on_coupon ? 0.0L : last.amount_ld - k;
    ev.push_back({static_cast<double>(last.t) / f, static_cast<double>(k + ai), true, 0, 1.0});
  }
  // Latest first; at equal times the call decision precedes the coupon paid on that date.
  std::sort(ev.begin(), ev.end(), [](const Event& a, const Event& b) { return a.t != b.t ? a.t > b.t : a.call > b.call; });
  const double T = static_cast<double>(mat.flows.back().t) / f;
  const int n = std::clamp(static_cast<int>(std::ceil(24.0 * T)), 24, std::max(24, max_steps));
  const double dt = T / n;
  const double s = static_cast<double>(sigma) * std::sqrt(dt);  // per-step shock (rate units)
  for (Event& e : ev) e.step = std::clamp(static_cast<int>(std::ceil(e.t / dt)) - 1, 0, n - 1);  // t in (k dt, (k+1) dt]

  // Node (k,j): short rate r = theta_k + x_kj, x_kj = s*(2j - k). Discount over a sub-step h:
  // exp(-r h) = exp(-theta_k h + s k h) * exp(-2 s h)^j  (one exp pair per step, then products).
  std::vector<double> theta(static_cast<size_t>(n));
  auto sub_discount_sum = [&](const std::vector<double>& q, int k, double h) {  // sum_j Q(k,j) exp(-r h)
    double g = std::exp(-theta[static_cast<size_t>(k)] * h + s * k * h), sum = 0.0;
    const double ratio = std::exp(-2.0 * s * h);
    for (int j = 0; j <= k; ++j, g *= ratio) sum += q[static_cast<size_t>(j)] * g;
    return sum;
  };
  // Forward induction on Arrow-Debreu prices Q(k,j): theta_k in closed form so that
  // sum_j Q(k,j) exp(-r dt) = P((k+1) dt). Each off-grid event also gets lambda = P(t) / E[D(t)],
  // so every cash flow (and every fixed call strategy) is repriced exactly, not just grid points.
  std::vector<double> q(static_cast<size_t>(n) + 2, 0.0), qn(static_cast<size_t>(n) + 2, 0.0);
  q[0] = 1.0;
  const double u = std::exp(-2.0 * s * dt);
  size_t fwd = ev.size();  // events ascending in time = reverse order
  for (int i = 0; i < n; ++i) {
    double e = std::exp(s * i * dt);  // exp(-x_i0 dt)
    double sum = 0.0;
    for (int j = 0; j <= i; ++j, e *= u) sum += q[static_cast<size_t>(j)] * e;
    const double p_next = std::exp(-rho * (i + 1) * dt);
    theta[static_cast<size_t>(i)] = std::log(sum / p_next) / dt;
    while (fwd > 0 && ev[fwd - 1].step == i) {
      Event& x = ev[--fwd];
      x.lambda = std::exp(-rho * x.t) / sub_discount_sum(q, i, x.t - i * dt);
    }
    const double scale = p_next / sum;  // exp(-theta_i dt)
    std::fill(qn.begin(), qn.begin() + i + 2, 0.0);
    e = std::exp(s * i * dt);
    for (int j = 0; j <= i; ++j, e *= u) {
      const double half = 0.5 * q[static_cast<size_t>(j)] * scale * e;
      qn[static_cast<size_t>(j)] += half;
      qn[static_cast<size_t>(j) + 1] += half;
    }
    q.swap(qn);
  }

  // Backward induction, straight (vs) and callable (vc) together, all values expressed at k*dt:
  // W = exp(-r dt) E[V_{k+1}], then events latest-first: flow W += a*D(t); call W = min(W, K*D(t)).
  std::vector<double> vs(static_cast<size_t>(n) + 2, 0.0), vc(static_cast<size_t>(n) + 2, 0.0);
  size_t e_idx = 0;
  for (int k = n - 1; k >= 0; --k) {
    const double scale = std::exp(-theta[static_cast<size_t>(k)] * dt);
    double e = scale * std::exp(s * k * dt);
    for (int j = 0; j <= k; ++j, e *= u) {
      vs[static_cast<size_t>(j)] = e * 0.5 * (vs[static_cast<size_t>(j)] + vs[static_cast<size_t>(j) + 1]);
      vc[static_cast<size_t>(j)] = e * 0.5 * (vc[static_cast<size_t>(j)] + vc[static_cast<size_t>(j) + 1]);
    }
    for (; e_idx < ev.size() && ev[e_idx].step == k; ++e_idx) {
      const Event& x = ev[e_idx];
      const double h = x.t - k * dt;
      double g = x.lambda * std::exp(-theta[static_cast<size_t>(k)] * h + s * k * h);
      const double ratio = std::exp(-2.0 * s * h);
      for (int j = 0; j <= k; ++j, g *= ratio) {
        const double pv = x.amount * g;
        if (x.call) {
          vc[static_cast<size_t>(j)] = std::min(vc[static_cast<size_t>(j)], pv);
        } else {
          vs[static_cast<size_t>(j)] += pv;
          vc[static_cast<size_t>(j)] += pv;
        }
      }
    }
  }
  CallTreeResult r;
  r.steps = n;
  r.straight = vs[0];
  r.callable = vc[0];
  r.option = std::max(0.0L, r.straight - r.callable);
  return r;
}

long double demand_quantity(const DemandSpec& d, long double price, long double yield) {
  if (d.model == DemandModel::IsoElastic) return d.base_quantity * xexp(-d.param * xlog1p(price / d.reference_price - 1.0L));
  return d.base_quantity * xexp(d.param * (yield - d.benchmark_yield));
}

DemandResult demand_analytics(const PricingContext& ctx, long double y, const DemandSpec& d) {
  DemandResult r;
  const PriceDerivs pd = price_derivs(ctx, y);
  const long double P = pd.price;
  r.quantity = demand_quantity(d, P, y);
  r.revenue = r.quantity * P / 100.0L;
  // Point elasticity: iso-elastic -> -eta; semi-elastic in yield -> beta * P / (dP/dy).
  r.elasticity = d.model == DemandModel::IsoElastic ? -d.param : d.param * P / pd.d1;

  constexpr long double h = 1e-6L;
  const long double pu = price_derivs(ctx, y + h).price, pdn = price_derivs(ctx, y - h).price;
  const long double qu = demand_quantity(d, pu, y + h), qd = demand_quantity(d, pdn, y - h);
  r.elasticity_fd = ((qu - qd) / r.quantity) / ((pu - pdn) / P);

  constexpr int kShocks[4] = {-50, -10, 10, 50};
  const long double f = static_cast<long double>(ctx.comp_freq);
  for (size_t i = 0; i < 4; ++i) {
    DemandShock& s = r.shocks[i];
    s.bps = kShocks[i];
    const long double ys = y + kShocks[i] * 1e-4L;
    if (!(1.0L + ys / f > 0.0L)) continue;
    const long double ps = price_derivs(ctx, ys).price;
    s.quantity = demand_quantity(d, ps, ys);
    s.dq_frac = r.quantity != 0.0L ? s.quantity / r.quantity - 1.0L : 0.0L;
    s.revenue_change = s.quantity * ps / 100.0L - r.revenue;
  }
  return r;
}

DemandModel parse_demand_model(std::string_view s) {
  if (s == "ISO" || s == "ISO_ELASTIC") return DemandModel::IsoElastic;
  if (s.empty() || s == "SEMI" || s == "SEMI_ELASTIC") return DemandModel::SemiElasticYield;
  throw std::invalid_argument("unknown demand model '" + std::string(s) + "'");
}

const char* to_string(DemandModel m) noexcept {
  return m == DemandModel::IsoElastic ? "ISO" : "SEMI";
}

}  // namespace yubi
