#include "calibrate/calibrate.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "dorq/build_info.hpp"
#include "dorq/number.hpp"
#include "dorq/violation.hpp"
#include "engine/engine.hpp"
#include "stats/special.hpp"

namespace dorq {
namespace {

using H = PriceHypothesis;
constexpr std::size_t kCount = kPriceHypotheses;
using Weights = std::array<double, kCount>;
constexpr double kNegInf = -std::numeric_limits<double>::infinity();

constexpr std::size_t idx(H h) noexcept { return static_cast<std::size_t>(h); }

// The fitted log prior weights stay within about this many e-folds of the
// configured ones: a Gaussian penalty, so a few labels cannot drive a prior to
// zero.
constexpr double kPriorSpread = 1.5;
// A label covers scored moves within this many calendar days of its span.
constexpr int kSlackDays = 3;

Weights weights_of(const PricePriors& p) {
  return {p.market_move,        p.tick_move,           p.bad_print,       p.bad_close,
          p.unreported_split,   p.scale_error,         p.history_segment, p.explained_split,
          p.explained_dividend, p.pending_distribution};
}

PricePriors priors_of(const Weights& w, const PricePriors& base) {
  PricePriors p = base;
  p.market_move = w.at(idx(H::kMarketMove));
  p.tick_move = w.at(idx(H::kTickMove));
  p.bad_print = w.at(idx(H::kBadPrint));
  p.bad_close = w.at(idx(H::kBadClose));
  p.unreported_split = w.at(idx(H::kUnreportedSplit));
  p.scale_error = w.at(idx(H::kScaleError));
  p.history_segment = w.at(idx(H::kHistorySegment));
  p.explained_split = w.at(idx(H::kExplainedSplit));
  p.explained_dividend = w.at(idx(H::kExplainedDividend));
  p.pending_distribution = w.at(idx(H::kPendingDistribution));
  return p;
}

// The hypotheses a label allows, or nullopt for a label about something the
// price model does not judge (a gap, a volume step, a split on file).
std::optional<std::array<bool, kCount>> allowed_for(const Label& label) {
  // A label about statements is not about price moves, even on a series whose
  // id is a security's, as fafnir's are.
  if (label.about_statements()) {
    return std::nullopt;
  }
  std::array<bool, kCount> a{};
  const auto set = [&a](H h) { a.at(idx(h)) = true; };
  if (label.label_class == LabelClass::kMarketFact) {
    if (label.codes != "DQ" && !label.codes.starts_with("DQ2")) {
      return std::nullopt;
    }
    set(H::kMarketMove);
    set(H::kTickMove);
    set(H::kExplainedSplit);
    set(H::kExplainedDividend);
    set(H::kPendingDistribution);
    return a;
  }
  // A context gap is context the data did not record: a split, or a dividend.
  // Once it is on file (fafnir loads it as the repair), the same move is
  // explained by it.
  const bool gap = label.label_class == LabelClass::kContextGap;
  const auto set_gap = [&] {
    if (gap) {
      set(H::kExplainedSplit);
      set(H::kExplainedDividend);
      set(H::kPendingDistribution);
    }
  };
  if (label.expect.empty()) {
    if (gap) {
      set(H::kUnreportedSplit);
      set_gap();
    } else {
      for (std::size_t h = 0; h < kCount; ++h) {
        a.at(h) = is_error(static_cast<H>(h));
      }
    }
    return a;
  }
  // Each code of "DQ202|DQ205" allows its own; a label naming none the price model
  // judges says nothing to it.
  bool any = false;
  std::stringstream codes(label.expect);
  for (std::string code; std::getline(codes, code, '|');) {
    if (code == "DQ201") {
      set(H::kBadPrint);
    } else if (code == "DQ202") {
      set(H::kScaleError);
    } else if (code == "DQ203" || code == "DQ601") {
      set(H::kUnreportedSplit);
    } else if (code == "DQ204") {
      set(H::kBadClose);
    } else if (code == "DQ205") {
      set(H::kHistorySegment);
    } else {
      continue;
    }
    any = true;
  }
  if (!any) {
    return std::nullopt;
  }
  set_gap();
  return a;
}

// The price settings and bounds the engine would use for a series: the global
// ones, with the matching profiles' patches over them.
struct SeriesSettings {
  PriceSettings price;
  std::optional<Bounds> bounds;
  double trade_size = 0.0;
};

SeriesSettings settings_for(const Config& config, const Series& series, const SeriesMeta* meta) {
  SeriesSettings out{config.price, config.integrity.bounds, config.coverage.trade_size};
  for (const Profile& profile : config.profiles) {
    if (profile.matches(series, meta)) {
      profile.price.apply_to(out.price);
      if (profile.integrity.bounds) {
        out.bounds = profile.integrity.bounds;
      }
      if (profile.coverage.trade_size) {
        out.trade_size = *profile.coverage.trade_size;
      }
    }
  }
  return out;
}

struct Hyper {
  double jump_prob = 0.03;
  double jump_scale = 6.0;
  double ratio_tolerance = 0.01;
  double block_decay = 0.5;
  int revert_max_bars = 5;
};

// Whether a label is about a bad print: a data error it expects DQ201 of.
bool about_bad_print(const Label& label) {
  if (label.label_class != LabelClass::kDataError || label.about_statements()) {
    return false;
  }
  std::stringstream codes(label.expect);
  for (std::string code; std::getline(codes, code, '|');) {
    if (code == "DQ201") {
      return true;
    }
  }
  return false;
}

// Each bad-print label's block: the bars of its series within its span, and its
// weight. A span of more than 20 bars is no block (a label over a repair's range).
std::vector<std::pair<int, double>> labelled_blocks(const std::vector<Series>& series,
                                                    const std::vector<Label>& labels) {
  std::unordered_map<std::string, const Series*> by_key;
  for (const Series& s : series) {
    for (const std::string* key : {&s.label, &s.id}) {
      if (!key->empty()) {
        by_key[*key] = &s;
      }
    }
  }
  std::vector<std::pair<int, double>> blocks;
  for (const Label& label : labels) {
    const auto it = by_key.find(label.series);
    if (!about_bad_print(label) || it == by_key.end()) {
      continue;
    }
    const std::vector<Date>& dates = it->second->date;
    const auto bars = std::count_if(dates.begin(), dates.end(), [&label](Date day) {
      return day >= label.first && day <= label.last;
    });
    if (bars >= 1 && bars <= 20) {
      blocks.emplace_back(static_cast<int>(bars), label.weight);
    }
  }
  return blocks;
}

class Collector {
 public:
  Collector(const std::vector<Series>& series, const std::vector<Label>& labels,
            const Config& config, const Calendar& calendar, const Context& context,
            const CalibrateOptions& options)
      : series_(series),
        config_(config),
        calendar_(calendar),
        context_(context),
        options_(options),
        labels_(&labels),
        matched_(labels.size(), 0) {
    for (const Label& label : labels) {
      by_series_[label.series].push_back(&label);
    }
  }

