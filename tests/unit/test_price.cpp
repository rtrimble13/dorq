#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#include "config/config.hpp"
#include "context/context.hpp"
#include "dorq/calendar.hpp"
#include "dorq/date.hpp"
#include "dorq/series.hpp"
#include "price/features.hpp"
#include "price/tick.hpp"
#include "stats/nig.hpp"
#include "stats/robust.hpp"
#include "stats/student_t.hpp"
#include "test_support.hpp"

using dorq::test::contains;
using dorq::test::count_matching;
using dorq::test::Result;
using dorq::test::run;

namespace {

// ---------------------------------------------------------------------------
// A deterministic market: a random walk with fat-ish tails, and bars around it.

class Noise {
 public:
  explicit Noise(std::uint64_t seed) : state_(seed) {}
  double uniform() {
    state_ = state_ * 6364136223846793005ULL + 1442695040888963407ULL;
    return static_cast<double>(state_ >> 11U) * 0x1.0p-53;
  }
  double normal() {  // Irwin-Hall: plenty for test data
    double sum = 0.0;
    for (int i = 0; i < 12; ++i) {
      sum += uniform();
    }
    return sum - 6.0;
  }

 private:
  std::uint64_t state_;
};

struct Row {
  dorq::Date date;
  double open = 0, high = 0, low = 0, close = 0, volume = 0;
};

std::vector<Row> walk(int n, double start, double vol, double volume, std::uint64_t seed) {
  static const dorq::Calendar kCalendar;
  Noise noise(seed);
  std::vector<Row> rows;
  double price = start;
  dorq::Date day = dorq::Date::from_ymd(2020, 1, 2);
  while (static_cast<int>(rows.size()) < n) {
    if (kCalendar.is_session(day)) {
      const double prev = price;
      price *= std::exp(vol * noise.normal());
      Row row;
      row.date = day;
      row.close = price;
      row.open = prev * std::exp(0.3 * vol * noise.normal());
      row.high = std::max(row.open, row.close) * (1.0 + 0.4 * vol * noise.uniform());
      row.low = std::min(row.open, row.close) * (1.0 - 0.4 * vol * noise.uniform());
      row.volume = std::round(volume * std::exp(0.3 * noise.normal()));
      rows.push_back(row);
    }
    day = dorq::Date::from_days(day.days() + 1);
  }
  return rows;
}

std::string price_text(double price, int decimals) {
  std::ostringstream out;
  out.setf(std::ios::fixed);
  out.precision(decimals);
  out << price;
  return out.str();
}

std::string to_csv(const std::string& id, const std::vector<Row>& rows, int decimals = 2,
                   bool header = true) {
  std::string csv = header ? "series,date,open,high,low,close,volume\n" : "";
  for (const Row& r : rows) {
    csv += id + "," + r.date.to_string() + "," + price_text(r.open, decimals) + "," +
           price_text(r.high, decimals) + "," + price_text(r.low, decimals) + "," +
           price_text(r.close, decimals) + "," + price_text(r.volume, 0) + "\n";
  }
  return csv;
}

void scale_bar(Row& row, double factor) {
  row.open *= factor;
  row.high *= factor;
  row.low *= factor;
  row.close *= factor;
}

// The price checks' findings as JSON lines, optionally with info.
Result check_prices(const std::string& csv, bool show_info = false) {
  if (show_info) {
    return run(
        {"--isolated", "--select", "DQ2", "--ignore", "DQ206", "--format", "jsonl", "--show-info"},
        csv);
  }
  return run({"--isolated", "--select", "DQ2", "--ignore", "DQ206", "--format", "jsonl"}, csv);
}

}  // namespace

// ---------------------------------------------------------------------------
// Statistics

TEST_CASE("Student t against SciPy") {
  // scipy.stats.t.logpdf(1.5, 4, scale=2.0), t.logpdf(-0.3, 1, scale=0.3)
  CHECK(dorq::stats::student_t_log_pdf(1.5, 4.0, 2.0) == doctest::Approx(-2.00291732804347));
  CHECK(dorq::stats::student_t_log_pdf(-0.3, 1.0, 0.3) == doctest::Approx(-0.6339042620834092));
  // 2 * t.sf(2.7764451, 4) and 2 * t.sf(8.6103016, 4)
  CHECK(dorq::stats::student_t_two_sided_tail(2.776445105197793, 4.0) ==
        doctest::Approx(0.05).epsilon(1e-10));
  CHECK(dorq::stats::student_t_two_sided_tail(-8.610301581, 4.0) ==
        doctest::Approx(0.001).epsilon(1e-8));
  // t.cdf(-1.2, 7.5), t.cdf(3.0, 30)
  CHECK(dorq::stats::student_t_cdf(-1.2, 7.5) == doctest::Approx(0.13333446139661093));
  CHECK(dorq::stats::student_t_cdf(3.0, 30.0) == doctest::Approx(0.9973050179671741));
  CHECK(dorq::stats::student_t_two_sided_tail(std::numeric_limits<double>::infinity(), 4.0) == 0.0);
}

TEST_CASE("discounted Normal-Inverse-Gamma volatility") {
  using dorq::stats::DiscountedNig;
  DiscountedNig nig = DiscountedNig::prior(0.0004, 10.0);
  CHECK(nig.variance() == doctest::Approx(0.0004));
  // Returns of 0.02 keep the estimate where it is; the forgetting factor bounds
  // the weight at about 1 / (1 - discount) returns.
  for (int i = 0; i < 500; ++i) {
    nig.update(i % 2 == 0 ? 0.02 : -0.02, 0.97, 4.0);
  }
  CHECK(nig.variance() == doctest::Approx(0.0004).epsilon(1e-6));
  CHECK(2.0 * nig.a == doctest::Approx(1.0 / 0.03).epsilon(1e-3));
  // A clipped outlier moves it by at most clip^2 / weight.
  DiscountedNig clipped = nig;
  clipped.update(5.0, 0.97, 4.0);
  CHECK(clipped.variance() < 1.6 * nig.variance());
  DiscountedNig unclipped = nig;
  unclipped.update(5.0, 0.97, 0.0);
  CHECK(unclipped.variance() > 100.0 * nig.variance());
  const DiscountedNig both = dorq::stats::combine(nig, nig);
  CHECK(both.variance() == doctest::Approx(nig.variance()));
  CHECK(both.a == doctest::Approx(2.0 * nig.a));
}

