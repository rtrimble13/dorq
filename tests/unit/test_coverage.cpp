#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#include "dorq/calendar.hpp"
#include "test_support.hpp"

using dorq::test::contains;
using dorq::test::count_matching;
using dorq::test::Result;
using dorq::test::run;

namespace {

// Deterministic pseudo-random numbers, so the universe is the same on every run.
class Lcg {
 public:
  explicit Lcg(std::uint64_t seed) : state_(seed) {}
  double next() {
    state_ = state_ * 6364136223846793005ULL + 1442695040888963407ULL;
    return static_cast<double>(state_ >> 11U) / static_cast<double>(1ULL << 53U);
  }

 private:
  std::uint64_t state_;
};

std::vector<dorq::Date> sessions(const char* from, const char* to,
                                 const dorq::Calendar& calendar = dorq::Calendar{}) {
  std::vector<dorq::Date> out;
  for (auto d = dorq::parse_date(from)->days(); d <= dorq::parse_date(to)->days(); ++d) {
    if (calendar.is_session(dorq::Date::from_days(d))) {
      out.push_back(dorq::Date::from_days(d));
    }
  }
  return out;
}

void bar(std::string& csv, const std::string& id, dorq::Date date, double volume) {
  csv += id + "," + date.to_string() + ",10,11,9,10.5," +
         std::to_string(static_cast<long>(volume)) + "\n";
}

// The plan's M2 acceptance universe: 30 liquid names that trade every session,
// 10 thin ones that trade about 30% of sessions on a few shares, and one failed
// load (2023-06-15) that 20 of the liquid names miss.
std::string universe() {
  std::string csv = "id,date,open,high,low,close,volume\n";
  const auto days = sessions("2023-01-03", "2023-12-29");
  const auto failed_load = *dorq::parse_date("2023-06-15");
  const auto lone_gap = *dorq::parse_date("2023-03-14");
  Lcg rng(42);
  for (int s = 0; s < 30; ++s) {
    const std::string id = "L" + std::to_string(s);
    for (const dorq::Date d : days) {
      if ((d == failed_load && s < 20) || (d == lone_gap && s == 25)) {
        continue;
      }
      bar(csv, id, d, 500000 + 1000000 * rng.next());
    }
  }
  const auto hole_from = *dorq::parse_date("2023-08-01");
  const auto hole_to = *dorq::parse_date("2023-12-08");
  for (int s = 0; s < 10; ++s) {
    const std::string id = "T" + std::to_string(s);
    for (const dorq::Date d : days) {
      const bool in_hole = s == 0 && d >= hole_from && d <= hole_to;
      if (rng.next() < 0.3 && !in_hole) {
        bar(csv, id, d, 1 + 3 * rng.next());
      }
    }
  }
  return csv;
}

}  // namespace

TEST_CASE("M2 acceptance: one cohort, the lone liquid gap, no thin-name noise") {
  // Every bar closes at 10.5 on heavy volume: DQ501's repeated price, rightly.
  const Result result = run({"--isolated", "--format", "jsonl", "--ignore", "DQ501"}, universe());
  CAPTURE(result.err);
  // DQ303 fires once, for the failed load.
  CHECK(count_matching(result.out, R"("code":"DQ303")") == 1);
  CHECK(contains(result.out, R"("series":null,"label":null,"source":"XNYS","date":"2023-06-15")"));
  // The single missing day on a liquid name is reported.
  CHECK(count_matching(result.out, R"("series":"L25")") == 1);
  CHECK(contains(result.out,
                 R"("series":"L25","label":null,"source":"<stdin>","date":"2023-03-14")"));
  // The cohort's members are explained by it: no DQ301 at warn or above for them.
  CHECK(count_matching(result.out, R"("date":"2023-06-15","end_date")") == 0);
  for (int s = 0; s < 20; ++s) {
    if (s != 25) {
      CHECK_FALSE(contains(result.out, "\"series\":\"L" + std::to_string(s) + "\""));
    }
  }
  // Thin names: their ordinary gaps are not reported; T0's 90-session hole is.
  for (int s = 1; s < 10; ++s) {
    CHECK_FALSE(contains(result.out, "\"series\":\"T" + std::to_string(s) + "\""));
  }
  CHECK(count_matching(result.out, R"("series":"T0")") == 1);
  CHECK(contains(result.out, R"("check":"missing-run")"));
}

