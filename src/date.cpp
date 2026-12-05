#include "date.hpp"

#include <cstdio>
#include <stdexcept>

namespace yubi {
namespace {

// Howard Hinnant's civil-calendar algorithms (exact for the proleptic Gregorian calendar).
constexpr int32_t days_from_civil(int y, int m, int d) noexcept {
  y -= m <= 2 ? 1 : 0;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const int yoe = y - era * 400;
  const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

constexpr void civil_from_days(int32_t z, int& y, int& m, int& d) noexcept {
  z += 719468;
  const int era = (z >= 0 ? z : z - 146096) / 146097;
  const int doe = z - era * 146097;
  const int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const int mp = (5 * doy + 2) / 153;
  d = doy - (153 * mp + 2) / 5 + 1;
  m = mp < 10 ? mp + 3 : mp - 9;
  y = yoe + era * 400 + (m <= 2 ? 1 : 0);
}

int parse_int(std::string_view s, size_t pos, size_t len) {
  if (pos + len > s.size()) throw std::invalid_argument("Date: truncated input");
  int v = 0;
  for (size_t i = pos; i < pos + len; ++i) {
    if (s[i] < '0' || s[i] > '9') throw std::invalid_argument("Date: non-digit in '" + std::string(s) + "'");
    v = v * 10 + (s[i] - '0');
  }
  return v;
}

}  // namespace

bool is_leap_year(int y) noexcept { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

int days_in_month(int y, int m) noexcept {
  static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  return (m == 2 && is_leap_year(y)) ? 29 : kDays[m - 1];
}

Date Date::from_ymd(int y, int m, int d) {
  if (m < 1 || m > 12 || d < 1 || d > days_in_month(y, m)) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "Date: invalid date %04d-%02d-%02d", y, m, d);
    throw std::invalid_argument(buf);
  }
  return Date(days_from_civil(y, m, d));
}

Date Date::parse(std::string_view iso) {
  while (!iso.empty() && (iso.back() == ' ' || iso.back() == '\r')) iso.remove_suffix(1);
  while (!iso.empty() && iso.front() == ' ') iso.remove_prefix(1);
  if (iso.size() != 10 || iso[4] != '-' || iso[7] != '-') {
    throw std::invalid_argument("Date: expected YYYY-MM-DD, got '" + std::string(iso) + "'");
  }
  return from_ymd(parse_int(iso, 0, 4), parse_int(iso, 5, 2), parse_int(iso, 8, 2));
}

void Date::ymd(int& y, int& m, int& d) const noexcept { civil_from_days(serial_, y, m, d); }
int Date::year() const noexcept { int y, m, d; ymd(y, m, d); return y; }
int Date::month() const noexcept { int y, m, d; ymd(y, m, d); return m; }
int Date::day() const noexcept { int y, m, d; ymd(y, m, d); return d; }

int Date::weekday() const noexcept {
  // 1970-01-01 was a Thursday (index 3 with Monday = 0).
  return static_cast<int>(((serial_ % 7) + 7 + 3) % 7);
}

std::string Date::to_string() const {
  int y, m, d;
  ymd(y, m, d);
  char buf[48];
  std::snprintf(buf, sizeof buf, "%04d-%02d-%02d", y, m, d);
  return buf;
}

bool is_end_of_month(Date d) noexcept {
  int y, m, dd;
  d.ymd(y, m, dd);
  return dd == days_in_month(y, m);
}

bool is_last_day_of_february(Date d) noexcept {
  int y, m, dd;
  d.ymd(y, m, dd);
  return m == 2 && dd == days_in_month(y, 2);
}

Date add_months(Date d, int months, bool eom) noexcept {
  int y, m, dd;
  d.ymd(y, m, dd);
  const int total = y * 12 + (m - 1) + months;
  const int ny = total >= 0 ? total / 12 : (total - 11) / 12;
  const int nm = total - ny * 12 + 1;
  const int dim = days_in_month(ny, nm);
  const int nd = (eom && dd == days_in_month(y, m)) ? dim : (dd < dim ? dd : dim);
  return Date(days_from_civil(ny, nm, nd));
}

bool is_business_day(Date d) noexcept { return d.weekday() < 5; }

Date adjust(Date d, Roll roll) noexcept {
  if (roll == Roll::Unadjusted || is_business_day(d)) return d;
  Date f = d;
  while (!is_business_day(f)) f = f.add_days(1);
  if (roll == Roll::Following || f.month() == d.month()) return f;
  Date p = d;  // ModifiedFollowing crossed a month boundary -> roll backwards instead
  while (!is_business_day(p)) p = p.add_days(-1);
  return p;
}

Roll parse_roll(std::string_view s) {
  if (s == "UNADJUSTED" || s == "NONE") return Roll::Unadjusted;
  if (s == "FOLLOWING" || s == "F") return Roll::Following;
  if (s == "MODIFIED_FOLLOWING" || s == "MF") return Roll::ModifiedFollowing;
  throw std::invalid_argument("unknown roll convention '" + std::string(s) + "'");
}

const char* to_string(Roll r) noexcept {
  switch (r) {
    case Roll::Unadjusted: return "UNADJUSTED";
    case Roll::Following: return "FOLLOWING";
    case Roll::ModifiedFollowing: return "MODIFIED_FOLLOWING";
  }
  return "?";
}

}  // namespace yubi
