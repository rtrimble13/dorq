#include "config/config.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <toml++/toml.hpp>

#include "context/context.hpp"
#include "core/text.hpp"
#include "dorq/number.hpp"

namespace dorq {
namespace {

// The parts of a price class's name (DE-32), after the asset type.
constexpr std::array<std::string_view, 3> kLeverageClasses = {"1x", "2x", "3x"};
constexpr std::array<std::string_view, 4> kPriceLevels = {"<1", "<5", "<20", "20+"};
constexpr std::array<std::string_view, 2> kVolumeClasses = {"thin", "liquid"};

namespace fs = std::filesystem;

[[noreturn]] void fail(const std::string& where, const toml::node& node, const std::string& what) {
  const auto& begin = node.source().begin;
  std::string message = where;
  if (begin.line > 0) {
    message += ":" + std::to_string(begin.line);
  }
  throw ConfigError(message + ": " + what);
}

std::string key_path(const std::string& prefix, std::string_view key) {
  return prefix.empty() ? std::string{key} : prefix + "." + std::string{key};
}

std::vector<std::string> read_string_list(const toml::node& node, const std::string& where,
                                          const std::string& key) {
  std::vector<std::string> out;
  if (const auto* text = node.as_string()) {  // "DQ1,DQ2" is allowed too
    std::string_view rest = text->get();
    while (!rest.empty()) {
      const auto comma = rest.find(',');
      const std::string_view item = trim(rest.substr(0, comma));
      if (!item.empty()) {
        out.emplace_back(item);
      }
      rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
    }
    return out;
  }
  const auto* array = node.as_array();
  if (array == nullptr) {
    fail(where, node, "\"" + key + "\" must be a list of strings");
  }
  for (const auto& item : *array) {
    const auto* text = item.as_string();
    if (text == nullptr) {
      fail(where, item, "\"" + key + "\" must be a list of strings");
    }
    out.emplace_back(text->get());
  }
  return out;
}

std::string read_string(const toml::node& node, const std::string& where, const std::string& key) {
  const auto* text = node.as_string();
  if (text == nullptr) {
    fail(where, node, "\"" + key + "\" must be a string");
  }
  return text->get();
}

bool read_bool(const toml::node& node, const std::string& where, const std::string& key) {
  const auto* value = node.as_boolean();
  if (value == nullptr) {
    fail(where, node, "\"" + key + "\" must be true or false");
  }
  return value->get();
}

int read_int(const toml::node& node, const std::string& where, const std::string& key, int min,
             int max) {
  const auto* value = node.as_integer();
  if (value == nullptr || value->get() < min || value->get() > max) {
    fail(where, node,
         "\"" + key + "\" must be a whole number from " + std::to_string(min) + " to " +
             std::to_string(max));
  }
  return static_cast<int>(value->get());
}

double read_double(const toml::node& node, const std::string& where, const std::string& key,
                   double min, double max) {
  std::optional<double> value;
  if (const auto* f = node.as_floating_point()) {
    value = f->get();
  } else if (const auto* i = node.as_integer()) {
    value = static_cast<double>(i->get());
  }
  if (!value || *value < min || *value > max) {
    fail(where, node,
         "\"" + key + "\" must be a number from " + format_number(min) + " to " +
             format_number(max));
  }
  return *value;
}

const toml::table& read_table(const toml::node& node, const std::string& where,
                              const std::string& key) {
  const auto* table = node.as_table();
  if (table == nullptr) {
    fail(where, node, "\"" + key + "\" must be a table");
  }
  return *table;
}

Bounds read_bounds(const toml::node& node, const std::string& where, const std::string& key) {
  const auto* array = node.as_array();
  const auto number = [](const toml::node* item) -> std::optional<double> {
    if (item == nullptr) {
      return std::nullopt;
    }
    if (const auto* f = item->as_floating_point()) {
      return f->get();
    }
    if (const auto* i = item->as_integer()) {
      return static_cast<double>(i->get());
    }
    return std::nullopt;
  };
  if (array == nullptr || array->size() != 2) {
    fail(where, node, "\"" + key + "\" must be [low, high]");
  }
  const auto low = number(array->get(0));
  const auto high = number(array->get(1));
  if (!low || !high || !std::isfinite(*low) || !std::isfinite(*high) || *low >= *high) {
    fail(where, node, "\"" + key + "\" must be [low, high] with low < high");
  }
  return {*low, *high};
}

// [calibration] p_error_map: [[raw, calibrated], ...], each in [0, 1], both
// non-decreasing.
std::vector<std::pair<double, double>> read_p_error_map(const toml::node& node,
                                                        const std::string& where,
                                                        const std::string& key) {
  const auto* array = node.as_array();
  const auto number = [](const toml::node* item) -> std::optional<double> {
    if (item == nullptr) {
      return std::nullopt;
    }
    if (const auto* f = item->as_floating_point()) {
      return f->get();
    }
    if (const auto* i = item->as_integer()) {
      return static_cast<double>(i->get());
    }
    return std::nullopt;
  };
  if (array == nullptr) {
    fail(where, node, "\"" + key + "\" must be a list of [raw, calibrated] pairs");
  }
  std::vector<std::pair<double, double>> knots;
  for (const toml::node& item : *array) {
    const auto* pair = item.as_array();
    const auto x = pair != nullptr && pair->size() == 2 ? number(pair->get(0)) : std::nullopt;
    const auto y = pair != nullptr && pair->size() == 2 ? number(pair->get(1)) : std::nullopt;
    if (!x || !y || *x < 0.0 || *x > 1.0 || *y < 0.0 || *y > 1.0) {
      fail(where, item, "\"" + key + "\" must be a list of [raw, calibrated] pairs in [0, 1]");
    }
    if (!knots.empty() && (*x <= knots.back().first || *y < knots.back().second)) {
      fail(where, item, "\"" + key + "\" must rise: raw strictly, calibrated never falling");
    }
    knots.emplace_back(*x, *y);
  }
  return knots;
}

// A [*.model] table (DE-35): the constants of `Models`, its groups' tables within it.
template <class Models>
ConstantsPatch read_constants(const toml::table& table, const std::string& where,
                              const std::string& prefix) {
  struct Known {
    std::size_t count = 0;
    ConstantSpan span;
  };
  std::map<std::string, Known, std::less<>> known;
  std::set<std::string, std::less<>> tables;
  const Models defaults;
  each_constant(defaults, [&](std::string_view group, std::string_view key,
                              std::span<const double> values, ConstantSpan span) {
    known[constant_name(group, key)] = {values.size(), span};
    tables.emplace(group);
  });
  ConstantsPatch patch;
  const auto read = [&](const toml::table& from, const std::string& group) {
    const std::string at = group.empty() ? prefix : prefix + "." + group;
    for (const auto& [key_node, node] : from) {
      const std::string path = key_path(at, key_node.str());
      if (group.empty() && !key_node.str().empty() && tables.contains(key_node.str())) {
        continue;  // a group's table, read below
      }
      const std::string name = constant_name(group, key_node.str());
      const auto it = known.find(name);
      if (it == known.end()) {
        fail(where, node, "unknown key \"" + path + "\"");
      }
      const auto& [count, span] = it->second;
      std::vector<double> values;
      if (count == 1) {
        values.push_back(read_double(node, where, path, span.low, span.high));
      } else {
        const auto* array = node.as_array();
        if (array == nullptr || array->size() != count) {
          fail(where, node,
               "\"" + path + "\" must be a list of " + std::to_string(count) + " numbers");
        }
        for (const toml::node& item : *array) {
          values.push_back(read_double(item, where, path, span.low, span.high));
        }
      }
      patch[name] = std::move(values);
    }
  };
  read(table, "");
  for (const auto& [key_node, node] : table) {
    const std::string group{key_node.str()};
    if (!group.empty() && tables.contains(group)) {
      read(read_table(node, where, key_path(prefix, group)), group);
    }
  }
  return patch;
}

// The constants one table sets, over those an included file's set.
void merge_constants(ConstantsPatch& patch, const ConstantsPatch& over) {
  for (const auto& [name, values] : over) {
    patch[name] = values;
  }
}

IntegrityPatch read_integrity(const toml::table& table, const std::string& where,
                              const std::string& prefix, IntegrityPatch patch) {
  for (const auto& [key_node, node] : table) {
    const std::string_view key = key_node.str();
    const std::string path = key_path(prefix, key);
    if (key == "positive_point_series") {
      patch.positive_point_series = read_bool(node, where, path);
    } else if (key == "precision_high_decimals") {
      patch.precision_high_decimals = read_int(node, where, path, 1, 20);
    } else if (key == "precision_high_sig_figs") {
      patch.precision_high_sig_figs = read_int(node, where, path, 1, 20);
    } else if (key == "precision_min_segment") {
      patch.precision_min_segment = read_int(node, where, path, 2, 1000000);
    } else if (key == "precision_min_contrast") {
      patch.precision_min_contrast = read_double(node, where, path, 0.0, 1.0);
    } else if (key == "flat_bar_steps") {
      patch.flat_bar_steps = read_double(node, where, path, 0.0, 1e6);
    } else if (key == "pinned_step_share") {
      patch.pinned_step_share = read_double(node, where, path, 0.0, 1.0);
    } else if (key == "flat_bar_min_median_volume") {
      patch.flat_bar_min_median_volume = read_double(node, where, path, 0.0, 1e15);
    } else if (key == "flat_bar_min_median_dollar_volume") {
      patch.flat_bar_min_median_dollar_volume = read_double(node, where, path, 0.0, 1e18);
    } else if (key == "flat_bar_volume_multiple") {
      patch.flat_bar_volume_multiple = read_double(node, where, path, 1.0, 1e6);
    } else if (key == "bounds") {
      patch.bounds = read_bounds(node, where, path);
    } else {
      fail(where, node, "unknown key \"" + path + "\"");
    }
  }
  return patch;
}

// Reads [coverage] keys. The run-report and cohort keys are global; a profile
// passing `global` = nullptr may not set them.
CoveragePatch read_coverage(const toml::table& table, const std::string& where,
                            const std::string& prefix, Config* global, CoveragePatch patch) {
  for (const auto& [key_node, node] : table) {
    const std::string_view key = key_node.str();
    const std::string path = key_path(prefix, key);
    if (key == "frequency") {
      const auto frequency = parse_frequency(read_string(node, where, path));
      if (!frequency) {
        fail(where, node,
             "\"" + path +
                 "\" must be auto, daily, weekly, monthly, quarterly, annual or irregular");
      }
      patch.frequency = frequency;
    } else if (key == "block_sessions") {
      patch.block_sessions = read_int(node, where, path, 10, 10000);
    } else if (key == "outage_start") {
      patch.outage_start = read_double(node, where, path, 1e-12, 0.5);
    } else if (key == "outage_end") {
      patch.outage_end = read_double(node, where, path, 1e-6, 1.0);
    } else if (key == "prior_density") {
      patch.prior_density = read_double(node, where, path, 0.0, 1.0);
    } else if (key == "prior_strength") {
      patch.prior_strength = read_double(node, where, path, 0.0, 1e6);
    } else if (key == "trade_size") {
      patch.trade_size = read_double(node, where, path, 1e-9, 1e12);
    } else if (key == "sparse_density") {
      patch.sparse_density = read_double(node, where, path, 0.0, 1.0);
    } else if (key == "publication_lag") {
      patch.publication_lag = read_int(node, where, path, 0, 100);
    } else if (key == "model") {
      merge_constants(patch.model,
                      read_constants<CoverageModels>(read_table(node, where, path), where, path));
    } else if (global != nullptr && key == "cohort_model") {
      apply_constants(read_constants<CohortModels>(read_table(node, where, path), where, path),
                      global->cohort.model);
    } else if (global != nullptr && key == "report") {
      const std::string report = read_string(node, where, path);
      if (report == "run") {
        global->gap_report = GapReport::kRun;
      } else if (report == "session") {
        global->gap_report = GapReport::kSession;
      } else {
        fail(where, node, "\"" + path + R"(" must be "run" or "session")");
      }
    } else if (global != nullptr && key == "cohort_min_series") {
      global->cohort.min_series = read_int(node, where, path, 2, 1000000);
    } else if (global != nullptr && key == "cohort_max_tail") {
      global->cohort.max_tail = read_double(node, where, path, 0.0, 1.0);
    } else if (global != nullptr && key == "confident_density") {
      global->cohort.confident_density = read_double(node, where, path, 0.0, 1.0);
    } else if (global != nullptr && key == "cohort_move_max_tail") {
      global->cohort.move_max_tail = read_double(node, where, path, 0.0, 1.0);
    } else if (global != nullptr && key == "cohort_by") {
      global->cohort.by.clear();
      for (const std::string& field : read_string_list(node, where, path)) {
        if (field != "exchange" && field != "asset_type" && field != "peer_group") {
          fail(where, node,
               "\"" + path + "\" names --meta fields: exchange, asset_type or peer_group");
        }
        global->cohort.by.push_back(field);
      }
    } else if (global != nullptr && key == "cohort_failure_prior") {
      global->cohort.failure_prior = read_double(node, where, path, 1e-12, 0.5);
    } else if (global != nullptr && key == "cohort_thin_day_sd") {
      global->cohort.thin_day_sd = read_double(node, where, path, 0.0, 2.0);
    } else {
      fail(where, node, "unknown key \"" + path + "\"");
    }
  }
  return patch;
}

// Reads [price.classes] (DE-32): by class, over an included file's.
void read_price_classes(const toml::table& table, const std::string& where,
                        const std::string& prefix, PriceClasses& classes) {
  for (const auto& [name_node, class_node] : table) {
    const std::string name{name_node.str()};
    const std::string path = key_path(prefix, name);
    if (!is_price_class_name(name)) {
      fail(where, class_node,
           "\"" + path +
               "\" is not a class: ASSET_TYPE/LEVERAGE/PRICE/VOLUME, as etf/3x/20+/liquid "
               "(doc/configuration.md)");
    }
    PriceClass& cls = classes[name];
    for (const auto& [key_node, node] : read_table(class_node, where, path)) {
      const std::string key_name = key_path(path, key_node.str());
      if (key_node.str() == "volatility") {
        cls.volatility = read_double(node, where, key_name, 1e-6, 10.0);
      } else if (key_node.str() == "jump_prob") {
        cls.jump_prob = read_double(node, where, key_name, 1e-6, 0.5);
      } else if (key_node.str() == "jump_scale") {
        cls.jump_scale = read_double(node, where, key_name, 1.0, 1000.0);
      } else {
        fail(where, node, "unknown key \"" + key_name + "\"");
      }
    }
  }
}

// Reads [price] keys.
void read_price(const toml::table& table, const std::string& where, const std::string& prefix,
                PricePatch& patch) {
  for (const auto& [key_node, node] : table) {
    const std::string_view key = key_node.str();
    const std::string path = key_path(prefix, key);
    if (key == "candidate_tail_prob") {
      patch.candidate_tail_prob = read_double(node, where, path, 0.0, 1.0);
    } else if (key == "floor_move") {
      patch.floor_move = read_double(node, where, path, 0.01, 1e6);
    } else if (key == "revert_max_bars") {
      patch.revert_max_bars = read_int(node, where, path, 1, 20);
    } else if (key == "volume_window") {
      patch.volume_window = read_int(node, where, path, 5, 1000);
    } else if (key == "violent_range") {
      patch.violent_range = read_double(node, where, path, 1.0, 1e6);
    } else if (key == "ratio_tolerance") {
      patch.ratio_tolerance = read_double(node, where, path, 1e-4, 1.0);
    } else if (key == "split_ratios") {
      std::vector<SplitRatio> ratios;
      for (const std::string& text : read_string_list(node, where, path)) {
        const auto ratio = parse_split_ratio(text);
        if (!ratio) {
          std::string what = "\"" + path;
          what += R"(" entries must be ratios like "2:1" or "1:10", not ")";
          what += text + "\"";
          fail(where, node, what);
        }
        ratios.push_back(*ratio);
      }
      patch.split_ratios = std::move(ratios);
    } else if (key == "provisional_bars") {
      patch.provisional_bars = read_int(node, where, path, 0, 100);
    } else if (key == "block_decay") {
      patch.block_decay = read_double(node, where, path, 0.01, 0.99);
    } else if (key == "provisional_severity") {
      const auto severity = parse_severity(read_string(node, where, path));
      if (!severity || *severity == Severity::kError) {
        fail(where, node, "\"" + path + R"(" must be "info" or "warn")");
      }
      patch.provisional_severity = severity;
    } else if (key == "segment_gap") {
      patch.segment_gap = read_int(node, where, path, 2, 100000);
    } else if (key == "volatility_discount") {
      patch.volatility_discount = read_double(node, where, path, 0.5, 0.9999);
    } else if (key == "tail_dof") {
      patch.tail_dof = read_double(node, where, path, 2.5, 1000.0);
    } else if (key == "jump_prob") {
      patch.jump_prob = read_double(node, where, path, 1e-6, 0.5);
    } else if (key == "jump_scale") {
      patch.jump_scale = read_double(node, where, path, 1.0, 100.0);
    } else if (key == "min_price") {
      patch.min_price = read_double(node, where, path, 0.0, 1e12);
    } else if (key == "max_price") {
      patch.max_price = read_double(node, where, path, 0.0, 1e15);
    } else if (key == "transform") {
      const auto transform = parse_transform(read_string(node, where, path));
      if (!transform) {
        fail(where, node, "\"" + path + R"(" must be "auto", "log" or "diff")");
      }
      patch.transform = transform;
    } else if (key == "dividend_tolerance") {
      patch.dividend_tolerance = read_double(node, where, path, 0.0, 1.0);
    } else if (key == "dividend_amount_tolerance") {
      patch.dividend_amount_tolerance = read_double(node, where, path, 0.0, 1.0);
    } else if (key == "quote_steps") {
      patch.quote_steps = read_double(node, where, path, 0.01, 1000.0);
    } else if (key == "quote_strength") {
      patch.quote_strength = read_double(node, where, path, 0.0, 1e9);
    } else if (key == "quote_follow") {
      patch.quote_follow = read_double(node, where, path, 0.0, 1.0);
    } else if (key == "seam_tail_prob") {
      patch.seam_tail_prob = read_double(node, where, path, 0.0, 1.0);
    } else if (key == "source_seam_bf") {
      patch.source_seam_bf = read_double(node, where, path, 1e-6, 1e6);
    } else if (key == "source_era_bf") {
      patch.source_era_bf = read_double(node, where, path, 1e-6, 1e6);
    } else if (key == "model") {
      merge_constants(patch.model,
                      read_constants<PriceModels>(read_table(node, where, path), where, path));
    } else if (key == "classes") {
      read_price_classes(read_table(node, where, path), where, path, patch.classes);
    } else {
      fail(where, node, "unknown key \"" + path + "\"");
    }
  }
}

// Reads [priors] keys: each hypothesis's prior weight.
void read_priors(const toml::table& table, const std::string& where, const std::string& prefix,
                 PricePatch& patch) {
  for (const auto& [key_node, node] : table) {
    const std::string_view key = key_node.str();
    const std::string path = key_path(prefix, key);
    const double value = read_double(node, where, path, 0.0, 1e6);
    if (key == "market_move") {
      patch.market_move = value;
    } else if (key == "bad_print") {
      patch.bad_print = value;
    } else if (key == "bad_close") {
      patch.bad_close = value;
    } else if (key == "unreported_split") {
      patch.unreported_split = value;
    } else if (key == "scale_error") {
      patch.scale_error = value;
    } else if (key == "tick_move") {
      patch.tick_move = value;
    } else if (key == "history_segment") {
      patch.history_segment = value;
    } else if (key == "explained_split") {
      patch.explained_split = value;
    } else if (key == "explained_dividend") {
      patch.explained_dividend = value;
    } else if (key == "pending_distribution") {
      patch.pending_distribution = value;
    } else if (key == "split_on_file_error") {
      if (value >= 1.0) {
        fail(where, node, "\"" + path + "\" is a probability: from 0 to below 1");
      }
      patch.split_on_file_error = value;
    } else if (key == "stale_run" || key == "lost_volume" || key == "indicative_quote" ||
               key == "copied_bar" || key == "dividend_slip") {
      if (value > 1.0 || (key == "dividend_slip" && (value <= 0.0 || value >= 1.0))) {
        fail(where, node,
             "\"" + path + "\" is a probability: from 0 to 1" +
                 (key == "dividend_slip" ? std::string{", both excluded"} : std::string{}));
      }
      const std::array<std::pair<std::string_view, std::optional<double>*>, 5> per_bar = {{
          {"stale_run", &patch.stale_run},
          {"lost_volume", &patch.lost_volume},
          {"indicative_quote", &patch.indicative_quote},
          {"copied_bar", &patch.copied_bar},
          {"dividend_slip", &patch.dividend_slip},
      }};
      for (const auto& [name, target] : per_bar) {
        if (key == name) {
          *target = value;
        }
      }
    } else {
      fail(where, node, "unknown key \"" + path + "\"");
    }
  }
}

void read_statements(const toml::table& table, const std::string& where, const std::string& prefix,
                     StatementSettings& settings, StatementPatch* patch);

// One leverage, or a list of them.
std::vector<double> read_leverage(const toml::node& node, const std::string& where,
                                  const std::string& path) {
  const auto* array = node.as_array();
  if (array == nullptr) {
    return {read_double(node, where, path, -100.0, 100.0)};
  }
  std::vector<double> out;
  for (const toml::node& item : *array) {
    out.push_back(read_double(item, where, path, -100.0, 100.0));
  }
  return out;
}

// A match table replaces an included one whole.
void clear_match(Profile& profile) {
  profile.match_kind.reset();
  profile.match_nav_priced.reset();
  for (auto* list : {&profile.match_series, &profile.match_asset_type, &profile.match_exchange,
                     &profile.match_peer_group, &profile.match_sector}) {
    list->clear();
  }
  profile.match_leverage.clear();
}

// Reads a profile's table into `profile`: a new one, or an included file's of the same
// name, whose keys these replace.
void read_profile(Profile& profile, const toml::table& table, const std::string& where) {
  const std::string prefix = "profiles." + profile.name;
  for (const auto& [key_node, node] : table) {
    const std::string_view key = key_node.str();
    const std::string path = key_path(prefix, key);
    if (key == "match") {
      clear_match(profile);
      for (const auto& [match_key_node, match_node] : read_table(node, where, path)) {
        const std::string_view match_key = match_key_node.str();
        const std::string match_path = key_path(path, match_key);
        if (match_key == "kind") {
          const std::string kind = read_string(match_node, where, match_path);
          if (kind == "ohlcv") {
            profile.match_kind = SeriesKind::kOhlcv;
          } else if (kind == "point") {
            profile.match_kind = SeriesKind::kPoint;
          } else if (kind == "statements") {
            profile.match_kind = SeriesKind::kStatements;
          } else {
            fail(where, match_node,
                 "\"" + match_path + R"(" must be "ohlcv", "point" or "statements")");
          }
        } else if (match_key == "series") {
          profile.match_series = read_string_list(match_node, where, match_path);
        } else if (match_key == "asset_type") {
          profile.match_asset_type = read_string_list(match_node, where, match_path);
          for (std::string& type : profile.match_asset_type) {
            type = normalize_name(type);
          }
        } else if (match_key == "nav_priced") {
          profile.match_nav_priced = read_bool(match_node, where, match_path);
        } else if (match_key == "exchange") {
          profile.match_exchange = read_string_list(match_node, where, match_path);
        } else if (match_key == "peer_group") {
          profile.match_peer_group = read_string_list(match_node, where, match_path);
        } else if (match_key == "sector") {
          profile.match_sector = read_string_list(match_node, where, match_path);
          for (std::string& sector : profile.match_sector) {
            sector = normalize_name(sector);
          }
        } else if (match_key == "leverage") {
          profile.match_leverage = read_leverage(match_node, where, match_path);
        } else {
          fail(where, match_node,
               "unknown key \"" + match_path +
                   "\" (a profile matches on kind, series, asset_type, nav_priced, exchange, "
                   "peer_group, sector or leverage)");
        }
      }
    } else if (key == "select") {
      profile.select = read_string_list(node, where, path);
    } else if (key == "ignore") {
      profile.ignore = read_string_list(node, where, path);
    } else if (key == "integrity") {
      profile.integrity =
          read_integrity(read_table(node, where, path), where, path, profile.integrity);
    } else if (key == "coverage") {
      profile.coverage = read_coverage(read_table(node, where, path), where, path, nullptr,
                                       std::move(profile.coverage));
    } else if (key == "price") {
      read_price(read_table(node, where, path), where, path, profile.price);
    } else if (key == "priors") {
      read_priors(read_table(node, where, path), where, path, profile.price);
    } else if (key == "statements") {
      read_statements(read_table(node, where, path), where, path, profile.statements.values,
                      &profile.statements);
    } else {
      fail(where, node, "unknown key \"" + path + "\"");
    }
  }
}

void read_severity(const toml::table& table, const toml::node& node, const std::string& where,
                   SeverityThresholds& severity) {
  for (const auto& [sub_node, value] : table) {
    const std::string path = key_path("severity", sub_node.str());
    if (sub_node.str() == "info") {
      severity.info = read_double(value, where, path, 0.0, 1.0);
    } else if (sub_node.str() == "warn") {
      severity.warn = read_double(value, where, path, 0.0, 1.0);
    } else if (sub_node.str() == "error") {
      severity.error = read_double(value, where, path, 0.0, 1.0);
    } else {
      fail(where, value, "unknown key \"" + path + "\"");
    }
  }
  if (severity.info > severity.warn || severity.warn > severity.error) {
    fail(where, node, "[severity] needs info <= warn <= error");
  }
}

void read_calendar(const toml::table& table, const std::string& where, Config& config) {
  for (const auto& [sub_node, value] : table) {
    const std::string path = key_path("calendar", sub_node.str());
    if (sub_node.str() == "name") {
      const auto kind = parse_calendar_name(read_string(value, where, path));
      if (!kind) {
        fail(where, value, "\"" + path + R"(" must be "XNYS", "weekdays" or "24x7")");
      }
      config.calendar = *kind;
    } else if (sub_node.str() == "file") {
      config.calendar_file = read_string(value, where, path);
    } else if (sub_node.str() == "exchange") {
      config.calendar_exchange = read_string(value, where, path);
    } else {
      fail(where, value, "unknown key \"" + path + "\"");
    }
  }
}

void read_fafnir(const toml::table& table, const std::string& where, Config& config) {
  for (const auto& [sub_node, value] : table) {
    const std::string path = key_path("fafnir", sub_node.str());
    if (sub_node.str() == "table_name") {
      config.fafnir_table = read_string(value, where, path);
    } else if (sub_node.str() == "tables") {
      for (const auto& [statement_node, table_node] : read_table(value, where, path)) {
        const std::string table_path = key_path(path, statement_node.str());
        const auto statement = parse_statement(statement_node.str());
        if (!statement || to_string(*statement) != statement_node.str()) {
          fail(where, table_node,
               "unknown key \"" + table_path +
                   "\" (the statements are income, balance_sheet "
                   "and cash_flow)");
        }
        config.fafnir_statement_tables.at(static_cast<std::size_t>(*statement)) =
            read_string(table_node, where, table_path);
      }
    } else {
      fail(where, value, "unknown key \"" + path + "\"");
    }
  }
}

// [calibration] unverified: "exclude", "include" or "weight:<x>" with x in (0, 1].
void read_unverified(const toml::node& node, const std::string& where, const std::string& path,
                     CalibrationSettings& settings) {
  const std::string text = read_string(node, where, path);
  if (text == "exclude") {
    settings.unverified = CalibrationSettings::Unverified::kExclude;
    settings.unverified_weight = 1.0;
    return;
  }
  if (text == "include") {
    settings.unverified = CalibrationSettings::Unverified::kInclude;
    settings.unverified_weight = 1.0;
    return;
  }
  constexpr std::string_view kWeight = "weight:";
  if (text.starts_with(kWeight)) {
    const ParsedNumber x = parse_number(std::string_view{text}.substr(kWeight.size()));
    if (x.status == ParsedNumber::Status::kOk && x.value > 0.0 && x.value <= 1.0) {
      settings.unverified = CalibrationSettings::Unverified::kWeight;
      settings.unverified_weight = x.value;
      return;
    }
  }
  fail(where, node,
       R"(")" + path + R"(" must be "exclude", "include" or "weight:<x>" with x in (0, 1])");
}

void read_calibration(const toml::table& table, const std::string& where, Config& config) {
  for (const auto& [sub_node, value] : table) {
    const std::string path = key_path("calibration", sub_node.str());
    if (sub_node.str() == "version") {
      config.calibration_version = read_string(value, where, path);
    } else if (sub_node.str() == "p_error_map") {
      config.price.p_error_map = read_p_error_map(value, where, path);
    } else if (sub_node.str() == "unverified") {
      read_unverified(value, where, path, config.calibration);
    } else if (sub_node.str() == "min_code_observations") {
      config.calibration.min_code_observations =
          static_cast<std::size_t>(read_int(value, where, path, 2, 1000000000));
    } else if (sub_node.str() == "codes" || sub_node.str() == "ceiling") {
      // DE-17: a bars code's own map, or its ceiling without one, by code (DQ501 or
      // dq501). Each key replaces only its own code's, so an included file's other
      // codes stay.
      const bool maps = sub_node.str() == "codes";
      for (const auto& [code_node, code_value] : read_table(value, where, path)) {
        std::string code{code_node.str()};
        std::transform(code.begin(), code.end(), code.begin(),
                       [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c; });
        const std::string code_path = key_path(path, code_node.str());
        if (!CodeCalibration::applies(code)) {
          fail(where, code_value,
               "\"" + code_path +
                   "\": a code of a bars or point-series check that judges, DQ106 to DQ899 "
                   "(not a rule check, DQ101 to DQ105, DQ108 or DQ109; statement codes take "
                   "[statements.calibration])");
        }
        if (maps) {
          config.code_calibration.codes[code] = read_p_error_map(code_value, where, code_path);
        } else {
          config.code_calibration.ceiling[code] =
              read_double(code_value, where, code_path, 0.0, 1.0);
        }
      }
    } else {
      fail(where, value, "unknown key \"" + path + "\"");
    }
  }
}

std::pair<int, int> read_spacing(const toml::node& node, const std::string& where,
                                 const std::string& key) {
  const auto* array = node.as_array();
  const auto day = [](const toml::node* item) -> std::optional<int> {
    const auto* value = item != nullptr ? item->as_integer() : nullptr;
    if (value == nullptr || value->get() < 1 || value->get() > 1000) {
      return std::nullopt;
    }
    return static_cast<int>(value->get());
  };
  const auto low = array != nullptr && array->size() == 2 ? day(array->get(0)) : std::nullopt;
  const auto high = array != nullptr && array->size() == 2 ? day(array->get(1)) : std::nullopt;
  if (!low || !high || *low > *high) {
    fail(where, node, "\"" + key + "\" must be [fewest, most] days, from 1 to 1000");
  }
  return {*low, *high};
}

// [statements.priors]. The three error priors leave real_change the rest, so they
// sum to less than 1.
void read_statement_priors(const toml::table& table, const std::string& where,
                           const std::string& prefix, StatementPriors& priors,
                           StatementPatch* patch) {
  for (const auto& [key_node, node] : table) {
    const std::string_view key = key_node.str();
    const std::string path = key_path(prefix, key);
    if (patch != nullptr) {
      patch->keys.insert("priors." + std::string{key == "identity_reclassification"
                                                     ? "identity_version_error"
                                                     : key});
    }
    if (key == "bad_value" || key == "unit_error" || key == "sign_error") {
      const double p = read_double(node, where, path, 1e-6, 0.5);
      double* target = &priors.sign_error;
      if (key == "bad_value") {
        target = &priors.bad_value;
      } else if (key == "unit_error") {
        target = &priors.unit_error;
      }
      *target = p;
      if (priors.bad_value + priors.unit_error + priors.sign_error >= 0.95) {
        fail(where, node,
             "\"statements.priors\": bad_value, unit_error and sign_error must sum to "
             "less than 0.95, leaving real_change the rest");
      }
    } else if (key == "flow_scale" || key == "stock_scale") {
      (key == "flow_scale" ? priors.flow_scale : priors.stock_scale) =
          read_double(node, where, path, 1e-4, 5.0);
    } else if (key == "prior_weight") {
      priors.prior_weight = read_double(node, where, path, 0.0, 1000.0);
    } else if (key == "identity_structural" || key == "identity_version_error" ||
               key == "identity_reclassification" || key == "identity_field_error" ||
               key == "identity_unexplained") {
      // Relative weights: only their ratios matter. identity_reclassification is
      // identity_version_error's name before 0.17.0 (DE-11), as a calibrated file
      // may still have it.
      const double w = read_double(node, where, path, 1e-6, 1.0);
      if (key == "identity_structural") {
        priors.identity_structural = w;
      } else if (key == "identity_version_error" || key == "identity_reclassification") {
        priors.identity_version_error = w;
      } else if (key == "identity_field_error") {
        priors.identity_field_error = w;
      } else {
        priors.identity_unexplained = w;
      }
    } else if (key == "filing_late" || key == "filing_early" || key == "filing_amendment") {
      const double w = read_double(node, where, path, 1e-6, 0.5);
      if (key == "filing_late") {
        priors.filing_late = w;
      } else if (key == "filing_early") {
        priors.filing_early = w;
      } else {
        priors.filing_amendment = w;
      }
      if (priors.filing_late + priors.filing_early + priors.filing_amendment >= 0.95) {
        fail(where, node,
             "\"statements.priors\": filing_late, filing_early and filing_amendment must "
             "sum to less than 0.95, leaving an ordinary filing the rest");
      }
    } else if (key == "period_missing" || key == "period_annual_only" || key == "period_cadence") {
      // Relative weights, as the identity priors are.
      const double w = read_double(node, where, path, 1e-6, 0.5);
      if (key == "period_missing") {
        priors.period_missing = w;
      } else if (key == "period_annual_only") {
        priors.period_annual_only = w;
      } else {
        priors.period_cadence = w;
      }
    } else {
      fail(where, node, "unknown key \"" + path + "\"");
    }
  }
}

// [statements.calibration]: `version`, and a p_error map per sub-family (dq90 to
// dq94), as `dorq calibrate` writes them.
void read_statement_calibration(const toml::table& table, const std::string& where,
                                StatementCalibration& calibration) {
  for (const auto& [key_node, node] : table) {
    const std::string_view key = key_node.str();
    const std::string path = key_path("statements.calibration", key);
    if (key == "version") {
      calibration.version = read_string(node, where, path);
      continue;
    }
    if (key.size() == 4 && key.starts_with("dq9") && key[3] >= '0' &&
        key[3] < static_cast<char>('0' + StatementCalibration::kFamilies)) {
      calibration.maps.at(static_cast<std::size_t>(key[3] - '0')) =
          read_p_error_map(node, where, path);
      continue;
    }
    // A code's own map (DE-02): dq903, of a code that is mapped or scored.
    if (key.size() == 5 && key.starts_with("dq9")) {
      std::string code{key};
      std::transform(code.begin(), code.end(), code.begin(),
                     [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c; });
      if (StatementCalibration::takes_code_map(code)) {
        calibration.codes[code] = read_p_error_map(node, where, path);
        continue;
      }
      std::string message = R"(")";
      message += path;
      message += R"(": )";
      message += code;
      message +=
          " takes no map (a code's own map is for DQ902 to DQ904, "
          "DQ911 to DQ916, DQ919, DQ921, DQ922, DQ931, DQ932, DQ941 and DQ942)";
      fail(where, node, message);
    }
    fail(where, node,
         "unknown key \"" + path + "\" (version, dq90 to dq94, or a code's own, such as dq903)");
  }
}

