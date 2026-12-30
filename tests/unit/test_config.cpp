#include <algorithm>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <doctest/doctest.h>

#include "config/config.hpp"
#include "context/context.hpp"
#include "dorq/series.hpp"
#include "test_support.hpp"

using dorq::Config;
using dorq::ConfigError;
using dorq::parse_config;
using dorq::test::contains;

TEST_CASE("defaults") {
  const Config config;
  CHECK(config.select == std::vector<std::string>{"DQ"});
  CHECK(config.min_severity == dorq::Severity::kWarn);
  CHECK(config.fail_on == dorq::Severity::kWarn);
  CHECK(config.integrity.precision_high_decimals == 5);
}

TEST_CASE("a dorq.toml, top-level or under [tool.dorq]") {
  const std::string body = R"(
select = ["DQ1"]
ignore = "DQ106, DQ107"
min_severity = "error"
fail_on = "never"
threads = 4
[columns]
date = "trade_date"
value = "DGS10"
[integrity]
precision_min_segment = 30
precision_min_contrast = 1
)";
  std::string nested = body;
  for (const std::string table : {"columns", "integrity"}) {
    const auto at = nested.find("[" + table + "]");
    nested.replace(at, table.size() + 2, "[tool.dorq." + table + "]");
  }
  for (const std::string& text : {body, "[tool.dorq]\n" + nested}) {
    const Config config = parse_config(text, "t.toml", false);
    CHECK(config.select == std::vector<std::string>{"DQ1"});
    CHECK(config.ignore == std::vector<std::string>{"DQ106", "DQ107"});
    CHECK(config.min_severity == dorq::Severity::kError);
    CHECK_FALSE(config.fail_on.has_value());
    CHECK(config.threads == 4);
    REQUIRE(config.columns.size() == 2);
    CHECK(config.columns[1].first == dorq::Field::kClose);
    CHECK(config.integrity.precision_min_segment == 30);
    CHECK(config.integrity.precision_min_contrast == 1.0);
  }
}

TEST_CASE("pyproject.toml without [tool.dorq] is the defaults") {
  const Config config = parse_config("[tool.black]\nline-length = 88\n", "pyproject.toml", true);
  CHECK(config.select == std::vector<std::string>{"DQ"});
}

TEST_CASE("mistakes are errors that say where") {
  const auto message = [](const std::string& text) -> std::string {
    try {
      static_cast<void>(parse_config(text, "t.toml", false));
    } catch (const ConfigError& error) {
      return error.what();
    }
    return "";
  };
  CHECK(message("selct = []") == "t.toml:1: unknown key \"selct\"");
  CHECK(message("\n[integrity]\nprecision_min_segment = 1\n") ==
        "t.toml:3: \"integrity.precision_min_segment\" must be a whole number from 2 to 1000000");
  CHECK(message("min_severity = \"loud\"").find("min_severity") != std::string::npos);
  CHECK(message("[columns]\ncolour = \"x\"").find("unknown field") != std::string::npos);
  CHECK(message("select = [1]").find("list of strings") != std::string::npos);
  CHECK(message("[profiles.a]\nmatch = { colour = \"x\" }").find("profiles.a.match.colour") !=
        std::string::npos);
  CHECK(message("select = [").find("t.toml:1:") == 0);
  CHECK(message("[tool.dorq]\nselect = []\n[columns]\ndate = \"d\"\n")
            .find("\"columns\" is outside [tool.dorq]") != std::string::npos);
}

TEST_CASE("profiles are sorted by name and match on kind or series") {
  const Config config = parse_config(R"(
[profiles.zeta]
match = { series = ["A", "B"] }
ignore = ["DQ107"]
[profiles.alpha]
match = { kind = "point" }
integrity = { positive_point_series = true }
)",
                                     "t.toml", false);
  REQUIRE(config.profiles.size() == 2);
  CHECK(config.profiles[0].name == "alpha");
  CHECK(config.profiles[1].name == "zeta");

  dorq::Series point;
  point.kind = dorq::SeriesKind::kPoint;
  point.id = "C";
  CHECK(config.profiles[0].matches(point));
  CHECK_FALSE(config.profiles[1].matches(point));
  point.id = "B";
  CHECK(config.profiles[1].matches(point));

  dorq::IntegritySettings settings;
  config.profiles[0].integrity.apply_to(settings);
  CHECK(settings.positive_point_series);
}

