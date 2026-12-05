#include "date.hpp"
#include "day_count.hpp"
#include "pricer.hpp"
#include "schedule.hpp"
#include "test_framework.hpp"

using namespace yubi;

namespace {
Date d(const char* s) { return Date::parse(s); }
Decimal128 D(const char* s) { return Decimal128::parse(s); }
}  // namespace

TEST(leap_year_rules) {
  CHECK(is_leap_year(2024));
  CHECK(is_leap_year(2000));
  CHECK(!is_leap_year(1900));
  CHECK(!is_leap_year(2100));
  CHECK(!is_leap_year(2023));
  CHECK(days_in_month(2024, 2) == 29);
  CHECK(days_in_month(2023, 2) == 28);
  CHECK(d("2024-03-01") - d("2024-02-28") == 2);
  CHECK(d("2023-03-01") - d("2023-02-28") == 1);
  CHECK_THROWS(d("2023-02-29"));
  CHECK_THROWS(d("2024-13-01"));
  CHECK_THROWS(d("2024/01/01"));
}

TEST(civil_calendar_round_trip_property) {
  CHECK(d("1970-01-01").serial() == 0);
  CHECK(d("2024-02-29").to_string() == "2024-02-29");
  for (int32_t s = -200000; s <= 200000; s += 37) {
    const Date x(s);
    int y, m, dd;
    x.ymd(y, m, dd);
    CHECK(Date::from_ymd(y, m, dd) == x);
  }
}

TEST(month_arithmetic_and_eom) {
  CHECK(add_months(d("2024-01-31"), 1, false) == d("2024-02-29"));
  CHECK(add_months(d("2023-01-31"), 1, false) == d("2023-02-28"));
  CHECK(add_months(d("2024-02-29"), 12, false) == d("2025-02-28"));
  CHECK(add_months(d("2024-02-29"), 6, true) == d("2024-08-31"));
  CHECK(add_months(d("2024-02-29"), 6, false) == d("2024-08-29"));
  CHECK(add_months(d("2024-03-31"), -1, false) == d("2024-02-29"));
  CHECK(add_months(d("2024-01-15"), -25, false) == d("2021-12-15"));
  CHECK(is_end_of_month(d("2024-02-29")));
  CHECK(is_last_day_of_february(d("2023-02-28")));
  CHECK(!is_last_day_of_february(d("2024-02-28")));
}

TEST(business_day_roll_conventions) {
  CHECK(d("2024-06-15").weekday() == 5);  // Saturday
  CHECK(adjust(d("2024-06-15"), Roll::Unadjusted) == d("2024-06-15"));
  CHECK(adjust(d("2024-06-15"), Roll::Following) == d("2024-06-17"));
  CHECK(adjust(d("2024-06-15"), Roll::ModifiedFollowing) == d("2024-06-17"));
  CHECK(adjust(d("2024-08-31"), Roll::Following) == d("2024-09-02"));
  CHECK(adjust(d("2024-08-31"), Roll::ModifiedFollowing) == d("2024-08-30"));  // month boundary
  CHECK(adjust(d("2024-06-14"), Roll::Following) == d("2024-06-14"));
}

TEST(thirty360_us_bond_basis_february_eom) {
  CHECK(thirty360_us_days(d("2024-02-29"), d("2024-08-31")) == 180);  // D1 last-Feb -> 30, D2 31 -> 30
  CHECK(thirty360_us_days(d("2023-02-28"), d("2024-02-29")) == 360);  // both last-Feb
  CHECK(thirty360_us_days(d("2024-02-28"), d("2024-03-31")) == 33);   // Feb 28 2024 is NOT month-end
  CHECK(thirty360_us_days(d("2024-01-31"), d("2024-03-31")) == 60);
  CHECK(thirty360_us_days(d("2024-03-15"), d("2024-03-31")) == 16);   // D1 < 30 keeps D2 = 31
  CHECK(thirty360_us_days(d("2024-01-15"), d("2024-07-15")) == 180);
}