// By name: a file adds identities to those it includes, or replaces them.
void read_identities(const toml::table& table, const std::string& where, const std::string& path,
                     std::vector<Identity>& identities) {
  for (const auto& [name_node, equation] : table) {
    const std::string name_path = key_path(path, name_node.str());
    Identity identity;
    identity.name = std::string{name_node.str()};
    if (const std::string error = parse_identity(read_string(equation, where, name_path), identity);
        !error.empty()) {
      std::string message = "\"" + name_path;
      message += "\": ";
      message += error;
      fail(where, equation, message);
    }
    std::erase_if(identities,
                  [&identity](const Identity& old) { return old.name == identity.name; });
    identities.push_back(std::move(identity));
  }
  std::sort(identities.begin(), identities.end(),
            [](const Identity& a, const Identity& b) { return a.name < b.name; });
}

// Reads [statements] keys into `settings`. For a profile's table, `patch` is what
// holds them: it notes the keys set, and takes no calibration, which is the input's.
void read_statements(const toml::table& table, const std::string& where, const std::string& prefix,
                     StatementSettings& settings, StatementPatch* patch) {
  for (const auto& [key_node, node] : table) {
    const std::string_view key = key_node.str();
    const std::string path = key_path(prefix, key);
    if (patch != nullptr && key != "priors" && key != "model") {
      patch->keys.emplace(key);
    }
    if (key == "identities") {
      read_identities(read_table(node, where, path), where, path, settings.identities);
    } else if (key == "nonnegative") {
      settings.nonnegative = read_string_list(node, where, path);
    } else if (key == "never_absent") {
      settings.never_absent = read_string_list(node, where, path);
    } else if (key == "null_is_zero") {
      settings.null_is_zero = read_string_list(node, where, path);
    } else if (key == "bounds") {
      settings.bounds.clear();
      for (const std::string& text : read_string_list(node, where, path)) {
        ItemBound bound;
        if (const std::string error = parse_item_bound(text, bound); !error.empty()) {
          std::string message = "\"" + path;
          message += "\": ";
          message += error;
          fail(where, node, message);
        }
        settings.bounds.push_back(std::move(bound));
      }
    } else if (key == "identity_share") {
      settings.identity_share = read_double(node, where, path, 0.0, 1.0);
    } else if (key == "tie_floor") {
      settings.tie_floor = read_double(node, where, path, 0.0, 1e15);
    } else if (key == "cash_tie_share") {
      settings.cash_tie_share = read_double(node, where, path, 0.0, 1.0);
    } else if (key == "quarter_spacing") {
      settings.quarter_spacing = read_spacing(node, where, path);
    } else if (key == "year_spacing") {
      settings.year_spacing = read_spacing(node, where, path);
    } else if (key == "coverage_floor" || key == "restricted_cash_from") {
      const std::string text = read_string(node, where, path);
      const auto date = parse_date(text);
      if (!date) {
        fail(where, node, "\"" + path + "\" must be a date (YYYY-MM-DD)");
      }
      (key == "coverage_floor" ? settings.coverage_floor : settings.restricted_cash_from) = *date;
    } else if (key == "restricted_cash_share") {
      settings.restricted_cash_share = read_double(node, where, path, 0.0, 1.0);
    } else if (key == "cash_tie") {
      settings.cash_tie = read_string_list(node, where, path);
      if (!settings.cash_tie.empty() && settings.cash_tie.size() != 2) {
        fail(where, node,
             "\"" + path +
                 "\" must name two items: the balance sheet's cash and the cash flow's "
                 "net change in it");
      }
    } else if (key == "explained_by") {
      // By identity name, as identities are: a file adds to those it includes.
      for (const auto& [name_node, items] : read_table(node, where, path)) {
        const std::string name{name_node.str()};
        std::erase_if(settings.explained_by,
                      [&name](const auto& old) { return old.first == name; });
        settings.explained_by.emplace_back(name,
                                           read_string_list(items, where, key_path(path, name)));
      }
      std::sort(settings.explained_by.begin(), settings.explained_by.end());
    } else if (key == "copy_min_items") {
      settings.copy_min_items = read_int(node, where, path, 2, 1000);
    } else if (key == "break_rate") {
      settings.break_rate = read_double(node, where, path, 1e-6, 0.99);
    } else if (key == "break_rate_strength") {
      settings.break_rate_strength = read_double(node, where, path, 0.0, 1000.0);
    } else if (key == "break_rates") {
      // By identity or tie name: a file adds to those it includes.
      for (const auto& [name_node, rate] : read_table(node, where, path)) {
        const std::string name{name_node.str()};
        std::erase_if(settings.break_rates, [&name](const auto& old) { return old.first == name; });
        settings.break_rates.emplace_back(
            name, read_double(rate, where, key_path(path, name), 1e-6, 0.99));
      }
      std::sort(settings.break_rates.begin(), settings.break_rates.end());
    } else if (key == "unexplained_is_error") {
      settings.unexplained_is_error = read_bool(node, where, path);
    } else if (key == "chronic_share") {
      settings.chronic_share = read_double(node, where, path, 0.0, 1.0);
    } else if (key == "chronic_min_periods") {
      settings.chronic_min_periods = read_int(node, where, path, 2, 1000);
    } else if (key == "chronic_warn_share") {
      settings.chronic_warn_share = read_double(node, where, path, 0.0, 1e6);
    } else if (key == "priors") {
      read_statement_priors(read_table(node, where, path), where, path, settings.priors, patch);
    } else if (key == "model") {
      const ConstantsPatch model =
          read_constants<StatementModels>(read_table(node, where, path), where, path);
      apply_constants(model, settings.model);
      if (patch != nullptr) {
        merge_constants(patch->model, model);
      }
    } else if (key == "calibration" && patch == nullptr) {
      read_statement_calibration(read_table(node, where, path), where, settings.calibration);
    } else {
      fail(where, node, "unknown key \"" + path + "\"");
    }
  }
}

