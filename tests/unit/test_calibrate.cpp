// M6: labels, --restore, [calibration], config include, dorq calibrate.

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <doctest/doctest.h>

#include "calibrate/calibrate.hpp"
#include "calibrate/classes.hpp"
#include "calibrate/constants.hpp"
#include "calibrate/labels.hpp"
#include "config/config.hpp"
#include "dorq/calendar.hpp"
#include "dorq/date.hpp"
#include "dorq/statement.hpp"
#include "io/input_error.hpp"
#include "price/model.hpp"
#include "test_support.hpp"

using dorq::test::contains;
using dorq::test::Result;
using dorq::test::run_in;
using dorq::test::TempDir;
using dorq::test::write_file;

namespace {

std::vector<dorq::Label> labels_of(const std::string& text) {
  std::istringstream in(text);
  return dorq::read_labels(in, "labels.jsonl");
}

std::string label_error(const std::string& text) {
  try {
    (void)labels_of(text);
  } catch (const dorq::InputError& e) {
    return e.what();
  }
  return {};
}

dorq::Date d(const char* text) { return dorq::parse_date(text).value(); }

dorq::Series series_of(const std::string& id,
                       const std::vector<std::pair<const char*, double>>& rows) {
  dorq::Series s;
  s.id = id;
  s.kind = dorq::SeriesKind::kPoint;
  for (const auto& [date, value] : rows) {
    s.date.push_back(d(date));
    s.close.push_back(value);
    s.close_decimals.push_back(2);
    s.close_sig_figs.push_back(4);
    s.line.push_back(static_cast<std::uint32_t>(s.line.size() + 2));
  }
  return s;
}

std::string read_text(const std::filesystem::path& path) {
  const std::ifstream in(path, std::ios::binary);
  std::ostringstream out;
  out << in.rdbuf();
  return out.str();
}

class Noise {
 public:
  explicit Noise(std::uint64_t seed) : state_(seed) {}
  double uniform() {
    state_ = state_ * 6364136223846793005ULL + 1442695040888963407ULL;
    return static_cast<double>(state_ >> 11U) * 0x1.0p-53;
  }
  double normal() {
    double sum = 0.0;
    for (int i = 0; i < 12; ++i) {
      sum += uniform();
    }
    return sum - 6.0;
  }

 private:
  std::uint64_t state_;
};

std::string fixed(double value, int decimals) {
  std::ostringstream out;
  out.setf(std::ios::fixed);
  out.precision(decimals);
  out << value;
  return out.str();
}

// Eight liquid stocks over 400 sessions; in each, one close is a bad print
// (times 1.4, back the next day), labelled. Market facts are labelled on two
// real 9% moves.
struct Universe {
  std::string bars;
  std::string labels;
};

Universe universe() {
  static const dorq::Calendar kCalendar;
  std::vector<dorq::Date> days;
  for (dorq::Date day = dorq::Date::from_ymd(2020, 1, 2); days.size() < 400;
       day = dorq::Date::from_days(day.days() + 1)) {
    if (kCalendar.is_session(day)) {
      days.push_back(day);
    }
  }
  Universe u;
  u.bars = "series,date,open,high,low,close,volume\n";
  for (int k = 0; k < 8; ++k) {
    Noise noise(static_cast<std::uint64_t>(k) + 11U);
    const std::string id = "S" + std::to_string(k);
    const std::size_t bad = 150 + static_cast<std::size_t>(k) * 25;
    const std::size_t jump = 120 + static_cast<std::size_t>(k) * 7;
    double price = 50.0 + k;
    for (std::size_t t = 0; t < days.size(); ++t) {
      const double prev = price;
      price *= std::exp(0.015 * noise.normal());
      if (t == jump && k < 2) {
        price *= 1.09;  // news: a real move
      }
      double close = price;
      if (t == bad) {
        close *= 1.4;
      }
      const double open = prev * std::exp(0.004 * noise.normal());
      const double high = std::max(open, close) * (1.0 + 0.004 * noise.uniform());
      const double low = std::min(open, close) * (1.0 - 0.004 * noise.uniform());
      u.bars += id + "," + days[t].to_string() + "," + fixed(open, 2) + "," + fixed(high, 2) + "," +
                fixed(low, 2) + "," + fixed(close, 2) + "," +
                fixed(std::round(2e6 * std::exp(0.3 * noise.normal())), 0) + "\n";
    }
    u.labels += R"({"series":")" + id + R"(","date":")" + days[bad].to_string() +
                R"(","class":"data_error","expect":"DQ201","kind":"bad_print","verified":true})" +
                "\n";
    if (k < 2) {
      u.labels += R"({"series":")" + id + R"(","date":")" + days[jump].to_string() +
                  R"(","class":"market_fact","kind":"news","verified":true})" + "\n";
    }
  }
  return u;
}

}  // namespace

// ---------------------------------------------------------------------------
// Labels

