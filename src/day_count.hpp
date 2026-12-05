// day_count.hpp — day-count conventions and the accrued-interest engine.
//
//   THIRTY_360_US  : 30/360 Bond Basis (SIA) incl. end-of-February rules
//   THIRTY_360_EU  : 30E/360 Eurobond Basis
//   ACT_360        : actual days / 360
//   ACT_365F       : actual days / 365
//   ACT_ACT_ICMA   : actual days / (frequency x actual days of the (quasi-)coupon period)
#pragma once

#include <cstdint>
#include <string_view>

#include "date.hpp"
#include "fixed_point.hpp"

namespace yubi {

enum class DayCount : uint8_t { Thirty360US, Thirty360EU, Act360, Act365F, ActActICMA };

DayCount parse_day_count(std::string_view s);
const char* to_string(DayCount dc) noexcept;

int64_t thirty360_us_days(Date d1, Date d2) noexcept;
int64_t thirty360_eu_days(Date d1, Date d2) noexcept;

// Day-count numerator between two dates (actual days for the ACT family).
int64_t day_count_days(DayCount dc, Date d1, Date d2) noexcept;

// Fixed denominator: 360 / 365; 0 for ACT/ACT ICMA (period-dependent).
int64_t year_basis(DayCount dc) noexcept;

struct Schedule;
struct Period;

// notional_rate x YearFraction(from, to) inside `period`, as an exact rational with a
// single half-even rounding per (quasi-)coupon segment. For ACT/ACT ICMA the year
// fraction is  sum_segments overlap_days / (freq x quasi_period_days).
Decimal128 accrual_amount(const Schedule& s, const Period& p, Date from, Date to, Decimal128 notional_rate);

// Fraction of coupon periods elapsed between `from` and `to` inside `period`
// in actual days (stub periods are measured against their notional quasi-coupon periods).
// Used as the exact discounting exponent t_i.
long double period_fraction(const Schedule& s, const Period& p, Date from, Date to);

}  // namespace yubi