void read_root(const toml::table& root, const std::string& where, Config& config) {
  for (const auto& [key_node, node] : root) {
    const std::string key{key_node.str()};
    if (key == "select") {
      config.select = read_string_list(node, where, key);
    } else if (key == "extend_select") {
      config.extend_select = read_string_list(node, where, key);
    } else if (key == "ignore") {
      config.ignore = read_string_list(node, where, key);
    } else if (key == "min_severity") {
      const auto severity = parse_severity(read_string(node, where, key));
      if (!severity) {
        fail(where, node, R"("min_severity" must be "info", "warn" or "error")");
      }
      config.min_severity = *severity;
    } else if (key == "fail_on") {
      const std::string text = read_string(node, where, key);
      if (text == "never") {
        config.fail_on.reset();
      } else if (const auto severity = parse_severity(text)) {
        config.fail_on = severity;
      } else {
        fail(where, node, R"("fail_on" must be "info", "warn", "error" or "never")");
      }
    } else if (key == "format") {
      const auto format = parse_output_format(read_string(node, where, key));
      if (!format) {
        fail(where, node, "\"format\" must be text, json, jsonl, csv or fafnir");
      }
      config.format = *format;
    } else if (key == "threads") {
      config.threads = read_int(node, where, key, 0, 1024);
    } else if (key == "kind") {
      if (const auto kind = parse_kind_option(read_string(node, where, key))) {
        config.kind = *kind;
      } else {
        fail(where, node, R"("kind" must be "auto", "ohlcv", "point" or "statements")");
      }
    } else if (key == "input_format") {
      const auto format = parse_input_format(read_string(node, where, key));
      if (!format) {
        fail(where, node, "\"input_format\" must be auto, csv, tsv, jsonl or json");
      }
      config.input_format = *format;
    } else if (key == "columns") {
      for (const auto& [field_node, column_node] : read_table(node, where, key)) {
        const std::string path = key_path(key, field_node.str());
        const auto field = parse_field_name(field_node.str());
        if (!field) {
          fail(where, column_node,
               "unknown field \"" + path + "\" (" + std::string{kFieldNames} + ")");
        }
        config.columns.emplace_back(*field, read_string(column_node, where, path));
      }
    } else if (key == "integrity") {
      read_integrity(read_table(node, where, key), where, key, {}).apply_to(config.integrity);
    } else if (key == "coverage") {
      read_coverage(read_table(node, where, key), where, key, &config, {})
          .apply_to(config.coverage);
    } else if (key == "price") {
      PricePatch patch;
      read_price(read_table(node, where, key), where, key, patch);
      patch.apply_to(config.price);
    } else if (key == "priors") {
      PricePatch patch;
      read_priors(read_table(node, where, key), where, key, patch);
      patch.apply_to(config.price);
    } else if (key == "severity") {
      read_severity(read_table(node, where, key), node, where, config.severity);
    } else if (key == "calendar") {
      read_calendar(read_table(node, where, key), where, config);
    } else if (key == "fafnir") {
      read_fafnir(read_table(node, where, key), where, config);
    } else if (key == "calibration") {
      read_calibration(read_table(node, where, key), where, config);
    } else if (key == "statements") {
      read_statements(read_table(node, where, key), where, key, config.statements, nullptr);
    } else if (key == "include") {
      // Read by load_config before the rest of the file.
    } else if (key == "profiles") {
      for (const auto& [name_node, profile_node] : read_table(node, where, key)) {
        const std::string name{name_node.str()};
        // By name: a file's profile sets its keys over an included file's of that name
        // (DE-32), as the fitted priors `dorq calibrate` writes for one.
        auto it = std::find_if(config.profiles.begin(), config.profiles.end(),
                               [&name](const Profile& p) { return p.name == name; });
        if (it == config.profiles.end()) {
          it = config.profiles.emplace(config.profiles.end());
          it->name = name;
        }
        read_profile(*it, read_table(profile_node, where, key_path(key, name)), where);
      }
      std::sort(config.profiles.begin(), config.profiles.end(),
                [](const Profile& a, const Profile& b) { return a.name < b.name; });
    } else {
      fail(where, node, "unknown key \"" + key + "\"");
    }
  }
}

