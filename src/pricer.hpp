// pricer.hpp — bond valuation kernel.
//
// All amounts are expressed per 100 of face value (market quoting convention).
//   Dirty(y) = sum_i CF_i * (1 + y/f)^(-t_i)        t_i = exact coupon-period fractions
//   Clean    = Dirty - Accrued                       (exact Decimal128 subtraction)
// Each discounted cash flow is evaluated in extended precision (the only transcendental
// step) and immediately rounded half-to-even into Decimal128; every ledger sum is exact.
#pragma once

#include <array>
#include <string>
#include <vector>

#include "date.hpp"
#include "day_count.hpp"
#include "fixed_point.hpp"
#include "schedule.hpp"

namespace yubi {

// Issuer call: the bond may be redeemed on `date` at `price` (per 100 face).
struct CallOption {
  Date date;
  Decimal128 price = Decimal128::from_int(100);
};

struct BondSpec {
  std::string id;
  Date issue;
  Date maturity;
  Date settlement;
  Decimal128 face = Decimal128::from_int(100);   // position notional (currency)
  Decimal128 coupon_rate;                        // annual, decimal (0.0725 = 7.25%)
  Frequency frequency = Frequency::SemiAnnual;
  DayCount day_count = DayCount::Thirty360US;
  Roll roll = Roll::Unadjusted;
  StubType stub = StubType::ShortFront;
  Calendar calendar = Calendar::Weekend;  // holiday calendar for payment-date rolls
  std::vector<CallOption> calls;          // call schedule (empty = bullet bond)
};

struct CashFlow {
  Date accrual_end;
  Date pay_date;
  Decimal128 amount;      // per 100 face (coupon + redemption)
  long double amount_ld;  // cached extended-precision copy for the solver kernel
  long double t;          // discount exponent in compounding periods
  bool unit_step;         // t == previous t + 1 exactly (regular period): DF_i = DF_{i-1} * v^-1
};

struct PricingContext {
  Schedule schedule;
  std::vector<CashFlow> flows;  // strictly after settlement
  Decimal128 accrued;           // per 100 face
  int comp_freq = 2;
  size_t current_period = 0;
  Date settlement;
};

// Builds schedule, accrued interest and the future cash-flow ladder to maturity. Throws on invalid terms.
PricingContext prepare(const BondSpec& spec);

// Same ladder, truncated at a call date: coupons accrue up to the call, then `call.price` is
// redeemed (a call between coupon dates pays the partial coupon). Requires settlement < call < maturity.
PricingContext prepare_to_call(const BondSpec& spec, const CallOption& call);

struct PriceDerivs {
  long double price = 0;  // dirty, per 100
  long double d1 = 0;     // dP/dy
  long double d2 = 0;     // d2P/dy2
};

// Extended-precision analytic kernel (used by the solver and risk analytics).
PriceDerivs price_derivs(const PricingContext& ctx, long double y);

// Decimal128 ledger price: sum of individually rounded discounted cash flows.
Decimal128 dirty_price(const PricingContext& ctx, long double y);

struct YtmResult {
  long double yield = 0;
  bool converged = false;
  int iterations = 0;
  int newton_steps = 0;
  int fallback_steps = 0;  // Brent-style interpolation / bisection steps
  bool above_range = false;  // target below P(+500%): the implied yield exceeds the bracket
  std::string error;
};

inline constexpr long double kYieldLo = -0.50L;
inline constexpr long double kYieldHi = 5.00L;

// Safeguarded Newton-Raphson + Brent hybrid on P_dirty(y) - target = 0, y in [-0.5, 5].
YtmResult solve_ytm(const PricingContext& ctx, long double target_dirty, long double guess);

struct RiskMetrics {
  long double macaulay = 0;   // years
  long double modified = 0;   // years
  long double convexity = 0;  // years^2
  long double dv01 = 0;       // price change per 100 face for a 1bp yield decrease
};

RiskMetrics risk_metrics(const PricingContext& ctx, long double y);

// Issuer call option valued on a Ho-Lee binomial short-rate lattice:
//   r(i,j) = theta_i + sigma*sqrt(dt)*(2j - i),  p = 1/2,  dt = T / steps (uniform)
// theta_i is fitted in closed form (forward induction on Arrow-Debreu prices) so the lattice
// reprices every zero-coupon bond on its grid exactly for the flat curve at yield `y`.
// Backward induction: flows are added at their exact times (sub-step discounting at the node
// rate); on a call date the issuer redeems if the continuation value exceeds call price +
// accrued, i.e. V = min(V, K + AI). Normal rates, so negative yields are allowed.
// Computed in double (a model value, not a ledger amount); rounded into Decimal128 by callers.
struct CallTreeResult {
  long double straight = 0;  // non-callable bond on the lattice (dirty, per 100)
  long double callable = 0;  // callable bond on the lattice (dirty, per 100)
  long double option = 0;    // issuer's call option = straight - callable (>= 0)
  int steps = 0;
};

// `calls[i]` must correspond to `call_ladders[i]` (= prepare_to_call(spec, calls[i])).
CallTreeResult call_option_tree(const PricingContext& maturity, const std::vector<PricingContext>& call_ladders,
                                const std::vector<CallOption>& calls, long double y, long double sigma,
                                int max_steps = 240);

enum class DemandModel : uint8_t { IsoElastic, SemiElasticYield };

struct DemandSpec {
  DemandModel model = DemandModel::SemiElasticYield;
  long double param = 0;            // eta (iso-elastic) or beta (semi-elastic, per unit yield)
  long double base_quantity = 0;    // Q0 (face notional demanded at the reference point)
  long double benchmark_yield = 0;  // y_bench
  long double reference_price = 100; // P0 (dirty, per 100): fair value at curve + spread
};

struct DemandShock {
  int bps = 0;
  long double quantity = 0;        // Q after the shock
  long double dq_frac = 0;         // Q'/Q - 1
  long double revenue_change = 0;  // Q'P'/100 - QP/100 (currency)
};

struct DemandResult {
  long double quantity = 0;
  long double elasticity = 0;     // analytic point elasticity (dQ/Q)/(dP/P)
  long double elasticity_fd = 0;  // central finite-difference check
  long double revenue = 0;        // Q * P / 100
  std::array<DemandShock, 4> shocks{};  // -50, -10, +10, +50 bps
};

long double demand_quantity(const DemandSpec& d, long double price, long double yield);
DemandResult demand_analytics(const PricingContext& ctx, long double y, const DemandSpec& d);

DemandModel parse_demand_model(std::string_view s);
const char* to_string(DemandModel m) noexcept;

}  // namespace yubi
