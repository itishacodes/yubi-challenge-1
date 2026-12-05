#include "schedule.hpp"

#include <stdexcept>
#include <string>

namespace yubi {

Frequency parse_frequency(std::string_view s) {
  if (s == "ZERO" || s == "0") return Frequency::Zero;
  if (s == "ANNUAL" || s == "1") return Frequency::Annual;
  if (s == "SEMIANNUAL" || s == "2") return Frequency::SemiAnnual;
  if (s == "QUARTERLY" || s == "4") return Frequency::Quarterly;
  if (s == "MONTHLY" || s == "12") return Frequency::Monthly;
  throw std::invalid_argument("unknown frequency '" + std::string(s) + "'");
}

const char* to_string(Frequency f) noexcept {
  switch (f) {
    case Frequency::Zero: return "ZERO";
    case Frequency::Annual: return "ANNUAL";
    case Frequency::SemiAnnual: return "SEMIANNUAL";
    case Frequency::Quarterly: return "QUARTERLY";
    case Frequency::Monthly: return "MONTHLY";
  }
  return "?";
}

StubType parse_stub(std::string_view s) {
  if (s.empty() || s == "SHORT_FRONT" || s == "NONE") return StubType::ShortFront;
  if (s == "LONG_FRONT") return StubType::LongFront;
  if (s == "SHORT_BACK") return StubType::ShortBack;
  if (s == "LONG_BACK") return StubType::LongBack;
  throw std::invalid_argument("unknown stub type '" + std::string(s) + "'");
}

const char* to_string(StubType s) noexcept {
  switch (s) {
    case StubType::ShortFront: return "SHORT_FRONT";
    case StubType::LongFront: return "LONG_FRONT";
    case StubType::ShortBack: return "SHORT_BACK";
    case StubType::LongBack: return "LONG_BACK";
  }
  return "?";
}

Schedule build_schedule(Date issue, Date maturity, Frequency freq, StubType stub, Roll roll, DayCount dc,
                        Calendar cal) {
  if (!(issue < maturity)) throw std::invalid_argument("schedule: issue date must precede maturity");
  Schedule s;
  s.frequency = freq;
  s.periods_per_year = freq == Frequency::Zero ? 1 : static_cast<int>(freq);
  s.step_months = 12 / s.periods_per_year;
  s.day_count = dc;
  constexpr int kMaxPeriods = 2000;  // 100+ years of monthly coupons

  if (freq == Frequency::Zero) {
    s.backward = true;
    s.anchor = maturity;
    s.eom = is_end_of_month(maturity);
    s.periods.push_back(Period{issue, maturity, adjust(maturity, roll, cal), false, 0});
    return s;
  }

  const bool backward = stub == StubType::ShortFront || stub == StubType::LongFront;
  s.backward = backward;
  s.anchor = backward ? maturity : issue;
  s.eom = is_end_of_month(s.anchor);

  if (backward) {
    int k = 0;  // quasi_date(k) > issue for k < K
    while (s.quasi_date(k) > issue) {
      if (++k > kMaxPeriods) throw std::invalid_argument("schedule: too many periods");
    }
    const int K = k;
    const bool exact = s.quasi_date(K) == issue;
    s.periods.reserve(static_cast<size_t>(K));
    for (int j = K - 1; j >= 0; --j) {
      const Date start = (j == K - 1) ? issue : s.quasi_date(j + 1);
      const Date end = s.quasi_date(j);
      s.periods.push_back(Period{start, end, adjust(end, roll, cal), (j < K - 1) || exact, j});
    }
    if (!exact && stub == StubType::LongFront && s.periods.size() >= 2) {
      Period merged{issue, s.periods[1].end, s.periods[1].pay, false, s.periods[1].anchor_index};
      s.periods.erase(s.periods.begin());
      s.periods[0] = merged;
    }
  } else {
    int k = 1;  // quasi_date(k) < maturity for 1 <= k <= K
    while (s.quasi_date(k) < maturity) {
      if (++k > kMaxPeriods) throw std::invalid_argument("schedule: too many periods");
    }
    const int K = k - 1;
    const bool exact = s.quasi_date(K + 1) == maturity;
    s.periods.reserve(static_cast<size_t>(K + 1));
    for (int j = 0; j <= K; ++j) {
      const Date start = s.quasi_date(j);
      const Date end = (j == K) ? maturity : s.quasi_date(j + 1);
      s.periods.push_back(Period{start, end, adjust(end, roll, cal), (j < K) || exact, j});
    }
    if (!exact && stub == StubType::LongBack && s.periods.size() >= 2) {
      const size_t n = s.periods.size();
      Period merged{s.periods[n - 2].start, maturity, s.periods[n - 1].pay, false, s.periods[n - 2].anchor_index};
      s.periods.pop_back();
      s.periods.back() = merged;
    }
  }
  return s;
}

}  // namespace yubi
