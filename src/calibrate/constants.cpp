#include "calibrate/constants.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <span>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "checks/check.hpp"
#include "config/model.hpp"
#include "dorq/number.hpp"
#include "engine/engine.hpp"

namespace dorq {
namespace {

// A step on a constant's scale: e-folds for a probability's odds or a positive value,
// nats for a log Bayes factor; and the prior's standard deviation about the configured
// value, in steps. Two steps are about a factor of e, or two nats.
constexpr double kFoldStep = 0.5;
constexpr double kNatStep = 1.0;
constexpr double kPriorSteps = 2.0;
constexpr int kMostSteps = 6;
// A move must lower the penalized loss by this much: about what one constant fitted to
// noise gains (half a chi-square's mean, twice over).
constexpr double kLeastGain = 1.0;
// A miss, and the least and most a report's p_error counts as.
constexpr double kFloor = 1e-3;
// The held-out series decide with this many outcomes or more.
constexpr std::size_t kMinHeldOut = 30;
constexpr int kSlackDays = 3;  // as the other fits'

// One constant of a config, and where it is.
struct Handle {
  std::string section;
  std::string key;
  ConstantSpan span;
  double* value = nullptr;
};

// The single constants of `models` under `root` that a fit may move. A list is a
// distribution, or several levels of one thing, and is set by hand.
template <class Models>
void add_handles(std::vector<Handle>& out, std::string_view root, Models& models) {
  each_constant(models, [&](std::string_view table, std::string_view key, std::span<double> values,
                            ConstantSpan span) {
    if (values.size() == 1 && table != "volume_ratios") {
      std::string section{root};
      if (!table.empty()) {
        section += "." + std::string{table};
      }
      out.push_back({std::move(section), std::string{key}, span, values.data()});
    }
  });
}

std::vector<Handle> handles(Config& config, bool statements) {
  std::vector<Handle> out;
  if (statements) {
    add_handles(out, "statements.model", config.statements.model);
  } else {
    add_handles(out, "price.model", config.price.model);
    add_handles(out, "coverage.model", config.coverage.model);
  }
  return out;
}

// `value` moved by `steps` on its scale, within its span.
double moved(double value, int steps, const ConstantSpan& span) {
  double x = value;
  switch (span.scale) {
    case ConstantSpan::Scale::kProbability: {
      const double odds = value / (1.0 - value) * std::exp(kFoldStep * steps);
      x = odds / (1.0 + odds);
      break;
    }
    case ConstantSpan::Scale::kPositive:
      x = value * std::exp(kFoldStep * steps);
      break;
    case ConstantSpan::Scale::kEvidence:
      x = value + kNatStep * steps;
      break;
  }
  // Three significant figures say all a fit this coarse knows.
  if (x != 0.0) {
    const double scale = std::pow(10.0, 2.0 - std::floor(std::log10(std::fabs(x))));
    x = std::round(x * scale) / scale;
  }
  return std::clamp(x, span.low, span.high);
}

// Whether a label covers a report on its series, as dorq-eval matches them.
bool covers(const Label& l, const Violation& v, int slack) {
  if (v.period) {
    if ((l.statement && *l.statement != v.period->statement) ||
        (l.period_type && *l.period_type != v.period->period_type) ||
        (l.version && v.period->version && *l.version != *v.period->version)) {
      return false;
    }
  }
  if (!l.item.empty()) {
    for (const DetailField& k : v.key) {
      const auto* text = std::get_if<std::string>(&k.value);
      if (k.key == "item" && text != nullptr && *text != l.item) {
        return false;
      }
    }
  }
  const Date first = v.date.value_or(Date{});
  const Date last = v.end_date.value_or(first);
  return first.days() <= l.last.days() + slack && l.first.days() <= last.days() + slack;
}

struct Loss {
  double value = 0.0;
  std::size_t faults = 0;
  std::size_t innocent = 0;
};

double clamped(double p) { return std::clamp(p, kFloor, 1.0 - kFloor); }

// Judges each series' reports as they come, and keeps only the loss.
class Judge final : public ResultSink {
 public:
  Judge(const std::unordered_map<std::string, std::vector<const Label*>>& labels, bool clean)
      : labels_(labels), clean_(clean) {}