TEST_CASE("info shows the downgraded members and the sparse series") {
  const Result result =
      run({"--isolated", "--select", "DQ3", "--show-info", "--format", "jsonl"}, universe());
  CHECK(count_matching(result.out, "part of the DQ303 cohort on 2023-06-15") == 20);
  CHECK(count_matching(result.out, R"("code":"DQ302")") == 10);
  CHECK(count_matching(result.out, R"("code":"DQ302")") ==
        count_matching(result.out, R"("classification":"market_fact")"));
}

TEST_CASE("DQ304: series that stop before the as-of date") {
  const Result result =
      run({"--isolated", "--select", "DQ304", "--as-of", "2024-01-05"}, universe());
  // Every liquid name is 4 sessions short of 2024-01-05 (3 after the publication
  // lag); the thin names are not overdue at 3 sessions.
  CHECK(count_matching(result.out, "DQ304") == 30);
  CHECK(count_matching(result.out, "L0  2024-01-02..2024-01-05  DQ304") == 1);
  CHECK_FALSE(contains(result.out, "T1 "));
  // Without --as-of, the latest bar is the as-of date and nothing is stale.
  CHECK(run({"--isolated", "--select", "DQ304"}, universe()).out.empty());
}

TEST_CASE("DQ206 and DQ105: a history dated a day late") {
  std::string csv = "date,open,high,low,close,volume\n";
  for (const dorq::Date d : sessions("2023-01-03", "2023-06-30")) {
    csv += dorq::Date::from_days(d.days() + 1).to_string() + ",10,11,9,10.5,1000000\n";
  }
  const Result result = run({"--isolated"}, csv);
  CHECK(count_matching(result.out, "DQ206 error  date-shift") == 1);
  CHECK(contains(result.out, "shift the history back a day"));
  CHECK(count_matching(result.out, "DQ105 warn  non-session-bar") == 1);  // one summary
}

TEST_CASE("DQ305: missing months in a monthly series") {
  std::string csv = "date,value\n";
  for (int m = 1; m <= 12; ++m) {
    if (m != 4 && m != 5) {
      csv += "2023-" + std::string(m < 10 ? "0" : "") + std::to_string(m) + "-01,3.5\n";
    }
  }
  const Result result = run({"--isolated"}, csv);
  CHECK(
      contains(result.out,
               "2023-04-01..2023-05-01  DQ305 warn  frequency-gap  2 monthly observations missing "
               "between 2023-03-01 and 2023-06-01"));
}

TEST_CASE(
    "calendars: weekdays sees holidays as gaps, and a reference file decides within its span") {
  std::string csv = "date,open,high,low,close,volume\n";
  for (const dorq::Date d : sessions("2023-06-01", "2023-07-31")) {
    csv += d.to_string() + ",10,11,9,10.5,1000000\n";
  }
  // XNYS knows July 4th: clean. Weekdays does not: a one-session gap. (The close
  // never moves on heavy volume: DQ501, rightly, so it is left out.)
  CHECK(run({"--isolated", "--ignore", "DQ501"}, csv).out.empty());
  const Result weekdays = run({"--isolated", "--calendar", "weekdays"}, csv);
  CHECK(contains(weekdays.out, "2023-06-19  DQ301"));  // Juneteenth
  CHECK(contains(weekdays.out, "2023-07-04  DQ301"));

  const dorq::test::TempDir dir;
  dorq::test::write_file(dir.path() / "cal.csv",
                         "exchange_code,trade_date,is_open\nNYSE,2023-07-03,t\nNYSE,2023-07-05,t\n"
                         "NYSE,2023-07-04,t\n");
  const auto path = (dir.path() / "cal.csv").string();
  // The file says July 4th was a session; the series has no bar on it.
  const Result with_file =
      dorq::test::run_in(dir.path(), {"--isolated", "--calendar-file", path.c_str()}, csv);
  CHECK(contains(with_file.out, "2023-07-04  DQ301"));
  CHECK_FALSE(contains(with_file.out, "2023-06-19"));  // outside the file: XNYS
  CHECK(dorq::test::run_in(dir.path(), {"--isolated", "--calendar-file", "nope.csv"}, csv).status ==
        2);
}