toml::table parse_toml(std::string_view text, const std::string& name) {
  try {
    return toml::parse(text, name);
  } catch (const toml::parse_error& error) {
    throw ConfigError(name + ":" + std::to_string(error.source().begin.line) + ": " +
                      std::string{error.description()});
  }
}

std::string read_file(const fs::path& path) {
  std::ifstream const in(path, std::ios::binary);
  if (!in) {
    throw ConfigError(path.string() + ": cannot read the file");
  }
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

bool pyproject_has_dorq(const fs::path& path) {
  const toml::table doc = parse_toml(read_file(path), path.string());
  return doc["tool"]["dorq"].as_table() != nullptr;
}

// TOML basic strings take the same escapes JSON strings do.
void append_toml_string(std::string& out, std::string_view text) { append_json_string(out, text); }

void append_toml_list(std::string& out, const std::vector<std::string>& items) {
  out += '[';
  for (std::size_t i = 0; i < items.size(); ++i) {
    if (i > 0) {
      out += ", ";
    }
    append_toml_string(out, items[i]);
  }
  out += ']';
}

std::string_view kind_name(KindOption kind) {
  switch (kind) {
    case KindOption::kAuto:
      return "auto";
    case KindOption::kOhlcv:
      return "ohlcv";
    case KindOption::kPoint:
      return "point";
    case KindOption::kStatements:
      return "statements";
  }
  return "auto";
}

std::string toml_key(std::string_view name) {
  const bool bare = !name.empty() && std::all_of(name.begin(), name.end(), [](char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
           ch == '_' || ch == '-';
  });
  if (bare) {
    return std::string{name};
  }
  std::string out;
  append_toml_string(out, name);
  return out;
}

// The constants of `models` that `patch` names, as TOML tables under `section`.
template <class Models>
void append_constants(std::string& out, std::string_view section, const ConstantsPatch& patch) {
  std::string_view open;
  bool any = false;
  const Models order;
  each_constant(order, [&](std::string_view table, std::string_view key, std::span<const double>,
                           ConstantSpan) {
    const auto it = patch.find(constant_name(table, key));
    if (it == patch.end()) {
      return;
    }
    if (!any || open != table) {
      out += "\n[";
      out += section;
      if (!table.empty()) {
        out += '.';
        out += table;
      }
      out += "]\n";
      open = table;
      any = true;
    }
    out += toml_key(key) + " = ";
    const std::vector<double>& values = it->second;
    if (values.size() == 1) {
      out += format_number(values.front());
    } else {
      for (std::size_t i = 0; i < values.size(); ++i) {
        out += (i == 0 ? "[" : ", ") + format_number(values[i]);
      }
      out += ']';
    }
    out += '\n';
  });
}

void append_integrity_patch(std::string& out, const IntegrityPatch& patch) {
  if (patch.positive_point_series) {
    out += "positive_point_series = ";
    out += *patch.positive_point_series ? "true\n" : "false\n";
  }
  if (patch.precision_high_decimals) {
    out += "precision_high_decimals = " + std::to_string(*patch.precision_high_decimals) + "\n";
  }
  if (patch.precision_high_sig_figs) {
    out += "precision_high_sig_figs = " + std::to_string(*patch.precision_high_sig_figs) + "\n";
  }
  if (patch.precision_min_segment) {
    out += "precision_min_segment = " + std::to_string(*patch.precision_min_segment) + "\n";
  }
  if (patch.precision_min_contrast) {
    out += "precision_min_contrast = " + format_number(*patch.precision_min_contrast) + "\n";
  }
  if (patch.flat_bar_steps) {
    out += "flat_bar_steps = " + format_number(*patch.flat_bar_steps) + "\n";
  }
  if (patch.pinned_step_share) {
    out += "pinned_step_share = " + format_number(*patch.pinned_step_share) + "\n";
  }
  if (patch.flat_bar_min_median_volume) {
    out +=
        "flat_bar_min_median_volume = " + format_number(*patch.flat_bar_min_median_volume) + "\n";
  }
  if (patch.flat_bar_min_median_dollar_volume) {
    out += "flat_bar_min_median_dollar_volume = " +
           format_number(*patch.flat_bar_min_median_dollar_volume) + "\n";
  }
  if (patch.flat_bar_volume_multiple) {
    out += "flat_bar_volume_multiple = " + format_number(*patch.flat_bar_volume_multiple) + "\n";
  }
  if (patch.bounds) {
    out += "bounds = [" + format_number(patch.bounds->low) + ", " +
           format_number(patch.bounds->high) + "]\n";
  }
}

IntegrityPatch full_patch(const IntegritySettings& settings) {
  IntegrityPatch full;
  full.positive_point_series = settings.positive_point_series;
  full.precision_high_decimals = settings.precision_high_decimals;
  full.precision_high_sig_figs = settings.precision_high_sig_figs;
  full.precision_min_segment = settings.precision_min_segment;
  full.precision_min_contrast = settings.precision_min_contrast;
  full.flat_bar_steps = settings.flat_bar_steps;
  full.pinned_step_share = settings.pinned_step_share;
  full.flat_bar_min_median_volume = settings.flat_bar_min_median_volume;
  full.flat_bar_min_median_dollar_volume = settings.flat_bar_min_median_dollar_volume;
  full.flat_bar_volume_multiple = settings.flat_bar_volume_multiple;
  full.bounds = settings.bounds;
  return full;
}

CoveragePatch full_patch(const CoverageSettings& settings) {
  CoveragePatch full;
  full.frequency = settings.frequency;
  full.block_sessions = settings.block_sessions;
  full.outage_start = settings.outage_start;
  full.outage_end = settings.outage_end;
  full.prior_density = settings.prior_density;
  full.prior_strength = settings.prior_strength;
  full.trade_size = settings.trade_size;
  full.sparse_density = settings.sparse_density;
  full.publication_lag = settings.publication_lag;
  return full;
}

void append_coverage_patch(std::string& out, const CoveragePatch& patch) {
  const auto number = [&out](const char* key, const std::optional<double>& value) {
    if (value) {
      out += key;
      out += " = ";
      out += format_number(*value);
      out += '\n';
    }
  };
  if (patch.frequency) {
    out += "frequency = \"";
    out += to_string(*patch.frequency);
    out += "\"\n";
  }
  if (patch.block_sessions) {
    out += "block_sessions = " + std::to_string(*patch.block_sessions) + "\n";
  }
  number("outage_start", patch.outage_start);
  number("outage_end", patch.outage_end);
  number("prior_density", patch.prior_density);
  number("prior_strength", patch.prior_strength);
  number("trade_size", patch.trade_size);
  number("sparse_density", patch.sparse_density);
  if (patch.publication_lag) {
    out += "publication_lag = " + std::to_string(*patch.publication_lag) + "\n";
  }
}

PricePatch full_patch(const PriceSettings& settings) {
  PricePatch full;
  full.candidate_tail_prob = settings.candidate_tail_prob;
  full.floor_move = settings.floor_move;
  full.revert_max_bars = settings.revert_max_bars;
  full.volume_window = settings.volume_window;
  full.violent_range = settings.violent_range;
  full.ratio_tolerance = settings.ratio_tolerance;
  full.split_ratios = settings.split_ratios;
  full.provisional_bars = settings.provisional_bars;
  full.block_decay = settings.block_decay;
  full.provisional_severity = settings.provisional_severity;
  full.segment_gap = settings.segment_gap;
  full.volatility_discount = settings.volatility_discount;
  full.tail_dof = settings.tail_dof;
  full.jump_prob = settings.jump_prob;
  full.jump_scale = settings.jump_scale;
  full.min_price = settings.min_price;
  full.max_price = settings.max_price;
  full.transform = settings.transform;
  full.dividend_tolerance = settings.dividend_tolerance;
  full.dividend_amount_tolerance = settings.dividend_amount_tolerance;
  full.market_move = settings.priors.market_move;
  full.bad_print = settings.priors.bad_print;
  full.bad_close = settings.priors.bad_close;
  full.unreported_split = settings.priors.unreported_split;
  full.scale_error = settings.priors.scale_error;
  full.tick_move = settings.priors.tick_move;
  full.history_segment = settings.priors.history_segment;
  full.explained_split = settings.priors.explained_split;
  full.explained_dividend = settings.priors.explained_dividend;
  full.pending_distribution = settings.priors.pending_distribution;
  full.split_on_file_error = settings.priors.split_on_file_error;
  full.stale_run = settings.priors.stale_run;
  full.lost_volume = settings.priors.lost_volume;
  full.indicative_quote = settings.priors.indicative_quote;
  full.copied_bar = settings.priors.copied_bar;
  full.dividend_slip = settings.priors.dividend_slip;
  full.quote_steps = settings.quote_steps;
  full.quote_strength = settings.quote_strength;
  full.quote_follow = settings.quote_follow;
  full.seam_tail_prob = settings.seam_tail_prob;
  full.source_seam_bf = settings.source_seam_bf;
  full.source_era_bf = settings.source_era_bf;
  return full;
}

void append_number(std::string& out, const char* key, const std::optional<double>& value) {
  if (value) {
    out += key;
    out += " = ";
    out += format_number(*value);
    out += '\n';
  }
}

void append_integer(std::string& out, const char* key, const std::optional<int>& value) {
  if (value) {
    out += key;
    out += " = ";
    out += std::to_string(*value);
    out += '\n';
  }
}

void append_price_patch(std::string& out, const PricePatch& patch) {
  append_number(out, "candidate_tail_prob", patch.candidate_tail_prob);
  append_number(out, "floor_move", patch.floor_move);
  append_integer(out, "revert_max_bars", patch.revert_max_bars);
  append_integer(out, "volume_window", patch.volume_window);
  append_number(out, "violent_range", patch.violent_range);
  append_number(out, "ratio_tolerance", patch.ratio_tolerance);
  if (patch.split_ratios) {
    std::vector<std::string> ratios;
    for (const SplitRatio& ratio : *patch.split_ratios) {
      ratios.push_back(ratio.to_string());
    }
    out += "split_ratios = ";
    append_toml_list(out, ratios);
    out += '\n';
  }
  append_integer(out, "provisional_bars", patch.provisional_bars);
  append_number(out, "block_decay", patch.block_decay);
  if (patch.provisional_severity) {
    out += "provisional_severity = \"";
    out += to_string(*patch.provisional_severity);
    out += "\"\n";
  }
  append_integer(out, "segment_gap", patch.segment_gap);
  append_number(out, "volatility_discount", patch.volatility_discount);
  append_number(out, "tail_dof", patch.tail_dof);
  append_number(out, "jump_prob", patch.jump_prob);
  append_number(out, "jump_scale", patch.jump_scale);
  append_number(out, "min_price", patch.min_price);
  append_number(out, "max_price", patch.max_price);
  if (patch.transform) {
    out += "transform = \"";
    out += to_string(*patch.transform);
    out += "\"\n";
  }
  append_number(out, "dividend_tolerance", patch.dividend_tolerance);
  append_number(out, "dividend_amount_tolerance", patch.dividend_amount_tolerance);
  append_number(out, "quote_steps", patch.quote_steps);
  append_number(out, "quote_strength", patch.quote_strength);
  append_number(out, "quote_follow", patch.quote_follow);
  append_number(out, "seam_tail_prob", patch.seam_tail_prob);
  append_number(out, "source_seam_bf", patch.source_seam_bf);
  append_number(out, "source_era_bf", patch.source_era_bf);
}

void append_price_classes(std::string& out, const std::string& section,
                          const PriceClasses& classes) {
  for (const auto& [name, cls] : classes) {
    if (cls == PriceClass{}) {
      continue;
    }
    out += "\n[" + section;
    out += "." + toml_key(name);
    out += "]\n";
    append_number(out, "volatility", cls.volatility);
    append_number(out, "jump_prob", cls.jump_prob);
    append_number(out, "jump_scale", cls.jump_scale);
  }
}

void append_priors_patch(std::string& out, const PricePatch& patch) {
  append_number(out, "market_move", patch.market_move);
  append_number(out, "bad_print", patch.bad_print);
  append_number(out, "bad_close", patch.bad_close);
  append_number(out, "unreported_split", patch.unreported_split);
  append_number(out, "scale_error", patch.scale_error);
  append_number(out, "tick_move", patch.tick_move);
  append_number(out, "history_segment", patch.history_segment);
  append_number(out, "explained_split", patch.explained_split);
  append_number(out, "explained_dividend", patch.explained_dividend);
  append_number(out, "pending_distribution", patch.pending_distribution);
  append_number(out, "split_on_file_error", patch.split_on_file_error);
  append_number(out, "stale_run", patch.stale_run);
  append_number(out, "lost_volume", patch.lost_volume);
  append_number(out, "indicative_quote", patch.indicative_quote);
  append_number(out, "copied_bar", patch.copied_bar);
  append_number(out, "dividend_slip", patch.dividend_slip);
}

// [statements]' own keys, in the order config show writes them: "key = value". The
// first kAlwaysHashed are in every config_hash; the others, added since, only where
// they are not at their defaults.
constexpr std::size_t kAlwaysHashed = 13;
std::vector<std::pair<std::string_view, std::string>> statement_lines(
    const StatementSettings& settings) {
  const auto list = [](const std::vector<std::string>& items) {
    std::string out;
    append_toml_list(out, items);
    return out;
  };
  const auto spacing = [](const std::pair<int, int>& days) {
    return "[" + std::to_string(days.first) + ", " + std::to_string(days.second) + "]";
  };
  std::vector<std::string> bounds;
  bounds.reserve(settings.bounds.size());
  for (const ItemBound& bound : settings.bounds) {
    bounds.push_back(bound.to_string());
  }
  return {
      {"identity_share", format_number(settings.identity_share)},
      {"tie_floor", format_number(settings.tie_floor)},
      {"cash_tie_share", format_number(settings.cash_tie_share)},
      {"quarter_spacing", spacing(settings.quarter_spacing)},
      {"year_spacing", spacing(settings.year_spacing)},
      {"coverage_floor", "\"" + settings.coverage_floor.to_string() + "\""},
      {"restricted_cash_from", "\"" + settings.restricted_cash_from.to_string() + "\""},
      {"restricted_cash_share", format_number(settings.restricted_cash_share)},
      {"cash_tie", list(settings.cash_tie)},
      {"nonnegative", list(settings.nonnegative)},
      {"never_absent", list(settings.never_absent)},
      {"null_is_zero", list(settings.null_is_zero)},
      {"bounds", list(bounds)},
      {"copy_min_items", std::to_string(settings.copy_min_items)},
      {"break_rate", format_number(settings.break_rate)},
      {"break_rate_strength", format_number(settings.break_rate_strength)},
      {"unexplained_is_error", settings.unexplained_is_error ? "true" : "false"},
      {"chronic_share", format_number(settings.chronic_share)},
      {"chronic_min_periods", std::to_string(settings.chronic_min_periods)},
      {"chronic_warn_share", format_number(settings.chronic_warn_share)},
  };
}

// [statements]' tables by name, under `section`: the identities, what explains their
// gaps, and the break rates.
void append_statement_names(std::string& out, const std::string& section,
                            const StatementSettings& settings) {
  if (!settings.identities.empty()) {
    out += "\n[" + section + ".identities]\n";
    for (const Identity& identity : settings.identities) {
      out += toml_key(identity.name) + " = ";
      append_toml_string(out, identity.to_string());
      out += "\n";
    }
  }
  if (!settings.explained_by.empty()) {
    out += "\n[" + section + ".explained_by]\n";
    for (const auto& [name, items] : settings.explained_by) {
      out += toml_key(name) + " = ";
      append_toml_list(out, items);
      out += "\n";
    }
  }
  if (!settings.break_rates.empty()) {
    out += "\n[" + section + ".break_rates]\n";
    for (const auto& [name, rate] : settings.break_rates) {
      out += toml_key(name) + " = " + format_number(rate) + "\n";
    }
  }
}

// [statements.priors]' keys, in order.
constexpr std::array<std::pair<std::string_view, double StatementPriors::*>, 16> kStatementPriors{{
    {"bad_value", &StatementPriors::bad_value},
    {"unit_error", &StatementPriors::unit_error},
    {"sign_error", &StatementPriors::sign_error},
    {"flow_scale", &StatementPriors::flow_scale},
    {"stock_scale", &StatementPriors::stock_scale},
    {"prior_weight", &StatementPriors::prior_weight},
    {"identity_structural", &StatementPriors::identity_structural},
    {"identity_version_error", &StatementPriors::identity_version_error},
    {"identity_field_error", &StatementPriors::identity_field_error},
    {"identity_unexplained", &StatementPriors::identity_unexplained},
    {"filing_late", &StatementPriors::filing_late},
    {"filing_early", &StatementPriors::filing_early},
    {"filing_amendment", &StatementPriors::filing_amendment},
    {"period_missing", &StatementPriors::period_missing},
    {"period_annual_only", &StatementPriors::period_annual_only},
    {"period_cadence", &StatementPriors::period_cadence},
}};

// What a profile's [statements] sets.
void append_statement_patch(std::string& out, const std::string& section,
                            const StatementPatch& patch) {
  std::string own;
  for (const auto& [key, value] : statement_lines(patch.values)) {
    if (patch.keys.contains(key)) {
      own += std::string{key} + " = " + value + "\n";
    }
  }
  if (!own.empty()) {
    out += "\n[" + section + "]\n" + own;
  }
  append_statement_names(out, section, patch.values);
  std::string priors;
  for (const auto& [key, member] : kStatementPriors) {
    if (patch.keys.contains("priors." + std::string{key})) {
      priors += std::string{key} + " = " + format_number(patch.values.priors.*member) + "\n";
    }
  }
  if (!priors.empty()) {
    out += "\n[" + section + ".priors]\n" + priors;
  }
  append_constants<StatementModels>(out, section + ".model", patch.model);
}

void append_statements(std::string& out, const StatementSettings& settings, bool all_sections) {
  out += "\n[statements]\n";
  const auto lines = statement_lines(settings);
  const auto defaults = statement_lines({});
  for (std::size_t i = 0; i < lines.size(); ++i) {
    if (all_sections || i < kAlwaysHashed || lines[i] != defaults[i]) {
      out += std::string{lines[i].first} + " = " + lines[i].second + "\n";
    }
  }
  append_statement_names(out, "statements", settings);
  // Left out of config_hash where they hold their defaults, so the release that
  // added them changed no hash.
  if (all_sections || settings.priors != StatementPriors{}) {
    const StatementPriors& p = settings.priors;
    out += "\n[statements.priors]\nbad_value = " + format_number(p.bad_value);
    out += "\nunit_error = " + format_number(p.unit_error);
    out += "\nsign_error = " + format_number(p.sign_error);
    out += "\nflow_scale = " + format_number(p.flow_scale);
    out += "\nstock_scale = " + format_number(p.stock_scale);
    out += "\nprior_weight = " + format_number(p.prior_weight);
    // DR-0911's identity and filing priors, likewise: a table that set only the
    // value model's keys keeps its hash.
    const StatementPriors d;
    const bool identities = p.identity_structural != d.identity_structural ||
                            p.identity_version_error != d.identity_version_error ||
                            p.identity_field_error != d.identity_field_error ||
                            p.identity_unexplained != d.identity_unexplained;
    if (all_sections || identities) {
      out += "\nidentity_structural = " + format_number(p.identity_structural);
      out += "\nidentity_version_error = " + format_number(p.identity_version_error);
      out += "\nidentity_field_error = " + format_number(p.identity_field_error);
      out += "\nidentity_unexplained = " + format_number(p.identity_unexplained);
    }
    const bool filings = p.filing_late != d.filing_late || p.filing_early != d.filing_early ||
                         p.filing_amendment != d.filing_amendment;
    if (all_sections || filings) {
      out += "\nfiling_late = " + format_number(p.filing_late);
      out += "\nfiling_early = " + format_number(p.filing_early);
      out += "\nfiling_amendment = " + format_number(p.filing_amendment);
    }
    const bool periods = p.period_missing != d.period_missing ||
                         p.period_annual_only != d.period_annual_only ||
                         p.period_cadence != d.period_cadence;
    if (all_sections || periods) {
      out += "\nperiod_missing = " + format_number(p.period_missing);
      out += "\nperiod_annual_only = " + format_number(p.period_annual_only);
      out += "\nperiod_cadence = " + format_number(p.period_cadence);
    }
    out += "\n";
  }
  append_constants<StatementModels>(out, "statements.model",
                                    constants_patch(settings.model, {}, all_sections));
  if (all_sections || !settings.calibration.empty()) {
    const StatementCalibration& c = settings.calibration;
    out += "\n[statements.calibration]\nversion = ";
    append_toml_string(out, c.version);
    for (std::size_t f = 0; f < StatementCalibration::kFamilies; ++f) {
      out += "\ndq9" + std::to_string(f) + " = [";
      for (std::size_t i = 0; i < c.maps.at(f).size(); ++i) {
        const auto& [x, y] = c.maps.at(f)[i];
        out += (i == 0 ? "[" : ", [") + format_number(x) + ", " + format_number(y) + "]";
      }
      out += "]";
    }
    for (const auto& [code, map] : c.codes) {
      std::string key = code;
      std::transform(key.begin(), key.end(), key.begin(), [](char ch) {
        return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + 32) : ch;
      });
      out += "\n" + key + " = [";
      for (std::size_t i = 0; i < map.size(); ++i) {
        const auto& [x, y] = map[i];
        out += (i == 0 ? "[" : ", [") + format_number(x) + ", " + format_number(y) + "]";
      }
      out += "]";
    }
    out += "\n";
  }
}