TEST_CASE("to_toml round-trips, and the hash follows only what changes the report") {
  const Config config = parse_config(R"(
select = ["DQ1"]
[columns]
date = "d"
[profiles."nav funds"]
match = { kind = "point", series = ["X"] }
ignore = ["DQ107"]
integrity = { precision_high_decimals = 6 }
)",
                                     "t.toml", false);
  const Config again = parse_config(dorq::to_toml(config), "again.toml", false);
  CHECK(dorq::to_toml(again) == dorq::to_toml(config));
  CHECK(dorq::config_hash(again) == dorq::config_hash(config));
  CHECK(dorq::config_hash(config).size() == 16);

  Config other = config;
  other.format = dorq::OutputFormat::kJson;
  other.threads = 3;
  other.fail_on.reset();
  CHECK(dorq::config_hash(other) == dorq::config_hash(config));
  other.ignore.emplace_back("DQ104");
  CHECK(dorq::config_hash(other) != dorq::config_hash(config));
}

TEST_CASE("the starter config loads, and equals the defaults") {
  const Config starter = parse_config(dorq::starter_config(), "dorq.toml", false);
  CHECK(dorq::config_hash(starter) == dorq::config_hash(Config{}));
}

TEST_CASE("discovery: nearest dorq.toml or pyproject [tool.dorq], stopping at .git") {
  const dorq::test::TempDir dir;
  const auto nested = dir.path() / "a" / "b";
  std::filesystem::create_directories(nested);
  dorq::test::write_file(dir.path() / "a" / "pyproject.toml", "[tool.black]\n");
  dorq::test::write_file(dir.path() / "dorq.toml", "select = [\"DQ1\"]\n");
  CHECK(dorq::discover_config(nested) == dir.path() / "dorq.toml");
  dorq::test::write_file(dir.path() / "a" / "pyproject.toml", "[tool.dorq]\nselect = [\"DQ2\"]\n");
  CHECK(dorq::discover_config(nested) == dir.path() / "a" / "pyproject.toml");
  CHECK(dorq::load_config(dir.path() / "a" / "pyproject.toml").select ==
        std::vector<std::string>{"DQ2"});
}

TEST_CASE("calendar, coverage and severity settings") {
  const Config config = parse_config(R"(
[calendar]
name = "weekdays"
file = "cal.csv"
exchange = "NYSE"
[coverage]
report = "session"
outage_start = 0.001
trade_size = 100
frequency = "daily"
cohort_min_series = 5
cohort_by = ["exchange", "asset_type"]
cohort_failure_prior = 0.02
cohort_thin_day_sd = 0.5
[severity]
warn = 0.5
[profiles.funds]
match = { series = ["VFIAX"] }
coverage = { publication_lag = 2 }
)",
                                     "t.toml", false);
  CHECK(config.calendar == dorq::CalendarKind::kWeekdays);
  CHECK(config.calendar_file == "cal.csv");
  CHECK(config.calendar_exchange == "NYSE");
  CHECK(config.gap_report == dorq::GapReport::kSession);
  CHECK(config.coverage.outage_start == 0.001);
  CHECK(config.coverage.trade_size == 100.0);
  CHECK(config.coverage.frequency == dorq::Frequency::kDaily);
  CHECK(config.cohort.min_series == 5);
  CHECK(config.cohort.by == std::vector<std::string>{"exchange", "asset_type"});
  CHECK(config.cohort.failure_prior == 0.02);
  CHECK(config.cohort.thin_day_sd == 0.5);
  CHECK(config.severity.warn == 0.5);
  REQUIRE(config.profiles.size() == 1);
  dorq::CoverageSettings coverage;
  config.profiles[0].coverage.apply_to(coverage);
  CHECK(coverage.publication_lag == 2);
  // And the round trip keeps all of it.
  const Config again = parse_config(dorq::to_toml(config), "again.toml", false);
  CHECK(dorq::config_hash(again) == dorq::config_hash(config));
}