TEST(thirty360_eu_eurobond_basis) {
  CHECK(thirty360_eu_days(d("2024-02-29"), d("2024-08-31")) == 181);
  CHECK(thirty360_eu_days(d("2024-03-15"), d("2024-03-31")) == 15);
  CHECK(thirty360_eu_days(d("2024-01-31"), d("2024-02-29")) == 29);
}

TEST(actual_day_counts) {
  CHECK(day_count_days(DayCount::Act360, d("2024-01-01"), d("2025-01-01")) == 366);
  CHECK(day_count_days(DayCount::Act365F, d("2023-01-01"), d("2024-01-01")) == 365);
  CHECK(year_basis(DayCount::Act360) == 360);
  CHECK(year_basis(DayCount::Act365F) == 365);
  CHECK(year_basis(DayCount::ActActICMA) == 0);
}

TEST(schedule_regular_and_short_front_stub) {
  const Schedule reg = build_schedule(d("2020-01-15"), d("2025-01-15"), Frequency::SemiAnnual, StubType::ShortFront,
                                      Roll::Unadjusted, DayCount::ActActICMA);
  REQUIRE(reg.periods.size() == 10);
  for (const Period& p : reg.periods) CHECK(p.regular);

  const Schedule s = build_schedule(d("2020-03-01"), d("2025-01-15"), Frequency::SemiAnnual, StubType::ShortFront,
                                    Roll::Unadjusted, DayCount::ActActICMA);
  REQUIRE(s.periods.size() == 10);
  CHECK(s.periods[0].start == d("2020-03-01"));
  CHECK(s.periods[0].end == d("2020-07-15"));
  CHECK(!s.periods[0].regular);
  CHECK(s.periods[1].regular);
  CHECK(s.periods.back().end == d("2025-01-15"));
}

TEST(schedule_long_front_and_back_stubs) {
  const Schedule lf = build_schedule(d("2020-03-01"), d("2025-01-15"), Frequency::SemiAnnual, StubType::LongFront,
                                     Roll::Unadjusted, DayCount::ActActICMA);
  REQUIRE(lf.periods.size() == 9);
  CHECK(lf.periods[0].start == d("2020-03-01"));
  CHECK(lf.periods[0].end == d("2021-01-15"));

  const Schedule sb = build_schedule(d("2020-01-15"), d("2024-11-30"), Frequency::SemiAnnual, StubType::ShortBack,
                                     Roll::Unadjusted, DayCount::ActActICMA);
  REQUIRE(sb.periods.size() == 10);
  CHECK(sb.periods.back().start == d("2024-07-15"));
  CHECK(sb.periods.back().end == d("2024-11-30"));
  CHECK(!sb.periods.back().regular);

  const Schedule lb = build_schedule(d("2020-01-15"), d("2024-11-30"), Frequency::SemiAnnual, StubType::LongBack,
                                     Roll::Unadjusted, DayCount::ActActICMA);
  REQUIRE(lb.periods.size() == 9);
  CHECK(lb.periods.back().start == d("2024-01-15"));

  const Schedule z = build_schedule(d("2020-01-15"), d("2030-01-15"), Frequency::Zero, StubType::ShortFront,
                                    Roll::Unadjusted, DayCount::Act365F);
  CHECK(z.periods.size() == 1);
  CHECK(z.periods_per_year == 1);
}

TEST(payment_dates_follow_roll_but_accrual_unadjusted) {
  const Schedule s = build_schedule(d("2023-08-31"), d("2026-08-31"), Frequency::SemiAnnual, StubType::ShortFront,
                                    Roll::ModifiedFollowing, DayCount::Thirty360US);
  bool saw_adjusted = false;
  for (const Period& p : s.periods) {
    CHECK(is_end_of_month(p.end));  // EOM schedule: Feb 28/29 and Aug 31
    CHECK(is_business_day(p.pay));
    CHECK(p.pay.month() == p.end.month());
    saw_adjusted |= p.pay != p.end;
  }
  CHECK(saw_adjusted);  // 2024-08-31 / 2025-08-31 fall on weekends
}