TEST_CASE("the cohort row in the fafnir format, and per-session reporting") {
  const Result fafnir = run({"--isolated", "--format", "fafnir"}, universe());
  CHECK(contains(
      fafnir.out,
      R"({"security_id":null,"table_name":"core.daily_price","record_key":{"trade_date":"2023-06-15"},"check_name":"dorq_cohort_gap")"));

  std::string csv = "date,open,high,low,close,volume\n";
  const auto days = sessions("2023-01-03", "2023-06-30");
  for (std::size_t i = 0; i < days.size(); ++i) {
    if (i < 50 || i > 52) {  // three consecutive sessions missing
      csv += days[i].to_string() + ",10,11,9,10.5,2000000\n";
    }
  }
  const dorq::test::TempDir dir;
  dorq::test::write_file(dir.path() / "dorq.toml", "[coverage]\nreport = \"session\"\n");
  const Result per_session = dorq::test::run_in(dir.path(), {}, csv);
  CHECK(count_matching(per_session.out, "DQ301") == 3);
  const Result per_run = run({"--isolated"}, csv);
  CHECK(count_matching(per_run.out, "DQ301") == 1);
  CHECK(contains(per_run.out, "3 sessions with no bar"));
}

TEST_CASE("output does not depend on where the calendar file lives") {
  // fafnir writes its calendar to a new temporary directory each run. The same
  // sessions must give the same output: in the cohort row's source and detail,
  // and in the per-series messages that name the calendar.
  std::string calendar = "exchange_code,trade_date,is_open\n";
  for (const dorq::Date d : sessions("2023-01-03", "2023-12-29")) {
    calendar +=
        "XNYS," + d.to_string() + "," + (d.to_string() == "2023-03-01" ? "false" : "true") + "\n";
  }
  const dorq::test::TempDir dir;
  const auto run_from = [&](const char* sub) {
    std::filesystem::create_directories(dir.path() / sub);
    const std::string file = (dir.path() / sub / "sessions.csv").string();
    dorq::test::write_file(file, calendar);
    return dorq::test::run_in(dir.path(),
                              {"--isolated", "--format", "fafnir", "--calendar-file", file.c_str()},
                              universe());
  };
  const Result a = run_from("run-a");
  const Result b = run_from("run-b");
  CAPTURE(a.err);
  CHECK(count_matching(a.out, R"("code":"DQ303")") == 1);
  // DQ105 on the closed day: the 30 liquid names, and the 3 thin ones trading then.
  CHECK(count_matching(a.out, "not a session on XNYS, with sessions.csv for") == 33);
  CHECK(contains(a.out, R"("source":"XNYS, with sessions.csv for 2023-01-03..2023-12-29")"));
  CHECK_FALSE(contains(a.out, dir.path().string()));
  CHECK(a.out == b.out);
}