TEST_CASE("coverage mistakes") {
  const auto fails = [](const std::string& text) {
    try {
      static_cast<void>(parse_config(text, "t.toml", false));
    } catch (const ConfigError&) {
      return true;
    }
    return false;
  };
  CHECK(fails("[calendar]\nname = \"LSE\"\n"));
  CHECK(fails("[coverage]\nreport = \"day\"\n"));
  CHECK(fails("[coverage]\nfrequency = \"hourly\"\n"));
  CHECK(fails("[severity]\nwarn = 0.95\n"));  // above error
  // Cohort and report settings are global.
  CHECK(fails("[profiles.p]\ncoverage = { cohort_min_series = 4 }\n"));
  CHECK(fails("[profiles.p]\ncoverage = { report = \"session\" }\n"));
  CHECK(fails("[profiles.p]\ncoverage = { cohort_by = [\"exchange\"] }\n"));
  // DE-21: a group is a --meta column dorq knows; the prior and the sd in range.
  CHECK(fails("[coverage]\ncohort_by = [\"sector\"]\n"));
  CHECK(fails("[coverage]\ncohort_failure_prior = 0.9\n"));
  CHECK(fails("[coverage]\ncohort_failure_prior = 0\n"));
  CHECK(fails("[coverage]\ncohort_thin_day_sd = 3\n"));
}

TEST_CASE("a calendar file named in a config file is relative to it") {
  const dorq::test::TempDir dir;
  dorq::test::write_file(dir.path() / "dorq.toml", "[calendar]\nfile = \"cal.csv\"\n");
  CHECK(dorq::load_config(dir.path() / "dorq.toml").calendar_file == dir.path() / "cal.csv");
}

TEST_CASE("DE-17: [calibration.codes] and [calibration.ceiling]") {
  const Config defaults;
  CHECK(defaults.code_calibration.ceiling.at("DQ701") == 0.85);
  CHECK(defaults.code_calibration.apply("DQ701", 1.0) == 0.85);
  CHECK(defaults.code_calibration.apply("DQ701", 0.4) == 0.4);
  CHECK(defaults.code_calibration.apply("DQ201", 0.97) == 0.97);
  CHECK_FALSE(dorq::CodeCalibration::applies("DQ101"));
  CHECK_FALSE(dorq::CodeCalibration::applies("DQ912"));
  CHECK(dorq::CodeCalibration::applies("DQ501"));

  const Config config = parse_config(R"(
[calibration.ceiling]
dq501 = 0.55
DQ107 = 1
[calibration.codes]
DQ701 = [[0.5, 0.1], [1.0, 0.3]]
)",
                                     "t.toml", false);
  const dorq::CodeCalibration& c = config.code_calibration;
  CHECK(c.ceiling.at("DQ501") == 0.55);
  CHECK(c.ceiling.at("DQ107") == 1.0);
  CHECK(c.ceiling.at("DQ702") == 0.85);  // the others keep their defaults
  CHECK(c.mapped("DQ701"));
  // A map replaces the code's ceiling.
  CHECK(c.apply("DQ701", 1.0) == doctest::Approx(0.3));
  CHECK(c.apply("DQ501", 0.9) == 0.55);
  // Rendered, and read back the same; the defaults change no hash.
  const Config again = parse_config(dorq::to_toml(config), "again.toml", false);
  CHECK(again.code_calibration == config.code_calibration);
  CHECK(dorq::config_hash(config) != dorq::config_hash(Config{}));
  CHECK(dorq::config_hash(parse_config("[calibration.ceiling]\nDQ701 = 0.85\n", "t.toml", false)) ==
        dorq::config_hash(Config{}));

  const auto message = [](const std::string& text) -> std::string {
    try {
      static_cast<void>(parse_config(text, "t.toml", false));
    } catch (const ConfigError& error) {
      return error.what();
    }
    return "";
  };
  CHECK(message("[calibration.ceiling]\nDQ911 = 0.5\n").find("statements.calibration") !=
        std::string::npos);
  CHECK(message("[calibration.ceiling]\nDQ101 = 0.5\n").find("rule check") != std::string::npos);
  CHECK(message("[calibration.ceiling]\nDQ501 = 1.5\n").find("calibration.ceiling.DQ501") !=
        std::string::npos);
  CHECK(message("[calibration.codes]\nDQ501 = 0.5\n").find("calibration.codes.DQ501") !=
        std::string::npos);
}