TEST_CASE("median and MAD") {
  CHECK(dorq::stats::median({3.0, 1.0, 2.0}) == 2.0);
  CHECK(dorq::stats::median({4.0, 1.0, 3.0, 2.0}) == 2.0);  // the lower median
  CHECK(std::isnan(dorq::stats::median({})));
  const std::vector<double> values = {1.0, 2.0, 3.0, 4.0, 100.0};
  CHECK(dorq::stats::mad(values) == doctest::Approx(1.4826));
}

TEST_CASE("tick size by era and price") {
  using dorq::Date;
  CHECK(dorq::tick_size(Date::from_ymd(1995, 3, 1), 20.0) == 0.125);
  CHECK(dorq::tick_size(Date::from_ymd(1999, 3, 1), 20.0) == 0.0625);
  CHECK(dorq::tick_size(Date::from_ymd(2010, 3, 1), 20.0) == 0.01);
  CHECK(dorq::tick_size(Date::from_ymd(2010, 3, 1), 0.5) == 0.0001);
}

// ---------------------------------------------------------------------------
// Configuration

TEST_CASE("split ratios") {
  const auto two = dorq::parse_split_ratio("2:1");
  REQUIRE(two);
  CHECK(two->price_factor() == 0.5);
  CHECK(two->to_string() == "2:1");
  const auto reverse = dorq::parse_split_ratio(" 1 : 10 ");
  REQUIRE(reverse);
  CHECK(reverse->price_factor() == 10.0);
  CHECK_FALSE(dorq::parse_split_ratio("2"));
  CHECK_FALSE(dorq::parse_split_ratio("2:2"));
  CHECK_FALSE(dorq::parse_split_ratio("0:1"));
  CHECK_FALSE(dorq::parse_split_ratio("a:1"));
  CHECK_FALSE(dorq::parse_split_ratio("1234567:1"));
}

TEST_CASE("[price] and [priors] tables") {
  const dorq::Config config = dorq::parse_config(R"(
[price]
floor_move = 0.8
split_ratios = ["2:1", "1:10"]
provisional_bars = 2

[priors]
bad_print = 0.1

[profiles.funds]
match = { kind = "point" }
price = { segment_gap = 30 }
priors = { scale_error = 0.05 }
)",
                                                 "dorq.toml", false);
  CHECK(config.price.floor_move == 0.8);
  CHECK(config.price.split_ratios.size() == 2);
  CHECK(config.price.provisional_bars == 2);
  CHECK(config.price.priors.bad_print == 0.1);
  CHECK(config.price.priors.market_move == 0.9);
  REQUIRE(config.profiles.size() == 1);
  dorq::PriceSettings settings = config.price;
  config.profiles[0].price.apply_to(settings);
  CHECK(settings.segment_gap == 30);
  CHECK(settings.priors.scale_error == 0.05);
  CHECK(settings.floor_move == 0.8);

  // The effective config reads back the same.
  const dorq::Config again = dorq::parse_config(dorq::to_toml(config), "again.toml", false);
  CHECK(dorq::to_toml(again) == dorq::to_toml(config));
  CHECK(dorq::config_hash(again) == dorq::config_hash(config));
  // And the starter file is the defaults.
  CHECK(dorq::to_toml(dorq::parse_config(dorq::starter_config(), "starter.toml", false)) ==
        dorq::to_toml(dorq::Config{}));

  CHECK_THROWS_WITH_AS(
      static_cast<void>(dorq::parse_config("[price]\nsplit_ratios = [\"2-1\"]", "d.toml", false)),
      doctest::Contains("ratios like"), dorq::ConfigError);
  CHECK_THROWS_WITH_AS(
      static_cast<void>(dorq::parse_config("[priors]\nbogus = 1", "d.toml", false)),
      doctest::Contains("unknown key \"priors.bogus\""), dorq::ConfigError);
  CHECK_THROWS_AS(
      static_cast<void>(dorq::parse_config("[price]\nrevert_max_bars = 0", "d.toml", false)),
      dorq::ConfigError);
}

// ---------------------------------------------------------------------------
// The checks

TEST_CASE("a clean random walk reports nothing at warn") {
  std::string csv = to_csv("A", walk(600, 50.0, 0.015, 1e6, 1));
  csv += to_csv("B", walk(600, 8.0, 0.03, 5e4, 2), 2, false);
  const Result result = check_prices(csv);
  CAPTURE(result.out);
  CHECK(result.status == 0);
  CHECK(result.out.empty());
}