TEST_CASE("DE-02: a fit's labels under [calibration] unverified") {
  const auto labels = labels_of(
      R"({"series":"A","date":"2020-01-02","class":"data_error","verified":true})"
      "\n"
      R"({"series":"B","date":"2020-01-02","class":"data_error","verified":false,"weight":4})"
      "\n"
      R"({"series":"C","date":"2020-01-02","class":"market_fact"})"
      "\n");
  dorq::CalibrationSettings settings;  // exclude, the default
  const dorq::FitLabels excluded = dorq::fit_labels(labels, settings);
  REQUIRE(excluded.labels.size() == 1);
  CHECK(excluded.labels[0].series == "A");
  CHECK(excluded.unverified == 2);
  CHECK(excluded.excluded == 2);
  settings.unverified = dorq::CalibrationSettings::Unverified::kWeight;
  settings.unverified_weight = 0.5;
  const dorq::FitLabels weighted = dorq::fit_labels(labels, settings);
  REQUIRE(weighted.labels.size() == 3);
  CHECK(weighted.excluded == 0);
  CHECK(weighted.labels[0].weight == doctest::Approx(1.0));
  CHECK(weighted.labels[1].weight == doctest::Approx(2.0));
  CHECK(weighted.labels[2].weight == doctest::Approx(0.5));
  settings.unverified = dorq::CalibrationSettings::Unverified::kInclude;
  const dorq::FitLabels all = dorq::fit_labels(labels, settings);
  REQUIRE(all.labels.size() == 3);
  CHECK(all.unverified == 2);
  CHECK(all.labels[1].weight == doctest::Approx(4.0));
}

TEST_CASE("labels: the JSONL schema, its defaults and its errors") {
  const auto labels = labels_of(
      R"({"series":"AKR","first":"2020-03-02","last":"2020-03-04","class":"data_error",)"
      R"("expect":"DQ202","kind":"scale_era","source":"operator_override","note":"x","extra":1})"
      "\n\n"
      R"({"series":"AKR","date":"2020-05-01","class":"market_fact"})"
      "\n"
      R"({"series":"B","date":"2021-01-04","class":"context_gap","remove":"2021-01-05, 2021-01-06"})"
      "\n");
  REQUIRE(labels.size() == 3);
  CHECK(labels[0].first == d("2020-03-02"));
  CHECK(labels[0].last == d("2020-03-04"));
  CHECK(labels[0].label_class == dorq::LabelClass::kDataError);
  CHECK(labels[0].expect == "DQ202");
  CHECK(labels[0].kind == "scale_era");
  CHECK(labels[0].source == "operator_override");
  CHECK(labels[0].line == 1);
  CHECK(labels[1].last == labels[1].first);
  CHECK(labels[1].codes == "DQ2");  // a market fact's default
  CHECK(labels[1].line == 3);
  CHECK(labels[2].label_class == dorq::LabelClass::kContextGap);
  CHECK(labels[2].remove == std::vector<dorq::Date>{d("2021-01-05"), d("2021-01-06")});

  CHECK(label_error(R"({"series":"A","date":"2020-01-02","class":"oops"})") ==
        "labels.jsonl line 1: class \"oops\" is not data_error, context_gap or market_fact");
  CHECK(label_error("\n"
                    R"({"date":"2020-01-02","class":"data_error"})") ==
        "labels.jsonl line 2: a label needs series, first (or date) and class");
  CHECK(contains(label_error(R"({"series":"A","date":"2020-13-02","class":"data_error"})"),
                 "is not a date"));
  CHECK(label_error(
            R"({"series":"A","first":"2020-01-03","last":"2020-01-02","class":"data_error"})") ==
        "labels.jsonl line 1: last is before first");
  CHECK(contains(label_error("{\"series\":"), "labels.jsonl line 1"));
}

TEST_CASE("--restore: rows as they stood before repair, by date, and removed dates") {
  const auto labels =
      labels_of(R"({"series":"A","date":"2020-01-03","class":"data_error","remove":"2020-01-07"})");
  const dorq::Restorer restorer(
      labels, {series_of("A", {{"2020-01-03", 99.0}, {"2020-01-02", 7.0}, {"2019-12-31", 5.0}})});
  CHECK_FALSE(restorer.empty());
  dorq::Series a = series_of(
      "A",
      {{"2020-01-02", 10.0}, {"2020-01-03", 11.0}, {"2020-01-06", 12.0}, {"2020-01-07", 13.0}});
  restorer.apply(a);
  REQUIRE(a.size() == 4);
  CHECK(a.date[0] == d("2019-12-31"));  // added
  CHECK(a.close[0] == 5.0);
  CHECK(a.close[1] == 7.0);   // replaced
  CHECK(a.close[2] == 99.0);  // replaced
  CHECK(a.date[3] == d("2020-01-06"));
  CHECK(a.close[3] == 12.0);  // 2020-01-07 removed

  dorq::Series b = series_of("B", {{"2020-01-02", 1.0}});
  restorer.apply(b);
  CHECK(b.size() == 1);
  CHECK(dorq::Restorer{}.empty());
}

// ---------------------------------------------------------------------------
// The p_error map