// DE-17's codes, left out of config_hash where they hold their defaults, as the
// other sections added since v0.10.0 are.
void append_code_calibration(std::string& out, const CodeCalibration& codes, bool all_sections) {
  if (all_sections || codes.ceiling != CodeCalibration::defaults().ceiling) {
    out += "\n[calibration.ceiling]\n";
    for (const auto& [code, ceiling] : codes.ceiling) {
      out += code + " = " + format_number(ceiling) + "\n";
    }
  }
  if (!codes.codes.empty()) {
    out += "\n[calibration.codes]\n";
    for (const auto& [code, map] : codes.codes) {
      out += code + " = [";
      for (std::size_t i = 0; i < map.size(); ++i) {
        out += (i == 0 ? "[" : ", [") + format_number(map[i].first) + ", " +
               format_number(map[i].second) + "]";
      }
      out += "]\n";
    }
  }
}

// The settings as TOML. With `all_sections` false, the sections added since
// v0.10.0 ([statements], [fafnir.tables]) are left out where they hold their
// defaults: what config_hash covers.
std::string render(const Config& config, bool all_sections);

// The settings that decide what is reported (config_hash): the effective
// configuration as TOML, with the keys that only change presentation, speed or
// the exit status held at their defaults. [statements] is left out where it holds
// its defaults, so the release that added it changed no existing hash; the
// --items file's content is in where one is given (ADR 0005).
std::string canonical(const Config& config) {
  Config copy = config;
  copy.format = OutputFormat::kText;
  copy.threads = 0;
  copy.fail_on = Severity::kWarn;
  copy.input_format = InputFormat::kAuto;
  copy.source.clear();
  if (!copy.calendar_digest.empty()) {
    copy.calendar_file = "content:" + copy.calendar_digest;
  }
  std::string out = render(copy, false);
  if (!copy.items_digest.empty()) {
    out += "\n# --items content: " + copy.items_digest + "\n";
  }
  return out;
}

}  // namespace

std::optional<OutputFormat> parse_output_format(std::string_view text) noexcept {
  if (iequals(text, "text")) {
    return OutputFormat::kText;
  }
  if (iequals(text, "json")) {
    return OutputFormat::kJson;
  }
  if (iequals(text, "jsonl") || iequals(text, "ndjson")) {
    return OutputFormat::kJsonl;
  }
  if (iequals(text, "csv")) {
    return OutputFormat::kCsv;
  }
  if (iequals(text, "fafnir")) {
    return OutputFormat::kFafnir;
  }
  return std::nullopt;
}

std::string_view to_string(OutputFormat format) noexcept {
  switch (format) {
    case OutputFormat::kText:
      return "text";
    case OutputFormat::kJson:
      return "json";
    case OutputFormat::kJsonl:
      return "jsonl";
    case OutputFormat::kCsv:
      return "csv";
    case OutputFormat::kFafnir:
      return "fafnir";
  }
  return "text";
}

void IntegrityPatch::apply_to(IntegritySettings& settings) const {
  if (positive_point_series) {
    settings.positive_point_series = *positive_point_series;
  }
  if (precision_high_decimals) {
    settings.precision_high_decimals = *precision_high_decimals;
  }
  if (precision_high_sig_figs) {
    settings.precision_high_sig_figs = *precision_high_sig_figs;
  }
  if (precision_min_segment) {
    settings.precision_min_segment = *precision_min_segment;
  }
  if (precision_min_contrast) {
    settings.precision_min_contrast = *precision_min_contrast;
  }
  if (flat_bar_steps) {
    settings.flat_bar_steps = *flat_bar_steps;
  }
  if (pinned_step_share) {
    settings.pinned_step_share = *pinned_step_share;
  }
  if (flat_bar_min_median_volume) {
    settings.flat_bar_min_median_volume = *flat_bar_min_median_volume;
  }
  if (flat_bar_min_median_dollar_volume) {
    settings.flat_bar_min_median_dollar_volume = *flat_bar_min_median_dollar_volume;
  }
  if (flat_bar_volume_multiple) {
    settings.flat_bar_volume_multiple = *flat_bar_volume_multiple;
  }
  if (bounds) {
    settings.bounds = *bounds;
  }
}

void CoveragePatch::apply_to(CoverageSettings& settings) const {
  if (frequency) {
    settings.frequency = *frequency;
  }
  if (block_sessions) {
    settings.block_sessions = *block_sessions;
  }
  if (outage_start) {
    settings.outage_start = *outage_start;
  }
  if (outage_end) {
    settings.outage_end = *outage_end;
  }
  if (prior_density) {
    settings.prior_density = *prior_density;
  }
  if (prior_strength) {
    settings.prior_strength = *prior_strength;
  }
  if (trade_size) {
    settings.trade_size = *trade_size;
  }
  if (sparse_density) {
    settings.sparse_density = *sparse_density;
  }
  if (publication_lag) {
    settings.publication_lag = *publication_lag;
  }
  apply_constants(model, settings.model);
}