TEST_CASE("DQ201: a bad print, and a block of them") {
  std::vector<Row> rows = walk(300, 40.0, 0.015, 1e6, 3);
  scale_bar(rows[100], 10.0);  // a decimal slip, one bar
  scale_bar(rows[200], 0.6);   // three bars at a plausible but wrong level
  scale_bar(rows[201], 0.6);
  scale_bar(rows[202], 0.6);
  const Result result = check_prices(to_csv("A", rows));
  CAPTURE(result.out);
  CHECK(count_matching(result.out, R"("code":"DQ201")") == 2);
  CHECK(count_matching(result.out, R"("severity":"error")") == 2);
  CHECK(contains(result.out, "\"date\":\"" + rows[100].date.to_string() + "\""));
  CHECK(contains(result.out, "\"date\":\"" + rows[200].date.to_string() + "\",\"end_date\":\"" +
                                 rows[202].date.to_string() + "\""));
  CHECK(contains(result.out, R"("suggested_action":{"kind":"delete_bars")"));
  CHECK(contains(result.out, R"("bars":3})"));
  CHECK(contains(result.out, R"("feature":"next_bars")"));
  CHECK(contains(result.out, R"("classification":"data_error")"));
  // The return back from each is explained, not reported again.
  CHECK(count_matching(result.out, R"("code":"DQ2)") == 2);
}

TEST_CASE("DQ203: a split the data does not record") {
  std::vector<Row> rows = walk(300, 120.0, 0.015, 1e6, 4);
  for (std::size_t i = 150; i < rows.size(); ++i) {
    scale_bar(rows[i], 0.5);
    rows[i].volume *= 2.0;
  }
  const Result result = check_prices(to_csv("A", rows));
  CAPTURE(result.out);
  CHECK(count_matching(result.out, R"("code":"DQ203")") == 1);
  CHECK(count_matching(result.out, R"("code":"DQ2)") == 1);
  CHECK(contains(result.out, R"("classification":"context_gap")"));
  CHECK(contains(result.out, R"("suggested_action":{"kind":"add_split","ratio":"2:1","ex_date":")" +
                                 rows[150].date.to_string() + "\"}"));
  CHECK(contains(result.out, "≈ a 2:1 split"));

  // A reverse split of a penny stock.
  std::vector<Row> penny = walk(300, 0.4, 0.03, 2e5, 5);
  for (std::size_t i = 150; i < penny.size(); ++i) {
    scale_bar(penny[i], 10.0);
    penny[i].volume /= 10.0;
  }
  const Result reverse = check_prices(to_csv("P", penny, 4));
  CAPTURE(reverse.out);
  CHECK(count_matching(reverse.out, R"("code":"DQ203")") == 1);
  CHECK(contains(reverse.out, R"("ratio":"1:10")"));
}

TEST_CASE("DQ202: an era at the wrong scale is reported once") {
  std::vector<Row> rows = walk(300, 30.0, 0.015, 1e6, 6);
  for (std::size_t i = 100; i < 160; ++i) {
    scale_bar(rows[i], 100.0);
  }
  const Result result = check_prices(to_csv("A", rows));
  CAPTURE(result.out);
  CHECK(count_matching(result.out, R"("code":"DQ202")") == 1);
  CHECK(count_matching(result.out, R"("code":"DQ2)") == 1);
  CHECK(contains(result.out, "\"date\":\"" + rows[100].date.to_string() + "\",\"end_date\":\"" +
                                 rows[159].date.to_string() + "\""));
  CHECK(contains(result.out, R"("suggested_action":{"kind":"rescale")"));
  CHECK(contains(result.out, "an era at the wrong scale"));
}

TEST_CASE("DQ204: only the close is wrong") {
  std::vector<Row> rows = walk(300, 60.0, 0.015, 1e6, 7);
  rows[120].close *= 0.5;  // open, high and low untouched
  const Result result = check_prices(to_csv("A", rows));
  CAPTURE(result.out);
  CHECK(count_matching(result.out, R"("code":"DQ204")") == 1);
  CHECK(count_matching(result.out, R"("code":"DQ2)") == 1);
  CHECK(contains(result.out, R"("suggested_action":{"kind":"refetch_bar")"));
}

TEST_CASE("DQ205: a new history after a long gap") {
  std::vector<Row> rows = walk(500, 4.0, 0.04, 3e4, 8);
  rows.erase(rows.begin() + 200, rows.begin() + 320);  // 120 sessions with no bar
  const double scale = 25.0 / rows[200].close;
  for (std::size_t i = 200; i < rows.size(); ++i) {
    scale_bar(rows[i], scale);
    rows[i].volume *= 20.0;
  }
  rows[200].close = 25.0;
  rows[200].high = std::max(rows[200].high, 25.0);
  rows[200].low = std::min(rows[200].low, 25.0);
  const Result result = check_prices(to_csv("A", rows));
  CAPTURE(result.out);
  CHECK(count_matching(result.out, R"("code":"DQ205")") == 1);
  CHECK(contains(result.out, "\"date\":\"" + rows[200].date.to_string() + "\""));
  CHECK(contains(result.out, R"("kind":"split_history")"));
}

// A walk's bars with a source and a load day per bar: `source(i)` names bar i's.
template <typename Source>
std::string to_provenance_csv(const std::string& id, const std::vector<Row>& rows, Source source,
                              bool header = true) {
  std::string csv = header ? "series,date,open,high,low,close,volume,source,loaded_on\n" : "";
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const Row& r = rows[i];
    csv += id + "," + r.date.to_string() + "," + price_text(r.open, 2) + "," +
           price_text(r.high, 2) + "," + price_text(r.low, 2) + "," + price_text(r.close, 2) + "," +
           price_text(r.volume, 0) + "," + source(i) + "," +
           dorq::Date::from_days(r.date.days() + 1).to_string() + "\n";
  }
  return csv;
}

TEST_CASE("DE-22: a history stitched from two sources at another level") {
  std::vector<Row> rows = walk(400, 50.0, 0.015, 1e6, 21);
  const std::size_t seam = 250;
  for (std::size_t i = 0; i < seam; ++i) {
    scale_bar(rows[i], 1.15);  // vendor B's history, 15% above vendor A's
  }
  const auto source = [&](std::size_t i) { return std::string{i < seam ? "vendorB" : "vendorA"}; };
  const std::string at = R"("date":")" + rows[seam].date.to_string() + "\"";
  SUBCASE("without the column the step is a move") {
    const Result result = check_prices(to_csv("A", rows));
    CAPTURE(result.out);
    CHECK_FALSE(contains(result.out, at));
  }
  SUBCASE("with it, the seam is the step's evidence") {
    const Result result = check_prices(to_provenance_csv("A", rows, source));
    CAPTURE(result.out);
    CHECK(count_matching(result.out, R"("code":"DQ205")") == 1);
    CHECK(contains(result.out, at));
    CHECK(contains(result.out, "change source from vendorB to vendorA"));
    CHECK(contains(result.out, R"("kind":"check_source")"));
  }
  SUBCASE("a change of source at the same level is not reported") {
    const std::vector<Row> level = walk(400, 50.0, 0.015, 1e6, 21);
    const Result result = check_prices(to_provenance_csv("A", level, source));
    CAPTURE(result.out);
    CHECK(count_matching(result.out, R"("code":"DQ2)") == 0);
  }
}

TEST_CASE("DE-17 and DE-22: a thin series' gap is ordinary, and a change of source there is not") {
  // A bar on a third of the sessions, then none for 150, and bars at 3.4 times the
  // walk's price after them.
  const std::vector<Row> all = walk(700, 50.0, 0.015, 1e6, 23);
  std::vector<Row> rows;
  std::size_t seam = 0;
  for (std::size_t i = 0; i < all.size(); ++i) {
    if ((i < 300 && i % 3 != 0) || (i >= 300 && i < 450)) {
      continue;
    }
    if (i == 450) {
      seam = rows.size();
    }
    rows.push_back(all[i]);
    if (i >= 450) {
      scale_bar(rows.back(), 3.4);
    }
  }
  const std::string at = R"("date":")" + rows[seam].date.to_string() + "\"";
  // The finding at the gap, at any severity, with its evidence.
  const auto finding = [&](const std::string& before) {
    const Result result = run({"--isolated", "--select", "DQ2", "--format", "jsonl", "--show-info"},
                              to_provenance_csv("A", rows, [&](std::size_t i) {
                                return i < seam ? before : std::string{"vendorA"};
                              }));
    std::istringstream lines(result.out);
    for (std::string line; std::getline(lines, line);) {
      if (contains(line, at)) {
        return line;
      }
    }
    return std::string{};
  };
  const auto p_error = [](const std::string& line) {
    const std::size_t from = line.find(R"("p_error":)");
    return from == std::string::npos ? 0.0 : std::stod(line.substr(from + 10));
  };
  const std::string one = finding("vendorA");
  const std::string two = finding("vendorB");
  CAPTURE(one);
  CAPTURE(two);
  // One source: the gap says little on a series this thin.
  CHECK(contains(one, "trading_density"));
  // Two: the seam is the evidence, whole, whatever the series' density.
  CHECK(contains(two, R"("code":"DQ205")"));
  CHECK(contains(two, "source_seam"));
  CHECK_FALSE(contains(two, "trading_density"));
  CHECK(p_error(two) > p_error(one));
  CHECK(p_error(two) >= 0.6);
}

TEST_CASE("DE-22: an era of another source's bars, undone where it ends") {
  std::vector<Row> rows = walk(400, 50.0, 0.015, 1e6, 22);
  for (std::size_t i = 200; i < 260; ++i) {
    scale_bar(rows[i], 1.0 / 1.15);
  }
  const auto source = [](std::size_t i) {
    return std::string{i >= 200 && i < 260 ? "vendorB" : "vendorA"};
  };
  const Result result = check_prices(to_provenance_csv("A", rows, source));
  CAPTURE(result.out);
  CHECK(count_matching(result.out, R"("code":"DQ205")") == 2);
  CHECK(contains(result.out, "\"date\":\"" + rows[200].date.to_string() + "\""));
  CHECK(contains(result.out, "\"date\":\"" + rows[260].date.to_string() + "\""));
}

TEST_CASE("DE-13: the newest bar is pending at info until the bars after it are in") {
  std::vector<Row> rows = walk(300, 50.0, 0.015, 1e6, 9);
  scale_bar(rows.back(), 100.0);
  const std::string csv = to_csv("A", rows);
  // Nothing about the bar itself says error: its fields agree, it traded as usual,
  // and 5,000 is a price. Only its size does, and whether it reverts is not in.
  const Result quiet = check_prices(csv);
  CAPTURE(quiet.out);
  CHECK(quiet.out.empty());
  const Result result = check_prices(csv, true);
  CAPTURE(result.out);
  CHECK(count_matching(result.out, R"("provisional":true)") == 1);
  CHECK(count_matching(result.out, R"("severity":"info")") == 1);
  CHECK(contains(result.out, R"("pending":true)"));
  CHECK(contains(result.out, ", pending the bars after it"));
  CHECK_FALSE(contains(result.out, R"("code":"DQ209")"));

  // [price] provisional_severity = "warn" reports it as 0.14 did.
  const dorq::test::TempDir dir;
  const std::string config = (dir.path() / "dorq.toml").string();
  dorq::test::write_file(config, "[price]\nprovisional_severity = \"warn\"\n");
  const Result warned = dorq::test::run_in(
      dir.path(),
      {"--config", config.c_str(), "--select", "DQ2", "--ignore", "DQ206", "--format", "jsonl"},
      csv);
  CAPTURE(warned.out);
  CAPTURE(warned.err);
  CHECK(count_matching(warned.out, R"("severity":"warn")") == 1);
  CHECK(contains(warned.out, R"("pending":true)"));

  // Once three bars after it are in, the case is decided either way: a bad print
  // that went back is an error; a level that held is not reported as one.
  std::vector<Row> later = walk(303, 50.0, 0.015, 1e6, 9);
  scale_bar(later[299], 100.0);
  const Result back = check_prices(to_csv("A", later));
  CAPTURE(back.out);
  CHECK(count_matching(back.out, R"("code":"DQ201","check":"bad-print","severity":"error")") == 1);
  CHECK_FALSE(contains(back.out, R"("pending")"));
}

TEST_CASE("DE-13: evidence from the newest bar itself settles it") {
  const auto newest = [](double factor) {
    std::vector<Row> rows = walk(300, 50.0, 0.015, 1e6, 9);
    scale_bar(rows.back(), factor);
    return rows;
  };
  const auto settled = [](const Result& r) {
    CHECK(count_matching(r.out, R"("severity":"warn")") == 1);
    CHECK(contains(r.out, R"("pending":false)"));
    CHECK(contains(r.out, ", provisional"));
    CHECK_FALSE(contains(r.out, R"("severity":"error")"));
  };
  // It moved on no volume, on a series that trades a million shares a day.
  std::vector<Row> zero = newest(100.0);
  zero.back().volume = 0.0;
  const Result no_volume = check_prices(to_csv("A", zero));
  CAPTURE(no_volume.out);
  settled(no_volume);

  // Its close is far outside a range that held the level before (DQ204's case).
  std::vector<Row> close_only = walk(300, 50.0, 0.015, 1e6, 9);
  close_only.back().close *= 3.0;
  const Result outside = check_prices(to_csv("A", close_only));
  CAPTURE(outside.out);
  settled(outside);

  // A price no security trades at.
  const Result implausible = check_prices(to_csv("A", newest(1e5)));
  CAPTURE(implausible.out);
  settled(implausible);

  // A bad print the next bar undoes has its evidence after it: not pending.
  std::vector<Row> spike = walk(301, 50.0, 0.015, 1e6, 9);
  scale_bar(spike[299], 100.0);
  const Result reverted = check_prices(to_csv("A", spike));
  CAPTURE(reverted.out);
  CHECK(count_matching(reverted.out, R"("code":"DQ201","check":"bad-print","severity":"warn")") ==
        1);
  CHECK(contains(reverted.out, R"("pending":false)"));
}

TEST_CASE("DE-13: a real jump on the newest bar is not reported at warn") {
  // A low-volatility fund jumps 60% on ten times its volume, and the bar trades
  // from the old level to the new: news, not an error, though by size alone the
  // model leans to an error until the bars after say otherwise.
  std::vector<Row> rows = walk(300, 40.0, 0.006, 2e5, 31);
  Row& bar = rows.back();
  const double prev = rows[rows.size() - 2].close;
  bar.close = prev * 1.6;
  bar.open = prev * 1.05;
  bar.low = prev * 1.02;
  bar.high = bar.close * 1.02;
  bar.volume *= 10.0;
  const Result result = check_prices(to_csv("F", rows));
  CAPTURE(result.out);
  CHECK_FALSE(contains(result.out, R"("severity":"warn")"));
  CHECK_FALSE(contains(result.out, R"("severity":"error")"));
}

TEST_CASE("tick moves on a coarse grid are not errors") {
  // A sub-dime stock quoted in cents: every move is 10-50%.
  std::vector<Row> rows = walk(400, 0.05, 0.05, 3e5, 10);
  for (Row& r : rows) {
    r.close = std::max(0.01, std::round(r.close * 100.0) / 100.0);
    r.open = std::max(0.01, std::round(r.open * 100.0) / 100.0);
    r.high = std::max({r.open, r.close}) + 0.01;
    r.low = std::max(0.01, std::min({r.open, r.close}) - 0.01);
  }
  const Result result = check_prices(to_csv("P", rows));
  CAPTURE(result.out);
  CHECK(result.out.empty());
}

TEST_CASE("carry bars are not prices") {
  // A thin name: most days nothing trades and the last close is repeated on zero
  // volume; when it trades, the move covers all those sessions.
  std::vector<Row> rows = walk(400, 6.0, 0.03, 2000, 11);
  Noise noise(12);
  double last = rows.front().close;
  for (Row& r : rows) {
    if (noise.uniform() < 0.7) {
      r.open = r.high = r.low = r.close = last;
      r.volume = 0;
    } else {
      last = r.close;
    }
  }
  const Result result = check_prices(to_csv("T", rows));
  CAPTURE(result.out);
  CHECK(result.out.empty());
}

TEST_CASE("point series: the log scale when positive, the difference scale otherwise") {
  std::string csv = "date,value\n";
  std::vector<Row> rows = walk(300, 100.0, 0.01, 0, 13);
  rows[150].close *= 100.0;
  for (const Row& r : rows) {
    csv += r.date.to_string() + "," + price_text(r.close, 4) + "\n";
  }
  const Result result = check_prices(csv);
  CAPTURE(result.out);
  CHECK(count_matching(result.out, R"("code":"DQ201")") == 1);

  // A rate that crosses zero is judged on the difference scale (transform "auto"):
  // its ordinary moves are clean.
  std::string rates = "date,value\n";
  Noise noise(14);
  for (const Row& r : rows) {
    rates += r.date.to_string() + "," + price_text(noise.normal() * 0.5, 4) + "\n";
  }
  CHECK(check_prices(rates).out.empty());
}

TEST_CASE("DQ209 is info: shown with --show-info") {
  std::vector<Row> rows = walk(300, 50.0, 0.015, 1e6, 15);
  // A real crash: a 42% fall on heavy volume (no split ratio is near 0.58), and the
  // weeks after it volatile and busy.
  Noise noise(17);
  double drift = 0.58;
  for (std::size_t i = 150; i < rows.size(); ++i) {
    if (i > 150 && i < 180) {
      drift *= std::exp(0.06 * noise.normal());
      rows[i].volume *= 3.0;
    }
    scale_bar(rows[i], drift);
  }
  rows[150].volume *= 8.0;
  const Result quiet = check_prices(to_csv("A", rows));
  CHECK(quiet.out.empty());
  const Result info = check_prices(to_csv("A", rows), true);
  CAPTURE(info.out);
  CHECK(contains(info.out, R"("code":"DQ209","check":"large-move","severity":"info")"));
  CHECK(contains(info.out, R"("classification":"market_fact")"));
  CHECK(contains(info.out, R"("hypotheses":{"market_move":)"));
}

TEST_CASE("every record carries the model's keys, and --show-evidence prints them") {
  std::vector<Row> rows = walk(300, 40.0, 0.015, 1e6, 16);
  scale_bar(rows[100], 10.0);
  const std::string csv = to_csv("A", rows) + "A,2021-06-01,1,0.5,1,1,1\n";  // DQ101
  const Result jsonl = run({"--isolated", "--format", "jsonl"}, csv);
  CAPTURE(jsonl.out);
  CHECK(contains(jsonl.out,
                 R"("hypotheses":{},"evidence":[],"suggested_action":null,"provisional":false)"));
  CHECK(contains(jsonl.out, R"("evidence":[{"feature":"prior","value":)"));

  const Result text = run({"--isolated", "--show-evidence"}, csv);
  CAPTURE(text.out);
  CHECK(contains(text.out, "      → delete or re-fetch " + rows[100].date.to_string()));
  CHECK(contains(text.out, "      hypotheses: bad_print "));
  CHECK(contains(text.out, "      evidence (log Bayes factor against market_move):"));
  CHECK(contains(text.out, "        return "));
  // Without the flag, one line per violation.
  const Result plain = run({"--isolated"}, csv);
  CHECK_FALSE(contains(plain.out, "hypotheses:"));
}

TEST_CASE("price findings do not depend on the thread count") {
  std::string csv;
  for (int s = 0; s < 12; ++s) {
    const auto index = static_cast<std::size_t>(s);
    std::vector<Row> rows = walk(400, 20.0 + s, 0.02, 1e5 * (s + 1), 100 + index);
    scale_bar(rows[50 + 20 * index], s % 2 == 0 ? 10.0 : 0.1);
    csv += to_csv("S" + std::to_string(s), rows, 2, s == 0);
  }
  const Result one = run({"--isolated", "--show-info", "--format", "jsonl", "--threads", "1"}, csv);
  const Result many =
      run({"--isolated", "--show-info", "--format", "jsonl", "--threads", "8"}, csv);
  CHECK(count_matching(one.out, R"("code":"DQ201")") == 12);
  CHECK(one.out == many.out);
}

// ---------------------------------------------------------------------------
// fafnir's labelled shadow nights (0.10.0): real moves, funds' distributions, and
// splits that volume does not bear out.

namespace {

// dorq on `csv` with a --meta file holding `meta`, the price checks only.
Result check_prices_with_meta(const std::string& csv, const std::string& meta,
                              bool show_info = false) {
  const dorq::test::TempDir dir;
  dorq::test::write_file(dir.path() / "meta.csv", meta);
  if (show_info) {
    return dorq::test::run_in(dir.path(),
                              {"--isolated", "--select", "DQ2", "--ignore", "DQ206", "--format",
                               "jsonl", "--meta", "meta.csv", "--show-info"},
                              csv);
  }
  return dorq::test::run_in(dir.path(),
                            {"--isolated", "--select", "DQ2", "--ignore", "DQ206", "--format",
                             "jsonl", "--meta", "meta.csv"},
                            csv);
}

// A microcap's news squeeze at bar `at`: the close ×`factor` on a session that
// trades through a range five times the price before, on thousands of times its
// volume, which stays heavy for days and then decays; the price fades after, and
// the walk goes on from where it fades to.
void squeeze(std::vector<Row>& rows, std::size_t at, double factor) {
  const double usual = rows[at - 1].volume;
  const double prev = rows[at - 1].close;
  Row& bar = rows[at];
  bar.close = prev * factor;
  bar.open = prev * factor * 0.4;
  bar.low = prev * factor * 0.29;
  bar.high = prev * factor * 1.49;
  bar.volume = usual * 6000.0;
  // The closes after, as shares of the squeeze's, and the volume, times the usual.
  const std::array<double, 7> fade = {0.18, 0.22, 0.13, 0.13, 0.13, 0.11, 0.11};
  const std::array<double, 7> heavy = {700, 1300, 170, 1500, 125, 105, 75};
  const std::size_t end = std::min(rows.size(), at + 1 + fade.size());
  const double rest = rows[end - 1].close;  // the walk's close where the fade ends
  for (std::size_t j = 0; at + 1 + j < end; ++j) {
    Row& after = rows[at + 1 + j];
    const double c = bar.close * fade.at(j);
    after.close = c;
    after.open = c * 1.05;
    after.high = c * 1.15;
    after.low = c * 0.9;
    after.volume = usual * heavy.at(j);
  }
  const double level = rows[end - 1].close / rest;
  for (std::size_t i = end; i < rows.size(); ++i) {
    scale_bar(rows[i], level);
  }
}

}  // namespace

TEST_CASE("P1: a squeeze that trades through its range on a surge of volume is a real move") {
  std::vector<Row> rows = walk(300, 0.9, 0.05, 3e4, 21);
  squeeze(rows, 280, 7.8);
  const Result shown = check_prices(to_csv("MI", rows, 4), true);
  CAPTURE(shown.out);
  const std::string day = rows[280].date.to_string();
  // Not a scale shift, a split or a bad print, at warn or above.
  CHECK_FALSE(contains(shown.out, R"("date":")" + day + R"(","line":282,"code":"DQ202")"));
  CHECK(count_matching(shown.out, R"("severity":"error")") == 0);
  CHECK(count_matching(shown.out, R"("severity":"warn")") == 0);
  // DQ209 at info, with the evidence that decided it.
  CHECK(contains(shown.out, R"("date":")" + day + R"(","line":282,"code":"DQ209")"));
  CHECK(contains(shown.out, R"("leading_hypothesis":"market_move")"));
  CHECK(contains(shown.out, R"("feature":"bar_range")"));
  CHECK(contains(shown.out, R"("range_vs_typical":)"));
}

TEST_CASE("P1: a volume base that is mostly zero says nothing") {
  // A vendor with no volume for most of the history before the move, then a
  // real move on millions of shares that trades through its range.
  std::vector<Row> rows = walk(300, 1.2, 0.03, 3e4, 22);
  for (std::size_t i = 0; i < 250; ++i) {
    rows[i].volume = i % 4 == 0 ? 51300.0 : 0.0;
  }
  const double prev = rows[249].close;
  rows[250].close = prev * 1.875;
  rows[250].open = prev * 1.05;
  rows[250].low = prev * 1.05;
  rows[250].high = prev * 2.4;
  rows[250].volume = 9.1e6;
  for (std::size_t i = 251; i < rows.size(); ++i) {
    scale_bar(rows[i], 1.8);
    rows[i].volume = 3e5;
  }
  const Result shown = check_prices(to_csv("W", rows, 4), true);
  CAPTURE(shown.out);
  CHECK(count_matching(shown.out, R"("code":"DQ202")") == 0);
  CHECK(contains(shown.out, R"("base_volume_zero":true)"));
  CHECK_FALSE(contains(shown.out, "×51300"));
}

TEST_CASE("P1: a reverse split with a wild first session is still a split") {
  // The split signature beats the violent session: the level moves by a clean
  // ratio and share volume by its inverse.
  std::vector<Row> rows = walk(300, 0.4, 0.03, 2e5, 23);
  for (std::size_t i = 150; i < rows.size(); ++i) {
    scale_bar(rows[i], 10.0);
    rows[i].volume /= 10.0;
  }
  rows[150].high = rows[150].close * 1.8;
  rows[150].low = rows[150].close * 0.7;
  const Result result = check_prices(to_csv("P", rows, 4));
  CAPTURE(result.out);
  CHECK(count_matching(result.out, R"("code":"DQ203")") == 1);
  CHECK(contains(result.out, R"("ratio":"1:10")"));
}

TEST_CASE("P1: an era at a power of ten on unchanged volume stays a scale shift") {
  for (const double factor : {10.0, 100.0}) {
    std::vector<Row> rows = walk(300, 30.0, 0.015, 1e6, 24);
    for (std::size_t i = 100; i < 160; ++i) {
      scale_bar(rows[i], factor);
    }
    const Result result = check_prices(to_csv("A", rows));
    CAPTURE(result.out);
    CHECK(count_matching(result.out,
                         R"("code":"DQ202","check":"scale-shift","severity":"error")") == 1);
  }
}

TEST_CASE("P5: DQ203 needs share volume to shift inversely, or no volume to judge by") {
  // A traded fund whose history carried another instrument's prices, and whose
  // newest bar is its own first print, a fifth of them, on its usual volume.
  std::vector<Row> rows = walk(200, 57.0, 0.01, 5.3e4, 25);
  scale_bar(rows.back(), 0.2013);
  const Result flat = check_prices(to_csv("O", rows), true);
  CAPTURE(flat.out);
  CHECK(count_matching(flat.out, R"("code":"DQ203")") == 0);
  CHECK(count_matching(flat.out, R"("code":"DQ201")") == 1);
  CHECK(contains(flat.out, R"("provisional":true)"));
  CHECK(contains(flat.out, R"("pending":true)"));  // DE-13: at info until the bars after

  // The same level change with the volume five times over is a 5:1 split.
  std::vector<Row> split = walk(200, 57.0, 0.01, 5.3e4, 25);
  for (std::size_t i = 150; i < split.size(); ++i) {
    scale_bar(split[i], 0.2);
    split[i].volume *= 5.0;
  }
  const Result inverse = check_prices(to_csv("O", split));
  CAPTURE(inverse.out);
  CHECK(count_matching(inverse.out, R"("code":"DQ203")") == 1);

  // A fund struck at NAV has no volume to judge by: its real 4:1 is DQ203.
  std::vector<Row> nav = walk(200, 204.0, 0.006, 0.0, 26);
  for (Row& row : nav) {
    row.open = row.high = row.low = row.close;
  }
  for (std::size_t i = 150; i < nav.size(); ++i) {
    scale_bar(nav[i], 0.25);
  }
  const Result fund = check_prices_with_meta(to_csv("1907", nav), "series,nav_priced\n1907,true\n");
  CAPTURE(fund.out);
  CHECK(count_matching(fund.out, R"("code":"DQ203")") == 1);
}

TEST_CASE("P4: a NAV fund's drop that holds, with no dividend on file, is a pending distribution") {
  std::vector<Row> nav = walk(260, 19.8, 0.004, 0.0, 27);
  for (Row& row : nav) {
    row.open = row.high = row.low = row.close;
  }
  // 18% off from bar 258, holding to the end: a capital-gain distribution the
  // actions file does not have yet.
  for (std::size_t i = 258; i < nav.size(); ++i) {
    scale_bar(nav[i], 0.8163);
  }
  const std::string csv = to_csv("7150", nav);
  const Result fund = check_prices_with_meta(csv, "series,nav_priced\n7150,true\n", true);
  CAPTURE(fund.out);
  CHECK(count_matching(fund.out, R"("severity":"warn")") == 0);
  CHECK(count_matching(fund.out, R"("severity":"error")") == 0);
  CHECK(contains(fund.out, R"("code":"DQ209")"));
  CHECK(contains(fund.out, R"("hypothesis":"pending_distribution")"));
  CHECK(contains(fund.out, "likely a distribution not yet on file"));
  CHECK(contains(fund.out, R"("suggested_action":{"kind":"check_distribution")"));

  // Not NAV-priced (no metadata): the same drop is an error to report, pending
  // the bars after it (DE-13).
  const Result plain = check_prices(csv, true);
  CAPTURE(plain.out);
  CHECK(count_matching(plain.out, R"("code":"DQ20)") == 1);
  CHECK_FALSE(contains(plain.out, R"("code":"DQ209")"));
  CHECK(contains(plain.out, R"("pending":true)"));

  // A NAV fund's bad print that reverts is still a bad print.
  std::vector<Row> spike = walk(260, 24.35, 0.004, 0.0, 28);
  for (Row& row : spike) {
    row.open = row.high = row.low = row.close;
  }
  scale_bar(spike[200], 0.85);
  const Result back =
      check_prices_with_meta(to_csv("7150", spike), "series,nav_priced\n7150,true\n");
  CAPTURE(back.out);
  CHECK(count_matching(back.out, R"("code":"DQ201")") == 1);
}

// ---------------------------------------------------------------------------
// DE-32: classes of series

namespace {

dorq::Series series_from(const std::vector<Row>& rows) {
  dorq::Series s;
  s.id = "A";
  s.kind = dorq::SeriesKind::kOhlcv;
  for (const Row& r : rows) {
    s.date.push_back(r.date);
    s.open.push_back(r.open);
    s.high.push_back(r.high);
    s.low.push_back(r.low);
    s.close.push_back(r.close);
    s.volume.push_back(r.volume);
    s.close_decimals.push_back(2);
  }
  return s;
}

}  // namespace

TEST_CASE("DE-32: the class prior takes the leverage, or the class's own volatility") {
  const dorq::Calendar calendar;
  const dorq::Series series = series_from(walk(300, 50.0, 0.03, 2e6, 5));
  dorq::PriceSettings settings;
  const auto features = [&](const dorq::SeriesClass& cls) {
    return dorq::compute_price_features(series, calendar, settings, nullptr, cls);
  };
  const dorq::PriceFeatures plain = features({});
  const dorq::PriceFeatures inverse = features({"etf", -2.0});
  CHECK(plain.price_class == "unknown/1x/20+/liquid");
  CHECK(inverse.price_class == "etf/2x/20+/liquid");
  CHECK(inverse.class_volatility == doctest::Approx(2.0 * plain.class_volatility));
  CHECK(inverse.own_volatility == plain.own_volatility);
  CHECK(plain.own_volatility == doctest::Approx(0.03).epsilon(0.2));

  settings.classes["etf/2x/20+/liquid"].volatility = 0.031;
  CHECK(features({"etf", -2.0}).class_volatility == 0.031);  // the whole of it
  CHECK(features({}).class_volatility == plain.class_volatility);
}

TEST_CASE("DE-32: with a market, a leveraged fund's beta starts from its leverage") {
  const dorq::Calendar calendar;
  const std::vector<Row> index = walk(300, 100.0, 0.01, 2e6, 9);
  const dorq::Series market_series = series_from(index);
  const dorq::MarketSeries market = dorq::make_market(market_series);
  // Three times the index a day, in too short a history to learn it well from.
  std::vector<Row> fund(index.begin(), index.begin() + 40);
  for (std::size_t t = 1; t < fund.size(); ++t) {
    const double move = index[t].close / index[t - 1].close - 1.0;
    fund[t].close = fund[t - 1].close * (1.0 + 3.0 * move);
  }
  const dorq::Series series = series_from(fund);
  const auto beta = [&](double leverage) {
    return dorq::compute_price_features(series, calendar, {}, &market, {"etf", leverage}).beta[1];
  };
  CHECK(std::fabs(beta(3.0) - 3.0) < 0.1);
  CHECK(std::fabs(beta(3.0) - 3.0) < std::fabs(beta(1.0) - 3.0));
}

TEST_CASE("DE-32: a class's own jumps weigh a move of its series, and no other's") {
  // A move that holds: with rare jumps it looks more like an error.
  std::vector<Row> rows = walk(300, 50.0, 0.02, 2e6, 21);
  for (std::size_t t = 298; t < rows.size(); ++t) {
    scale_bar(rows[t], 1.35);
  }
  const dorq::test::TempDir dir;
  dorq::test::write_file(dir.path() / "bars.csv", to_csv("A", rows));
  dorq::test::write_file(dir.path() / "meta.csv", "series,asset_type,leverage\nA,etf,3\n");
  const std::string bars = (dir.path() / "bars.csv").string();
  const std::string meta = (dir.path() / "meta.csv").string();
  const auto evidence = [&](const std::string& config) {
    dorq::test::write_file(dir.path() / "dorq.toml", config);
    const Result r = dorq::test::run_in(
        dir.path(), {bars.c_str(), "--meta", meta.c_str(), "--select", "DQ2", "--ignore", "DQ206",
                     "--format", "jsonl", "--show-info", "--exit-zero"});
    CAPTURE(r.err);
    CHECK(r.status == 0);
    return r.out;
  };
  // The records name the configuration's hash; the findings are what is compared.
  const auto findings = [&evidence](const std::string& config) {
    const std::string out = evidence(config);
    const auto at = out.find("\"p_error\":");
    return at == std::string::npos ? std::string{} : out.substr(at, 24);
  };
  const std::string plain = findings("");
  REQUIRE_FALSE(plain.empty());
  const std::string own = findings("[price.classes.\"etf/3x/20+/liquid\"]\njump_prob = 0.0001\n");
  CHECK(own != plain);
  CHECK(own == findings("[price]\njump_prob = 0.0001\n"));
  CHECK(plain == findings("[price.classes.\"equity/1x/20+/liquid\"]\njump_prob = 0.0001\n"));
}