// ---------------------------------------------------------------------------
// DE-35: the models' constants, and a profile's [statements]

TEST_CASE("DE-35: the models' constants are settings, with their defaults") {
  const Config config = parse_config(R"(
[price.model]
bounce = 0.9
class_volatility = [0.09, 0.05, 0.03, 0.02]
[price.model.split_weights]
"2:1" = 0.4
[price.model.volume]
step_prior = 0.02
[coverage.model]
least_no_trade = 0.00001
[statements.model.identities]
no_match = 0
[statements.model.filings]
annual_lag = 90
)",
                                     "t.toml", false);
  CHECK(config.price.model.price.bounce == 0.9);
  CHECK(config.price.model.price.class_volatility[0] == 0.09);
  CHECK(config.price.model.volume.step_prior == 0.02);
  CHECK(config.coverage.model.coverage.least_no_trade == 0.00001);
  CHECK(config.statements.model.identities.no_match == 0.0);
  CHECK(config.statements.model.filings.annual_lag == 90.0);
  // The rest keep their defaults.
  CHECK(config.price.model.price.clip == dorq::PriceModel{}.clip);

  const std::string shown = dorq::to_toml(config);
  CHECK(contains(shown, "[price.model.split_weights]\n\"2:1\" = 0.4\n"));
  CHECK(contains(shown, "[statements.model.identities]"));
  const Config again = parse_config(shown, "again.toml", false);
  CHECK(dorq::to_toml(again) == shown);
  CHECK(dorq::config_hash(again) == dorq::config_hash(config));
  CHECK(dorq::config_hash(config) != dorq::config_hash(Config{}));
  // Written at their defaults they change no hash.
  const Config same = parse_config(dorq::to_toml(Config{}), "same.toml", false);
  CHECK(dorq::config_hash(same) == dorq::config_hash(Config{}));
}

TEST_CASE("DE-35: a constant's mistakes are errors that name it") {
  const auto message = [](const std::string& text) -> std::string {
    try {
      (void)parse_config(text, "t.toml", false);
    } catch (const ConfigError& error) {
      return error.what();
    }
    return {};
  };
  CHECK(contains(message("[price.model]\nbonce = 1\n"), "unknown key \"price.model.bonce\""));
  CHECK(contains(message("[price.model.dividend]\nscreen = 1\n"),
                 "unknown key \"price.model.dividend\""));
  CHECK(contains(message("[price.model]\nclass_volatility = [0.1]\n"),
                 "\"price.model.class_volatility\" must be a list of 4 numbers"));
  CHECK(contains(message("[price.model]\nbounce = \"wide\"\n"), "price.model.bounce"));
  CHECK(contains(message("[price.model.volume]\nstep_prior = 1.5\n"),
                 "price.model.volume.step_prior"));
  CHECK(contains(message("[statements.model.shares]\nunit_prior = 0\n"),
                 "statements.model.shares.unit_prior"));
}