TEST_CASE("DE-13: a bad print's block length, fitted to the labelled blocks") {
  using Blocks = std::vector<std::pair<int, double>>;
  // Too few labels: as configured, with what they show reported.
  const dorq::BlockFit few = dorq::fit_blocks(Blocks(19, {2, 1.0}), 0.5, 5);
  CHECK_FALSE(few.fitted);
  CHECK(few.labels == 19);
  CHECK(few.longest == 2);
  CHECK(few.block_decay == 0.5);
  CHECK(few.revert_max_bars == 5);

  // Thirty one-bar blocks: a mean of 1 against the pseudo-labels' 2 gives d =
  // (40 - 35) / 40, and two bars already leave less than 1/31 beyond them.
  const dorq::BlockFit single = dorq::fit_blocks(Blocks(30, {1, 1.0}), 0.5, 5);
  CHECK(single.fitted);
  CHECK(single.block_decay == doctest::Approx(0.125));
  CHECK(single.revert_max_bars == 2);

  // Twenty three-bar blocks: d = (70 - 25) / 70, and a longest block of 7, past
  // any labelled one: with blocks that long, a longer one would be expected.
  const dorq::BlockFit long_blocks = dorq::fit_blocks(Blocks(20, {3, 1.0}), 0.5, 5);
  CHECK(long_blocks.block_decay == doctest::Approx(45.0 / 70.0));
  CHECK(long_blocks.revert_max_bars == 7);
  CHECK(long_blocks.longest == 3);

  // A label's weight counts its block that many times (DE-01).
  Blocks weighted(20, {1, 1.0});
  weighted.front() = {4, 11.0};
  const dorq::BlockFit heavy = dorq::fit_blocks(weighted, 0.5, 5);
  CHECK(heavy.block_decay == doctest::Approx((19.0 + 44.0 + 10.0 - 35.0) / (19.0 + 44.0 + 10.0)));
  CHECK(heavy.revert_max_bars >= 4);
}

TEST_CASE("calibrated: linear between knots, flat beyond them, identity without a map") {
  CHECK(dorq::calibrated({}, 0.37) == 0.37);
  const std::vector<std::pair<double, double>> map = {{0.1, 0.05}, {0.5, 0.25}, {0.9, 0.95}};
  CHECK(dorq::calibrated(map, 0.0) == doctest::Approx(0.05));
  CHECK(dorq::calibrated(map, 0.3) == doctest::Approx(0.15));
  CHECK(dorq::calibrated(map, 0.7) == doctest::Approx(0.6));
  CHECK(dorq::calibrated(map, 1.0) == doctest::Approx(0.95));
}

TEST_CASE("isotonic_map: rising knots at six decimals, pooling violators") {
  std::vector<dorq::WeightedPoint> points;
  for (int i = 0; i < 200; ++i) {
    const double p = (i + 0.5) / 200.0;
    // Observed: zero below 0.5 except a bump, one above.
    const bool bump = i % 10 == 0 && p > 0.2 && p < 0.3;
    const double y = p >= 0.5 || bump ? 1.0 : 0.0;
    points.push_back({p, y});
  }
  const auto map = dorq::isotonic_map(points, 20);
  REQUIRE(map.size() >= 2);
  CHECK(map.size() <= 20);
  for (std::size_t i = 1; i < map.size(); ++i) {
    CHECK(map[i].first > map[i - 1].first);
    CHECK(map[i].second >= map[i - 1].second);
  }
  for (const auto& [x, y] : map) {
    CHECK(std::round(x * 1e6) / 1e6 == x);
    CHECK(std::round(y * 1e6) / 1e6 == y);
  }
  CHECK(map.front().second == doctest::Approx(0.0).epsilon(0.1));
  CHECK(map.back().second == 1.0);
  CHECK(dorq::isotonic_map({}, 20).empty());
}

TEST_CASE("expected calibration error") {
  CHECK(dorq::expected_calibration_error({}) == 0.0);
  // Perfect: p 0.25 with a quarter of them faults.
  CHECK(dorq::expected_calibration_error({{0.25, 1}, {0.25, 0}, {0.25, 0}, {0.25, 0}}) ==
        doctest::Approx(0.0));
  // Half the points at p 0.9 but never faults, half at 0.1 and always.
  CHECK(dorq::expected_calibration_error({{0.9, 0}, {0.1, 1}}) == doctest::Approx(0.9));
}

TEST_CASE("weighted points: a weight w counts as w copies of the point (DE-01)") {
  // ECE: one point of weight 3 is three of weight 1.
  CHECK(dorq::expected_calibration_error({{0.25, 1, 1.0}, {0.25, 0, 3.0}}) ==
        dorq::expected_calibration_error({{0.25, 1}, {0.25, 0}, {0.25, 0}, {0.25, 0}}));
  CHECK(dorq::expected_calibration_error({{0.9, 0, 3.0}, {0.1, 1, 1.0}}) ==
        doctest::Approx((3 * 0.9 + 0.9) / 4.0));
  // The isotonic map: a bin's x and y are its points' weighted means. One bin per
  // point (20 bins, two points), so the weights move the pooled knot.
  const auto map = dorq::isotonic_map({{0.2, 1, 3.0}, {0.6, 0, 1.0}}, 20);
  REQUIRE(map.size() == 1);
  CHECK(map.front().first == doctest::Approx(0.3));
  CHECK(map.front().second == doctest::Approx(0.75));
  const auto plain = dorq::isotonic_map({{0.2, 1}, {0.6, 0}}, 20);
  REQUIRE(plain.size() == 1);
  CHECK(plain.front().first == doctest::Approx(0.4));
  CHECK(plain.front().second == doctest::Approx(0.5));
}

// ---------------------------------------------------------------------------
// Configuration: [calibration] and include

