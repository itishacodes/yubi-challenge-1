#include "date.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <vector>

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

Date easter_sunday(int y) {
  const int a = y % 19, b = y / 100, c = y % 100, d = b / 4, e = b % 4, f = (b + 8) / 25, g = (b - f + 1) / 3;
  const int h = (19 * a + b - d - g + 15) % 30, i = c / 4, k = c % 4;
  const int l = (32 + 2 * e + 2 * i - h - k) % 7, m = (a + 11 * h + 22 * l) / 451;
  const int n = h + l - 7 * m + 114;
  return Date::from_ymd(y, n / 31, n % 31 + 1);
}

namespace {

// n-th (1-based) given weekday (0 = Mon) of a month; n = -1 means the last one.
Date nth_weekday(int y, int m, int weekday, int n) {
  if (n < 0) {
    Date last = Date::from_ymd(y, m, days_in_month(y, m));
    return last.add_days(-((last.weekday() - weekday + 7) % 7));
  }
  const Date first = Date::from_ymd(y, m, 1);
  return first.add_days((weekday - first.weekday() + 7) % 7 + 7 * (n - 1));
}

// US observance: Saturday -> preceding Friday, Sunday -> following Monday.
Date observed(Date d) {
  if (d.weekday() == 5) return d.add_days(-1);
  if (d.weekday() == 6) return d.add_days(1);
  return d;
}

bool is_us_holiday(Date d, int y, int m) {
  const Date good_friday = easter_sunday(y).add_days(-2);
  if (d == good_friday) return true;
  // New Year: Sunday -> Monday; a Saturday New Year is not observed on Dec 31 (NYSE rule).
  const Date ny = Date::from_ymd(y, 1, 1);
  if (d == ny || (ny.weekday() == 6 && d == ny.add_days(1))) return true;
  switch (m) {
    case 1: return d == nth_weekday(y, 1, 0, 3);                       // MLK Day
    case 2: return d == nth_weekday(y, 2, 0, 3);                       // Presidents Day
    case 5: return d == nth_weekday(y, 5, 0, -1);                      // Memorial Day
    case 6: return y >= 2022 && d == observed(Date::from_ymd(y, 6, 19));  // Juneteenth
    case 7: return d == observed(Date::from_ymd(y, 7, 4));             // Independence Day
    case 9: return d == nth_weekday(y, 9, 0, 1);                       // Labor Day
    case 10: return d == nth_weekday(y, 10, 0, 2);                     // Columbus Day
    case 11: return d == observed(Date::from_ymd(y, 11, 11)) ||        // Veterans Day
                    d == nth_weekday(y, 11, 3, 4);                     // Thanksgiving
    case 12: return d == observed(Date::from_ymd(y, 12, 25));          // Christmas
    default: return false;
  }
}

bool is_eu_holiday(Date d, int y, int m, int dd) {
  const Date easter = easter_sunday(y);
  if (d == easter.add_days(-2) || d == easter.add_days(1)) return true;  // Good Friday, Easter Monday
  return (m == 1 && dd == 1) || (m == 5 && dd == 1) || (m == 12 && (dd == 25 || dd == 26));
}

bool is_in_holiday(Date d, int y, int m, int dd) {
  if (d == easter_sunday(y).add_days(-2)) return true;  // Good Friday
  return (m == 1 && dd == 26) || (m == 5 && dd == 1) || (m == 8 && dd == 15) || (m == 10 && dd == 2) ||
         (m == 12 && dd == 25);
}

std::array<std::vector<int32_t>, 4>& custom_holidays() {
  static std::array<std::vector<int32_t>, 4> h;
  return h;
}

bool is_custom_holiday(Date d, Calendar cal) {
  const auto& v = custom_holidays()[static_cast<size_t>(cal)];
  return !v.empty() && std::binary_search(v.begin(), v.end(), d.serial());
}

}  // namespace

void add_holiday(Calendar cal, Date d) {
  auto& v = custom_holidays()[static_cast<size_t>(cal)];
  const auto it = std::lower_bound(v.begin(), v.end(), d.serial());
  if (it == v.end() || *it != d.serial()) v.insert(it, d.serial());
}

void clear_custom_holidays() {
  for (auto& v : custom_holidays()) v.clear();
}

size_t custom_holiday_count(Calendar cal) { return custom_holidays()[static_cast<size_t>(cal)].size(); }

int holiday_file_last_year(Calendar cal) {
  const auto& v = custom_holidays()[static_cast<size_t>(cal)];
  return v.empty() ? 0 : Date(v.back()).year();
}

size_t load_holiday_file(const std::string& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open holiday file " + path);
  std::string line;
  size_t n = 0, line_no = 0;
  while (std::getline(in, line)) {
    ++line_no;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line[0] == '#' || line.rfind("calendar", 0) == 0) continue;
    const size_t c1 = line.find(',');
    if (c1 == std::string::npos) throw std::runtime_error(path + ":" + std::to_string(line_no) + ": expected calendar,date");
    const size_t c2 = line.find(',', c1 + 1);
    const std::string cal = line.substr(0, c1);
    const std::string date = line.substr(c1 + 1, c2 == std::string::npos ? std::string::npos : c2 - c1 - 1);
    try {
      add_holiday(parse_calendar(cal), Date::parse(date));
    } catch (const std::exception& e) {
      throw std::runtime_error(path + ":" + std::to_string(line_no) + ": " + e.what());
    }
    ++n;
  }
  return n;
}

bool is_holiday(Date d, Calendar cal) {
  if (cal == Calendar::Weekend) return false;
  if (is_custom_holiday(d, cal)) return true;
  int y, m, dd;
  d.ymd(y, m, dd);
  switch (cal) {
    case Calendar::US: return is_us_holiday(d, y, m);
    case Calendar::EU: return is_eu_holiday(d, y, m, dd);
    case Calendar::IN: return is_in_holiday(d, y, m, dd);
    default: return false;
  }
}

bool is_business_day(Date d, Calendar cal) { return d.weekday() < 5 && !is_holiday(d, cal); }

Date adjust(Date d, Roll roll, Calendar cal) {
  if (roll == Roll::Unadjusted || is_business_day(d, cal)) return d;
  Date f = d;
  while (!is_business_day(f, cal)) f = f.add_days(1);
  if (roll == Roll::Following || f.month() == d.month()) return f;
  Date p = d;  // ModifiedFollowing crossed a month boundary -> roll backwards instead
  while (!is_business_day(p, cal)) p = p.add_days(-1);
  return p;
}

Calendar parse_calendar(std::string_view s) {
  if (s.empty() || s == "WEEKEND" || s == "NONE") return Calendar::Weekend;
  if (s == "US" || s == "USD") return Calendar::US;
  if (s == "EU" || s == "TARGET" || s == "EUR") return Calendar::EU;
  if (s == "IN" || s == "INR" || s == "INDIA") return Calendar::IN;
  throw std::invalid_argument("unknown calendar '" + std::string(s) + "'");
}

const char* to_string(Calendar c) noexcept {
  switch (c) {
    case Calendar::Weekend: return "WEEKEND";
    case Calendar::US: return "US";
    case Calendar::EU: return "EU";
    case Calendar::IN: return "IN";
  }
  return "?";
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