TEST(icma_stub_coupons_and_accrual) {
  const Schedule s = build_schedule(d("2020-03-01"), d("2025-01-15"), Frequency::SemiAnnual, StubType::ShortFront,
                                    Roll::Unadjusted, DayCount::ActActICMA);
  const Decimal128 nr = D("5");  // 100 face x 5%
  // short stub: 136 actual days of a 182-day quasi period
  CHECK(accrual_amount(s, s.periods[0], s.periods[0].start, s.periods[0].end, nr) == D("5").mul_div(136, 364));
  CHECK_NEAR(period_fraction(s, s.periods[0], s.periods[0].start, s.periods[0].end), 136.0L / 182.0L, 1e-18L);

  const Schedule lf = build_schedule(d("2020-03-01"), d("2025-01-15"), Frequency::SemiAnnual, StubType::LongFront,
                                     Roll::Unadjusted, DayCount::ActActICMA);
  const Decimal128 long_cpn = accrual_amount(lf, lf.periods[0], lf.periods[0].start, lf.periods[0].end, nr);
  CHECK(long_cpn == D("5").mul_div(136, 364) + D("5").mul_div(184, 368));
  CHECK_NEAR(period_fraction(lf, lf.periods[0], lf.periods[0].start, lf.periods[0].end), 136.0L / 182.0L + 1.0L, 1e-18L);
}

TEST(accrued_interest_exact_values) {
  BondSpec b;
  b.issue = d("2024-01-15");
  b.maturity = d("2029-01-15");
  b.settlement = d("2024-04-15");
  b.coupon_rate = D("0.05");
  b.frequency = Frequency::SemiAnnual;
  b.day_count = DayCount::ActActICMA;
  CHECK(prepare(b).accrued == D("1.25"));  // 5 * 91 / (2 * 182)

  b.day_count = DayCount::Thirty360US;
  CHECK(prepare(b).accrued == D("1.25"));  // 5 * 90 / 360

  b.day_count = DayCount::Act360;
  CHECK(prepare(b).accrued == D("5").mul_div(91, 360));
  b.day_count = DayCount::Act365F;
  CHECK(prepare(b).accrued == D("5").mul_div(91, 365));

  // EOM 30/360 US through a leap-year February.
  BondSpec e;
  e.issue = d("2024-02-29");
  e.maturity = d("2029-08-31");
  e.settlement = d("2024-05-31");
  e.coupon_rate = D("0.06");
  e.frequency = Frequency::SemiAnnual;
  e.day_count = DayCount::Thirty360US;
  CHECK(prepare(e).accrued == D("1.5"));  // 6 * 90 / 360
  e.day_count = DayCount::Thirty360EU;
  CHECK(prepare(e).accrued == D("6").mul_div(91, 360));
}

TEST(settlement_on_coupon_date_has_zero_accrued) {
  for (DayCount dc : {DayCount::Thirty360US, DayCount::Thirty360EU, DayCount::Act360, DayCount::Act365F,
                      DayCount::ActActICMA}) {
    BondSpec b;
    b.issue = d("2020-02-29");
    b.maturity = d("2030-02-28");
    b.settlement = d("2024-08-31");  // EOM coupon date
    b.coupon_rate = D("0.07");
    b.frequency = Frequency::SemiAnnual;
    b.day_count = dc;
    const PricingContext ctx = prepare(b);
    CHECK(ctx.accrued.is_zero());
    REQUIRE(!ctx.flows.empty());
    CHECK(ctx.flows.front().accrual_end == d("2025-02-28"));  // the coupon on settlement goes to the seller
    CHECK_NEAR(ctx.flows.front().t, 1.0L, 1e-18L);
  }
}

TEST(easter_computus) {
  CHECK(easter_sunday(2024) == d("2024-03-31"));
  CHECK(easter_sunday(2025) == d("2025-04-20"));
  CHECK(easter_sunday(2019) == d("2019-04-21"));
  CHECK(easter_sunday(2038) == d("2038-04-25"));  // latest possible date
  CHECK(easter_sunday(2285) == d("2285-03-22"));  // earliest possible date
}