TEST_CASE("[calibration]: a version and a monotone p_error map, checked") {
  const dorq::Config config = dorq::parse_config(R"(
[calibration]
version = "2026-10 fafnir"
p_error_map = [[0.1, 0.02], [0.5, 0.3], [0.9, 0.9]]
)",
                                                 "dorq.toml", false);
  CHECK(config.calibration_version == "2026-10 fafnir");
  REQUIRE(config.price.p_error_map.size() == 3);
  CHECK(config.price.p_error_map[1] == std::pair{0.5, 0.3});
  const std::string toml = dorq::to_toml(config);
  CHECK(contains(toml, "[calibration]"));
  const dorq::Config again = dorq::parse_config(toml, "again.toml", false);
  CHECK(again.price.p_error_map == config.price.p_error_map);
  CHECK(again.calibration_version == config.calibration_version);

  const auto error = [](const std::string& map) {
    try {
      (void)dorq::parse_config("[calibration]\np_error_map = " + map + "\n", "dorq.toml", false);
    } catch (const dorq::ConfigError& e) {
      return std::string{e.what()};
    }
    return std::string{};
  };
  CHECK_FALSE(error("[[0.5, 0.1], [0.4, 0.2]]").empty());  // raw not rising
  CHECK_FALSE(error("[[0.1, 0.5], [0.4, 0.2]]").empty());  // calibrated falling
  CHECK_FALSE(error("[[0.1, 1.5]]").empty());              // outside [0, 1]
  CHECK(error("[[0.1, 0.1], [0.4, 0.4]]").empty());
}

TEST_CASE("include: files read first, relative to the including file, then overridden") {
  const TempDir dir;
  std::filesystem::create_directories(dir.path() / "fits");
  write_file(dir.path() / "fits" / "priors.toml", R"(
threads = 3
[price]
jump_prob = 0.05
[calibration]
p_error_map = [[0.2, 0.1], [0.8, 0.7]]
)");
  write_file(dir.path() / "base.toml", "min_severity = \"error\"\nthreads = 2\n");
  write_file(dir.path() / "dorq.toml",
             "include = [\"base.toml\", \"fits/priors.toml\"]\nthreads = 4\n");
  const dorq::Config config = dorq::load_config(dir.path() / "dorq.toml");
  CHECK(config.threads == 4);  // the including file wins
  CHECK(config.min_severity == dorq::Severity::kError);
  CHECK(config.price.jump_prob == 0.05);
  CHECK(config.price.p_error_map.size() == 2);

  write_file(dir.path() / "loop.toml", "include = \"loop.toml\"\n");
  CHECK_THROWS_AS((void)dorq::load_config(dir.path() / "loop.toml"), dorq::ConfigError);
  write_file(dir.path() / "missing.toml", "include = \"nope.toml\"\n");
  CHECK_THROWS_AS((void)dorq::load_config(dir.path() / "missing.toml"), dorq::ConfigError);
}

// ---------------------------------------------------------------------------
// dorq calibrate, end to end