void PricePatch::apply_to(PriceSettings& settings) const {
  const auto set = [](auto& target, const auto& value) {
    if (value) {
      target = *value;
    }
  };
  set(settings.candidate_tail_prob, candidate_tail_prob);
  set(settings.floor_move, floor_move);
  set(settings.revert_max_bars, revert_max_bars);
  set(settings.volume_window, volume_window);
  set(settings.violent_range, violent_range);
  set(settings.ratio_tolerance, ratio_tolerance);
  set(settings.split_ratios, split_ratios);
  set(settings.provisional_bars, provisional_bars);
  set(settings.block_decay, block_decay);
  set(settings.provisional_severity, provisional_severity);
  set(settings.segment_gap, segment_gap);
  set(settings.volatility_discount, volatility_discount);
  set(settings.tail_dof, tail_dof);
  set(settings.jump_prob, jump_prob);
  set(settings.jump_scale, jump_scale);
  set(settings.min_price, min_price);
  set(settings.max_price, max_price);
  set(settings.transform, transform);
  set(settings.dividend_tolerance, dividend_tolerance);
  set(settings.dividend_amount_tolerance, dividend_amount_tolerance);
  set(settings.priors.market_move, market_move);
  set(settings.priors.bad_print, bad_print);
  set(settings.priors.bad_close, bad_close);
  set(settings.priors.unreported_split, unreported_split);
  set(settings.priors.scale_error, scale_error);
  set(settings.priors.tick_move, tick_move);
  set(settings.priors.history_segment, history_segment);
  set(settings.priors.explained_split, explained_split);
  set(settings.priors.explained_dividend, explained_dividend);
  set(settings.priors.pending_distribution, pending_distribution);
  set(settings.priors.split_on_file_error, split_on_file_error);
  set(settings.priors.stale_run, stale_run);
  set(settings.priors.lost_volume, lost_volume);
  set(settings.priors.indicative_quote, indicative_quote);
  set(settings.priors.copied_bar, copied_bar);
  set(settings.priors.dividend_slip, dividend_slip);
  set(settings.quote_steps, quote_steps);
  set(settings.quote_strength, quote_strength);
  set(settings.quote_follow, quote_follow);
  set(settings.seam_tail_prob, seam_tail_prob);
  set(settings.source_seam_bf, source_seam_bf);
  set(settings.source_era_bf, source_era_bf);
  apply_constants(model, settings.model);
  const bool volatility = model.contains("class_volatility") || model.contains("thin_volatility");
  for (auto& [name, cls] : settings.classes) {
    if (jump_prob) {
      cls.jump_prob.reset();
    }
    if (jump_scale) {
      cls.jump_scale.reset();
    }
    if (volatility) {
      cls.volatility.reset();
    }
  }
  for (const auto& [name, cls] : classes) {
    PriceClass& target = settings.classes[name];
    target.volatility = cls.volatility ? cls.volatility : target.volatility;
    target.jump_prob = cls.jump_prob ? cls.jump_prob : target.jump_prob;
    target.jump_scale = cls.jump_scale ? cls.jump_scale : target.jump_scale;
  }
}

void StatementPatch::apply_to(StatementSettings& settings) const {
  const auto set = [this](std::string_view key, auto& target, const auto& value) {
    if (keys.contains(key)) {
      target = value;
    }
  };
  // Lists of named entries, each sorted by name.
  const auto merge = [](auto& target, const auto& entries, const auto& name) {
    for (const auto& entry : entries) {
      std::erase_if(target, [&](const auto& old) { return name(old) == name(entry); });
      target.push_back(entry);
    }
    std::sort(target.begin(), target.end(),
              [&name](const auto& a, const auto& b) { return name(a) < name(b); });
  };
  const auto first = [](const auto& entry) -> const std::string& { return entry.first; };
  merge(settings.identities, values.identities,
        [](const Identity& identity) -> const std::string& { return identity.name; });
  merge(settings.explained_by, values.explained_by, first);
  merge(settings.break_rates, values.break_rates, first);
  set("nonnegative", settings.nonnegative, values.nonnegative);
  set("never_absent", settings.never_absent, values.never_absent);
  set("null_is_zero", settings.null_is_zero, values.null_is_zero);
  set("bounds", settings.bounds, values.bounds);
  set("identity_share", settings.identity_share, values.identity_share);
  set("tie_floor", settings.tie_floor, values.tie_floor);
  set("cash_tie_share", settings.cash_tie_share, values.cash_tie_share);
  set("quarter_spacing", settings.quarter_spacing, values.quarter_spacing);
  set("year_spacing", settings.year_spacing, values.year_spacing);
  set("coverage_floor", settings.coverage_floor, values.coverage_floor);
  set("restricted_cash_from", settings.restricted_cash_from, values.restricted_cash_from);
  set("restricted_cash_share", settings.restricted_cash_share, values.restricted_cash_share);
  set("cash_tie", settings.cash_tie, values.cash_tie);
  set("copy_min_items", settings.copy_min_items, values.copy_min_items);
  set("break_rate", settings.break_rate, values.break_rate);
  set("break_rate_strength", settings.break_rate_strength, values.break_rate_strength);
  set("unexplained_is_error", settings.unexplained_is_error, values.unexplained_is_error);
  set("chronic_share", settings.chronic_share, values.chronic_share);
  set("chronic_min_periods", settings.chronic_min_periods, values.chronic_min_periods);
  set("chronic_warn_share", settings.chronic_warn_share, values.chronic_warn_share);
  for (const auto& [key, member] : kStatementPriors) {
    set("priors." + std::string{key}, settings.priors.*member, values.priors.*member);
  }
  apply_constants(model, settings.model);
}

std::optional<Transform> parse_transform(std::string_view text) noexcept {
  if (text == "auto") {
    return Transform::kAuto;
  }
  if (text == "log") {
    return Transform::kLog;
  }
  if (text == "diff") {
    return Transform::kDiff;
  }
  return std::nullopt;
}

std::string_view to_string(Transform transform) noexcept {
  switch (transform) {
    case Transform::kAuto:
      return "auto";
    case Transform::kLog:
      return "log";
    case Transform::kDiff:
      return "diff";
  }
  return "auto";
}

std::string SplitRatio::to_string() const {
  return std::to_string(shares_after) + ":" + std::to_string(shares_before);
}

std::optional<SplitRatio> parse_split_ratio(std::string_view text) noexcept {
  text = trim(text);
  const auto colon = text.find(':');
  if (colon == std::string_view::npos) {
    return std::nullopt;
  }
  const auto read = [](std::string_view part) -> std::optional<int> {
    part = trim(part);
    if (part.empty() || part.size() > 6) {
      return std::nullopt;
    }
    int value = 0;
    for (const char ch : part) {
      if (ch < '0' || ch > '9') {
        return std::nullopt;
      }
      value = value * 10 + (ch - '0');
    }
    return value > 0 ? std::optional<int>{value} : std::nullopt;
  };
  const auto after = read(text.substr(0, colon));
  const auto before = read(text.substr(colon + 1));
  if (!after || !before || *after == *before) {
    return std::nullopt;
  }
  return SplitRatio{*after, *before};
}

namespace {

bool is_item_name(std::string_view name) {
  const auto letter = [](char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_';
  };
  return !name.empty() && letter(name.front()) &&
         std::all_of(name.begin(), name.end(),
                     [&letter](char ch) { return letter(ch) || (ch >= '0' && ch <= '9'); });
}

// One side of an identity: "b + c - d", or "-a + b".
std::string parse_terms(std::string_view text, std::vector<IdentityTerm>& out) {
  out.clear();
  std::string_view rest = trim(text);
  bool negative = false;
  if (!rest.empty() && (rest.front() == '-' || rest.front() == '+')) {
    negative = rest.front() == '-';
    rest = trim(rest.substr(1));
  }
  while (true) {
    const std::size_t op = rest.find_first_of("+-");
    const std::string_view name = trim(rest.substr(0, op));
    if (!is_item_name(name)) {
      return name.empty() ? std::string{"a term is missing"}
                          : "\"" + std::string{name} + "\" is not an item name";
    }
    out.push_back({std::string{name}, negative});
    if (op == std::string_view::npos) {
      return {};
    }
    negative = rest[op] == '-';
    rest = trim(rest.substr(op + 1));
  }
}

void append_terms(std::string& out, const std::vector<IdentityTerm>& terms) {
  for (std::size_t i = 0; i < terms.size(); ++i) {
    if (i == 0) {
      out += terms[i].negative ? "-" : "";
    } else {
      out += terms[i].negative ? " - " : " + ";
    }
    out += terms[i].item;
  }
}

}  // namespace

std::string parse_identity(std::string_view text, Identity& out) {
  const std::size_t eq = text.find('=');
  if (eq == std::string_view::npos || text.find('=', eq + 1) != std::string_view::npos) {
    return R"(an identity has one "=" between two sums of items, as "a = b + c")";
  }
  if (const std::string error = parse_terms(text.substr(0, eq), out.left); !error.empty()) {
    return "left of \"=\": " + error;
  }
  if (const std::string error = parse_terms(text.substr(eq + 1), out.right); !error.empty()) {
    return "right of \"=\": " + error;
  }
  return {};
}

std::string Identity::to_string() const {
  std::string out;
  append_terms(out, left);
  out += " = ";
  append_terms(out, right);
  return out;
}

std::string parse_item_bound(std::string_view text, ItemBound& out) {
  const std::size_t at = text.find("<=");
  if (at == std::string_view::npos) {
    return R"(a bound is one item at most another, as "a <= b")";
  }
  const std::string_view lesser = trim(text.substr(0, at));
  const std::string_view greater = trim(text.substr(at + 2));
  if (!is_item_name(lesser) || !is_item_name(greater)) {
    return "\"" + std::string{trim(text)} + R"(" is not "item <= item")";
  }
  out.lesser = std::string{lesser};
  out.greater = std::string{greater};
  return {};
}

std::string ItemBound::to_string() const { return lesser + " <= " + greater; }

double StatementSettings::break_rate_for(std::string_view name) const noexcept {
  const auto it = std::lower_bound(break_rates.begin(), break_rates.end(), name,
                                   [](const std::pair<std::string, double>& entry,
                                      std::string_view n) { return entry.first < n; });
  return it != break_rates.end() && it->first == name ? it->second : break_rate;
}

std::vector<std::pair<std::string, std::string>> StatementSettings::named_items() const {
  std::vector<std::pair<std::string, std::string>> out;
  for (const Identity& identity : identities) {
    for (const auto* side : {&identity.left, &identity.right}) {
      for (const IdentityTerm& term : *side) {
        out.emplace_back("identities." + identity.name, term.item);
      }
    }
  }
  for (const std::string& item : nonnegative) {
    out.emplace_back("nonnegative", item);
  }
  for (const std::string& item : never_absent) {
    out.emplace_back("never_absent", item);
  }
  for (const std::string& item : null_is_zero) {
    out.emplace_back("null_is_zero", item);
  }
  for (const ItemBound& bound : bounds) {
    out.emplace_back("bounds", bound.lesser);
    out.emplace_back("bounds", bound.greater);
  }
  for (const auto& [name, items] : explained_by) {
    for (const std::string& item : items) {
      out.emplace_back("explained_by." + name, item);
    }
  }
  for (const std::string& item : cash_tie) {
    out.emplace_back("cash_tie", item);
  }
  return out;
}

std::optional<Severity> SeverityThresholds::for_probability(double p) const noexcept {
  if (p >= error) {
    return Severity::kError;
  }
  if (p >= warn) {
    return Severity::kWarn;
  }
  if (p >= info) {
    return Severity::kInfo;
  }
  return std::nullopt;
}

std::optional<std::size_t> StatementCalibration::family(std::string_view code) noexcept {
  if (code.size() != 5 || !code.starts_with("DQ9")) {
    return std::nullopt;
  }
  const char tens = code[3];
  if (tens < '0' || tens >= static_cast<char>('0' + kFamilies)) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(tens - '0');
}

bool StatementCalibration::mapped(std::string_view code) noexcept {
  static constexpr std::array<std::string_view, 14> kMapped = {
      "DQ903", "DQ904", "DQ911", "DQ912", "DQ913", "DQ914", "DQ915",
      "DQ916", "DQ919", "DQ921", "DQ922", "DQ931", "DQ932", "DQ942"};
  return std::find(kMapped.begin(), kMapped.end(), code) != kMapped.end();
}

CodeCalibration CodeCalibration::defaults() {
  // DE-17 (#66): the structural verdicts reached p_error 1.0 on bars an outside
  // source confirmed (fafnir's Phase 1 audit). 0.85 is warn under the default
  // thresholds; a map fitted on labels replaces the ceiling.
  CodeCalibration out;
  for (const std::string_view code : {"DQ107", "DQ701", "DQ702", "DQ703", "DQ704"}) {
    out.ceiling.emplace(std::string{code}, 0.85);
  }
  return out;
}

bool CodeCalibration::applies(std::string_view code) noexcept {
  // The rule checks are certain by construction: the row breaks the rule (a high
  // below the low, a date with no session, a value out of bounds, a bad context row).
  static constexpr std::array<std::string_view, 7> kRules = {"DQ101", "DQ102", "DQ103", "DQ104",
                                                             "DQ105", "DQ108", "DQ109"};
  return code.size() == 5 && code.starts_with("DQ") && code[2] >= '1' && code[2] <= '8' &&
         code[3] >= '0' && code[3] <= '9' && code[4] >= '0' && code[4] <= '9' &&
         std::find(kRules.begin(), kRules.end(), code) == kRules.end();
}

bool CodeCalibration::mapped(std::string_view code) const noexcept {
  const auto it = codes.find(code);
  return it != codes.end() && !it->second.empty();
}

double CodeCalibration::apply(std::string_view code, double p) const noexcept {
  if (const auto it = codes.find(code); it != codes.end() && !it->second.empty()) {
    return StatementCalibration::through(it->second, p);
  }
  if (const auto it = ceiling.find(code); it != ceiling.end()) {
    return std::min(p, it->second);
  }
  return p;
}