TEST_CASE("DE-35: a profile's [statements] go over the global ones") {
  const Config config = parse_config(R"(
[statements]
identities = { balance = "assets = liabilities + equity", gross = "revenue - cost = gross" }
nonnegative = ["assets"]
break_rate = 0.04
[profiles.banks]
match = { sector = "Financial Services" }
[profiles.banks.statements]
nonnegative = []
break_rate = 0.2
identities = { gross = "interest - expense = gross" }
[profiles.banks.statements.priors]
bad_value = 0.004
[profiles.banks.statements.model.identities]
persistent = 5
[profiles.banks.price.model]
bounce = 0.8
)",
                                     "t.toml", false);
  REQUIRE(config.profiles.size() == 1);
  dorq::Series series;
  series.id = "A";
  series.kind = dorq::SeriesKind::kStatements;
  dorq::SeriesMeta bank;
  bank.sector = "Financial Services";
  dorq::SeriesMeta maker;
  maker.sector = "Industrials";

  const dorq::StatementSettings plain = dorq::statements_for(config, series, &maker);
  CHECK(plain.nonnegative == std::vector<std::string>{"assets"});
  CHECK(plain.break_rate == 0.04);
  CHECK(plain.model.identities.persistent == 4.0);

  const dorq::StatementSettings banks = dorq::statements_for(config, series, &bank);
  CHECK(banks.nonnegative.empty());
  CHECK(banks.break_rate == 0.2);
  CHECK(banks.priors.bad_value == 0.004);
  CHECK(banks.priors.unit_error == plain.priors.unit_error);
  CHECK(banks.model.identities.persistent == 5.0);
  CHECK(banks.model.identities.no_match == plain.model.identities.no_match);
  // An identity of the same name is replaced, the others stay.
  REQUIRE(banks.identities.size() == 2);
  CHECK(banks.identities[0].name == "balance");
  CHECK(banks.identities[0] == plain.identities[0]);
  CHECK(banks.identities[1].to_string() == "interest - expense = gross");

  const std::string shown = dorq::to_toml(config);
  const Config again = parse_config(shown, "again.toml", false);
  CHECK(dorq::to_toml(again) == shown);
  CHECK(dorq::config_hash(again) == dorq::config_hash(config));

  CHECK_THROWS_AS(
      (void)parse_config("[profiles.a.statements.calibration]\nversion = \"x\"\n", "t.toml", false),
      ConfigError);
  CHECK_THROWS_AS((void)parse_config("[profiles.a.statements]\nbreakrate = 0.1\n", "t.toml", false),
                  ConfigError);
}

TEST_CASE("DE-35: profiles' error priors must leave a real change something") {
  // Each table's own sum is under the bound; the global one with the profile's is not.
  CHECK_THROWS_AS((void)parse_config("[statements.priors]\nbad_value = 0.5\n"
                                     "[profiles.a.statements.priors]\nunit_error = 0.49\n",
                                     "t.toml", false),
                  ConfigError);
  CHECK_NOTHROW(
      (void)parse_config("[statements.priors]\nbad_value = 0.4\n"
                         "[profiles.a.statements.priors]\nunit_error = 0.4\n",
                         "t.toml", false));
}

TEST_CASE("DE-35: doc/constants.md lists every constant, at its default") {
  std::ifstream file(std::string{DORQ_DOC_DIR} + "/constants.md", std::ios::binary);
  REQUIRE(file);
  std::string documented;
  bool toml = false;
  for (std::string line; std::getline(file, line);) {
    if (line.starts_with("```")) {
      toml = line == "```toml";
    } else if (toml) {
      documented += line + "\n";
    }
  }
  // "table.key = value" for each line of the constants' tables, comments left out.
  const auto constants = [](const std::string& text) {
    std::set<std::string> out;
    std::string table;
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
      if (line.starts_with("[")) {
        table = line;
      } else if (contains(table, "model") && !line.empty()) {
        line.resize(std::min(line.find('#'), line.size()));
        line.resize(line.find_last_not_of(' ') + 1);
        std::string entry = table;
        entry += line;
        out.insert(std::move(entry));
      }
    }
    return out;
  };
  CHECK(constants(documented) == constants(dorq::to_toml(Config{})));
  CHECK(dorq::config_hash(parse_config(documented, "constants.md", false)) ==
        dorq::config_hash(Config{}));
}