TEST_CASE("dorq calibrate: fits the labels, writes priors.toml that dorq check reads") {
  const TempDir dir;
  const Universe u = universe();
  const auto path = [&dir](const char* name) { return (dir.path() / name).string(); };
  const std::string bars = path("bars.csv");
  const std::string labels = path("labels.jsonl");
  const std::string priors_path = path("priors.toml");
  const std::string again_path = path("again.toml");
  const std::string config_path = path("dorq.toml");
  write_file(bars, u.bars);
  write_file(labels, u.labels);
  const Result fit = run_in(dir.path(), {"calibrate", bars.c_str(), "--labels", labels.c_str(),
                                         "--out", priors_path.c_str(), "--isolated", "--threads",
                                         "2", "--clean-unlabelled", "--name", "test fit"});
  INFO(fit.err);
  REQUIRE(fit.status == 0);
  CHECK(contains(fit.out, "observations:"));
  CHECK(contains(fit.out, "expected calibration error:"));
  const std::string priors = read_text(priors_path);
  CHECK(contains(priors, "[priors]"));
  CHECK(contains(priors, "[calibration]"));
  CHECK(contains(priors, "version = \"test fit\""));
  // DE-13: the block length is written with the rest of [price].
  CHECK(contains(priors, "block_decay = "));
  CHECK(contains(priors, "revert_max_bars = "));
  CHECK(contains(priors, "# bad-print blocks: "));
  CHECK(contains(fit.out, "bad-print blocks: "));
  // DE-17: each bars code's own map, or a comment that it has too few points.
  CHECK(contains(priors, "[calibration.codes]"));
  CHECK(contains(priors, "# DQ201: "));

  // With a lower floor, a code with enough labelled reports of each outcome gets a
  // map of its own, which dorq check reads back. The bad prints are reported as
  // DQ204 (the close off a bar whose open held), which their labels' `expect` does
  // not name: no false positive of DQ204's, and so not judged. Labels that expect
  // any code, five of them faults and three said to be real, give DQ204 a map.
  std::string mixed;
  {
    std::istringstream lines(u.labels);
    int bad = 0;
    for (std::string line; std::getline(lines, line);) {
      if (contains(line, R"("kind":"bad_print")")) {
        line = std::string{line}.replace(line.find(R"("expect":"DQ201",)"),
                                         std::string_view{R"("expect":"DQ201",)"}.size(), "");
        if (++bad > 5) {
          line.replace(line.find("data_error"), std::string_view{"data_error"}.size(),
                       "market_fact");
        }
      }
      mixed += line + "\n";
    }
  }
  const std::string mixed_labels = path("mixed.jsonl");
  write_file(mixed_labels, mixed);
  const std::string low_floor = path("low-floor.toml");
  const std::string low_priors = path("low-priors.toml");
  write_file(low_floor, "[calibration]\nmin_code_observations = 4\n");
  const Result per_code =
      run_in(dir.path(), {"calibrate", bars.c_str(), "--labels", mixed_labels.c_str(), "--out",
                          low_priors.c_str(), "--config", low_floor.c_str(), "--threads", "2",
                          "--clean-unlabelled", "--holdout", "0"});
  INFO(per_code.err);
  REQUIRE(per_code.status == 0);
  const std::string mapped = read_text(low_priors);
  INFO(mapped);
  CHECK(contains(mapped, "# DQ204: "));
  CHECK(contains(mapped, "DQ204 = ["));
  CHECK(contains(per_code.out, "map fitted"));
  // On the labels that expect DQ201, DQ204's reports are not judged.
  CHECK_FALSE(contains(priors, "# DQ204: "));
  CHECK_NOTHROW(static_cast<void>(dorq::load_config(low_priors)));

  // The same fit with one thread writes the same file.
  const Result again = run_in(dir.path(), {"calibrate", bars.c_str(), "--labels", labels.c_str(),
                                           "--out", again_path.c_str(), "--isolated", "--threads",
                                           "1", "--clean-unlabelled", "--name", "test fit"});
  REQUIRE(again.status == 0);
  CHECK(read_text(again_path) == priors);

  // DE-01: a label's weight scales its observations. Weight 1 is no weight, to the
  // byte; a heavier market fact pulls the fit toward real moves.
  const auto weighted_fit = [&](const std::string& name, const std::string& weight) {
    std::string text;
    std::istringstream lines(u.labels);
    for (std::string line; std::getline(lines, line);) {
      if (!weight.empty()) {
        line.insert(line.size() - 1, R"(,"weight":)" + weight);
      }
      text += line + "\n";
    }
    const std::string file = path((name + ".jsonl").c_str());
    const std::string out = path((name + ".toml").c_str());
    write_file(file, text);
    const Result run = run_in(
        dir.path(), {"calibrate", bars.c_str(), "--labels", file.c_str(), "--out", out.c_str(),
                     "--isolated", "--threads", "2", "--clean-unlabelled", "--name", "test fit"});
    REQUIRE(run.status == 0);
    return read_text(out);
  };
  CHECK(weighted_fit("unit-weights", "1") == priors);
  CHECK(weighted_fit("heavy-weights", "4") != priors);

  // A context row that cannot be used is skipped with a warning: calibrate reports
  // no violations to carry it as DQ109.
  const std::string actions = path("actions.csv");
  write_file(actions, "series,ex_date,type,amount\nZ,2020-01-02,spinoff,\n");
  const Result skipped =
      run_in(dir.path(), {"calibrate", bars.c_str(), "--labels", labels.c_str(), "--actions",
                          actions.c_str(), "--isolated", "--threads", "2"});
  CHECK(skipped.status == 0);
  CHECK(contains(skipped.err, "dorq: warning: 1 row(s) of the context files could not be used"));

  write_file(config_path, "include = \"priors.toml\"\n");
  const Result check =
      run_in(dir.path(), {bars.c_str(), "--config", config_path.c_str(), "--exit-zero"});
  INFO(check.err);
  CHECK(check.status == 0);
  CHECK(contains(check.out, "DQ201"));

  // A label about statements is counted, but is not about price moves, even on a
  // series the bars have.
  const auto counts = [](std::string out) {
    out.insert(0, "\n");  // the summary line may open the output
    const auto at = out.find("\nlabels: ");
    std::array<int, 3> n{-1, -1, -1};
    if (at != std::string::npos) {
      // "labels: 12 (5 about price moves, 3 matched)"
      std::istringstream in(out.substr(at + std::string_view{"\nlabels: "}.size()));
      char paren = 0;
      std::string about;
      std::string price;
      std::string moves;
      in >> n[0] >> paren >> n[1] >> about >> price >> moves >> n[2];
    }
    return n;
  };
  const std::string statement_labels = path("statement-labels.jsonl");
  write_file(statement_labels, u.labels + R"({"series":"LIQ01","first":"2015-01-02",)"
                                          R"("last":"2030-01-01","class":"data_error",)"
                                          R"("statement":"income","verified":true})"
                                          "\n");
  const std::string statement_priors = path("statement-priors.toml");
  const Result with_statements = run_in(
      dir.path(), {"calibrate", bars.c_str(), "--labels", statement_labels.c_str(), "--out",
                   statement_priors.c_str(), "--isolated", "--threads", "2", "--clean-unlabelled"});
  REQUIRE(with_statements.status == 0);
  const auto before = counts(fit.out);
  const auto after = counts(with_statements.out);
  CHECK(before[0] >= 0);
  CHECK(after[0] == before[0] + 1);
  CHECK(after[1] == before[1]);
  CHECK(after[2] == before[2]);

  const Result no_labels = run_in(dir.path(), {"calibrate", bars.c_str(), "--isolated"});
  CHECK(no_labels.status == 2);
  const Result bad_labels =
      run_in(dir.path(), {"calibrate", bars.c_str(), "--labels", bars.c_str(), "--isolated"});
  CHECK(bad_labels.status != 0);
  CHECK(contains(bad_labels.err, "bars.csv line 1"));
}