std::string unverified_text(const CalibrationSettings& settings) {
  switch (settings.unverified) {
    case CalibrationSettings::Unverified::kInclude:
      return "include";
    case CalibrationSettings::Unverified::kWeight:
      return "weight:" + format_number(settings.unverified_weight);
    case CalibrationSettings::Unverified::kExclude:
      break;
  }
  return "exclude";
}

bool StatementCalibration::scored(std::string_view code) noexcept {
  return code == "DQ902" || code == "DQ904" || code == "DQ941";
}

bool StatementCalibration::takes_code_map(std::string_view code) noexcept {
  return mapped(code) || scored(code);
}

double StatementCalibration::apply(std::string_view code, double p) const noexcept {
  if (!scored(code)) {
    if (const auto it = codes.find(code); it != codes.end() && !it->second.empty()) {
      return through(it->second, p);
    }
  }
  const std::optional<std::size_t> f = family(code);
  if (!f || !mapped(code)) {
    return p;
  }
  return apply_family(*f, p);
}

std::optional<double> StatementCalibration::apply_score(std::string_view code,
                                                        double score) const noexcept {
  if (!scored(code)) {
    return std::nullopt;
  }
  const auto it = codes.find(code);
  if (it == codes.end() || it->second.empty()) {
    return std::nullopt;
  }
  return through(it->second, score);
}

double StatementCalibration::apply_family(std::size_t f, double p) const noexcept {
  if (f >= kFamilies) {
    return p;
  }
  return through(maps.at(f), p);
}

double StatementCalibration::through(const Map& map, double p) noexcept {
  if (map.empty()) {
    return p;
  }
  if (p <= map.front().first) {
    return map.front().second;
  }
  for (std::size_t i = 1; i < map.size(); ++i) {
    const auto& [x0, y0] = map[i - 1];
    const auto& [x1, y1] = map[i];
    if (p <= x1) {
      return y0 + (y1 - y0) * (p - x0) / (x1 - x0);
    }
  }
  return map.back().second;
}

bool StatementCalibration::empty() const noexcept {
  return version.empty() &&
         std::all_of(maps.begin(), maps.end(), [](const auto& m) { return m.empty(); }) &&
         codes.empty();
}

std::size_t price_level(double median_price) noexcept {
  std::size_t level = 0;
  for (const double top : {1.0, 5.0, 20.0}) {
    level += median_price < top ? 0U : 1U;
  }
  return level;
}

std::string price_class_name(std::string_view asset_type, double leverage, double median_price,
                             double median_dollar_volume) {
  std::string out{asset_type.empty() ? std::string_view{"unknown"} : asset_type};
  const double size = std::fabs(leverage);
  out += "/";
  std::size_t multiple = 0;
  for (const double top : {1.0, 2.0}) {
    multiple += size > top ? 1U : 0U;
  }
  out += kLeverageClasses.at(multiple);
  out += "/";
  out += kPriceLevels.at(price_level(median_price));
  out += "/";
  out +=
      median_dollar_volume < PriceModel::kThinDollarVolume ? kVolumeClasses[0] : kVolumeClasses[1];
  return out;
}

bool is_price_class_name(std::string_view name) {
  const auto last = [&name](const auto& parts) {
    const std::size_t slash = name.rfind('/');
    if (slash == std::string_view::npos ||
        std::find(parts.begin(), parts.end(), name.substr(slash + 1)) == parts.end()) {
      return false;
    }
    name = name.substr(0, slash);
    return true;
  };
  return last(kVolumeClasses) && last(kPriceLevels) && last(kLeverageClasses) && !name.empty() &&
         name == normalize_name(name);
}

bool Profile::matches(const Series& series, const SeriesMeta* meta) const {
  if (match_kind && *match_kind != series.kind) {
    return false;
  }
  const auto listed = [](const std::vector<std::string>& list, const std::string& value) {
    return list.empty() || std::find(list.begin(), list.end(), value) != list.end();
  };
  if (!listed(match_series, series.id)) {
    return false;
  }
  if (!matches_on_meta()) {
    return true;
  }
  if (meta == nullptr) {
    return false;
  }
  return listed(match_asset_type, meta->asset_type) &&
         (!match_nav_priced || meta->nav_priced == match_nav_priced) &&
         listed(match_exchange, meta->exchange) && listed(match_peer_group, meta->peer_group) &&
         listed(match_sector, normalize_name(meta->sector)) &&
         (match_leverage.empty() ||
          (meta->leverage && std::find(match_leverage.begin(), match_leverage.end(),
                                       *meta->leverage) != match_leverage.end()));
}

std::optional<fs::path> discover_config(const fs::path& start) {
  std::error_code ec;
  fs::path dir = fs::absolute(start, ec);
  if (ec) {
    dir = start;
  }
  while (true) {
    if (fs::is_regular_file(dir / "dorq.toml", ec)) {
      return dir / "dorq.toml";
    }
    if (fs::is_regular_file(dir / "pyproject.toml", ec) &&
        pyproject_has_dorq(dir / "pyproject.toml")) {
      return dir / "pyproject.toml";
    }
    if (fs::exists(dir / ".git", ec) || dir == dir.parent_path() || dir.empty()) {
      break;
    }
    dir = dir.parent_path();
  }
  // Read on the main thread before any worker starts.
  const char* xdg = std::getenv("XDG_CONFIG_HOME");  // NOLINT(concurrency-mt-unsafe)
  const char* home = std::getenv("HOME");            // NOLINT(concurrency-mt-unsafe)
  fs::path user_dir;
  if (xdg != nullptr && *xdg != '\0') {
    user_dir = fs::path(xdg);
  } else if (home != nullptr && *home != '\0') {
    user_dir = fs::path(home) / ".config";
  }
  if (!user_dir.empty() && fs::is_regular_file(user_dir / "dorq" / "dorq.toml", ec)) {
    return user_dir / "dorq" / "dorq.toml";
  }
  return std::nullopt;
}

namespace {

// The table that holds the settings: the document, or its [tool.dorq] table.
const toml::table* settings_table(const toml::table& doc, const std::string& name,
                                  bool is_pyproject) {
  if (const auto* tool = doc["tool"]["dorq"].as_table()) {
    if (!is_pyproject) {
      for (const auto& [key, node] : doc) {
        if (key.str() != "tool") {
          fail(name, node,
               "\"" + std::string{key.str()} + "\" is outside [tool.dorq]; write [tool.dorq." +
                   std::string{key.str()} + "], or drop the [tool.dorq] header");
        }
      }
    }
    return tool;
  }
  return is_pyproject ? nullptr : &doc;
}

// Reads `path` over `config`: its includes first, then its own keys. `depth`
// stops an include cycle.
// NOLINTNEXTLINE(misc-no-recursion): an include nests at most kMaxDepth deep
void read_config_file(const fs::path& path, Config& config, int depth) {
  constexpr int kMaxDepth = 8;
  if (depth > kMaxDepth) {
    throw ConfigError(path.string() + ": includes nest more than 8 deep (a cycle?)");
  }
  const std::string name = path.string();
  const bool is_pyproject = path.filename() == "pyproject.toml";
  const toml::table doc = parse_toml(read_file(path), name);
  const toml::table* table = settings_table(doc, name, is_pyproject);
  if (table == nullptr) {
    return;
  }
  if (const toml::node* include = table->get("include")) {
    for (const std::string& file : read_string_list(*include, name, "include")) {
      const fs::path included =
          fs::path(file).is_relative() ? path.parent_path() / file : fs::path(file);
      read_config_file(included, config, depth + 1);
      // A calendar file named in an included file is relative to that file.
      if (!config.calendar_file.empty() && config.calendar_file.is_relative()) {
        config.calendar_file = included.parent_path() / config.calendar_file;
      }
    }
  }
  const fs::path calendar_before = config.calendar_file;
  read_root(*table, name, config);
  if (config.calendar_file != calendar_before && !config.calendar_file.empty() &&
      config.calendar_file.is_relative()) {
    config.calendar_file = path.parent_path() / config.calendar_file;
  }
}

}  // namespace

namespace {

// A profile's error priors are checked with the ones it leaves alone: whichever
// profiles match a series, the most each prior can be leaves the rest (real_change, an
// ordinary filing) something.
void check_profile_priors(const Config& config, const std::string& where) {
  using Prior = double StatementPriors::*;
  struct Group {
    const char* names = nullptr;
    std::array<std::pair<const char*, Prior>, 3> priors{};
  };
  const std::array<Group, 2> groups{{
      {"bad_value, unit_error and sign_error",
       {{{"priors.bad_value", &StatementPriors::bad_value},
         {"priors.unit_error", &StatementPriors::unit_error},
         {"priors.sign_error", &StatementPriors::sign_error}}}},
      {"filing_late, filing_early and filing_amendment",
       {{{"priors.filing_late", &StatementPriors::filing_late},
         {"priors.filing_early", &StatementPriors::filing_early},
         {"priors.filing_amendment", &StatementPriors::filing_amendment}}}},
  }};
  for (const Group& group : groups) {
    double sum = 0.0;
    bool set = false;
    for (const auto& [key, prior] : group.priors) {
      double most = config.statements.priors.*prior;
      for (const Profile& profile : config.profiles) {
        if (profile.statements.keys.contains(key)) {
          most = std::max(most, profile.statements.values.priors.*prior);
          set = true;
        }
      }
      sum += most;
    }
    if (set && sum >= 0.95) {
      throw ConfigError(where + ": the profiles' statements.priors: " + group.names +
                        " must sum to less than 0.95 whichever profiles match");
    }
  }
}

}  // namespace

Config parse_config(std::string_view text, const std::string& name, bool is_pyproject) {
  const toml::table doc = parse_toml(text, name);
  Config config;
  if (const auto* tool = doc["tool"]["dorq"].as_table()) {
    if (!is_pyproject) {
      // In a dorq.toml with a [tool.dorq] table, a later [columns] header is a
      // top-level table, not part of the settings. Say so rather than ignore it.
      for (const auto& [key, node] : doc) {
        if (key.str() != "tool") {
          fail(name, node,
               "\"" + std::string{key.str()} + "\" is outside [tool.dorq]; write [tool.dorq." +
                   std::string{key.str()} + "], or drop the [tool.dorq] header");
        }
      }
    }
    read_root(*tool, name, config);
  } else if (!is_pyproject) {
    read_root(doc, name, config);
  }
  check_profile_priors(config, name);
  return config;
}

Config load_config(const fs::path& path) {
  Config config;
  read_config_file(path, config, 0);
  check_profile_priors(config, path.string());
  config.source = path;
  return config;
}