  // Every labelled scored move under one setting.
  std::vector<Observation> collect(const Hyper& hyper, const PricePriors& priors) {
    std::vector<std::vector<Observation>> per_series(series_.size());
    std::vector<std::vector<std::uint8_t>> per_matched(series_.size());
    std::atomic<std::size_t> next{0};
    const auto work = [&] {
      for (std::size_t i = next++; i < series_.size(); i = next++) {
        per_matched[i].assign(labels_->size(), 0);
        per_series[i] = observe(series_[i], hyper, priors, per_matched[i]);
        for (Observation& o : per_series[i]) {
          o.series = i;
        }
      }
    };
    std::vector<std::thread> threads;
    for (unsigned t = 1; t < std::max(1U, options_.threads); ++t) {
      threads.emplace_back(work);
    }
    work();
    for (std::thread& thread : threads) {
      thread.join();
    }
    std::vector<Observation> out;
    std::fill(matched_.begin(), matched_.end(), 0);
    for (std::size_t i = 0; i < series_.size(); ++i) {
      out.insert(out.end(), per_series[i].begin(), per_series[i].end());
      for (std::size_t l = 0; l < matched_.size(); ++l) {
        matched_[l] = static_cast<std::uint8_t>(matched_[l] | per_matched[i][l]);
      }
    }
    return out;
  }

  [[nodiscard]] std::size_t matched_labels() const {
    return static_cast<std::size_t>(std::count(matched_.begin(), matched_.end(), 1));
  }

 private:
  std::vector<Observation> observe(const Series& s, const Hyper& hyper, const PricePriors& priors,
                                   std::vector<std::uint8_t>& matched) const {
    std::vector<const Label*> labels;
    for (const std::string* key : {&s.id, &s.label}) {
      if (const auto it = by_series_.find(*key); !key->empty() && it != by_series_.end()) {
        labels.insert(labels.end(), it->second.begin(), it->second.end());
      }
    }
    if (const auto it = by_series_.find("*"); it != by_series_.end()) {
      labels.insert(labels.end(), it->second.begin(), it->second.end());
    }
    std::vector<Observation> out;
    if (labels.empty() && !options_.clean_unlabelled) {
      return out;
    }
    const SeriesMeta* meta = context_.meta_for(s);
    SeriesSettings settings = settings_for(config_, s, meta);
    settings.price.jump_prob = hyper.jump_prob;
    settings.price.jump_scale = hyper.jump_scale;
    settings.price.ratio_tolerance = hyper.ratio_tolerance;
    settings.price.block_decay = hyper.block_decay;
    settings.price.revert_max_bars = hyper.revert_max_bars;
    settings.price.priors = priors;
    settings.price.p_error_map.clear();
    const PriceAnalysis analysis =
        analyze_prices(s, calendar_, settings.price,
                       {.bounds = settings.bounds,
                        .have_actions = context_.have_actions,
                        .actions = context_.actions_for(s),
                        .tick_size = meta != nullptr ? meta->tick_size : std::nullopt,
                        .market = context_.market ? &context_.market.value() : nullptr,
                        .nav_priced = meta != nullptr && meta->nav_priced.value_or(false),
                        .cls = series_class(meta),
                        .trade_size = settings.trade_size});
    const bool test = is_held_out(s.id, options_.holdout);
    for (const PriceFinding& finding : analysis.findings) {
      if (finding.claimed || std::none_of(finding.considered.begin(), finding.considered.end(),
                                          [](bool on) { return on; })) {
        continue;
      }
      const Date day = s.date[analysis.features.row[finding.bar]];
      // The label: a fault's before a market fact's.
      const Label* best = nullptr;
      std::optional<std::array<bool, kCount>> allowed;
      for (const Label* label : labels) {
        if (day.days() < label->first.days() - kSlackDays ||
            day.days() > label->last.days() + kSlackDays) {
          continue;
        }
        const auto a = allowed_for(*label);
        if (!a) {
          continue;
        }
        if (best == nullptr || (best->label_class == LabelClass::kMarketFact &&
                                label->label_class != LabelClass::kMarketFact)) {
          best = label;
          allowed = a;
        }
      }
      Observation o;
      o.log_likelihood = finding.log_likelihood;
      o.considered = finding.considered;
      o.test = test;
      if (best != nullptr) {
        o.allowed = *allowed;
        o.error = best->label_class != LabelClass::kMarketFact;
        o.weight = best->weight;
        matched.at(static_cast<std::size_t>(best - labels_->data())) = 1;
      } else if (options_.clean_unlabelled) {
        o.allowed.at(idx(H::kMarketMove)) = true;
        o.allowed.at(idx(H::kTickMove)) = true;
        o.allowed.at(idx(H::kExplainedSplit)) = true;
        o.allowed.at(idx(H::kExplainedDividend)) = true;
        o.allowed.at(idx(H::kPendingDistribution)) = true;
      } else {
        continue;
      }
      // A label the model cannot express here (a split on a point series) says
      // nothing about the priors.
      bool possible = false;
      for (std::size_t h = 0; h < kCount; ++h) {
        possible = possible || (o.allowed.at(h) && o.considered.at(h));
      }
      if (possible) {
        out.push_back(o);
      }
    }
    return out;
  }

