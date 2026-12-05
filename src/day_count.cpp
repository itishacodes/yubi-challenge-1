#include "day_count.hpp"

#include <stdexcept>
#include <string>

#include "schedule.hpp"

namespace yubi {

DayCount parse_day_count(std::string_view s) {
  if (s == "30_360_US" || s == "THIRTY_360_US" || s == "30/360") return DayCount::Thirty360US;
  if (s == "30_360_EU" || s == "THIRTY_360_EU" || s == "30E/360") return DayCount::Thirty360EU;
  if (s == "ACT_360" || s == "ACT/360") return DayCount::Act360;
  if (s == "ACT_365F" || s == "ACT/365F") return DayCount::Act365F;
  if (s == "ACT_ACT_ICMA" || s == "ACT/ACT") return DayCount::ActActICMA;
  throw std::invalid_argument("unknown day count '" + std::string(s) + "'");
}

const char* to_string(DayCount dc) noexcept {
  switch (dc) {
    case DayCount::Thirty360US: return "30_360_US";
    case DayCount::Thirty360EU: return "30_360_EU";
    case DayCount::Act360: return "ACT_360";
    case DayCount::Act365F: return "ACT_365F";
    case DayCount::ActActICMA: return "ACT_ACT_ICMA";
  }
  return "?";
}

int64_t thirty360_us_days(Date d1, Date d2) noexcept {
  int y1, m1, dd1, y2, m2, dd2;
  d1.ymd(y1, m1, dd1);
  d2.ymd(y2, m2, dd2);
  const bool feb1 = is_last_day_of_february(d1);
  const bool feb2 = is_last_day_of_february(d2);
  // SIA Bond Basis rules, applied in order:
  if (feb1 && feb2) dd2 = 30;           // 1. both last-of-Feb -> D2 = 30
  if (feb1) dd1 = 30;                   // 2. D1 last-of-Feb   -> D1 = 30
  if (dd2 == 31 && dd1 >= 30) dd2 = 30; // 3. D2 = 31 and D1 >= 30 -> D2 = 30
  if (dd1 == 31) dd1 = 30;              // 4. D1 = 31 -> 30
  return 360LL * (y2 - y1) + 30LL * (m2 - m1) + (dd2 - dd1);
}

int64_t thirty360_eu_days(Date d1, Date d2) noexcept {
  int y1, m1, dd1, y2, m2, dd2;
  d1.ymd(y1, m1, dd1);
  d2.ymd(y2, m2, dd2);
  if (dd1 == 31) dd1 = 30;
  if (dd2 == 31) dd2 = 30;
  return 360LL * (y2 - y1) + 30LL * (m2 - m1) + (dd2 - dd1);
}

int64_t day_count_days(DayCount dc, Date d1, Date d2) noexcept {
  switch (dc) {
    case DayCount::Thirty360US: return thirty360_us_days(d1, d2);
    case DayCount::Thirty360EU: return thirty360_eu_days(d1, d2);
    default: return static_cast<int64_t>(d2 - d1);
  }
}

int64_t year_basis(DayCount dc) noexcept {
  switch (dc) {
    case DayCount::Act365F: return 365;
    case DayCount::ActActICMA: return 0;
    default: return 360;
  }
}

Decimal128 accrual_amount(const Schedule& s, const Period& p, Date from, Date to, Decimal128 notional_rate) {
  if (notional_rate.is_zero() || !(from < to)) return Decimal128{};
  if (s.day_count != DayCount::ActActICMA) {
    return notional_rate.mul_div(day_count_days(s.day_count, from, to), year_basis(s.day_count));
  }
  Decimal128 acc{};
  const int64_t f = s.periods_per_year;
  for_each_quasi_segment(s, p, from, to, s.day_count, [&](int64_t overlap, int64_t quasi) {
    acc += notional_rate.mul_div(overlap, f * (quasi > 0 ? quasi : 1));
  });
  return acc;
}

long double period_fraction(const Schedule& s, const Period& p, Date from, Date to) {
  // Discount exponents always use actual elapsed days (ICMA yield convention): a 30/360
  // numerator can be zero over a real calendar day (e.g. Mar 30 -> Mar 31 under 30E/360),
  // which would make the price yield-insensitive and the YTM undefined.
  long double frac = 0.0L;
  for_each_quasi_segment(s, p, from, to, DayCount::ActActICMA, [&](int64_t overlap, int64_t quasi) {
    frac += static_cast<long double>(overlap) / static_cast<long double>(quasi > 0 ? quasi : 1);
  });
  return frac;
}

}  // namespace yubi