namespace {

void append_match(std::string& out, const std::string& section, const Profile& profile) {
  out += "\n[" + section + ".match]\n";
  if (profile.match_kind) {
    out += "kind = \"" + std::string{to_string(*profile.match_kind)} + "\"\n";
  }
  const auto match_list = [&out](std::string_view key, const std::vector<std::string>& list) {
    if (!list.empty()) {
      out += key;
      out += " = ";
      append_toml_list(out, list);
      out += "\n";
    }
  };
  match_list("series", profile.match_series);
  match_list("asset_type", profile.match_asset_type);
  if (profile.match_nav_priced) {
    out += std::string{"nav_priced = "} + (*profile.match_nav_priced ? "true" : "false") + "\n";
  }
  match_list("exchange", profile.match_exchange);
  match_list("peer_group", profile.match_peer_group);
  match_list("sector", profile.match_sector);
  if (!profile.match_leverage.empty()) {
    out += "leverage = [";
    for (std::size_t i = 0; i < profile.match_leverage.size(); ++i) {
      out += i == 0 ? "" : ", ";
      out += format_number(profile.match_leverage[i]);
    }
    out += "]\n";
  }
}

std::string render(const Config& config, bool all_sections) {
  std::string out;
  out += "select = ";
  append_toml_list(out, config.select);
  out += "\nextend_select = ";
  append_toml_list(out, config.extend_select);
  out += "\nignore = ";
  append_toml_list(out, config.ignore);
  out += "\nmin_severity = \"" + std::string{to_string(config.min_severity)} + "\"";
  out += "\nfail_on = \"" +
         std::string{config.fail_on ? to_string(*config.fail_on) : std::string_view{"never"}} +
         "\"";
  out += "\nformat = \"" + std::string{to_string(config.format)} + "\"";
  out += "\nthreads = " + std::to_string(config.threads);
  out += "\nkind = \"" + std::string{kind_name(config.kind)} + "\"";
  out += "\ninput_format = \"" + std::string{to_string(config.input_format)} + "\"\n";

  out += "\n[columns]\n";
  for (const auto& [field, column] : config.columns) {
    out += std::string{field_name(field, SeriesKind::kOhlcv)} + " = ";
    append_toml_string(out, column);
    out += "\n";
  }

  out += "\n[integrity]\n";
  append_integrity_patch(out, full_patch(config.integrity));

  out += "\n[coverage]\n";
  append_coverage_patch(out, full_patch(config.coverage));
  out += "report = \"";
  out += config.gap_report == GapReport::kRun ? "run" : "session";
  out += "\"\ncohort_min_series = " + std::to_string(config.cohort.min_series);
  out += "\ncohort_max_tail = " + format_number(config.cohort.max_tail);
  out += "\nconfident_density = " + format_number(config.cohort.confident_density);
  out += "\ncohort_move_max_tail = " + format_number(config.cohort.move_max_tail) + "\n";
  // DE-21's keys, left out of config_hash at their defaults.
  const CohortSettings cohort_defaults;
  if (all_sections || !config.cohort.by.empty()) {
    out += "cohort_by = [";
    for (std::size_t i = 0; i < config.cohort.by.size(); ++i) {
      out += i == 0 ? "" : ", ";
      append_toml_string(out, config.cohort.by[i]);
    }
    out += "]\n";
  }
  if (all_sections || config.cohort.failure_prior != cohort_defaults.failure_prior) {
    out += "cohort_failure_prior = " + format_number(config.cohort.failure_prior) + "\n";
  }
  if (all_sections || config.cohort.thin_day_sd != cohort_defaults.thin_day_sd) {
    out += "cohort_thin_day_sd = " + format_number(config.cohort.thin_day_sd) + "\n";
  }
  // DE-35's constants, each left out of config_hash at its default.
  append_constants<CoverageModels>(out, "coverage.model",
                                   constants_patch(config.coverage.model, {}, all_sections));
  append_constants<CohortModels>(out, "coverage.cohort_model",
                                 constants_patch(config.cohort.model, {}, all_sections));

  PricePatch price = full_patch(config.price);
  // DE-13's settings are left out of config_hash where they hold their defaults,
  // so the release that added them changed no existing hash.
  if (!all_sections) {
    const PriceSettings defaults;
    if (config.price.block_decay == defaults.block_decay) {
      price.block_decay.reset();
    }
    if (config.price.provisional_severity == defaults.provisional_severity) {
      price.provisional_severity.reset();
    }
    // DE-14's, likewise.
    const auto omit = [](std::optional<double>& key, double value, double fallback) {
      if (value == fallback) {
        key.reset();
      }
    };
    omit(price.quote_steps, config.price.quote_steps, defaults.quote_steps);
    omit(price.quote_strength, config.price.quote_strength, defaults.quote_strength);
    omit(price.quote_follow, config.price.quote_follow, defaults.quote_follow);
    // DE-22's seam settings act only on an input with a source column.
    omit(price.seam_tail_prob, config.price.seam_tail_prob, defaults.seam_tail_prob);
    omit(price.source_seam_bf, config.price.source_seam_bf, defaults.source_seam_bf);
    omit(price.source_era_bf, config.price.source_era_bf, defaults.source_era_bf);
    omit(price.lost_volume, config.price.priors.lost_volume, defaults.priors.lost_volume);
    omit(price.indicative_quote, config.price.priors.indicative_quote,
         defaults.priors.indicative_quote);
    omit(price.copied_bar, config.price.priors.copied_bar, defaults.priors.copied_bar);
    omit(price.dividend_slip, config.price.priors.dividend_slip, defaults.priors.dividend_slip);
  }
  out += "\n[price]\n";
  append_price_patch(out, price);
  append_constants<PriceModels>(out, "price.model",
                                constants_patch(config.price.model, {}, all_sections));
  append_price_classes(out, "price.classes", config.price.classes);
  out += "\n[priors]\n";
  append_priors_patch(out, price);

  out += "\n[severity]\ninfo = " + format_number(config.severity.info);
  out += "\nwarn = " + format_number(config.severity.warn);
  out += "\nerror = " + format_number(config.severity.error) + "\n";

  out += "\n[calendar]\nname = \"";
  out += to_string(config.calendar);
  out += "\"\n";
  if (!config.calendar_file.empty()) {
    out += "file = ";
    append_toml_string(out, config.calendar_file.string());
    out += "\n";
  }
  if (!config.calendar_exchange.empty()) {
    out += "exchange = ";
    append_toml_string(out, config.calendar_exchange);
    out += "\n";
  }

  out += "\n[fafnir]\ntable_name = ";
  append_toml_string(out, config.fafnir_table);
  out += "\n";
  if (all_sections || config.fafnir_statement_tables != Config{}.fafnir_statement_tables) {
    out += "\n[fafnir.tables]\n";
    for (std::size_t i = 0; i < config.fafnir_statement_tables.size(); ++i) {
      out += to_string(static_cast<Statement>(i));
      out += " = ";
      append_toml_string(out, config.fafnir_statement_tables.at(i));
      out += "\n";
    }
  }

  const bool fit_settings = config.calibration != CalibrationSettings{};
  if (!config.calibration_version.empty() || !config.price.p_error_map.empty() || fit_settings) {
    out += "\n[calibration]\nversion = ";
    append_toml_string(out, config.calibration_version);
    out += "\np_error_map = [";
    for (std::size_t i = 0; i < config.price.p_error_map.size(); ++i) {
      const auto& [x, y] = config.price.p_error_map[i];
      out += (i == 0 ? "[" : ", [") + format_number(x) + ", " + format_number(y) + "]";
    }
    out += "]\n";
    // calibrate's own settings (DE-02), only where set: they change no check's
    // output, so a config without them keeps its hash.
    if (fit_settings) {
      out += "unverified = ";
      append_toml_string(out, unverified_text(config.calibration));
      out +=
          "\nmin_code_observations = " + std::to_string(config.calibration.min_code_observations) +
          "\n";
    }
  }

  append_code_calibration(out, config.code_calibration, all_sections);
  if (all_sections || config.statements != StatementSettings{}) {
    append_statements(out, config.statements, all_sections);
  }

  for (const Profile& profile : config.profiles) {
    const std::string section = "profiles." + toml_key(profile.name);
    out += "\n[" + section + "]\n";
    out += "select = ";
    append_toml_list(out, profile.select);
    out += "\nignore = ";
    append_toml_list(out, profile.ignore);
    out += "\n";
    append_match(out, section, profile);
    std::string integrity;
    append_integrity_patch(integrity, profile.integrity);
    if (!integrity.empty()) {
      out += "\n[";
      out += section;
      out += ".integrity]\n";
      out += integrity;
    }
    std::string coverage;
    append_coverage_patch(coverage, profile.coverage);
    if (!coverage.empty()) {
      out += "\n[";
      out += section;
      out += ".coverage]\n";
      out += coverage;
    }
    append_constants<CoverageModels>(out, section + ".coverage.model", profile.coverage.model);
    std::string price_keys;
    append_price_patch(price_keys, profile.price);
    if (!price_keys.empty()) {
      out += "\n[";
      out += section;
      out += ".price]\n";
      out += price_keys;
    }
    append_constants<PriceModels>(out, section + ".price.model", profile.price.model);
    append_price_classes(out, section + ".price.classes", profile.price.classes);
    std::string priors;
    append_priors_patch(priors, profile.price);
    if (!priors.empty()) {
      out += "\n[";
      out += section;
      out += ".priors]\n";
      out += priors;
    }
    append_statement_patch(out, section + ".statements", profile.statements);
  }
  return out;
}

}  // namespace

std::string to_toml(const Config& config) { return render(config, true); }

std::string profile_match_toml(const Profile& profile) {
  std::string out;
  append_match(out, "profiles." + toml_key(profile.name), profile);
  return out;
}

std::string profile_priors_toml(const std::string& name, const PricePatch& patch) {
  std::string out = "\n[profiles." + toml_key(name) + ".priors]\n";
  append_priors_patch(out, patch);
  return out;
}

StatementSettings statements_for(const Config& config, const Series& series,
                                 const SeriesMeta* meta) {
  StatementSettings out = config.statements;
  for (const Profile& profile : config.profiles) {
    if (!profile.statements.empty() && profile.matches(series, meta)) {
      profile.statements.apply_to(out);
    }
  }
  return out;
}

std::string config_hash(const Config& config) {
  // FNV-1a, 64-bit: an identity for a set of settings, not a security measure.
  std::uint64_t hash = 0xcbf29ce484222325ULL;
  for (const char ch : canonical(config)) {
    hash ^= static_cast<unsigned char>(ch);
    hash *= 0x100000001b3ULL;
  }
  constexpr std::array<char, 16> kHex = {'0', '1', '2', '3', '4', '5', '6', '7',
                                         '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
  std::string out(16, '0');
  for (std::size_t i = 0; i < 16; ++i) {
    out[15 - i] = kHex.at(std::size_t{hash & 0xFU});
    hash >>= 4U;
  }
  return out;
}

std::string starter_config() {
  return R"(# dorq configuration. Every key is optional; the values shown are the defaults.
# dorq reads this file from the current directory or the nearest parent (stopping at
# a .git directory), or [tool.dorq] in pyproject.toml. See doc/configuration.md.

# Which checks run: codes ("DQ101"), code prefixes ("DQ1") or names ("ohlc-bounds").
select = ["DQ"]
extend_select = []
ignore = []

# Report violations at or above this severity: "info", "warn" or "error".
min_severity = "warn"
# Exit with status 1 when a reported violation is at or above this: or "never".
fail_on = "warn"

# Output: "text", "json", "jsonl", "csv" or "fafnir".
format = "text"
# Worker threads; 0 means one per core. Output does not depend on it.
threads = 0

# How to read input: kind is "auto", "ohlcv" or "point"; input_format is "auto",
# "csv", "tsv", "jsonl" or "json".
kind = "auto"
input_format = "auto"

# Column names, when the defaults ("date", "trade_date", "close", ...) do not find them.
[columns]
# date = "trade_date"
# series = "security_id"
# label = "symbol"

[integrity]
# DQ102 also applies to point series (off: rates can be negative).
positive_point_series = false
# DQ106: a close is high-precision when it needs this many decimals and significant figures.
precision_high_decimals = 5
precision_high_sig_figs = 5
precision_min_segment = 20
precision_min_contrast = 0.8
# DQ107: a flat bar is expected where nearby bars span this many price-grid steps or fewer.
flat_bar_steps = 3
# DQ107: with no ranged bar nearby, a grid step under this share of the price, with closes
# moving flat_bar_steps or fewer, is a pinned price (a SPAC at its trust value), not a lost range.
pinned_step_share = 0.002
# DQ107 and DQ501: a series trading a median below this many shares a day (or dollars,
# 0 for no dollar floor) is thin: its flat bars and repeated closes are reported at info,
# but a flat bar on flat_bar_volume_multiple times the median stays at warn.
flat_bar_min_median_volume = 5000
flat_bar_min_median_dollar_volume = 0
flat_bar_volume_multiple = 5
# DQ108: the range values must lie in, e.g. bounds = [-5, 25] for a yield; none by default.

[coverage]
# DQ3xx: how missing sessions are judged (doc/checks/DQ301.md).
frequency = "auto"            # or daily, weekly, monthly, quarterly, annual, irregular
block_sessions = 60           # sessions per block of the local density estimate
outage_start = 0.0001         # P(a feed outage starts on a given session)
outage_end = 0.05             # P(an outage ends on a given session)
prior_density = 0.999         # prior on the density estimated from the counts
prior_strength = 2            # its weight, in sessions
trade_size = 1000             # volume per trade: median volume / trade_size is trades a day
sparse_density = 0.8          # DQ302 below this
publication_lag = 1           # DQ304: the latest sessions not yet expected
report = "run"                # DQ301: one violation per run, or per "session"
cohort_min_series = 3         # DQ303: fewest missing series that make a cohort
cohort_max_tail = 1e-06       # DQ303: Poisson tail probability at or below which
confident_density = 0.95      # DQ303: a series counts as expected above this density
cohort_move_max_tail = 0.0001 # DQ601: Poisson tail at or below which a cohort beats chance
cohort_by = []                # DQ303: the --meta fields a load fails by; none, the whole input
cohort_failure_prior = 0.01   # DQ303: P(a group's load fails on a session)
cohort_thin_day_sd = 0.3      # DQ303: a session's trading intensity, sd of its log

[price]
# DQ2xx: how suspicious bars are found and judged (doc/checks/DQ201.md).
candidate_tail_prob = 0.001   # score a bar whose return is this improbable as ordinary,
floor_move = 0.5              # and every move of 50% or more, either way
revert_max_bars = 5           # the longest bad print, in bars
volume_window = 40            # bars either side for volume levels
violent_range = 5             # a bar's range this many times the usual: a violent session
ratio_tolerance = 0.01        # slack on a clean ratio, on the log scale
split_ratios = ["2:1", "3:1", "3:2", "4:1", "5:1", "5:4", "8:1", "10:1", "15:1", "20:1", "1:2", "1:3", "1:4", "1:5", "1:8", "1:10", "1:15", "1:20", "1:25", "1:30", "1:40", "1:50", "1:100"]
provisional_bars = 3          # fewer bars after a bar than this: provisional, at most warn
block_decay = 0.5             # a bad print of k bars has prior weight block_decay^k
provisional_severity = "info" # a provisional finding the bar alone cannot settle: pending
segment_gap = 60             # DQ205: sessions without a bar before a new history
volatility_discount = 0.97    # volatility follows about 1 / (1 - discount) returns
tail_dof = 4                  # degrees of freedom of ordinary returns (Student t)
jump_prob = 0.03              # a real move's chance of being a jump,
jump_scale = 6                # and a jump's size, in ordinary returns
min_price = 1e-05             # prices outside [min_price, max_price] are implausible
max_price = 1000000
transform = "auto"            # point series: "log", "diff" (rates crossing zero) or "auto"
dividend_tolerance = 0.015    # DQ705: an ex-date close within this share of the close before,
dividend_amount_tolerance = 0.25  # or of the amount, of (close before - amount) corroborates it
quote_steps = 1               # DQ403: an indicative quote moves about this many grid steps (sd)
quote_strength = 50           # DQ403: the class rate's weight, in bars, against the series' own
quote_follow = 0.5            # DQ403: the share of quotes that follow the value, not the last close
seam_tail_prob = 0.05         # where the bars change source (a source column), a move's screen
source_seam_bf = 30           # a change of source: for a segment, scale or short bad print, against a real move
source_era_bf = 10            # and where a later seam undoes the move: for a segment or scale

[priors]
# Each explanation's prior weight for a suspicious bar, normalized over those that apply.
market_move = 0.9
bad_print = 0.05
bad_close = 0.01
unreported_split = 0.02
scale_error = 0.02
tick_move = 0.01
history_segment = 0.05
explained_split = 0.9         # with --actions: a split on file between the bars explains a move
explained_dividend = 0.9      # with --actions: a cash dividend on file between the bars comes off
pending_distribution = 0.05   # a NAV fund's drop with no dividend on file (x2 Sep-Dec)
split_on_file_error = 0.06    # with --actions: a split on file being wrong (DQ701-DQ704)
stale_run = 0.00003           # DQ501: a run of repeated closes being a stale feed, per bar
lost_volume = 0.001           # DQ403: a traded bar's volume lost, per bar
indicative_quote = 0.0001     # DQ403: a zero-volume mark that moved, per bar, on a series
                              # that always trades (plus e^-(trades a day) on one that does not)
copied_bar = 0.001            # DQ107: a bar's open, high and low overwritten with its close
dividend_slip = 0.5           # DQ705: a dividend ten times off the others is a slip, not special

[severity]
# p_error at or above which a probabilistic check reports info, warn or error.
info = 0.2
warn = 0.6
error = 0.9

[calendar]
# Built in: "XNYS" (NYSE holidays and closures), "weekdays" or "24x7". A reference
# file (date column, optional is_open and exchange columns) overrides it within the
# file's span; a relative path is relative to this file.
name = "XNYS"
# file = "trading_calendar.csv"
# exchange = "NASDAQ"

[fafnir]
# The table_name written into --format fafnir records.
table_name = "core.daily_price"

# Profiles apply settings to the series they match, in name order. Rates, for
# example: changes rather than ratios, and a plausible range.
# [profiles.rates]
# match = { kind = "point" }
# ignore = ["DQ106"]
# price = { transform = "diff" }
# integrity = { bounds = [-5, 25] }
)";
}

}  // namespace dorq