  void series_done(SeriesResult&& result) override {
    const SeriesResult done = std::move(result);
    if (done.from_context || done.cross_sectional) {
      return;
    }
    const auto it = labels_.find(done.id);
    static const std::vector<const Label*> kNone;
    const std::vector<const Label*>& own = it != labels_.end() ? it->second : kNone;
    std::vector<double> best(own.size(), 0.0);
    double sum = 0.0;
    std::size_t innocent = 0;
    for (const Violation& v : done.violations) {
      if (v.check == nullptr || !v.date) {
        continue;
      }
      bool fault = false;
      double fact = clean_ ? 1.0 : 0.0;  // the weight of what calls it innocent
      for (std::size_t k = 0; k < own.size(); ++k) {
        const Label& l = *own[k];
        if (l.label_class == LabelClass::kMarketFact) {
          if (covers(l, v, 0) && v.check->code.starts_with(l.codes)) {
            fact = std::max(fact, l.weight);
          }
        } else if (covers(l, v, kSlackDays)) {
          fault = true;
          if (label_names(l, v.check->code)) {
            best[k] = std::max(best[k], v.p_error);
          }
        }
      }
      if (!fault && fact > 0.0) {
        sum -= fact * std::log1p(-clamped(v.p_error));
        ++innocent;
      }
    }
    std::size_t faults = 0;
    for (std::size_t k = 0; k < own.size(); ++k) {
      if (own[k]->label_class != LabelClass::kMarketFact) {
        sum -= own[k]->weight * std::log(clamped(best[k]));
        ++faults;
      }
    }
    by_series_[done.id] = {sum, faults, innocent};
  }

  // Summed in id order, so the threads' order changes no digit.
  [[nodiscard]] Loss total() const {
    Loss out;
    for (const auto& [id, loss] : by_series_) {
      out.value += loss.value;
      out.faults += loss.faults;
      out.innocent += loss.innocent;
    }
    return out;
  }