  const std::vector<Series>& series_;
  const Config& config_;
  const Calendar& calendar_;
  const Context& context_;
  const CalibrateOptions& options_;
  const std::vector<Label>* labels_ = nullptr;
  std::unordered_map<std::string, std::vector<const Label*>> by_series_;
  std::vector<std::uint8_t> matched_;
};

// log sum over hypotheses in `mask` of exp(w + ll).
double log_sum(const Observation& o, const Weights& w, const std::array<bool, kCount>& mask) {
  double total = kNegInf;
  for (std::size_t h = 0; h < kCount; ++h) {
    if (mask.at(h) && o.considered.at(h) && w.at(h) > kNegInf) {
      total = stats::log_add(total, w.at(h) + o.log_likelihood.at(h));
    }
  }
  return total;
}

// log P(the label | the evidence), and its gradient in the log weights, times the
// observation's weight.
double label_log_lik(const Observation& o, const Weights& w, Weights* gradient) {
  const double allowed = log_sum(o, w, o.allowed);
  const double all = log_sum(o, w, o.considered);
  if (gradient != nullptr && allowed > kNegInf) {
    for (std::size_t h = 0; h < kCount; ++h) {
      if (!o.considered.at(h) || w.at(h) == kNegInf) {
        continue;
      }
      const double share = std::exp(w.at(h) + o.log_likelihood.at(h) - all);
      const double in =
          o.allowed.at(h) ? std::exp(w.at(h) + o.log_likelihood.at(h) - allowed) : 0.0;
      gradient->at(h) += o.weight * (in - share);
    }
  }
  return allowed - all;
}

// P(an error | the evidence) under log weights w.
double p_error(const Observation& o, const Weights& w) {
  std::array<bool, kCount> errors{};
  for (std::size_t h = 0; h < kCount; ++h) {
    errors.at(h) = is_error(static_cast<H>(h));
  }
  const double e = log_sum(o, w, errors);
  return e == kNegInf ? 0.0 : std::exp(e - log_sum(o, w, o.considered));
}

struct Objective {
  double value = 0.0;
  double log_lik = 0.0;  // weighted
  std::size_t count = 0;
  double weight = 0.0;  // of the observations counted
};

Objective objective(const std::vector<Observation>& obs, const Weights& w, const Weights& w0,
                    bool test, Weights* gradient, double spread = kPriorSpread) {
  Objective out;
  for (const Observation& o : obs) {
    if (o.test != test) {
      continue;
    }
    const double ll = label_log_lik(o, w, gradient);
    if (ll > kNegInf) {
      out.log_lik += o.weight * ll;
      ++out.count;
      out.weight += o.weight;
    }
  }
  out.value = out.log_lik;
  for (std::size_t h = 0; h < kCount; ++h) {
    if (w0.at(h) > kNegInf) {
      const double d = w.at(h) - w0.at(h);
      out.value -= d * d / (2.0 * spread * spread);
      if (gradient != nullptr) {
        gradient->at(h) -= d / (spread * spread);
      }
    }
  }
  return out;
}

Weights log_weights(const PricePriors& priors) {
  Weights w = weights_of(priors);
  for (double& x : w) {
    x = x > 0.0 ? std::log(x) : kNegInf;
  }
  return w;
}

// Gradient ascent with backtracking from w0, on the training observations.
Weights fit_weights(const std::vector<Observation>& obs, const Weights& w0,
                    double spread = kPriorSpread) {
  constexpr int kIterations = 400;
  Weights w = w0;
  double step = 0.5;
  double current = objective(obs, w, w0, false, nullptr, spread).value;
  for (int it = 0; it < kIterations && step > 1e-8; ++it) {
    Weights gradient{};
    static_cast<void>(objective(obs, w, w0, false, &gradient, spread));
    double norm = 0.0;
    for (const double g : gradient) {
      norm += g * g;
    }
    norm = std::sqrt(norm);
    if (norm < 1e-9) {
      break;
    }
    Weights trial = w;
    for (std::size_t h = 0; h < kCount; ++h) {
      if (w.at(h) > kNegInf) {
        trial.at(h) += step * gradient.at(h) / norm;
      }
    }
    const double value = objective(obs, trial, w0, false, nullptr, spread).value;
    if (value > current) {
      w = trial;
      current = value;
      step *= 1.2;
    } else {
      step *= 0.5;
    }
  }
  return w;
}

// The priors log weights stand for: as weights summing to 1 over the seven hypotheses
// every bar may have; explained_split, explained_dividend and pending_distribution,
// which need context, on the same scale.
PricePriors priors_from(const Weights& w, const PricePriors& base) {
  Weights normalized = w;
  double total = 0.0;
  for (std::size_t h = 0; h < kCount; ++h) {
    if (h != idx(H::kExplainedSplit) && h != idx(H::kExplainedDividend) &&
        h != idx(H::kPendingDistribution) && w.at(h) > kNegInf) {
      total += std::exp(w.at(h));
    }
  }
  for (double& x : normalized) {
    x = x > kNegInf ? std::exp(x) / total : 0.0;
  }
  return priors_of(normalized, base);
}

Fit evaluate(const std::vector<Observation>& obs, const Weights& w, const Weights& w0,
             const Hyper& hyper, const PricePriors& base) {
  Fit fit;
  fit.priors = priors_from(w, base);
  fit.jump_prob = hyper.jump_prob;
  fit.jump_scale = hyper.jump_scale;
  fit.ratio_tolerance = hyper.ratio_tolerance;
  fit.block_decay = hyper.block_decay;
  fit.revert_max_bars = hyper.revert_max_bars;
  const Objective train = objective(obs, w, w0, false, nullptr);
  const Objective test = objective(obs, w, w0, true, nullptr);
  fit.objective = train.value;
  fit.mean_log_lik = train.count > 0 ? train.log_lik / train.weight : 0.0;
  fit.test_mean_log_lik = test.count > 0 ? test.log_lik / test.weight : 0.0;
  return fit;
}

// ---------------------------------------------------------------------------
// The classes and the profiles (DE-32)

// How far, in e-folds, a class's jump_prob may sit from the global fit's (a normal's sd;
// jump_scale's is kScaleShare of it): the widths tried on the held-out labels, and the one
// taken without enough of them. And how far a profile's priors may from the global ones.
constexpr std::array<double, 2> kJumpSpreads = {0.25, 0.5};
constexpr double kDefaultJumpSpread = 0.25;
constexpr double kScaleShare = 0.7;
constexpr double kProfileSpread = 0.75;
// The least training observations a class or a profile needs, and the least held-out ones
// that can speak against a fit.
constexpr std::size_t kMinGroupObservations = 10;
constexpr std::size_t kMinHeldOut = 30;

// Each series' own volatility and class, by its place in the input; none for one the
// class has no part in (statements, the value scale).
std::vector<std::optional<SeriesVolatility>> series_volatilities(const std::vector<Series>& series,
                                                                 const Config& config,
                                                                 const Calendar& calendar,
                                                                 const Context& context,
                                                                 const CalibrateOptions& options) {
  std::vector<std::optional<SeriesVolatility>> out(series.size());
  std::atomic<std::size_t> next{0};
  const auto work = [&] {
    for (std::size_t i = next++; i < series.size(); i = next++) {
      const Series& s = series[i];
      if (s.kind == SeriesKind::kStatements) {
        continue;
      }
      const SeriesMeta* meta = context.meta_for(s);
      const SeriesClass cls = series_class(meta);
      const PriceFeatures f =
          compute_price_features(s, calendar, settings_for(config, s, meta).price,
                                 context.market ? &*context.market : nullptr, cls);
      if (f.price_class.empty()) {
        continue;
      }
      SeriesVolatility v;
      v.price_class = f.price_class;
      v.level = price_level(f.median_price);
      v.thin = f.median_volume * f.median_price < PriceModel::kThinDollarVolume;
      v.leverage = std::fabs(cls.leverage);
      v.volatility = f.size() > kMinVolatilityReturns ? f.own_volatility : 0.0;
      v.test = is_held_out(s.id, options.holdout);
      out[i] = std::move(v);
    }
  };
  std::vector<std::thread> threads;
  for (unsigned t = 1; t < std::max(1U, options.threads); ++t) {
    threads.emplace_back(work);
  }
  work();
  for (std::thread& thread : threads) {
    thread.join();
  }
  return out;
}

// The mean log-likelihood of the held-out observations, each under its series' weights.
double held_out_mean(const std::vector<Observation>& obs,
                     const std::function<const Weights&(std::size_t)>& weights) {
  double total = 0.0;
  double weight = 0.0;
  for (const Observation& o : obs) {
    if (!o.test) {
      continue;
    }
    const double ll = label_log_lik(o, weights(o.series), nullptr);
    if (ll > kNegInf) {
      total += o.weight * ll;
      weight += o.weight;
    }
  }
  return weight > 0.0 ? total / weight : 0.0;
}

// The training observations' log-likelihood by class: its sum and their weight.
struct ClassSum {
  double log_lik = 0.0;
  double weight = 0.0;
  std::size_t count = 0;
};
using ClassSums = std::map<std::string, ClassSum>;

ClassSums class_sums(const std::vector<Observation>& obs, const Weights& w,
                     const std::vector<std::optional<SeriesVolatility>>& classes) {
  ClassSums out;
  for (const Observation& o : obs) {
    const auto& cls = classes.at(o.series);
    if (o.test || !cls) {
      continue;
    }
    const double ll = label_log_lik(o, w, nullptr);
    if (ll > kNegInf) {
      ClassSum& sum = out[cls->price_class];
      sum.log_lik += o.weight * ll;
      sum.weight += o.weight;
      ++sum.count;
    }
  }
  return out;
}

// One setting of the jumps tried for every class at once.
struct JumpTrial {
  double prob = 0.0;  // logs, of the ratio to the global value
  double scale = 0.0;
  ClassSums sums;
};

// The training labels' likelihood by class, over a grid about the global fit's jumps; the
// first trial is those.
std::vector<JumpTrial> try_jumps(Collector& collector, const Hyper& global, const PricePriors& base,
                                 const Weights& w,
                                 const std::vector<std::optional<SeriesVolatility>>& classes) {
  std::vector<JumpTrial> trials;
  for (const double prob : {0.0, -2.0, -1.0, 1.0, 2.0}) {
    for (const double scale : {0.0, -0.8, -0.4, 0.4, 0.8}) {
      Hyper hyper = global;
      hyper.jump_prob = std::min(0.4, global.jump_prob * std::exp(prob));
      hyper.jump_scale = std::max(1.0, global.jump_scale * std::exp(scale));
      trials.push_back({std::log(hyper.jump_prob / global.jump_prob),
                        std::log(hyper.jump_scale / global.jump_scale),
                        class_sums(collector.collect(hyper, base), w, classes)});
    }
  }
  return trials;
}

// Each class's jump_prob and jump_scale: the mean, on the log scale, of their posterior
// over the grid, under a normal prior of sd `spread` centred on the global fit's. A class
// with few labels stays near those, one with many has its own.
std::map<std::string, ClassJumps> fit_jumps(const std::vector<JumpTrial>& trials,
                                            const Hyper& global, double spread) {
  std::map<std::string, ClassJumps> out;
  for (const auto& [name, centre] : trials.front().sums) {
    if (centre.count < kMinGroupObservations) {
      continue;
    }
    double total = 0.0;
    double prob = 0.0;
    double scale = 0.0;
    for (const JumpTrial& t : trials) {
      const auto it = t.sums.find(name);
      if (it == t.sums.end()) {
        continue;
      }
      // A setting can score slightly other moves, so means are compared, not sums.
      const double gain =
          centre.weight * (it->second.log_lik / it->second.weight - centre.log_lik / centre.weight);
      const double weight = std::exp(gain - 0.5 * std::pow(t.prob / spread, 2.0) -
                                     0.5 * std::pow(t.scale / (kScaleShare * spread), 2.0));
      total += weight;
      prob += weight * t.prob;
      scale += weight * t.scale;
    }
    out[name] = {.observations = centre.count,
                 .jump_prob = global.jump_prob * std::exp(prob / total),
                 .jump_scale = global.jump_scale * std::exp(scale / total)};
  }
  return out;
}

// The price classes a fit gives, over the configured ones.
PriceClasses classes_of(const PriceClasses& configured, const ClassFit& fit, bool jumps) {
  PriceClasses out = configured;
  if (fit.volatility.classes_kept) {
    for (const auto& [name, v] : fit.volatility.classes) {
      out[name].volatility = v.volatility;
    }
  }
  if (jumps) {
    for (const auto& [name, j] : fit.jumps) {
      out[name].jump_prob = j.jump_prob;
      out[name].jump_scale = j.jump_scale;
    }
  }
  return out;
}

// The profile whose priors a series takes: the last it matches, in name order.
std::vector<std::optional<std::size_t>> owners(const std::vector<Series>& series,
                                               const Config& config, const Context& context) {
  std::vector<std::optional<std::size_t>> out(series.size());
  for (std::size_t i = 0; i < series.size(); ++i) {
    const SeriesMeta* meta = context.meta_for(series[i]);
    for (std::size_t p = 0; p < config.profiles.size(); ++p) {
      if (config.profiles[p].matches(series[i], meta)) {
        out[i] = p;
      }
    }
  }
  return out;
}

// Each profile's priors, fitted to its own series' observations as the global ones are,
// about those.
std::vector<ProfilePriors> fit_profiles(const std::vector<Observation>& obs, const Config& config,
                                        const std::vector<std::optional<std::size_t>>& owner,
                                        const Weights& global) {
  std::vector<ProfilePriors> out;
  for (std::size_t p = 0; p < config.profiles.size(); ++p) {
    std::vector<Observation> own;
    std::copy_if(obs.begin(), obs.end(), std::back_inserter(own),
                 [&](const Observation& o) { return owner[o.series] == p; });
    ProfilePriors fit;
    fit.name = config.profiles[p].name;
    fit.test_observations = static_cast<std::size_t>(
        std::count_if(own.begin(), own.end(), [](const Observation& o) { return o.test; }));
    fit.observations = own.size() - fit.test_observations;
    if (own.empty()) {
      continue;
    }
    if (fit.observations >= kMinGroupObservations) {
      const Weights w = fit_weights(own, global, kProfileSpread);
      fit.priors = priors_from(w, config.price.priors);
      fit.test_global = held_out_mean(own, [&](std::size_t) -> const Weights& { return global; });
      fit.test_own = held_out_mean(own, [&](std::size_t) -> const Weights& { return w; });
      fit.kept = fit.test_observations < kMinHeldOut || fit.test_own >= fit.test_global;
    }
    fit.match_toml = profile_match_toml(config.profiles[p]);
    fit.own = config.profiles[p].price;
    out.push_back(std::move(fit));
  }
  return out;
}

std::string fixed(double value, int decimals) {
  std::ostringstream out;
  out.setf(std::ios::fixed);
  out.precision(decimals);
  out << value;
  return out.str();
}

// To four significant figures.
double rounded(double value) {
  if (value <= 0.0) {
    return 0.0;
  }
  const double magnitude = std::floor(std::log10(value));
  const double scale = std::pow(10.0, 3.0 - magnitude);
  return std::round(value * scale) / scale;
}

std::string weight(double value) { return format_number(rounded(value)); }

// The block fit for people: "bad-print blocks: 30 labels, longest 3 bars".
std::string blocks_text(const BlockFit& b) {
  std::string out = "bad-print blocks: " + std::to_string(b.labels) + " labels";
  if (b.labels > 0) {
    out += ", longest " + std::to_string(b.longest) + " bar" + (b.longest == 1 ? "" : "s");
  }
  if (!b.fitted) {
    out += " (fewer than " + std::to_string(kMinBlockLabels) + ": as configured)";
  }
  return out;
}

// DE-17: a bars report as the code fit sees it.
struct CodeReport {
  std::string series;
  std::string label;
  std::string code;
  Date first;
  Date last;
  double p = 0.0;
};

// Keeps the bars reports of series that have labels (every series', with
// --clean-unlabelled), as the checks make them.
class CodeCollect final : public ResultSink {
 public:
  CodeCollect(std::vector<CodeReport>& out,
              const std::unordered_map<std::string, std::vector<const Label*>>& labelled,
              bool every_series)
      : out_(out), labelled_(labelled), every_series_(every_series) {}

