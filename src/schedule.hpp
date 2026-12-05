// schedule.hpp — coupon schedule generation.
//
// * Front stubs (SHORT_FRONT / LONG_FRONT) roll backward from maturity (market default).
// * Back stubs  (SHORT_BACK  / LONG_BACK)  roll forward from the issue date.
// * ZERO frequency yields a single accrual period with annual quasi-periods for discounting.
// Accrual dates are unadjusted (street convention); payment dates follow the roll rule
// on the bond's holiday calendar.
#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include "date.hpp"
#include "day_count.hpp"

namespace yubi {

enum class Frequency : uint8_t { Zero = 0, Annual = 1, SemiAnnual = 2, Quarterly = 4, Monthly = 12 };
enum class StubType : uint8_t { ShortFront, LongFront, ShortBack, LongBack };

Frequency parse_frequency(std::string_view s);
const char* to_string(Frequency f) noexcept;
StubType parse_stub(std::string_view s);
const char* to_string(StubType s) noexcept;

struct Period {
  Date start;            // unadjusted accrual start
  Date end;              // unadjusted accrual end
  Date pay;              // business-day adjusted payment date
  bool regular = true;   // exactly one notional coupon period
  int32_t anchor_index = 0;  // quasi-date index of the anchor-side boundary
};

struct Schedule {
  std::vector<Period> periods;
  Frequency frequency = Frequency::SemiAnnual;
  int periods_per_year = 2;  // compounding frequency (1 for zero-coupon)
  int step_months = 6;
  DayCount day_count = DayCount::Thirty360US;
  bool backward = true;  // quasi dates generated backward from maturity
  bool eom = false;      // end-of-month rule (anchor is a month-end)
  Date anchor;           // maturity (backward) or issue date (forward)

  // k-th notional coupon date counted from the anchor.
  Date quasi_date(int k) const noexcept {
    return add_months(anchor, (backward ? -k : k) * step_months, eom);
  }
};

Schedule build_schedule(Date issue, Date maturity, Frequency freq, StubType stub, Roll roll, DayCount dc,
                        Calendar cal = Calendar::Weekend);

// Visits every notional (quasi) coupon period overlapping [a, b) inside `p` and calls
// fn(overlap_days, quasi_period_days) using the day-count numerator of `dc`.
template <class Fn>
void for_each_quasi_segment(const Schedule& s, const Period& p, Date a, Date b, DayCount dc, Fn&& fn) {
  if (!(a < b)) return;
  if (p.regular) {
    fn(day_count_days(dc, a, b), day_count_days(dc, p.start, p.end));
    return;
  }
  constexpr int kMaxSegments = 4096;
  for (int k = p.anchor_index; k < p.anchor_index + kMaxSegments; ++k) {
    const Date lo = s.backward ? s.quasi_date(k + 1) : s.quasi_date(k);
    const Date hi = s.backward ? s.quasi_date(k) : s.quasi_date(k + 1);
    const Date x = max(a, lo), y = min(b, hi);
    if (x < y) fn(day_count_days(dc, x, y), day_count_days(dc, lo, hi));
    if (s.backward ? (lo <= a) : (hi >= b)) break;
  }
}

}  // namespace yubi