TEST_CASE("dorq check --restore: checks the series as it stood before repair") {
  const TempDir dir;
  const std::string rates = (dir.path() / "rates.csv").string();
  const std::string before = (dir.path() / "before.csv").string();
  const std::string labels = (dir.path() / "labels.jsonl").string();
  // A quiet rate, repaired on one day that had been stored ten times too large.
  static const dorq::Calendar kCalendar;
  std::string csv = "date,value\n";
  std::string day;
  int n = 0;
  for (dorq::Date at = dorq::Date::from_ymd(2020, 1, 2); n < 80;
       at = dorq::Date::from_days(at.days() + 1)) {
    if (kCalendar.is_session(at)) {
      csv += at.to_string() + "," + fixed(1.5 + 0.01 * (n % 3), 2) + "\n";
      if (++n == 60) {
        day = at.to_string();
      }
    }
  }
  write_file(rates, csv);
  write_file(before, "series,date,value\nrates," + day + ",15.10\n");
  write_file(labels, R"({"series":"rates","date":")" + day + R"(","class":"data_error"})");
  const Result plain =
      run_in(dir.path(), {rates.c_str(), "--isolated", "--format", "csv", "--exit-zero"});
  const Result restored =
      run_in(dir.path(), {rates.c_str(), "--isolated", "--format", "csv", "--exit-zero", "--labels",
                          labels.c_str(), "--restore", before.c_str()});
  INFO(restored.err);
  CHECK_FALSE(contains(plain.out, day));
  CHECK(contains(restored.out, day));
}

TEST_CASE("labels: decided_at, applies_until, verified and a cohort's members") {
  const auto labels = labels_of(
      R"({"series":"752016","first":"2016-01-04","last":"2026-03-31","class":"data_error",)"
      R"("expect":"DQ202","decided_at":"2026-10-13T18:50:22Z",)"
      R"("applies_until":"2026-10-13T18:50:22+00:00","verified":true})"
      "\n"
      R"({"series":"*","date":"2026-10-06","class":"market_fact","codes":"DQ601",)"
      R"("members":"3560, 5286,19195","verified":"false"})"
      "\n");
  REQUIRE(labels.size() == 2);
  REQUIRE(labels[0].decided_at.has_value());
  CHECK(*labels[0].decided_at == *labels[0].applies_until);
  CHECK(labels[0].verified == std::optional<bool>{true});
  CHECK(labels[1].verified == std::optional<bool>{false});
  CHECK(labels[1].members == std::vector<std::string>{"3560", "5286", "19195"});
  CHECK_FALSE(labels[1].decided_at.has_value());

  CHECK(contains(label_error(R"({"series":"A","date":"2020-01-02","class":"data_error",)"
                             R"("applies_until":"yesterday"})"),
                 "applies_until \"yesterday\" is not an ISO 8601 timestamp"));
  CHECK(contains(label_error(R"({"series":"A","date":"2020-01-02","class":"data_error",)"
                             R"("verified":"maybe"})"),
                 "verified \"maybe\" is not true or false"));
}

TEST_CASE("labels: a sampled label's weight and sample (DE-01)") {
  const auto labels = labels_of(
      R"({"series":"A","date":"2020-01-02","class":"data_error","weight":12.5,"sample":"s1"})"
      "\n"
      R"({"series":"B","date":"2020-01-02","class":"market_fact"})"
      "\n");
  REQUIRE(labels.size() == 2);
  CHECK(labels[0].weight == 12.5);
  CHECK(labels[0].sample == "s1");
  CHECK(labels[1].weight == 1.0);
  CHECK(labels[1].sample.empty());
  CHECK(contains(label_error(R"({"series":"A","date":"2020-01-02","class":"data_error",)"
                             R"("weight":0.5})"),
                 "weight \"0.5\" is not a number of at least 1"));
  CHECK(contains(label_error(R"({"series":"A","date":"2020-01-02","class":"data_error",)"
                             R"("weight":"x"})"),
                 "labels.jsonl line 1: weight"));
}

TEST_CASE("labels: a statements label's statement, period type, version and item") {
  const auto labels =
      labels_of(R"({"series":"IND01","date":"2020-06-30","class":"data_error","expect":"DQ912",)"
                R"("statement":"income","period_type":"quarter","version_no":2,"item":"revenue"})"
                "\n"
                R"({"series":"IND01","date":"2020-06-30","class":"data_error",)"
                R"("statement":"core.balance_sheet","identity":"balance_sheet"})"
                "\n"
                R"({"series":"IND01","date":"2020-06-30","class":"data_error"})"
                "\n");
  REQUIRE(labels.size() == 3);
  CHECK(labels[0].statement == std::optional<dorq::Statement>{dorq::Statement::kIncome});
  CHECK(labels[0].period_type == std::optional<dorq::PeriodType>{dorq::PeriodType::kQuarter});
  CHECK(labels[0].version == std::optional<std::int32_t>{2});
  CHECK(labels[0].item == "revenue");
  CHECK(labels[0].about_statements());
  // fafnir's table names are read too; an unset field covers every value.
  CHECK(labels[1].statement == std::optional<dorq::Statement>{dorq::Statement::kBalanceSheet});
  CHECK_FALSE(labels[1].period_type.has_value());
  CHECK_FALSE(labels[1].version.has_value());
  CHECK(labels[1].about_statements());
  CHECK_FALSE(labels[2].about_statements());

  const auto with = [](const std::string& field) {
    return label_error(R"({"series":"A","date":"2020-01-02","class":"data_error",)" + field + "}");
  };
  CHECK(contains(with(R"("statement":"ledger")"),
                 "statement \"ledger\" is not income, balance_sheet or cash_flow"));
  CHECK(contains(with(R"("period_type":"monthly")"),
                 "period_type \"monthly\" is not quarter or annual"));
  for (const char* version : {"0", "1.5", "\"x\""}) {
    CHECK(
        contains(with(std::string{R"("version_no":)"} + version), "is not a whole number from 1"));
  }
}