TEST_CASE("K1: --since keeps a stale feed or a gap still active in the window") {
  // Every liquid name's last bar is 2023-12-29; as of 2024-01-05 they are stale
  // from 2024-01-02. A --since after that date keeps them, under the same key.
  const Result kept = run({"--isolated", "--select", "DQ304", "--as-of", "2024-01-05", "--since",
                           "2024-01-04", "--format", "fafnir"},
                          universe());
  CAPTURE(kept.out);
  CHECK(count_matching(kept.out, R"("check_name":"dorq_stale_feed")") == 30);
  CHECK(count_matching(kept.out, R"("record_key":{"trade_date":"2024-01-02"})") == 30);
  CHECK(contains(kept.out, R"("first_missing":"2024-01-02","active_through":"2024-01-05")"));
  // A gap counts by its last session: T0's hole, kept by a --since on its last
  // missing session, dropped by one the day after.
  const Result all = run({"--isolated", "--select", "DQ301", "--format", "csv"}, universe());
  const std::size_t row = all.out.find("\nT0,");
  REQUIRE(row != std::string::npos);
  // series,label,source,date,end_date,...
  std::istringstream fields(all.out.substr(row + 1));
  std::string field;
  std::vector<std::string> cells;
  for (int i = 0; i < 5 && std::getline(fields, field, ','); ++i) {
    cells.push_back(field);
  }
  REQUIRE(cells.size() == 5);
  const std::string last = cells[4];
  const std::string after = dorq::Date::from_days(dorq::parse_date(last)->days() + 1).to_string();
  const Result gap = run({"--isolated", "--select", "DQ301", "--since", last.c_str()}, universe());
  CHECK(count_matching(gap.out, "T0  " + cells[3] + ".." + last + "  DQ301") == 1);
  const Result gone =
      run({"--isolated", "--select", "DQ301", "--since", after.c_str()}, universe());
  CHECK(count_matching(gone.out, "T0 ") == 0);
}

TEST_CASE("DQ306: bars one night loaded with the same fault, and the first load not") {
  const std::vector<dorq::Date> days = sessions("2021-01-04", "2022-03-31");
  REQUIRE(days.size() > 300);
  const auto night = [&](std::size_t t) {
    return dorq::Date::from_days(days[std::max<std::size_t>(t, 199)].days() + 1);
  };
  const dorq::Date late = dorq::Date::from_days(days[256].days() + 1);
  Lcg rng(306);
  std::string csv = "series,date,open,high,low,close,volume,source,loaded_on\n";
  std::string plain = "series,date,open,high,low,close,volume\n";
  for (int s = 0; s < 10; ++s) {
    const std::string id = "S" + std::to_string(s);
    double price = 40.0 + 5.0 * s;
    for (std::size_t t = 0; t < 300; ++t) {
      const bool carry = s < 6 && t >= 250 && t < 254;  // filled late, as copies
      double volume = 0.0;
      if (!carry) {
        price *= 1.0 + 0.02 * (rng.next() - 0.5);
        volume = std::round(1e6 * (0.7 + 0.6 * rng.next()));
      }
      std::ostringstream row;
      row << id << ',' << days[t].to_string() << ',' << price << ',' << price * (carry ? 1 : 1.01)
          << ',' << price * (carry ? 1 : 0.99) << ',' << price << ',' << volume;
      plain += row.str() + "\n";
      csv += row.str() + ",vendorA," + (carry ? late : night(t)).to_string() + "\n";
    }
  }
  const Result with = run({"--isolated", "--format", "jsonl"}, csv);
  CAPTURE(with.out);
  CHECK(count_matching(with.out, R"("code":"DQ306")") == 1);
  CHECK(
      contains(with.out, "\"date\":\"" + late.to_string() + "\",\"line\":null,\"code\":\"DQ306\""));
  CHECK_FALSE(contains(
      with.out, "\"date\":\"" + night(0).to_string() + "\",\"line\":null,\"code\":\"DQ306\""));
  const Result without = run({"--isolated", "--format", "jsonl"}, plain);
  CHECK(count_matching(without.out, R"("code":"DQ306")") == 0);
}