 private:
  const std::unordered_map<std::string, std::vector<const Label*>>& labels_;
  bool clean_;
  std::map<std::string, Loss> by_series_;
};

std::string fixed(double value, int decimals) {
  std::ostringstream out;
  out.setf(std::ios::fixed);
  out.precision(decimals);
  out << value;
  return out.str();
}

}  // namespace

std::vector<std::string> constant_sections(bool statements) {
  Config config;
  std::vector<std::string> out;
  for (const Handle& h : handles(config, statements)) {
    if (out.empty() || out.back() != h.section) {
      out.push_back(h.section);
    }
  }
  return out;
}

ConstantsReport fit_constants(const std::vector<Series>& series, const std::vector<Label>& labels,
                              Config& config, const Calendar& calendar, const Context& context,
                              const ConstantsOptions& options) {
  ConstantsReport report;
  const bool statements = std::any_of(series.begin(), series.end(), [](const Series& s) {
    return s.kind == SeriesKind::kStatements;
  });
  // Each series' labels, by its id; the series a label or --clean-unlabelled judges.
  const FitLabels kept = fit_labels(labels, config.calibration);
  std::unordered_map<std::string, std::vector<const Label*>> named;
  for (const Label& l : kept.labels) {
    if (is_statements_label(l) == statements) {
      named[l.series].push_back(&l);
    }
  }
  std::unordered_map<std::string, std::vector<const Label*>> by_series;
  std::vector<const Series*> train;
  std::vector<const Series*> test;
  for (const Series& s : series) {
    std::vector<const Label*> own;
    for (const std::string* key : {&s.id, &s.label}) {
      if (const auto it = named.find(*key);
          !key->empty() && it != named.end() && (key == &s.id || s.label != s.id)) {
        own.insert(own.end(), it->second.begin(), it->second.end());
      }
    }
    if (!own.empty() || options.clean_unlabelled) {
      (is_held_out(s.id, options.holdout) ? test : train).push_back(&s);
      by_series[s.id] = std::move(own);
    }
  }

  // The checks as `dorq check` runs them, with every report kept and none mapped: the
  // maps are fitted after, on what these constants give.
  Config run = config;
  run.severity.info = 0.0;
  run.min_severity = Severity::kInfo;
  run.statements.report_all = true;
  run.statements.calibration = {};
  run.price.p_error_map.clear();
  run.code_calibration = {};
  run.ignore.emplace_back("DQ502");  // info by construction, and most reports
  const std::vector<Handle> at = handles(run, statements);
  const auto loss = [&](const std::vector<const Series*>& over) {
    Judge judge(by_series, options.clean_unlabelled);
    Engine engine(run,
                  {.threads = options.threads,
                   .min_severity = Severity::kInfo,
                   .since = std::nullopt,
                   .as_of = options.as_of,
                   .calendar = &calendar,
                   .context = &context},
                  judge);
    for (const Series* s : over) {
      engine.submit(Series{*s});
    }
    engine.finish();
    return judge.total();
  };

  const Loss before = loss(train);
  const Loss test_before = loss(test);
  report.faults = before.faults;
  report.innocent = before.innocent;
  report.test_outcomes = test_before.faults + test_before.innocent;
  report.loss_before = before.value;
  report.test_loss_before = test_before.value;
  const std::set<std::string, std::less<>> wanted(options.sections.begin(), options.sections.end());
  double current = before.value;  // of the constants as they stand
  report.runs = 1;
  for (const Handle& h : at) {
    if (!wanted.empty() && !wanted.contains(h.section)) {
      continue;
    }
    ++report.constants;
    const double given = *h.value;
    const auto penalty = [](int steps) {
      return 0.5 * steps * steps / (kPriorSteps * kPriorSteps);
    };
    double best_value = given;
    double best_loss = current;
    double best_cost = current - kLeastGain;
    for (const int way : {1, -1}) {
      for (int steps = 1; steps <= kMostSteps; ++steps) {
        const double value = moved(given, way * steps, h.span);
        if (value == *h.value) {
          break;  // at the end of its span
        }
        *h.value = value;
        const double tried = loss(train).value;
        ++report.runs;
        const double cost = tried + penalty(steps);
        if (!(cost < best_cost)) {
          break;
        }
        best_cost = cost;
        best_loss = tried;
        best_value = value;
      }
      *h.value = given;
      if (best_value != given) {
        break;  // one way is better: the other is not
      }
    }
    if (best_value != given) {
      *h.value = best_value;
      current = best_loss;
      report.moves.push_back({h.section, h.key, given, best_value});
    }
  }
  report.loss_after = current;
  report.test_loss_after = report.moves.empty() ? test_before.value : loss(test).value;
  report.kept = !report.moves.empty() && report.test_outcomes >= kMinHeldOut &&
                report.test_loss_after < report.test_loss_before;
  if (report.kept) {
    config.price.model = run.price.model;
    config.coverage.model = run.coverage.model;
    config.statements.model = run.statements.model;
  }
  return report;
}

std::string constants_summary(const ConstantsReport& r) {
  std::string out = "constants: " + std::to_string(r.constants) + " tried on " +
                    std::to_string(r.faults) + " faults and " + std::to_string(r.innocent) +
                    " innocent reports, " + std::to_string(r.moves.size()) + " moved; log loss " +
                    fixed(r.loss_before, 2) + " before, " + fixed(r.loss_after, 2) +
                    " after; held out (" + std::to_string(r.test_outcomes) + " outcomes) " +
                    fixed(r.test_loss_before, 2) + " before, " + fixed(r.test_loss_after, 2) +
                    " after\n";
  if (!r.moves.empty() && !r.kept) {
    out += r.test_outcomes < kMinHeldOut
               ? "constants: not kept: fewer than " + std::to_string(kMinHeldOut) +
                     " held-out outcomes to check them on\n"
               : "constants: not kept: they do no better on the held-out series\n";
  }
  for (const ConstantMove& m : r.moves) {
    out += "  [" + m.section + "] " + m.key + ": " + format_number(m.before) + " -> " +
           format_number(m.after) + (r.kept ? "" : " (not kept)") + "\n";
  }
  return out;
}

namespace {

std::string line_of(const ConstantMove& m) {
  // A split ratio ("2:1") is no bare key.
  const bool quoted = m.key.find(':') != std::string::npos;
  return (quoted ? "\"" + m.key + "\"" : m.key) + " = " + format_number(m.after) + "\n";
}

}  // namespace

std::string constant_lines(const ConstantsReport& r, const std::string& section,
                           const std::string& except) {
  std::string out;
  for (const ConstantMove& m : r.moves) {
    if (r.kept && m.section == section && m.key != except) {
      out += line_of(m);
    }
  }
  return out;
}

std::string constants_toml(const ConstantsReport& r, const std::string& without) {
  std::string out = "\n";
  std::istringstream lines(constants_summary(r));
  for (std::string line; std::getline(lines, line);) {
    out += "# " + line + "\n";
  }
  if (!r.kept) {
    return out;
  }
  std::string open;
  for (const ConstantMove& m : r.moves) {
    if (m.section == without) {
      continue;
    }
    if (m.section != open) {
      out += "\n[" + m.section + "]\n";
      open = m.section;
    }
    out += line_of(m);
  }
  return out;
}

}  // namespace dorq