TEST_CASE("parse_timestamp: ISO 8601 dates and times, in seconds since 1970 UTC") {
  CHECK(dorq::parse_timestamp("1970-01-01") == std::optional<std::int64_t>{0});
  CHECK(dorq::parse_timestamp("1970-01-02T00:00:01Z") == std::optional<std::int64_t>{86401});
  CHECK(dorq::parse_timestamp("2026-10-14T17:15:47") ==
        dorq::parse_timestamp("2026-10-14 19:15:47.123+02:00"));
  CHECK(dorq::parse_timestamp("2026-10-14T17:15") == dorq::parse_timestamp("2026-10-14T17:15:00Z"));
  CHECK(*dorq::parse_timestamp("2026-10-14T00:00-05:00") ==
        *dorq::parse_timestamp("2026-10-14T05:00:00Z"));
  for (const char* bad : {"", "2026-10-14T", "2026-10-14T25:00", "2026-10-14T10:00Z+", "10/14/2026",
                          "2026-10-14T10:00:00.Z"}) {
    CAPTURE(bad);
    CHECK_FALSE(dorq::parse_timestamp(bad).has_value());
  }
}

TEST_CASE("dorq calibrate takes --restore-actions, as check does") {
  const TempDir dir;
  const Universe u = universe();
  const auto path = [&dir](const char* name) { return (dir.path() / name).string(); };
  const std::string bars = path("bars.csv");
  const std::string labels = path("labels.jsonl");
  const std::string actions = path("actions.csv");
  const std::string before = path("before-actions.csv");
  write_file(bars, u.bars);
  write_file(labels, u.labels);
  write_file(actions, "series,ex_date,type,amount\nZ,2020-01-02,dividend,0.1\n");
  write_file(before,
             "series,ex_date,type,amount,added_by_repair\nZ,2020-01-02,dividend,0.1,true\n");
  const Result fit = run_in(dir.path(), {"calibrate", bars.c_str(), "--labels", labels.c_str(),
                                         "--actions", actions.c_str(), "--restore-actions",
                                         before.c_str(), "--isolated", "--threads", "2"});
  INFO(fit.err);
  CHECK(fit.status == 0);
  CHECK(contains(fit.out, "[priors]"));
  CHECK(contains(fit.out, "pending_distribution = "));
}

TEST_CASE("DE-35: dorq calibrate --constants moves a constant the labels speak against") {
  const TempDir dir;
  const Universe u = universe();
  const auto path = [&dir](const char* name) { return (dir.path() / name).string(); };
  const std::string bars = path("bars.csv");
  const std::string labels = path("labels.jsonl");
  const std::string config = path("dorq.toml");
  write_file(bars, u.bars);
  write_file(labels, u.labels);
  // A volume model that calls ordinary days' volume spikes.
  write_file(config,
             "min_severity = \"info\"\n"
             "[price.model.volume]\nspike_screen = 0.5\nspike_spreads = 1.0\nspike_quiet = 9.0\n");
  const auto fit = [&](const char* constants, const char* holdout, const char* threads,
                       const char* out) {
    return run_in(dir.path(),
                  {"calibrate", bars.c_str(), "--labels", labels.c_str(), "--config",
                   config.c_str(), "--name", "test", "--clean-unlabelled", "--constants", constants,
                   "--holdout", holdout, "--threads", threads, "--out", out});
  };

  const Result kept = fit("price.model.volume", "0.5", "2", "fit.toml");
  INFO(kept.err);
  REQUIRE(kept.status == 0);
  const std::string toml = read_text(dir.path() / "fit.toml");
  INFO(kept.out);
  CHECK(contains(toml, "# constants: "));
  CHECK_FALSE(contains(toml, "# constants: not kept"));
  // It is a config file the checks read, with the constants moved and only those.
  const dorq::Config read = dorq::load_config(dir.path() / "fit.toml");
  const dorq::VolumeModel& volume = read.price.model.volume;
  CHECK(volume.spike_spreads + volume.spike_screen > 1.5);
  CHECK(read.price.model.price.bounce == dorq::PriceModel{}.bounce);
  // Deterministic, whatever the threads.
  const Result again = fit("price.model.volume", "0.5", "1", "again.toml");
  REQUIRE(again.status == 0);
  CHECK(read_text(dir.path() / "again.toml") == toml);

  // Without --constants nothing is said of them.
  const Result plain = run_in(dir.path(), {"calibrate", bars.c_str(), "--labels", labels.c_str(),
                                           "--config", config.c_str(), "--threads", "2"});
  REQUIRE(plain.status == 0);
  CHECK_FALSE(contains(plain.out, "constants:"));

  const Result no_holdout = fit("all", "0", "2", "none.toml");
  CHECK(no_holdout.status == 2);
  CHECK(contains(no_holdout.err, "--constants needs --holdout"));
  const Result other_kind = fit("statements.model.identities", "0.3", "2", "none.toml");
  CHECK(other_kind.status == 2);
  CHECK(contains(other_kind.err, "is not one of this input's tables: all, price.model"));
}

// ---------------------------------------------------------------------------
// DE-32: classes and profiles

namespace {

// `n` series of a class about one volatility, every third held out where `test`.
void add_class(std::vector<dorq::SeriesVolatility>& out, const std::string& name, double leverage,
               int n, double volatility, bool test) {
  Noise noise(out.size() + 3U);
  for (int i = 0; i < n; ++i) {
    out.push_back({.price_class = name,
                   .level = 3,
                   .thin = false,
                   .leverage = leverage,
                   .volatility = volatility * std::exp(0.2 * noise.normal()),
                   .test = test && i % 3 == 0});
  }
}

}  // namespace

