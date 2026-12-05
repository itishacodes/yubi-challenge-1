// date.hpp — proleptic-Gregorian calendar dates (serial day numbers), month arithmetic
// with end-of-month (EOM) preservation, and business-day roll conventions.
#pragma once

#include <compare>
#include <cstdint>
#include <string>
#include <string_view>

namespace yubi {

enum class Roll : uint8_t { Unadjusted, Following, ModifiedFollowing };

class Date {
 public:
  constexpr Date() noexcept = default;
  constexpr explicit Date(int32_t serial) noexcept : serial_(serial) {}

  // Throws std::invalid_argument for impossible dates (e.g. 2023-02-29).
  static Date from_ymd(int y, int m, int d);
  // Parses ISO-8601 "YYYY-MM-DD".
  static Date parse(std::string_view iso);

  constexpr int32_t serial() const noexcept { return serial_; }
  void ymd(int& y, int& m, int& d) const noexcept;
  int year() const noexcept;
  int month() const noexcept;
  int day() const noexcept;
  int weekday() const noexcept;  // 0 = Monday ... 6 = Sunday
  std::string to_string() const;

  constexpr Date add_days(int32_t n) const noexcept { return Date(serial_ + n); }

  friend constexpr auto operator<=>(const Date&, const Date&) = default;
  friend constexpr int32_t operator-(Date a, Date b) noexcept { return a.serial_ - b.serial_; }

 private:
  int32_t serial_ = 0;  // days since 1970-01-01
};

constexpr Date min(Date a, Date b) noexcept { return a < b ? a : b; }
constexpr Date max(Date a, Date b) noexcept { return a < b ? b : a; }

bool is_leap_year(int y) noexcept;
int days_in_month(int y, int m) noexcept;
bool is_end_of_month(Date d) noexcept;
bool is_last_day_of_february(Date d) noexcept;

// Adds calendar months. The day is clamped to the target month's length; when `eom`
// is true and `d` is the last day of its month, the result is the target month-end.
Date add_months(Date d, int months, bool eom) noexcept;

bool is_business_day(Date d) noexcept;  // Mon-Fri (weekend calendar)
Date adjust(Date d, Roll roll) noexcept;

Roll parse_roll(std::string_view s);
const char* to_string(Roll r) noexcept;

}  // namespace yubi