TEST_CASE("DE-32: a price class's name") {
  CHECK(dorq::price_class_name("etf", 3.0, 45.0, 1e7) == "etf/3x/20+/liquid");
  CHECK(dorq::price_class_name("etf", -2.0, 12.0, 1e7) == "etf/2x/<20/liquid");
  CHECK(dorq::price_class_name("", 1.0, 0.4, 2e4) == "unknown/1x/<1/thin");
  // Half the index is no leverage; more than twice is the last class.
  CHECK(dorq::price_class_name("etf", 0.5, 4.0, 1e7) == "etf/1x/<5/liquid");
  CHECK(dorq::price_class_name("etf", 5.0, 4.0, 1e7) == "etf/3x/<5/liquid");
  // Without volume there is nothing to call it thin by.
  CHECK(dorq::price_class_name("fund", 1.0, 25.0, std::numeric_limits<double>::quiet_NaN()) ==
        "fund/1x/20+/liquid");
  for (const char* name : {"etf/3x/20+/liquid", "unknown/1x/<1/thin", "a/b/1x/<5/thin"}) {
    CHECK(dorq::is_price_class_name(name));
  }
  for (const char* name : {"etf", "etf/4x/20+/liquid", "/1x/20+/liquid", "ETF/1x/20+/liquid",
                           "etf/1x/20+/deep", "etf/1x/<9/thin"}) {
    CHECK_FALSE(dorq::is_price_class_name(name));
  }
}

TEST_CASE("DE-32: [price.classes] is read, checked, rendered and hashed") {
  const Config config = parse_config(
      "[price.classes.\"etf/3x/20+/liquid\"]\nvolatility = 0.05\njump_prob = 0.1\n"
      "[price.classes.\"equity/1x/<1/thin\"]\njump_scale = 6\n",
      "t.toml", false);
  REQUIRE(config.price.classes.size() == 2);
  const dorq::PriceClass& leveraged = config.price.classes.at("etf/3x/20+/liquid");
  CHECK(leveraged.volatility == 0.05);
  CHECK(leveraged.jump_prob == 0.1);
  CHECK_FALSE(leveraged.jump_scale.has_value());
  CHECK(config.price.classes.at("equity/1x/<1/thin").jump_scale == 6.0);
  // config show writes them back as they are, and they are part of the hash.
  const Config again = parse_config(dorq::to_toml(config), "t.toml", false);
  CHECK(again.price.classes == config.price.classes);
  CHECK(dorq::config_hash(again) == dorq::config_hash(config));
  CHECK(dorq::config_hash(config) != dorq::config_hash(Config{}));
  CHECK_FALSE(contains(dorq::to_toml(Config{}), "classes"));

  for (const char* text : {"[price.classes.etf]\njump_prob = 0.1\n",
                           "[price.classes.\"etf/3x/20+/liquid\"]\njump_prob = 0.9\n",
                           "[price.classes.\"etf/3x/20+/liquid\"]\nvolatility = 0\n",
                           "[price.classes.\"etf/3x/20+/liquid\"]\nratio_tolerance = 0.1\n"}) {
    CAPTURE(text);
    CHECK_THROWS_AS((void)parse_config(text, "t.toml", false), ConfigError);
  }
}