  void series_done(SeriesResult&& result) override {
    const SeriesResult done = std::move(result);
    if (done.kind == SeriesKind::kStatements || done.from_context || done.cross_sectional) {
      return;
    }
    if (!every_series_ && !labelled_.contains(done.id) && !labelled_.contains(done.label)) {
      return;
    }
    for (const Violation& v : done.violations) {
      if (v.check == nullptr || v.rule || !v.date || !CodeCalibration::applies(v.check->code)) {
        continue;
      }
      out_.push_back({done.id, done.label, std::string{v.check->code}, *v.date,
                      v.end_date.value_or(*v.date), v.p_error});
    }
  }

 private:
  std::vector<CodeReport>& out_;
  const std::unordered_map<std::string, std::vector<const Label*>>& labelled_;
  bool every_series_;
};

// What the labels say of a report: an error (a fault label within kSlackDays that
// expects the code), not one (a market fact on its span whose `codes` it falls
// under), or nothing. The fault wins; the weight is the largest among the labels
// of the deciding class. A report on another fault (one whose `expect` names other
// codes) is neither, and is not taken for clean with --clean-unlabelled: it is no
// false positive of its code.
struct CodeJudgement {
  bool labelled = false;
  bool error = false;
  bool other_fault = false;
  double weight = 1.0;
};

CodeJudgement judge_code(const CodeReport& r, const std::vector<const Label*>& labels) {
  CodeJudgement fault;
  CodeJudgement fact;
  for (const Label* l : labels) {
    if (l->about_statements()) {
      continue;
    }
    if (l->label_class == LabelClass::kMarketFact) {
      if (r.last < l->first || r.first > l->last || !r.code.starts_with(l->codes)) {
        continue;
      }
      fact.weight = fact.labelled ? std::max(fact.weight, l->weight) : l->weight;
      fact.labelled = true;
      continue;
    }
    if (r.last.days() < l->first.days() - kSlackDays ||
        r.first.days() > l->last.days() + kSlackDays) {
      continue;
    }
    if (!label_names(*l, r.code)) {
      fault.other_fault = true;
      continue;
    }
    fault.weight = fault.labelled ? std::max(fault.weight, l->weight) : l->weight;
    fault.labelled = true;
    fault.error = true;
  }
  if (fault.labelled) {
    return fault;
  }
  if (fault.other_fault) {
    return {.labelled = false, .error = false, .other_fault = true, .weight = 1.0};
  }
  return fact;
}

// What a profile's fit sets: its priors but those the profile sets itself, which stand;
// with `whole`, over all else the profile's [price] and [priors] set.
PricePatch profile_patch(const ProfilePriors& p, bool whole) {
  PricePatch out = whole ? p.own : PricePatch{};
  const auto set = [](std::optional<double>& target, const std::optional<double>& own,
                      double value) {
    if (!own) {
      target = rounded(value);
    }
  };
  set(out.market_move, p.own.market_move, p.priors.market_move);
  set(out.tick_move, p.own.tick_move, p.priors.tick_move);
  set(out.bad_print, p.own.bad_print, p.priors.bad_print);
  set(out.bad_close, p.own.bad_close, p.priors.bad_close);
  set(out.unreported_split, p.own.unreported_split, p.priors.unreported_split);
  set(out.scale_error, p.own.scale_error, p.priors.scale_error);
  set(out.history_segment, p.own.history_segment, p.priors.history_segment);
  set(out.explained_split, p.own.explained_split, p.priors.explained_split);
  set(out.explained_dividend, p.own.explained_dividend, p.priors.explained_dividend);
  set(out.pending_distribution, p.own.pending_distribution, p.priors.pending_distribution);
  return out;
}

// The settings the fitted calibration would run the checks with, every report kept:
// the fitted priors and hyperparameters and the new price map; no code's own map
// nor ceiling, which is what is being fitted. DQ502 (info by construction, and most
// of a large input's reports) is left out.
Config code_fit_config(const Config& config, const CalibrationReport& report) {
  Config run = config;
  run.severity.info = 0.0;
  run.min_severity = Severity::kInfo;
  run.price.priors = report.after.priors;
  run.price.jump_prob = report.after.jump_prob;
  run.price.jump_scale = report.after.jump_scale;
  run.price.ratio_tolerance = report.after.ratio_tolerance;
  run.price.block_decay = report.after.block_decay;
  run.price.revert_max_bars = report.after.revert_max_bars;
  run.price.p_error_map = report.p_error_map;
  if (report.classes_fitted) {
    run.price.model.price.class_volatility = report.classes.volatility.levels;
    run.price.model.price.thin_volatility = report.classes.volatility.thin;
    run.price.classes = report.price_classes;
    for (Profile& profile : run.profiles) {
      for (const ProfilePriors& p : report.classes.profiles) {
        if (p.kept && p.name == profile.name) {
          profile.price = profile_patch(p, true);
        }
      }
    }
  }
  run.code_calibration = {};
  run.ignore.emplace_back("DQ502");
  return run;
}

std::vector<CodeMapFit> fit_code_maps(const std::vector<Series>& series,
                                      const std::vector<Label>& labels, const Config& run,
                                      const Calendar& calendar, const Context& context,
                                      const CalibrateOptions& options,
                                      std::size_t min_observations) {
  std::unordered_map<std::string, std::vector<const Label*>> by_series;
  for (const Label& l : labels) {
    if (l.series != "*") {
      by_series[l.series].push_back(&l);
    }
  }
  std::vector<CodeReport> reports;
  CodeCollect sink(reports, by_series, options.clean_unlabelled);
  {
    Engine engine(run,
                  {.threads = options.threads,
                   .min_severity = Severity::kInfo,
                   .since = std::nullopt,
                   .as_of = std::nullopt,
                   .calendar = &calendar,
                   .context = &context},
                  sink);
    for (const Series& s : series) {
      if (s.kind != SeriesKind::kStatements) {
        engine.submit(Series{s});
      }
    }
    engine.finish();
  }
  struct CodePoints {
    std::vector<WeightedPoint> train;
    std::vector<WeightedPoint> test;
    std::size_t errors = 0;
    std::size_t train_errors = 0;
  };
  std::map<std::string, CodePoints> by_code;
  for (const CodeReport& r : reports) {
    std::vector<const Label*> own;
    for (const std::string* key : {&r.series, &r.label}) {
      if (const auto it = by_series.find(*key); !key->empty() && it != by_series.end()) {
        own.insert(own.end(), it->second.begin(), it->second.end());
      }
    }
    CodeJudgement j = judge_code(r, own);
    if (!j.labelled) {
      if (!options.clean_unlabelled || j.other_fault) {
        continue;
      }
      j = {.labelled = true, .error = false, .other_fault = false, .weight = 1.0};
    }
    const bool test = is_held_out(r.series, options.holdout);
    CodePoints& points = by_code[r.code];
    const WeightedPoint point{r.p, j.error ? 1.0 : 0.0, j.weight};
    (test ? points.test : points.train).push_back(point);
    points.errors += j.error ? 1 : 0;
    points.train_errors += (j.error && !test) ? 1 : 0;
  }
  std::vector<CodeMapFit> out;
  for (auto& [code, points] : by_code) {
    CodeMapFit fit;
    fit.code = code;
    fit.points = points.train.size() + points.test.size();
    fit.errors = points.errors;
    fit.test_points = points.test.size();
    const std::size_t train_clean = points.train.size() - points.train_errors;
    if (options.isotonic && points.train.size() >= min_observations && points.train_errors >= 2 &&
        train_clean >= 2) {
      fit.map = isotonic_map(points.train);
    }
    std::vector<WeightedPoint> check = points.test.empty() ? points.train : points.test;
    fit.ece_raw = expected_calibration_error(check);
    for (WeightedPoint& point : check) {
      point.x = calibrated(fit.map, point.x);
    }
    fit.ece_mapped = expected_calibration_error(check);
    out.push_back(std::move(fit));
  }
  return out;
}

}  // namespace

std::vector<std::pair<double, double>> isotonic_map(std::vector<WeightedPoint> points,
                                                    std::size_t bins) {
  std::vector<std::pair<double, double>> out;
  if (points.empty() || bins == 0) {
    return out;
  }
  std::stable_sort(points.begin(), points.end(),
                   [](const WeightedPoint& a, const WeightedPoint& b) { return a.x < b.x; });
  // Equal-count bins: (weighted mean x, weighted mean y, weight).
  struct Block {
    double x = 0.0;
    double y = 0.0;
    double n = 0.0;
  };
  std::vector<Block> blocks;
  const std::size_t per = std::max<std::size_t>(1, (points.size() + bins - 1) / bins);
  for (std::size_t i = 0; i < points.size(); i += per) {
    Block b;
    for (std::size_t j = i; j < std::min(points.size(), i + per); ++j) {
      b.x += points[j].weight * points[j].x;
      b.y += points[j].weight * points[j].y;
      b.n += points[j].weight;
    }
    b.x /= b.n;
    b.y /= b.n;
    blocks.push_back(b);
  }
  // Pool adjacent violators.
  std::vector<Block> pooled;
  for (const Block& b : blocks) {
    pooled.push_back(b);
    while (pooled.size() > 1 && pooled[pooled.size() - 2].y > pooled.back().y) {
      const Block top = pooled.back();
      pooled.pop_back();
      Block& prev = pooled.back();
      const double n = prev.n + top.n;
      prev.x = (prev.x * prev.n + top.x * top.n) / n;
      prev.y = (prev.y * prev.n + top.y * top.n) / n;
      prev.n = n;
    }
  }
  // Knots to six decimals, as priors_toml writes them; knots that coincide there
  // become one.
  const auto round6 = [](double v) { return std::round(v * 1e6) / 1e6; };
  for (const Block& b : pooled) {
    const double x = round6(b.x);
    const double y = round6(b.y);
    if (!out.empty() && x <= out.back().first) {
      out.back().second = std::max(out.back().second, y);
      continue;
    }
    out.emplace_back(x, y);
  }
  return out;
}

double expected_calibration_error(const std::vector<WeightedPoint>& points, std::size_t bins) {
  if (points.empty() || bins == 0) {
    return 0.0;
  }
  std::vector<double> p(bins, 0.0);
  std::vector<double> y(bins, 0.0);
  std::vector<double> n(bins, 0.0);
  double total = 0.0;
  for (const WeightedPoint& point : points) {
    const auto b =
        std::min(bins - 1, static_cast<std::size_t>(point.x * static_cast<double>(bins)));
    p[b] += point.weight * point.x;
    y[b] += point.weight * point.y;
    n[b] += point.weight;
    total += point.weight;
  }
  double ece = 0.0;
  for (std::size_t b = 0; b < bins; ++b) {
    if (n[b] > 0.0) {
      ece += std::fabs(p[b] - y[b]) / total;
    }
  }
  return ece;
}

BlockFit fit_blocks(const std::vector<std::pair<int, double>>& blocks, double block_decay,
                    int revert_max_bars) {
  BlockFit fit;
  fit.block_decay = block_decay;
  fit.revert_max_bars = revert_max_bars;
  fit.labels = blocks.size();
  double weight = 0.0;
  double bars = 0.0;
  for (const auto& [k, w] : blocks) {
    fit.longest = std::max(fit.longest, k);
    weight += w;
    bars += w * k;
  }
  if (blocks.size() < kMinBlockLabels) {
    return fit;
  }
  fit.fitted = true;
  // A geometric distribution on 1, 2, ... with P(k) proportional to d^k has mean
  // 1 / (1 - d); its maximum-likelihood d from blocks of mean m is (m - 1) / m. The
  // pseudo-labels add the configured distribution's mean.
  const double n = weight + kBlockPseudoLabels;
  const double total = bars + kBlockPseudoLabels / (1.0 - block_decay);
  fit.block_decay = std::clamp((total - n) / total, 0.01, 0.99);
  int k = std::max(fit.longest, 1);
  while (k < 20 && std::pow(fit.block_decay, k) > 1.0 / (weight + 1.0)) {
    ++k;
  }
  fit.revert_max_bars = k;
  return fit;
}

namespace {

// The series with a volatility of their own to learn from.
std::vector<SeriesVolatility> usable(const std::vector<std::optional<SeriesVolatility>>& all) {
  std::vector<SeriesVolatility> out;
  for (const auto& v : all) {
    if (v && v->volatility > 0.0) {
      out.push_back(*v);
    }
  }
  return out;
}

// `fitted`, and with `grid` each setting of the jumps and the ratio tolerance too.
std::vector<Hyper> settings_tried(const Hyper& fitted, bool grid) {
  std::vector<Hyper> out = {fitted};
  if (!grid) {
    return out;
  }
  for (const double jp : {0.01, 0.02, 0.03, 0.05}) {
    for (const double js : {4.0, 6.0, 8.0}) {
      for (const double rt : {0.005, 0.01, 0.02}) {
        out.push_back({jp, js, rt, fitted.block_decay, fitted.revert_max_bars});
      }
    }
  }
  return out;
}

}  // namespace

CalibrationReport calibrate(const std::vector<Series>& series, const std::vector<Label>& labels,
                            const Config& config, const Calendar& calendar, const Context& context,
                            const CalibrateOptions& options) {
  CalibrationReport report;
  report.labels = labels.size();
  // The labels the fit uses, under [calibration] unverified (DE-02).
  const FitLabels kept = fit_labels(labels, config.calibration);
  report.unverified = kept.unverified;
  report.excluded = kept.excluded;
  report.unverified_rule = unverified_text(config.calibration);
  report.price_labels = static_cast<std::size_t>(
      std::count_if(kept.labels.begin(), kept.labels.end(),
                    [](const Label& l) { return allowed_for(l).has_value(); }));
  report.version = options.version;
  Config run = config;  // what the checks run with, as the fit goes
  Collector collector(series, kept.labels, run, calendar, context, options);
  const PricePriors& base = config.price.priors;
  const Weights w0 = log_weights(base);
  const Hyper given{config.price.jump_prob, config.price.jump_scale, config.price.ratio_tolerance,
                    config.price.block_decay, config.price.revert_max_bars};
  // DE-13: the block length, from the labelled blocks, before the grid: the bars
  // after a candidate are scored with it.
  report.blocks = fit_blocks(labelled_blocks(series, kept.labels), config.price.block_decay,
                             config.price.revert_max_bars);

  // As configured.
  const std::vector<Observation> before_obs = collector.collect(given, base);
  report.before = evaluate(before_obs, w0, w0, given, base);
  report.matched_labels = collector.matched_labels();

  // First the class volatilities (DE-32): no label plays a part in them.
  report.classes_fitted = options.classes;
  std::vector<std::optional<SeriesVolatility>> volatilities;
  if (options.classes) {
    volatilities = series_volatilities(series, config, calendar, context, options);
    report.classes.volatility = fit_volatility(usable(volatilities), config.price.model.price);
    run.price.model.price.class_volatility = report.classes.volatility.levels;
    run.price.model.price.thin_volatility = report.classes.volatility.thin;
  }
  Hyper fitted = given;
  fitted.block_decay = report.blocks.block_decay;
  fitted.revert_max_bars = report.blocks.revert_max_bars;
  std::vector<Observation> best_obs;
  Weights best_w = w0;
  double best_score = kNegInf;
  // Each setting of the grid, the priors fitted to it; the best by the mean
  // penalized log-likelihood of the training observations (the grid's settings
  // can score slightly different sets of moves).
  for (const Hyper& hyper : settings_tried(fitted, options.grid)) {
    std::vector<Observation> obs = collector.collect(hyper, base);
    const Weights w = fit_weights(obs, w0);
    const Objective o = objective(obs, w, w0, false, nullptr);
    const double score = o.count > 0 ? o.value / o.weight : kNegInf;
    ++report.settings_tried;
    if (score > best_score) {
      best_score = score;
      best_obs = std::move(obs);
      best_w = w;
      report.after = evaluate(best_obs, w, w0, hyper, base);
    }
  }
  Hyper best{report.after.jump_prob, report.after.jump_scale, report.after.ratio_tolerance,
             report.after.block_decay, report.after.revert_max_bars};
  // The configured settings stand where the fit does worse on the held-out labels.
  const auto held = static_cast<std::size_t>(
      std::count_if(best_obs.begin(), best_obs.end(), [](const Observation& o) { return o.test; }));
  if (held >= kMinHeldOut) {
    std::vector<Observation> obs = collector.collect(fitted, base);
    const Fit configured = evaluate(obs, w0, w0, fitted, base);
    if (configured.test_mean_log_lik > report.after.test_mean_log_lik) {
      report.configured_kept = true;
      report.after = configured;
      best_obs = std::move(obs);
      best_w = w0;
      best = fitted;
    }
  }

  // Then what differs by class and by profile, each pooled toward the global fit.
  std::vector<Weights> profile_weights(config.profiles.size(), best_w);
  std::vector<std::optional<std::size_t>> owner(series.size());
  const auto weights = [&](std::size_t i) -> const Weights& {
    return owner[i] ? profile_weights[*owner[i]] : best_w;
  };
  if (options.classes) {
    ClassFit& classes = report.classes;
    classes.test_global = report.after.test_mean_log_lik;
    run.price.classes = classes_of(config.price.classes, classes, false);
    best_obs = collector.collect(best, base);
    classes.test_classes = held_out_mean(best_obs, weights);
    if (options.grid) {
      const std::vector<JumpTrial> trials = try_jumps(collector, best, base, best_w, volatilities);
      const PriceClasses without = run.price.classes;
      PriceClasses kept_classes = without;
      const auto attempt = [&](double spread) {
        ClassFit fit = classes;
        fit.jumps = fit_jumps(trials, best, spread);
        if (fit.jumps.empty()) {
          return;
        }
        run.price.classes = classes_of(config.price.classes, fit, true);
        std::vector<Observation> obs = collector.collect(best, base);
        const double test = held_out_mean(obs, weights);
        if (held < kMinHeldOut || test > classes.test_classes) {
          classes.jumps = std::move(fit.jumps);
          classes.jumps_spread = spread;
          classes.test_classes = test;
          kept_classes = run.price.classes;
          best_obs = std::move(obs);
        }
      };
      if (held < kMinHeldOut) {
        attempt(kDefaultJumpSpread);
      } else {
        std::for_each(kJumpSpreads.begin(), kJumpSpreads.end(), attempt);
      }
      run.price.classes = kept_classes;
    }
    report.price_classes = run.price.classes;
    owner = owners(series, config, context);
    classes.profiles = fit_profiles(best_obs, config, owner, best_w);
    for (const ProfilePriors& p : classes.profiles) {
      if (p.kept) {
        const auto at = std::find_if(config.profiles.begin(), config.profiles.end(),
                                     [&p](const Profile& q) { return q.name == p.name; });
        profile_weights[static_cast<std::size_t>(at - config.profiles.begin())] =
            log_weights(p.priors);
      }
    }
    classes.test_profiles = held_out_mean(best_obs, weights);
  }
  report.observations = best_obs.size();
  report.errors = static_cast<std::size_t>(std::count_if(
      best_obs.begin(), best_obs.end(), [](const Observation& o) { return o.error; }));
  report.test_observations = static_cast<std::size_t>(
      std::count_if(best_obs.begin(), best_obs.end(), [](const Observation& o) { return o.test; }));

  // The p_error map, from the training observations; calibration error on the
  // held-out ones (all, without a hold-out).
  const bool held_out = report.test_observations > 0;
  std::vector<WeightedPoint> train;
  std::vector<WeightedPoint> check_before;
  std::vector<WeightedPoint> check_raw;
  for (const Observation& o : best_obs) {
    if (!o.test) {
      train.push_back({p_error(o, weights(o.series)), o.error ? 1.0 : 0.0, o.weight});
    }
    if (o.test == held_out) {
      check_raw.push_back({p_error(o, weights(o.series)), o.error ? 1.0 : 0.0, o.weight});
    }
  }
  for (const Observation& o : before_obs) {
    if (o.test == held_out) {
      check_before.push_back(
          {calibrated(config.price.p_error_map, p_error(o, w0)), o.error ? 1.0 : 0.0, o.weight});
    }
  }
  if (options.isotonic) {
    report.p_error_map = isotonic_map(train);
  }
  for (WeightedPoint& point : check_raw) {
    point.x = calibrated(report.p_error_map, point.x);
  }
  report.ece_before = expected_calibration_error(check_before);
  report.ece_after = expected_calibration_error(check_raw);
  // DE-17: each bars code's own map, on its reports as the fitted settings make
  // them.
  report.min_code_observations = config.calibration.min_code_observations;
  report.code_maps = fit_code_maps(series, kept.labels, code_fit_config(config, report), calendar,
                                   context, options, config.calibration.min_code_observations);
  return report;
}

namespace {

// The classes and profiles for people, a line each.
std::string classes_text(const CalibrationReport& r) {
  const ClassFit& c = r.classes;
  const VolatilityFit& v = c.volatility;
  const auto stands = [](bool kept) { return kept ? std::string{} : std::string{" (not kept)"}; };
  std::string out = "class volatilities: " + std::to_string(v.series) + " series";
  if (v.test_series > 0) {
    out += ", " + std::to_string(v.test_series) + " held out, their error in logs " +
           fixed(v.error_before, 3) + " as configured, " + fixed(v.error_table, 3) +
           " with the table fitted" + stands(v.table_kept);
    if (!v.classes.empty()) {
      out += ", " + fixed(v.error_classes, 3) + " by class" + stands(v.classes_kept);
    }
  }
  out += "\nclass jumps: ";
  out += c.jumps.empty()
             ? std::string{"none (too few labels, or no better held out)"}
             : std::to_string(c.jumps.size()) + " classes, spread " + format_number(c.jumps_spread);
  out += "\n";
  if (r.test_observations > 0) {
    out += "mean log P(label | evidence), held out: " + fixed(c.test_global, 4) +
           " with the global fit, " + fixed(c.test_classes, 4) + " by class, " +
           fixed(c.test_profiles, 4) + " with the profiles' priors\n";
  }
  for (const ProfilePriors& p : c.profiles) {
    out += "profile " + p.name + ": " + std::to_string(p.observations) + " observations";
    if (p.observations < kMinGroupObservations) {
      out += ", too few for priors of its own\n";
      continue;
    }
    if (p.test_observations > 0) {
      out += "; held out (" + std::to_string(p.test_observations) + ") " + fixed(p.test_global, 4) +
             " with the global priors, " + fixed(p.test_own, 4) + " with its own";
    }
    out += stands(p.kept) + "\n";
  }
  return out;
}

// [price.model]'s fitted table, [price.classes] and each profile's priors (DE-32).
std::string classes_toml(const CalibrationReport& r, const std::string& model_lines) {
  std::string out = "\n";
  std::istringstream lines(classes_text(r));
  for (std::string line; std::getline(lines, line);) {
    out += "# " + line + "\n";
  }
  const VolatilityFit& v = r.classes.volatility;
  out += "\n[price.model]\nclass_volatility = [";
  for (std::size_t i = 0; i < v.levels.size(); ++i) {
    out += (i == 0 ? "" : ", ") + weight(v.levels.at(i));
  }
  out += "]\nthin_volatility = " + weight(v.thin) + "\n" + model_lines;
  for (const auto& [name, cls] : r.price_classes) {
    out += "\n[price.classes.\"" + name + "\"]\n";
    for (const auto& [key, value] :
         {std::pair{"volatility", cls.volatility}, std::pair{"jump_prob", cls.jump_prob},
          std::pair{"jump_scale", cls.jump_scale}}) {
      if (value) {
        out += std::string{key} + " = " + weight(*value) + "\n";
      }
    }
  }
  for (const ProfilePriors& p : r.classes.profiles) {
    if (p.kept) {
      out += p.match_toml + profile_priors_toml(p.name, profile_patch(p, false));
    }
  }
  return out;
}

}  // namespace

std::string priors_toml(const CalibrationReport& r, const std::string& model_lines) {
  const PricePriors& p = r.after.priors;
  std::string out;
  out += "# Written by `dorq calibrate` (dorq " + std::string{build_info().version} +
         "). Include it from a\n";
  out += "# config file: include = \"priors.toml\". See doc/calibration.md.\n#\n";
  out += "# labels: " + std::to_string(r.labels) + ", of which " + std::to_string(r.price_labels) +
         " about price moves and " + std::to_string(r.matched_labels) + " matching a scored move\n";
  out += "# unverified labels: " + std::to_string(r.unverified) + " (" + r.unverified_rule + ": " +
         std::to_string(r.excluded) + " left out)\n";
  out += "# observations: " + std::to_string(r.observations) + " (" + std::to_string(r.errors) +
         " errors), " + std::to_string(r.test_observations) + " held out\n";
  out += "# settings tried: " + std::to_string(r.settings_tried) + "\n";
  out += "# mean log P(label | evidence), training: " + fixed(r.before.mean_log_lik, 4) +
         " before, " + fixed(r.after.mean_log_lik, 4) + " after\n";
  if (r.test_observations > 0) {
    out += "# mean log P(label | evidence), held out: " + fixed(r.before.test_mean_log_lik, 4) +
           " before, " + fixed(r.after.test_mean_log_lik, 4) + " after\n";
  }
  if (r.configured_kept) {
    out += "# the configured priors and jumps stand: the fit does worse on the held-out labels\n";
  }
  out += "# expected calibration error of p_error: " + fixed(r.ece_before, 4) + " before, " +
         fixed(r.ece_after, 4) + " after\n";
  out += "\n[price]\n";
  out += "jump_prob = " + format_number(r.after.jump_prob) + "\n";
  out += "jump_scale = " + format_number(r.after.jump_scale) + "\n";
  out += "ratio_tolerance = " + format_number(r.after.ratio_tolerance) + "\n";
  out += "# " + blocks_text(r.blocks) + "\n";
  out += "block_decay = " + weight(r.after.block_decay) + "\n";
  out += "revert_max_bars = " + std::to_string(r.after.revert_max_bars) + "\n";
  out += "\n[priors]\n";
  const std::array<std::pair<const char*, double>, 10> priors = {{
      {"market_move", p.market_move},
      {"tick_move", p.tick_move},
      {"bad_print", p.bad_print},
      {"bad_close", p.bad_close},
      {"unreported_split", p.unreported_split},
      {"scale_error", p.scale_error},
      {"history_segment", p.history_segment},
      {"explained_split", p.explained_split},
      {"explained_dividend", p.explained_dividend},
      {"pending_distribution", p.pending_distribution},
  }};
  for (const auto& [name, value] : priors) {
    out += std::string{name} + " = " + weight(value) + "\n";
  }
  if (r.classes_fitted) {
    out += classes_toml(r, model_lines);
  }
  out += "\n[calibration]\nversion = \"" + r.version + "\"\np_error_map = [";
  for (std::size_t i = 0; i < r.p_error_map.size(); ++i) {
    out += (i == 0 ? "\n  [" : ",\n  [") + fixed(r.p_error_map[i].first, 6) + ", " +
           fixed(r.p_error_map[i].second, 6) + "]";
  }
  out += r.p_error_map.empty() ? "]\n" : ",\n]\n";
  // DE-17: the bars codes' own maps. A code with too few judged reports keeps its
  // ceiling ([calibration.ceiling]) and is listed in a comment.
  if (!r.code_maps.empty()) {
    out += "\n# Each bars code's own map (DE-17), on the reports a label judges; expected\n";
    out += "# calibration error " +
           std::string{r.test_observations > 0 ? "held out" : "on training"} +
           ", as reported -> through the map.\n# A code needs " +
           std::to_string(r.min_code_observations) +
           " training points and two of each outcome; one without keeps its ceiling.\n";
    out += "[calibration.codes]\n";
    for (const CodeMapFit& fit : r.code_maps) {
      out += "# " + fit.code + ": " + std::to_string(fit.points) + " judged (" +
             std::to_string(fit.errors) + " errors), " + std::to_string(fit.test_points) +
             " held out";
      if (fit.map.empty()) {
        out += "; too few for a map of its own\n";
        continue;
      }
      out += "; ECE " + fixed(fit.ece_raw, 4) + " -> " + fixed(fit.ece_mapped, 4) + "\n";
      out += fit.code + " = [";
      for (std::size_t i = 0; i < fit.map.size(); ++i) {
        out += (i == 0 ? "\n  [" : ",\n  [") + fixed(fit.map[i].first, 6) + ", " +
               fixed(fit.map[i].second, 6) + "]";
      }
      out += ",\n]\n";
    }
  }
  return out;
}

std::string calibration_summary(const CalibrationReport& r) {
  std::string out;
  out += "labels: " + std::to_string(r.labels) + " (" + std::to_string(r.price_labels) +
         " about price moves, " + std::to_string(r.matched_labels) + " matched)\n";
  out += "unverified labels: " + std::to_string(r.unverified) + " (" + r.unverified_rule + ": " +
         std::to_string(r.excluded) + " left out)\n";
  out += "observations: " + std::to_string(r.observations) + " (" + std::to_string(r.errors) +
         " errors, " + std::to_string(r.test_observations) + " held out)\n";
  out += "settings tried: " + std::to_string(r.settings_tried) + "; chosen jump_prob " +
         format_number(r.after.jump_prob) + ", jump_scale " + format_number(r.after.jump_scale) +
         ", ratio_tolerance " + format_number(r.after.ratio_tolerance) + "\n";
  out += "mean log P(label | evidence): " + fixed(r.before.mean_log_lik, 4) + " -> " +
         fixed(r.after.mean_log_lik, 4);
  if (r.test_observations > 0) {
    out += " (held out: " + fixed(r.before.test_mean_log_lik, 4) + " -> " +
           fixed(r.after.test_mean_log_lik, 4) + ")";
  }
  out += "\nexpected calibration error: " + fixed(r.ece_before, 4) + " -> " +
         fixed(r.ece_after, 4) + "\n";
  out += blocks_text(r.blocks) + "; block_decay " + format_number(r.before.block_decay) + " -> " +
         weight(r.after.block_decay) + ", revert_max_bars " +
         std::to_string(r.before.revert_max_bars) + " -> " +
         std::to_string(r.after.revert_max_bars) + "\n";
  if (r.configured_kept) {
    out += "the configured priors and jumps stand: the fit does worse on the held-out labels\n";
  }
  if (r.classes_fitted) {
    out += classes_text(r);
  }
  for (const CodeMapFit& fit : r.code_maps) {
    out += fit.code + ": " + std::to_string(fit.points) + " judged (" + std::to_string(fit.errors) +
           " errors)" +
           (fit.map.empty() ? std::string{", too few for a map"}
                            : ", map fitted, ECE " + fixed(fit.ece_raw, 4) + " -> " +
                                  fixed(fit.ece_mapped, 4)) +
           "\n";
  }
  return out;
}

}  // namespace dorq