TEST(us_holiday_calendar_rules) {
  for (const char* h : {"2024-01-01", "2024-01-15", "2024-02-19", "2024-03-29", "2024-05-27", "2024-06-19",
                        "2024-07-04", "2024-09-02", "2024-10-14", "2024-11-11", "2024-11-28", "2024-12-25",
                        "2021-12-24", "2022-01-17", "2023-01-02", "2026-07-03"}) {
    CHECK_MSG(is_holiday(d(h), Calendar::US), h);
  }
  CHECK(!is_holiday(d("2021-06-18"), Calendar::US));  // Juneteenth only from 2022
  CHECK(!is_holiday(d("2021-12-31"), Calendar::US));  // Saturday New Year not observed on Dec 31
  CHECK(!is_holiday(d("2024-07-04"), Calendar::Weekend));
  CHECK(adjust(d("2024-07-04"), Roll::Following, Calendar::US) == d("2024-07-05"));
  CHECK(adjust(d("2024-11-28"), Roll::Following, Calendar::US) == d("2024-11-29"));
}

TEST(target2_and_india_calendars) {
  for (const char* h : {"2024-01-01", "2024-03-29", "2024-04-01", "2024-05-01", "2024-12-25", "2024-12-26"})
    CHECK_MSG(is_holiday(d(h), Calendar::EU), h);
  for (const char* h : {"2024-01-26", "2024-03-29", "2024-05-01", "2024-08-15", "2024-10-02", "2024-12-25"})
    CHECK_MSG(is_holiday(d(h), Calendar::IN), h);
  CHECK(!is_holiday(d("2024-08-15"), Calendar::EU));
  // Good Friday 2024-03-29 + Easter Monday: Following lands in April, ModifiedFollowing rolls back to Thu.
  CHECK(adjust(d("2024-03-29"), Roll::Following, Calendar::EU) == d("2024-04-02"));
  CHECK(adjust(d("2024-03-29"), Roll::ModifiedFollowing, Calendar::EU) == d("2024-03-28"));
  CHECK(adjust(d("2024-08-15"), Roll::Following, Calendar::IN) == d("2024-08-16"));
  CHECK(parse_calendar("TARGET") == Calendar::EU);
  CHECK_THROWS(parse_calendar("MARS"));
}

TEST(schedule_payment_dates_skip_holidays) {
  const Schedule s = build_schedule(d("2020-07-04"), d("2030-07-04"), Frequency::Annual, StubType::ShortFront,
                                    Roll::Following, DayCount::Thirty360US, Calendar::US);
  for (const Period& p : s.periods) {
    CHECK(is_business_day(p.pay, Calendar::US));
    CHECK(p.end.month() == 7 && p.end.day() == 4);  // accrual dates stay unadjusted
  }
}

TEST(exchange_holiday_file_adds_moving_festivals) {
  clear_custom_holidays();
  CHECK(!is_holiday(d("2026-03-03"), Calendar::IN));  // Holi is lunar: not in the rule-based set
  const size_t n = load_holiday_file("data/holidays.csv");
  CHECK(n >= 30);
  CHECK(is_holiday(d("2026-03-03"), Calendar::IN));   // Holi 2026
  CHECK(is_holiday(d("2025-10-21"), Calendar::IN));   // Diwali Laxmi Pujan 2025
  CHECK(is_holiday(d("2026-11-10"), Calendar::IN));   // Diwali Balipratipada 2026
  CHECK(!is_holiday(d("2026-03-03"), Calendar::US));  // other calendars untouched
  CHECK(adjust(d("2025-10-21"), Roll::Following, Calendar::IN) == d("2025-10-23"));  // skips 21st and 22nd
  add_holiday(Calendar::US, d("2025-01-09"));  // ad-hoc closure (National Day of Mourning)
  CHECK(is_holiday(d("2025-01-09"), Calendar::US));
  CHECK_THROWS(load_holiday_file("data/does_not_exist.csv"));
  CHECK(holiday_file_last_year(Calendar::IN) == 2026);
  CHECK(holiday_file_last_year(Calendar::EU) == 0);
  clear_custom_holidays();
  CHECK(holiday_file_last_year(Calendar::IN) == 0);
  CHECK(!is_holiday(d("2026-03-03"), Calendar::IN));
}

TF_MAIN("day_count")