TEST_CASE("DE-32: a setting over the classes' replaces them, but for its own classes") {
  const char* const base =
      "[price.classes.\"etf/3x/20+/liquid\"]\nvolatility = 0.05\njump_prob = 0.1\njump_scale = 6\n";
  const Config config = parse_config(std::string{base} +
                                         "[profiles.jumps]\nmatch = { leverage = 3 }\n"
                                         "price = { jump_prob = 0.2 }\n"
                                         "[profiles.table.price.model]\nthin_volatility = 2\n"
                                         "[profiles.own.price]\njump_scale = 9\n"
                                         "[profiles.own.price.classes.\"etf/3x/20+/liquid\"]\n"
                                         "jump_scale = 7\n",
                                     "t.toml", false);
  REQUIRE(config.profiles.size() == 3);
  const auto with = [&config](const char* name) {
    dorq::PriceSettings settings = config.price;
    for (const dorq::Profile& p : config.profiles) {
      if (p.name == name) {
        p.price.apply_to(settings);
      }
    }
    return settings.classes.at("etf/3x/20+/liquid");
  };
  CHECK(with("jumps") == dorq::PriceClass{0.05, std::nullopt, 6.0});
  CHECK(with("table") == dorq::PriceClass{std::nullopt, 0.1, 6.0});
  CHECK(with("own") == dorq::PriceClass{0.05, 0.1, 7.0});
}

TEST_CASE("DE-32: a profile matches on the leverage, sign and all") {
  const Config config = parse_config(
      "[profiles.geared]\nmatch = { leverage = [2, 3] }\n"
      "[profiles.inverse]\nmatch = { leverage = -1 }\n",
      "t.toml", false);
  dorq::Series series;
  series.id = "A";
  const auto matched = [&](std::optional<double> leverage) {
    dorq::SeriesMeta meta;
    meta.leverage = leverage;
    std::string out;
    for (const dorq::Profile& p : config.profiles) {
      CHECK(p.matches_on_meta());
      CHECK_FALSE(p.matches(series, nullptr));
      out += p.matches(series, &meta) ? p.name : "";
    }
    return out;
  };
  CHECK(matched(3.0) == "geared");
  CHECK(matched(-1.0) == "inverse");
  CHECK(matched(1.0).empty());
  CHECK(matched(std::nullopt).empty());  // unset is not 1
  const Config again = parse_config(dorq::to_toml(config), "t.toml", false);
  CHECK(again.profiles.at(0).match_leverage == std::vector<double>{2.0, 3.0});
  CHECK_THROWS_AS(
      (void)parse_config("[profiles.a]\nmatch = { leverage = \"3x\" }\n", "t.toml", false),
      ConfigError);
}

TEST_CASE("DE-32: a profile's keys go over an included file's profile of the same name") {
  const dorq::test::TempDir dir;
  dorq::test::write_file(dir.path() / "fit.toml",
                         "[profiles.etfs.match]\nasset_type = [\"etf\"]\nnav_priced = false\n"
                         "[profiles.etfs.priors]\nbad_print = 0.001\nbad_close = 0.002\n"
                         "[profiles.funds.match]\nasset_type = [\"fund\"]\n");
  dorq::test::write_file(dir.path() / "dorq.toml",
                         "include = \"fit.toml\"\n[profiles.new.match]\nleverage = 3\n"
                         "[profiles.etfs]\nignore = [\"DQ206\"]\n"
                         "match = { exchange = \"ARCX\" }\npriors = { bad_close = 0.003 }\n");
  const Config config = dorq::load_config(dir.path() / "dorq.toml");
  REQUIRE(config.profiles.size() == 3);
  const dorq::Profile& etfs = config.profiles[0];  // in the place it was first named
  CHECK(etfs.name == "etfs");
  CHECK(etfs.price.bad_print == 0.001);
  CHECK(etfs.price.bad_close == 0.003);
  CHECK(etfs.ignore == std::vector<std::string>{"DQ206"});
  // A match table replaces the included one whole.
  CHECK(etfs.match_asset_type.empty());
  CHECK_FALSE(etfs.match_nav_priced.has_value());
  CHECK(etfs.match_exchange.size() == 1);
  CHECK(config.profiles[1].match_asset_type == std::vector<std::string>{"fund"});
  CHECK(config.profiles[2].name == "new");
}