TEST_CASE("DE-32: fit_volatility learns the table, and each class pooled toward it") {
  const dorq::PriceModel configured;
  std::vector<dorq::SeriesVolatility> series;
  add_class(series, "equity/1x/20+/liquid", 1.0, 60, 0.02, true);
  add_class(series, "etf/1x/20+/liquid", 1.0, 60, 0.008, true);
  add_class(series, "fund/1x/20+/liquid", 1.0, 4, 0.004, false);
  add_class(series, "rate/1x/20+/liquid", 1.0, 2, 0.05, false);
  const dorq::VolatilityFit fit = dorq::fit_volatility(series, configured);
  CHECK(fit.series == 86);
  CHECK(fit.test_series == 40);
  CHECK(fit.table_kept);
  CHECK(fit.classes_kept);
  CHECK(fit.error_table <= fit.error_before);
  CHECK(fit.error_classes < 0.5 * fit.error_table);
  CHECK(fit.classes.at("equity/1x/20+/liquid").volatility == doctest::Approx(0.02).epsilon(0.1));
  CHECK(fit.classes.at("etf/1x/20+/liquid").volatility == doctest::Approx(0.008).epsilon(0.1));
  // Few series: between their own and the table's.
  const double few = fit.classes.at("fund/1x/20+/liquid").volatility;
  CHECK(few > 0.0036);
  CHECK(few < fit.levels[3]);
  CHECK_FALSE(fit.classes.contains("rate/1x/20+/liquid"));  // two series are no class
  // No series at this level or thin: as configured.
  CHECK(fit.levels[0] == doctest::Approx(configured.class_volatility[0]).epsilon(0.6));
  CHECK(fit.thin == doctest::Approx(configured.thin_volatility));
}

TEST_CASE("DE-32: fit_volatility keeps what the held-out series speak for") {
  const dorq::PriceModel configured;
  CHECK(dorq::fit_volatility({}, configured).levels == configured.class_volatility);
  // The held-out series move as configured, and the training series five times that.
  std::vector<dorq::SeriesVolatility> series;
  add_class(series, "equity/1x/20+/liquid", 1.0, 30, 5.0 * configured.class_volatility[3], false);
  add_class(series, "etf/1x/20+/liquid", 1.0, 20, configured.class_volatility[3], false);
  for (std::size_t i = 30; i < series.size(); ++i) {
    series[i].test = true;
    series[i].price_class = "equity/1x/20+/liquid";
  }
  const dorq::VolatilityFit fit = dorq::fit_volatility(series, configured);
  CHECK_FALSE(fit.table_kept);
  CHECK_FALSE(fit.classes_kept);
  CHECK(fit.levels == configured.class_volatility);
}

TEST_CASE("DE-32: a fit's constants of [price.model] go in the table the classes write") {
  dorq::ConstantsReport report;
  report.kept = true;
  dorq::ConstantMove move;
  move.section = "price.model";
  move.key = "volatility_decay";
  move.after = 0.9;
  report.moves.push_back(move);
  move.key = "thin_volatility";
  report.moves.push_back(move);
  move.section = "price.model.volume";
  move.key = "spike_screen";
  report.moves.push_back(move);
  CHECK(dorq::constant_lines(report, "price.model", "thin_volatility") ==
        "volatility_decay = 0.9\n");
  const std::string rest = dorq::constants_toml(report, "price.model");
  CHECK_FALSE(contains(rest, "\n[price.model]\n"));
  CHECK(contains(rest, "[price.model.volume]\nspike_screen = 0.9\n"));
  CHECK(contains(dorq::constants_toml(report), "[price.model]\nvolatility_decay = 0.9\n"));
}

TEST_CASE("DE-32: --no-classes fits one set, and few labels give a class no jumps") {
  const TempDir dir;
  const Universe u = universe();
  write_file(dir.path() / "bars.csv", u.bars);
  write_file(dir.path() / "labels.jsonl", u.labels);
  write_file(dir.path() / "dorq.toml", "[profiles.few]\nmatch = { series = [\"S0\"] }\n");
  const std::string bars = (dir.path() / "bars.csv").string();
  const std::string labels = (dir.path() / "labels.jsonl").string();
  const auto fit = [&](bool classes) {
    const Result r =
        classes ? run_in(dir.path(),
                         {"calibrate", bars.c_str(), "--labels", labels.c_str(), "--threads", "2"})
                : run_in(dir.path(),
                         {"calibrate", bars.c_str(), "--labels", labels.c_str(), "--no-classes"});
    INFO(r.err);
    CHECK(r.status == 0);
    return r.out;
  };
  const std::string with = fit(true);
  CHECK(contains(with, "class volatilities: 8 series"));
  CHECK(contains(with, "class jumps: none"));
  CHECK(contains(with, "profile few: 2 observations, too few for priors of its own"));
  CHECK_FALSE(contains(with, "[profiles."));
  CHECK_FALSE(contains(with, "jump_prob = 0.0\n"));
  CHECK_NOTHROW((void)dorq::parse_config(with, "fit.toml", false));
  const std::string without = fit(false);
  CHECK(contains(without, "[priors]"));
  CHECK_FALSE(contains(without, "class"));
}
