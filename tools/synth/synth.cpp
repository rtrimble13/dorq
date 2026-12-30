// dorq-synth: synthetic market data with labelled faults, and a scorer for dorq's
// output against the labels. See tools/synth/README.md.
//
//   dorq-synth provenance [--seed N] --out DIR   bars with source and load-date columns (DE-22)
//   dorq-synth feeds [--seed N] --out DIR        thin funds, a partial feed outage, a family split
//   (DE-21) dorq-synth generate [--seed N] --out DIR     writes DIR/bars.csv, points.csv,
//   labels.csv,
//                                                labels.jsonl, actions.csv, meta.csv, market.csv
//   dorq-synth statements [--seed N] --out DIR   writes DIR/statements.csv, items.csv,
//                                                actions.csv, meta.csv, labels.csv, labels.jsonl
//   dorq-synth verify-statements --dir DIR --config F
//   dorq-synth newest [--seed N] --out DIR       writes DIR/end.csv, later.csv, labels.csv:
//                                                events on the newest bars (DE-13)
//   dorq-synth score --labels F --results F [--gates F] [--verbose]
//
// The generator draws from its own PRNG (xoshiro256**) and its own normal and t
// samplers, so a seed gives the same data with any C++ library.

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <numbers>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "dorq/calendar.hpp"
#include "dorq/date.hpp"
#include "dorq/number.hpp"
#include "io/csv.hpp"
#include "rng.hpp"
#include "statements.hpp"

namespace {

using dorq::Date;

using synth::Rng;

// ---------------------------------------------------------------------------
// Generation

// kFund: a quiet fund or ETF (the newest-bar universe), with no earnings.
enum class Class : std::uint8_t { kLiquid, kMid, kThin, kPenny, kSixteenths, kFund };

struct Bar {
  Date date;
  double open = 0, high = 0, low = 0, close = 0, volume = 0;
  bool present = true;
};

struct Label {
  Label(std::string id, Date from, Date to, std::string what, std::string code, std::string prefix)
      : series(std::move(id)),
        first(from),
        last(to),
        kind(std::move(what)),
        expect(std::move(code)),
        codes(std::move(prefix)) {}

  std::string series;  // "*" for every series
  Date first;
  Date last;
  std::string kind;
  std::string expect;  // the code dorq should report; empty for a hard negative
  std::string codes;   // hard negatives: the code prefix a report would be wrong under
  // Statements: what the label covers; empty covers every one.
  std::string statement;
  std::string period_type;
  std::string version;
  std::string item;
};

// A row of actions.csv: a split (numerator new shares for denominator old) or a
// cash dividend.
struct Action {
  std::string series;
  Date ex_date;
  bool split = true;
  double numerator = 1.0;
  double denominator = 1.0;
  double amount = 0.0;
};

struct SeriesPlan {
  std::string id;
  std::string peer_group;  // meta.csv
  Class cls = Class::kLiquid;
  double price = 50.0;
  double vol = 0.02;
  double volume = 1e6;
  double beta = 1.0;
  std::vector<Bar> bars;
};

double round_to(double value, double grid) {
  return std::round(value / grid) * grid + 0.0;  // + 0.0: no "-0"
}

// A price as an exporter writes it: fixed decimals for its grid.
std::string price_text(double price, Class cls) {
  int decimals = price >= 1.0 ? 2 : 4;
  if (cls == Class::kPenny) {
    decimals = 2;
  }
  std::ostringstream out;
  out.setf(std::ios::fixed);
  out.precision(decimals);
  out << price;
  return out.str();
}

// The grid a class's prices are quoted on, at `price`.
double grid_of(double price, Class cls) {
  switch (cls) {
    case Class::kPenny:
      return 0.01;
    case Class::kSixteenths:
      return 0.0625;
    default:
      return price >= 1.0 ? 0.01 : 0.0001;
  }
}

double round_price(double price, Class cls) {
  switch (cls) {
    case Class::kPenny:
      return std::max(0.01, round_to(price, 0.01));
    case Class::kSixteenths:
      return std::max(0.0625, round_to(price, 0.0625));
    default:
      return price >= 1.0 ? round_to(price, 0.01) : round_to(price, 0.0001);
  }
}

using Pool = std::vector<SeriesPlan*>;

// A split: `after` new shares for `before` old ones.
struct SplitShares {
  double after = 1.0;
  double before = 1.0;
};

// A bar picked for a split, and the split.
struct SplitPick {
  SeriesPlan* plan = nullptr;
  std::size_t t = 0;
  SplitShares ratio;
};

void apply_split(SeriesPlan& plan, std::size_t from, double price_factor);

namespace classes {
struct Spec;
}

class Generator {
 public:
  explicit Generator(std::uint64_t seed) : rng_(seed), calendar_(dorq::CalendarKind::kXnys) {}
  // For `bench`: bars only, with `prefix` before each series id and no header.
  Generator(std::uint64_t seed, std::string prefix) : Generator(seed) {
    prefix_ = std::move(prefix);
  }

  struct Outputs {
    std::ostream& bars;
    std::ostream& points;
    std::ostream& labels;
    std::ostream& labels_jsonl;
    std::ostream& actions;
    std::ostream& meta;
    std::ostream& market;
  };
  void run(const Outputs& out);

  // The newest-bar universe (DE-13): each series ends with an event on one of its
  // last provisional_bars bars. `end` is the universe as of that night; `later`
  // the same series kLaterSessions sessions on, when the bars after are in.
  struct NewestOutputs {
    std::ostream& end;
    std::ostream& later;
    std::ostream& labels;
  };
  void run_newest(const NewestOutputs& out);

  // The provenance universe (DE-22): bars with a source and a load date. Histories
  // stitched from two sources at different levels, an era of another source's
  // bars, and a block filled late with carries; and their hard negatives.
  // `plain` is the same bars without the two columns.
  struct ProvenanceOutputs {
    std::ostream& bars;
    std::ostream& plain;
    std::ostream& labels;
  };
  void run_provenance(const ProvenanceOutputs& out);

  // The feeds universe (DE-21): thin funds whose bars a healthy feed leaves out on
  // the sessions nothing traded, a partial feed outage across some of them, and a
  // family that splits on the last bar; half days and thin market days as hard
  // negatives.
  struct FeedsOutputs {
    std::ostream& bars;
    std::ostream& meta;
    std::ostream& labels;
  };
  void run_feeds(const FeedsOutputs& out);

  // The classes universe (DE-32): seven classes of security that move by different
  // amounts, with meta.csv's asset type and leverage, half of them listed lately.
  struct ClassesOutputs {
    std::ostream& bars;
    std::ostream& meta;
    std::ostream& labels;
    std::ostream& labels_jsonl;
  };
  void run_classes(const ClassesOutputs& out);
  void class_series(const classes::Spec& spec, const std::string& id,
                    const std::vector<Date>& dates, std::ostream& bars);

 private:
  // What one night's events in the newest-bar universe have used: a series per
  // split ratio, and per decimal slip or scale, so that none is a cohort (DQ601).
  struct NewestNights {
    std::set<std::pair<std::size_t, double>> splits;  // (bar, price factor)
    std::set<std::pair<std::size_t, double>> slips;
    int evident = 0;
  };
  // Series `plan`'s event of kind `kind` (0 to 4), from bar t, the end view's last
  // bar `end` or one or two before it.
  void newest_event(SeriesPlan& plan, std::size_t kind, std::size_t t, std::size_t end,
                    const std::vector<Date>& dates, NewestNights& nights);

  [[nodiscard]] std::vector<Date> sessions(Date from, int count) const {
    std::vector<Date> out;
    for (Date d = from; static_cast<int>(out.size()) < count; d = Date::from_days(d.days() + 1)) {
      if (calendar_.is_session(d)) {
        out.push_back(d);
      }
    }
    return out;
  }

  void simulate(SeriesPlan& plan, const std::vector<Date>& dates, const std::vector<double>& market,
                std::size_t crash_index);
  void inject(std::vector<SeriesPlan>& universe);
  void inject_bad_prints(Pool& tradable);
  void inject_bad_closes(Pool& tradable);
  void inject_splits(Pool& tradable);
  void inject_scale_eras(Pool& tradable);
  void inject_segments(Pool& thin_or_mid);
  void inject_outages(Pool& liquid);
  void inject_flat_bars(Pool& liquid);
  void inject_volume_units(Pool& liquid);
  void inject_zero_volume_moves(Pool& liquid);
  void inject_stale(Pool& tradable);
  void rates(const std::vector<Date>& dates, std::ostream& points);
  void inject_failed_load(Pool& liquid);
  void inject_actions(std::vector<SeriesPlan>& universe);
  void inject_family_split(Pool& liquid);
  // DE-14's cases, drawn last so that every draw before them is as it was.
  void inject_de14(std::vector<SeriesPlan>& universe);
  void inject_indicative_quotes(Pool& thin);
  void inject_real_flats(Pool& mid);
  void inject_dividend_cases(Pool& liquid);
  void inject_moved_marks(std::vector<SeriesPlan>& universe);
  void splits_on_file(Pool& tradable, Pool& thin);
  void wrong_splits(Pool& tradable);
  void dividends(Pool& liquid);
  std::optional<SplitPick> pick_split(Pool& tradable, std::size_t extra);
  void file_split(const SeriesPlan& plan, Date ex, SplitShares ratio);
  void split_hard_negative(const SeriesPlan& plan, std::size_t t, const char* kind);
  SeriesPlan& any(Pool& from);
  void label(const SeriesPlan& plan, std::size_t first, std::size_t last, const char* kind,
             const char* expect);
  std::size_t pick_bar(const SeriesPlan& plan, std::size_t margin);
  bool reserve(const std::string& id, std::size_t from, std::size_t to);
  bool is_free(const std::string& id, std::size_t from, std::size_t to);

  Rng rng_;
  std::string prefix_;
  dorq::Calendar calendar_;
  std::vector<Label> labels_;
  std::vector<Action> actions_;
  std::map<std::string, std::vector<std::pair<std::size_t, std::size_t>>> used_;
};

void Generator::simulate(SeriesPlan& plan, const std::vector<Date>& dates,
                         const std::vector<double>& market, std::size_t crash_index) {
  const std::size_t n = dates.size();
  const double alpha = 0.06;
  const double garch_beta = 0.92;
  const double target = plan.vol * plan.vol;
  double variance = target;
  double log_price = std::log(plan.price);
  double prev_close = plan.price;
  double volume_state = 0.0;
  double surge = 0.0;  // extra log volume, decaying after an earnings day
  const bool thin = plan.cls == Class::kThin;
  // Earnings: two to four large reactions over the history.
  std::set<std::size_t> earnings;
  if (plan.cls == Class::kLiquid || plan.cls == Class::kMid) {
    const int count = rng_.integer(2, 4);
    for (int i = 0; i < count; ++i) {
      earnings.insert(static_cast<std::size_t>(rng_.integer(40, static_cast<int>(n) - 40)));
    }
  }
  plan.bars.clear();
  for (std::size_t t = 0; t < n; ++t) {
    const double z = rng_.t4();
    double r = std::sqrt(variance) * z;
    if (plan.cls != Class::kSixteenths) {
      r += plan.beta * market[t];
    }
    double gap_share = rng_.uniform();
    double day_surge = 0.0;
    if (earnings.contains(t)) {
      used_[plan.id].emplace_back(t, t);  // faults keep clear of earnings days
      const double size = rng_.uniform(0.08, plan.cls == Class::kLiquid ? 0.25 : 0.35);
      r += (rng_.chance(0.5) ? 1.0 : -1.0) * std::log1p(size);
      day_surge = std::log(rng_.uniform(3.0, 10.0));
      surge = 0.7;
      gap_share = rng_.uniform(0.7, 1.0);
      labels_.emplace_back(plan.id, dates[t], dates[t], "hn_earnings", "", "DQ2");
    }
    if (t == crash_index) {
      day_surge = std::max(day_surge, std::log(rng_.uniform(2.5, 5.0)));
      surge = std::max(surge, 0.5);
    }
    const double eps = r - (plan.cls != Class::kSixteenths ? plan.beta * market[t] : 0.0);
    variance = target * (1.0 - alpha - garch_beta) + alpha * eps * eps + garch_beta * variance;
    variance = std::min(variance, 25.0 * target);
    log_price += r;
    volume_state = 0.7 * volume_state + 0.35 * rng_.normal();
    surge *= 0.8;
    const double log_volume = std::log(plan.volume) + volume_state +
                              0.3 * std::fabs(r) / std::sqrt(target) + surge + day_surge;

    Bar bar;
    bar.date = dates[t];
    // Thin names: many sessions without a bar, and carry bars with no trade.
    if (thin && rng_.chance(0.3)) {
      bar.present = false;
      plan.bars.push_back(bar);
      continue;
    }
    const double close = round_price(std::exp(log_price), plan.cls);
    if (thin && rng_.chance(0.15)) {
      bar.open = bar.high = bar.low = bar.close = prev_close;
      bar.volume = 0.0;
      plan.bars.push_back(bar);
      continue;
    }
    const double open = round_price(
        prev_close * std::exp(gap_share * (std::log(close) - std::log(prev_close))), plan.cls);
    const double spread = 0.5 * std::sqrt(variance);
    bar.close = close;
    bar.open = open;
    bar.high =
        round_price(std::max(open, close) * std::exp(std::fabs(rng_.normal()) * spread), plan.cls);
    bar.low =
        round_price(std::min(open, close) * std::exp(-std::fabs(rng_.normal()) * spread), plan.cls);
    bar.high = std::max({bar.high, open, close});
    bar.low = std::min({bar.low, open, close});
    // A traded day's prints land on both sides of the spread: the range spans a
    // tick most days, however quiet (it matters on a coarse grid).
    const double tick = grid_of(close, plan.cls);
    if (rng_.chance(0.7)) {
      bar.high = std::max(bar.high, round_price(std::max(open, close) + tick, plan.cls));
    }
    if (rng_.chance(0.7) && std::min(open, close) > tick) {
      bar.low = std::min(bar.low, round_price(std::min(open, close) - tick, plan.cls));
    }
    bar.volume = std::round(std::exp(log_volume));
    prev_close = close;
    plan.bars.push_back(bar);
  }
}

bool Generator::is_free(const std::string& id, std::size_t from, std::size_t to) {
  return std::none_of(used_[id].begin(), used_[id].end(), [&](const auto& range) {
    return from <= range.second + 60 && range.first <= to + 60;
  });
}

bool Generator::reserve(const std::string& id, std::size_t from, std::size_t to) {
  if (!is_free(id, from, to)) {
    return false;
  }
  used_[id].emplace_back(from, to);
  return true;
}

std::size_t Generator::pick_bar(const SeriesPlan& plan, std::size_t margin) {
  const auto n = static_cast<int>(plan.bars.size());
  return static_cast<std::size_t>(
      rng_.integer(static_cast<int>(margin), n - 1 - static_cast<int>(margin)));
}

// A multiplier for a bad value: a decimal slip, or a plausible-looking wrong price.
double bad_factor(Rng& rng) {
  if (rng.chance(0.5)) {
    static constexpr std::array<double, 4> kSlips = {10.0, 0.1, 100.0, 0.01};
    return kSlips.at(static_cast<std::size_t>(rng.integer(0, 3)));
  }
  const double size = rng.log_uniform(1.35, 2.5);
  return rng.chance(0.5) ? size : 1.0 / size;
}

// Every price of a bar multiplied by `factor`, back on the grid.
void scale_bar(Bar& bar, double factor, Class cls) {
  bar.open = round_price(bar.open * factor, cls);
  bar.high = round_price(bar.high * factor, cls);
  bar.low = round_price(bar.low * factor, cls);
  bar.close = round_price(bar.close * factor, cls);
}

SeriesPlan& Generator::any(Pool& from) {
  return *from.at(static_cast<std::size_t>(rng_.integer(0, static_cast<int>(from.size()) - 1)));
}

void Generator::label(const SeriesPlan& plan, std::size_t first, std::size_t last, const char* kind,
                      const char* expect) {
  labels_.emplace_back(plan.id, plan.bars[first].date, plan.bars[last].date, kind, expect, "");
}

// Bad prints: one to three bars off, then back.
void Generator::inject_bad_prints(Pool& tradable) {
  for (int done = 0; done < 30;) {
    SeriesPlan& plan = any(tradable);
    const std::size_t t = pick_bar(plan, 50);
    std::size_t k = 1;
    if (!rng_.chance(0.6)) {
      k = rng_.chance(0.6) ? 2 : 3;
    }
    if (!reserve(plan.id, t, t + k)) {
      continue;
    }
    const double factor = bad_factor(rng_);
    for (std::size_t i = t; i < t + k; ++i) {
      scale_bar(plan.bars[i], factor, plan.cls);
      plan.bars[i].volume = std::round(plan.bars[i].volume * rng_.uniform(0.2, 1.0));
    }
    label(plan, t, t + k - 1, "bad_print", "DQ201");
    ++done;
  }
}

// Only the close wrong.
void Generator::inject_bad_closes(Pool& tradable) {
  for (int done = 0; done < 12;) {
    SeriesPlan& plan = any(tradable);
    const std::size_t t = pick_bar(plan, 50);
    if (!reserve(plan.id, t, t)) {
      continue;
    }
    plan.bars[t].close = round_price(plan.bars[t].close * bad_factor(rng_), plan.cls);
    label(plan, t, t, "bad_close", "DQ204");
    ++done;
  }
}

// Splits the data does not record: the raw price changes level, volume inversely.
void Generator::inject_splits(Pool& tradable) {
  struct Split {
    double after = 1.0;
    double before = 1.0;
  };
  // Forward splits bring a high price down; reverse splits lift a low one.
  static constexpr std::array<Split, 6> kForward = {
      {{2, 1}, {2, 1}, {2, 1}, {3, 1}, {3, 2}, {4, 1}}};
  static constexpr std::array<Split, 3> kReverse = {{{1, 10}, {1, 5}, {1, 20}}};
  for (int done = 0; done < 16;) {
    SeriesPlan& plan = any(tradable);
    const std::size_t t = pick_bar(plan, 60);
    const double price = plan.bars[t - 1].close;
    if ((price < 25.0 && price >= 8.0) || !plan.bars[t - 1].present ||
        !reserve(plan.id, t, plan.bars.size())) {
      continue;
    }
    const Split split = price >= 25.0 ? kForward.at(static_cast<std::size_t>(rng_.integer(0, 5)))
                                      : kReverse.at(static_cast<std::size_t>(rng_.integer(0, 2)));
    const double price_factor = split.before / split.after;
    for (std::size_t i = t; i < plan.bars.size(); ++i) {
      scale_bar(plan.bars[i], price_factor, plan.cls);
      plan.bars[i].volume = std::round(plan.bars[i].volume / price_factor);
    }
    label(plan, t, t, "unreported_split", "DQ203");
    ++done;
  }
}

// Eras stored at the wrong scale; and a scale change that runs to the end.
void Generator::inject_scale_eras(Pool& tradable) {
  static constexpr std::array<double, 4> kScales = {100.0, 0.01, 1000.0, 0.001};
  for (int done = 0; done < 12;) {
    SeriesPlan& plan = any(tradable);
    const bool to_end = done % 3 == 2;
    const std::size_t t = pick_bar(plan, 60);
    const std::size_t end = to_end ? plan.bars.size() - 1
                                   : std::min(plan.bars.size() - 30,
                                              t + static_cast<std::size_t>(rng_.integer(20, 250)));
    if (!reserve(plan.id, t, end)) {
      continue;
    }
    const double factor = kScales.at(static_cast<std::size_t>(rng_.integer(0, 3)));
    for (std::size_t i = t; i <= end; ++i) {
      scale_bar(plan.bars[i], factor, plan.cls);
    }
    label(plan, t, end, to_end ? "scale_to_end" : "scale_era", "DQ202");
    ++done;
  }
}

// A new security's history continuing an old one after a long gap.
void Generator::inject_segments(Pool& thin_or_mid) {
  static constexpr std::array<double, 3> kListing = {10.0, 20.0, 25.0};
  for (int done = 0; done < 6;) {
    SeriesPlan& plan = any(thin_or_mid);
    const std::size_t t = pick_bar(plan, 400);
    const auto gap = static_cast<std::size_t>(rng_.integer(100, 300));
    if (!reserve(plan.id, t, plan.bars.size())) {
      continue;
    }
    const double start = kListing.at(static_cast<std::size_t>(rng_.integer(0, 2)));
    std::size_t first = t + gap;  // the new history's first traded bar
    while (first + 1 < plan.bars.size() &&
           (!plan.bars[first].present || plan.bars[first].volume == 0.0)) {
      ++first;
    }
    for (std::size_t i = t; i < first; ++i) {
      plan.bars[i].present = false;
    }
    const double scale = start / plan.bars[first].close;
    for (std::size_t i = first; i < plan.bars.size(); ++i) {
      Bar& bar = plan.bars[i];
      if (!bar.present) {
        continue;
      }
      scale_bar(bar, scale, plan.cls);
      bar.volume = std::round(bar.volume * rng_.uniform(5.0, 50.0));
    }
    Bar& listing = plan.bars[first];
    listing.close = start;
    listing.open = start;
    listing.high = std::max(listing.high, start);
    listing.low = std::min(listing.low, start);
    label(plan, first, first, "history_segment", "DQ205");
    // The gap itself is a long run with no bar: DQ301 is right to report it.
    label(plan, t, first - 1, "history_gap", "DQ301");
    ++done;
  }
}

// Feed outages on liquid names.
void Generator::inject_outages(Pool& liquid) {
  for (int done = 0; done < 8;) {
    SeriesPlan& plan = any(liquid);
    const std::size_t t = pick_bar(plan, 60);
    const auto k = static_cast<std::size_t>(rng_.integer(1, 8));
    if (!reserve(plan.id, t, t + k)) {
      continue;
    }
    for (std::size_t i = t; i < t + k; ++i) {
      plan.bars[i].present = false;
    }
    label(plan, t, t + k - 1, "outage", "DQ301");
    ++done;
  }
}

// The range lost: the close copied into open, high and low on a busy day.
void Generator::inject_flat_bars(Pool& liquid) {
  for (int done = 0; done < 8;) {
    SeriesPlan& plan = any(liquid);
    const std::size_t t = pick_bar(plan, 60);
    if (!plan.bars[t].present || !reserve(plan.id, t, t)) {
      continue;
    }
    std::vector<double> volumes;
    for (const Bar& b : plan.bars) {
      if (b.present && b.volume > 0.0) {
        volumes.push_back(b.volume);
      }
    }
    const auto mid = volumes.begin() + static_cast<std::ptrdiff_t>(volumes.size() / 2);
    std::nth_element(volumes.begin(), mid, volumes.end());
    Bar& bar = plan.bars[t];
    bar.open = bar.high = bar.low = bar.close;
    bar.volume = std::round(*mid * rng_.uniform(1.2, 3.0));  // a busy day
    label(plan, t, t, "flat_bar", "DQ107");
    ++done;
  }
}

// One failed load: a date missing from most liquid names.
void Generator::inject_failed_load(Pool& liquid) {
  const std::size_t load = pick_bar(*liquid.front(), 100);
  for (SeriesPlan* plan : liquid) {
    if (rng_.chance(0.7)) {
      plan->bars[load].present = false;
    }
  }
  const Date date = liquid.front()->bars[load].date;
  labels_.emplace_back("*", date, date, "failed_load", "DQ303", "");
}

// Volume in the wrong units, or adjusted for a split, for an era or to the end;
// prices untouched.
void Generator::inject_volume_units(Pool& liquid) {
  static constexpr std::array<double, 4> kFactors = {100.0, 0.01, 1000.0, 100.0};
  for (int done = 0; done < 6;) {
    SeriesPlan& plan = any(liquid);
    const bool to_end = done % 3 == 2;
    const std::size_t t = pick_bar(plan, 80);
    const std::size_t end = to_end ? plan.bars.size() - 1
                                   : std::min(plan.bars.size() - 50,
                                              t + static_cast<std::size_t>(rng_.integer(60, 200)));
    if (!reserve(plan.id, t, end)) {
      continue;
    }
    const double factor = kFactors.at(static_cast<std::size_t>(rng_.integer(0, 3)));
    for (std::size_t i = t; i <= end; ++i) {
      plan.bars[i].volume = std::round(plan.bars[i].volume * factor);
    }
    label(plan, t, end, "volume_units", "DQ401");
    ++done;
  }
}

// A bar that moved with its volume lost: an indicative quote, or a dropped field.
void Generator::inject_zero_volume_moves(Pool& liquid) {
  for (int done = 0; done < 6;) {
    SeriesPlan& plan = any(liquid);
    const std::size_t t = pick_bar(plan, 60);
    Bar& bar = plan.bars[t];
    if (!bar.present || !plan.bars[t - 1].present || bar.close == plan.bars[t - 1].close ||
        !reserve(plan.id, t, t)) {
      continue;
    }
    bar.volume = 0.0;
    label(plan, t, t, "zero_volume_move", "DQ403");
    ++done;
  }
}

// A stale feed: the last close (sometimes the whole bar) repeated for two to five
// bars, volume still arriving.
void Generator::inject_stale(Pool& tradable) {
  for (int done = 0; done < 8;) {
    SeriesPlan& plan = any(tradable);
    const std::size_t t = pick_bar(plan, 60);
    const auto k = static_cast<std::size_t>(rng_.integer(2, 5));
    if (!plan.bars[t - 1].present || !reserve(plan.id, t - 1, t + k)) {
      continue;
    }
    const Bar source = plan.bars[t - 1];
    const bool whole = rng_.chance(0.5);
    for (std::size_t i = t; i < t + k; ++i) {
      Bar& bar = plan.bars[i];
      bar.present = true;
      bar.close = source.close;
      if (whole) {
        bar.open = source.open;
        bar.high = source.high;
        bar.low = source.low;
      } else {
        bar.open =
            std::clamp(bar.open, std::min(bar.low, source.close), std::max(bar.high, source.close));
        bar.high = std::max(bar.high, source.close);
        bar.low = std::min(bar.low, source.close);
      }
      bar.volume = bar.volume > 0.0 ? bar.volume : source.volume;
    }
    label(plan, t, t + k - 1, "stale_feed", "DQ501");
    ++done;
  }
}

// Rates: a point series per rate, mean-reverting, quoted to two decimals, with
// policy moves of a quarter point; some hover near zero and cross it. Faults: a
// value off by 100, an era stored as a decimal (x0.01), and a value no rate takes.
void Generator::rates(const std::vector<Date>& dates, std::ostream& points) {
  points << "series,date,value\n";
  const std::size_t n = dates.size();
  for (int r = 0; r < 8; ++r) {
    std::ostringstream id;
    id << "RAT0" << (r + 1);
    const double mean = r % 3 == 0 ? 0.2 : rng_.uniform(1.0, 6.0);
    double x = mean + rng_.normal() * 0.2;
    std::vector<double> values(n);
    std::size_t last_policy = 0;
    for (std::size_t t = 0; t < n; ++t) {
      x += 0.003 * (mean - x) + 0.03 * rng_.t4();
      // Policy moves come at meetings, weeks apart, not days.
      if (t >= last_policy + 30 && rng_.chance(0.004)) {
        x += rng_.chance(0.5) ? 0.25 : -0.25;
        last_policy = t;
      }
      values[t] = round_to(x, 0.01);
    }
    const std::string name = id.str();
    labels_.emplace_back(name, dates.front(), dates.back(), "hn_rate", "", "DQ2");
    const auto at = static_cast<std::size_t>(rng_.integer(100, static_cast<int>(n) - 300));
    if (r == 1 || r == 4) {
      values[at] = round_to(values[at] * 100.0, 0.01);
      labels_.emplace_back(name, dates[at], dates[at], "rate_bad_print", "DQ201", "");
      if (values[at] < -5.0 || values[at] > 25.0) {  // the gate's bounds (dorq.toml)
        labels_.emplace_back(name, dates[at], dates[at], "rate_out_of_bounds", "DQ108", "");
      }
    } else if (r == 2 || r == 5) {
      const std::size_t end = at + static_cast<std::size_t>(rng_.integer(30, 150));
      for (std::size_t t = at; t <= end; ++t) {
        values[t] = round_to(values[t] * 0.01, 0.0001);
      }
      labels_.emplace_back(name, dates[at], dates[end], "rate_decimal_era", "DQ202", "");
    } else if (r == 3) {
      values[at] = 999.0;
      labels_.emplace_back(name, dates[at], dates[at], "rate_out_of_bounds", "DQ108", "");
      labels_.emplace_back(name, dates[at], dates[at], "rate_bad_print", "DQ201", "");
    }
    for (std::size_t t = 0; t < n; ++t) {
      std::ostringstream value;
      value.setf(std::ios::fixed);
      value.precision(4);
      value << values[t];
      points << name << ',' << dates[t].to_string() << ',' << value.str() << '\n';
    }
  }
}

void Generator::inject(std::vector<SeriesPlan>& universe) {
  Pool liquid;
  Pool tradable;  // liquid and mid
  Pool thin_or_mid;
  for (SeriesPlan& plan : universe) {
    if (plan.cls == Class::kLiquid) {
      liquid.push_back(&plan);
    }
    if (plan.cls == Class::kLiquid || plan.cls == Class::kMid) {
      tradable.push_back(&plan);
    }
    if (plan.cls == Class::kThin || plan.cls == Class::kMid) {
      thin_or_mid.push_back(&plan);
    }
  }
  inject_bad_prints(tradable);
  inject_bad_closes(tradable);
  inject_splits(tradable);
  inject_scale_eras(tradable);
  inject_segments(thin_or_mid);
  inject_outages(liquid);
  inject_failed_load(liquid);
  inject_flat_bars(liquid);
  inject_volume_units(liquid);
  inject_zero_volume_moves(liquid);
  inject_stale(tradable);
}

// Every price from bar `from` on multiplied by `price_factor`, and volume divided
// by it: a split as raw bars show it.
void apply_split(SeriesPlan& plan, std::size_t from, double price_factor) {
  for (std::size_t i = from; i < plan.bars.size(); ++i) {
    scale_bar(plan.bars[i], price_factor, plan.cls);
    plan.bars[i].volume = std::round(plan.bars[i].volume / price_factor);
  }
}

constexpr std::array<SplitShares, 4> kForwardSplits = {{{2, 1}, {2, 1}, {3, 1}, {3, 2}}};
constexpr std::array<SplitShares, 3> kReverseSplits = {{{1, 10}, {1, 5}, {1, 20}}};

void Generator::file_split(const SeriesPlan& plan, Date ex, SplitShares ratio) {
  actions_.push_back({plan.id, ex, true, ratio.after, ratio.before, 0.0});
}

void Generator::split_hard_negative(const SeriesPlan& plan, std::size_t t, const char* kind) {
  labels_.emplace_back(plan.id, plan.bars[t].date, plan.bars[t].date, kind, "", "DQ2");
  labels_.emplace_back(plan.id, plan.bars[t].date, plan.bars[t].date, kind, "", "DQ70");
}

// A bar of a tradable series with a split ratio for its price (forward above $25,
// reverse below $8), and the rest of the series, from `extra` bars before it, free
// of other faults.
std::optional<SplitPick> Generator::pick_split(Pool& tradable, std::size_t extra) {
  SeriesPlan& plan = any(tradable);
  const std::size_t t = pick_bar(plan, 60);
  if (!plan.bars[t - 1].present || !plan.bars[t].present) {
    return std::nullopt;
  }
  const double price = plan.bars[t - 1].close;
  std::optional<SplitShares> ratio;
  if (price >= 25.0) {
    ratio = kForwardSplits.at(static_cast<std::size_t>(rng_.integer(0, 3)));
  } else if (price < 8.0) {
    ratio = kReverseSplits.at(static_cast<std::size_t>(rng_.integer(0, 2)));
  }
  if (!ratio || !reserve(plan.id, t - extra, plan.bars.size())) {
    return std::nullopt;
  }
  return SplitPick{&plan, t, *ratio};
}

// Splits on file that the bars show at their ex-date (hard negatives), some of
// them between two stored bars of a thin name.
void Generator::splits_on_file(Pool& tradable, Pool& thin) {
  for (int done = 0; done < 8;) {
    if (const auto p = pick_split(tradable, 0)) {
      apply_split(*p->plan, p->t, p->ratio.before / p->ratio.after);
      file_split(*p->plan, p->plan->bars[p->t].date, p->ratio);
      split_hard_negative(*p->plan, p->t, "hn_split_on_file");
      ++done;
    }
  }
  // The ex-date a session the thin name has no bar on.
  for (int done = 0; done < 3;) {
    SeriesPlan& plan = any(thin);
    const std::size_t t = pick_bar(plan, 60);
    std::size_t next = t + 1;
    while (next < plan.bars.size() && !plan.bars[next].present) {
      ++next;
    }
    if (plan.bars[t].present || !plan.bars[t - 1].present || next + 30 >= plan.bars.size() ||
        !reserve(plan.id, t, plan.bars.size())) {
      continue;
    }
    const SplitShares ratio = kReverseSplits.at(static_cast<std::size_t>(rng_.integer(0, 1)));
    apply_split(plan, next, ratio.before / ratio.after);
    file_split(plan, plan.bars[t].date, ratio);
    split_hard_negative(plan, next, "hn_split_between_bars");
    ++done;
  }
}

// Splits on file that are wrong: misdated by a few sessions, not in the bars, at
// the wrong ratio (half of them inverted), or applied twice in the bars.
void Generator::wrong_splits(Pool& tradable) {
  for (int done = 0; done < 4;) {
    if (const auto p = pick_split(tradable, 5)) {
      const int k = (rng_.chance(0.5) ? 1 : -1) * rng_.integer(1, 3);
      const std::size_t on_file =
          k > 0 ? p->t + static_cast<std::size_t>(k) : p->t - static_cast<std::size_t>(-k);
      apply_split(*p->plan, p->t, p->ratio.before / p->ratio.after);
      file_split(*p->plan, p->plan->bars[on_file].date, p->ratio);
      label(*p->plan, std::min(p->t, on_file), std::max(p->t, on_file), "split_misdated", "DQ701");
      ++done;
    }
  }
  for (int done = 0; done < 4;) {
    if (const auto p = pick_split(tradable, 0)) {
      file_split(*p->plan, p->plan->bars[p->t].date, p->ratio);
      label(*p->plan, p->t, p->t, "split_without_jump", "DQ702");
      ++done;
    }
  }
  for (int done = 0; done < 4;) {
    if (const auto p = pick_split(tradable, 0)) {
      apply_split(*p->plan, p->t, p->ratio.before / p->ratio.after);
      SplitShares wrong{p->ratio.before, p->ratio.after};  // inverted
      if (done % 2 == 1) {
        wrong = p->ratio.after > p->ratio.before ? SplitShares{4, 1} : SplitShares{1, 50};
      }
      file_split(*p->plan, p->plan->bars[p->t].date, wrong);
      label(*p->plan, p->t, p->t, "split_ratio_mismatch", "DQ703");
      ++done;
    }
  }
  for (int done = 0; done < 3;) {
    if (const auto p = pick_split(tradable, 0)) {
      const auto second = p->t + static_cast<std::size_t>(rng_.integer(2, 12));
      apply_split(*p->plan, p->t, p->ratio.before / p->ratio.after);
      apply_split(*p->plan, second, p->ratio.before / p->ratio.after);
      file_split(*p->plan, p->plan->bars[p->t].date, p->ratio);
      label(*p->plan, p->t, second, "split_double_applied", "DQ704");
      ++done;
    }
  }
}

// Quarterly dividends on the liquid names, a yield of 1-4% a year; five wrong:
// three ×100, two at four times the price.
void Generator::dividends(Pool& liquid) {
  std::vector<std::size_t> rows;
  for (SeriesPlan* plan : liquid) {
    const double yield = rng_.uniform(0.01, 0.04);
    for (auto t = static_cast<std::size_t>(rng_.integer(20, 80)); t < plan->bars.size(); t += 63) {
      if (!plan->bars[t - 1].present) {
        continue;
      }
      const double amount = std::max(0.01, round_to(plan->bars[t - 1].close * yield / 4.0, 0.01));
      rows.push_back(actions_.size());
      actions_.push_back({plan->id, plan->bars[t].date, false, 1.0, 1.0, amount});
    }
  }
  std::set<std::size_t> faulted;
  for (int done = 0; done < 5; ++done) {
    const std::size_t row =
        rows.at(static_cast<std::size_t>(rng_.integer(0, static_cast<int>(rows.size()) - 1)));
    if (!faulted.insert(row).second) {
      --done;
      continue;
    }
    Action& dividend = actions_.at(row);
    dividend.amount = done < 3 ? dividend.amount * 100.0 : round_to(dividend.amount * 400.0, 0.01);
    labels_.emplace_back(dividend.series, dividend.ex_date, dividend.ex_date,
                         done < 3 ? "dividend_slip" : "dividend_above_price", "DQ705", "");
  }
}

// Corporate actions (actions.csv, read with --actions).
void Generator::inject_actions(std::vector<SeriesPlan>& universe) {
  Pool liquid;
  Pool tradable;
  Pool thin;
  for (SeriesPlan& plan : universe) {
    if (plan.cls == Class::kLiquid) {
      liquid.push_back(&plan);
    }
    if (plan.cls == Class::kLiquid || plan.cls == Class::kMid) {
      tradable.push_back(&plan);
    }
    if (plan.cls == Class::kThin) {
      thin.push_back(&plan);
    }
  }
  splits_on_file(tradable, thin);
  wrong_splits(tradable);
  dividends(liquid);
}

// A fund family that splits together (DQ601): four liquid names, one peer group,
// the same 2:1 split on the same day and none of it on file.
void Generator::inject_family_split(Pool& liquid) {
  std::vector<SeriesPlan*> family;
  std::size_t t = 0;
  while (family.size() < 4) {
    family.clear();
    t = pick_bar(*liquid.front(), 200);
    for (SeriesPlan* plan : liquid) {
      if (family.size() < 4 && plan->bars[t].present && plan->bars[t - 1].present &&
          is_free(plan->id, t, plan->bars.size())) {
        family.push_back(plan);
      }
    }
  }
  for (SeriesPlan* plan : family) {
    reserve(plan->id, t, plan->bars.size());
    plan->peer_group = "FAM1";
    apply_split(*plan, t, 0.5);
    label(*plan, t, t, "family_split", "DQ203");
  }
  labels_.emplace_back("*", family.front()->bars[t].date, family.front()->bars[t].date,
                       "family_split", "DQ601", "");
}

// DE-14's cases. Hard negatives: indicative quotes (a thin name's untraded day
// marked a tick from the last close, DQ403), real flat days (a low-priced name
// whose bars span a few steps of the grid, one price all day on its usual volume,
// DQ107) and special dividends (twelve to forty times the usual, which the price
// falls by, on a noisy day half the time, DQ705). Faults: decimal slips of ten.
void Generator::inject_de14(std::vector<SeriesPlan>& universe) {
  Pool thin;
  Pool mid;
  Pool liquid;
  for (SeriesPlan& plan : universe) {
    if (plan.cls == Class::kThin) {
      thin.push_back(&plan);
    } else if (plan.cls == Class::kMid) {
      mid.push_back(&plan);
    } else {
      liquid.push_back(&plan);
    }
  }
  inject_indicative_quotes(thin);
  inject_real_flats(mid);
  inject_dividend_cases(liquid);
}

void Generator::inject_indicative_quotes(Pool& thin) {
  // Indicative quotes: four marks on each thin name, on untraded days, a step of
  // its price grid either way from the close before.
  for (SeriesPlan* plan : thin) {
    for (int done = 0, tries = 0; done < 4 && tries < 400; ++tries) {
      const std::size_t t = pick_bar(*plan, 60);
      Bar& bar = plan->bars[t];
      const Bar& before = plan->bars[t - 1];
      if (!bar.present || !before.present || bar.volume != 0.0 || bar.close != before.close ||
          !reserve(plan->id, t, t)) {
        continue;
      }
      const double step = grid_of(before.close, plan->cls);
      bar.close = round_price(before.close + (rng_.chance(0.5) ? step : -step), plan->cls);
      bar.open = bar.high = bar.low = bar.close;
      labels_.emplace_back(plan->id, bar.date, bar.date, "hn_indicative_quote", "", "DQ403");
      ++done;
    }
  }
}

// DQ403's moved marks, drawn after every other case so the rest of a seed's
// universe is as it was. Hard negatives, each on a thin name's untraded day and one
// price: a quote that followed the value, 3 to 8 steps of the grid from the close
// before (two a name); and a mark carried across a dividend's ex-date on file, then
// marked down by the amount the session after (one a name).
void Generator::inject_moved_marks(std::vector<SeriesPlan>& universe) {
  const auto carry = [](const SeriesPlan& plan, std::size_t t) {
    const Bar& bar = plan.bars[t];
    const Bar& before = plan.bars[t - 1];
    return bar.present && before.present && bar.volume == 0.0 && bar.close == before.close;
  };
  for (SeriesPlan& plan : universe) {
    if (plan.cls != Class::kThin) {
      continue;
    }
    for (int done = 0, tries = 0; done < 2 && tries < 400; ++tries) {
      const std::size_t t = pick_bar(plan, 60);
      if (!carry(plan, t)) {
        continue;
      }
      const double before = plan.bars[t - 1].close;
      const double step = grid_of(before, plan.cls);
      const double moved = round_price(
          before + (rng_.chance(0.5) ? 1.0 : -1.0) * std::round(rng_.uniform(3.0, 8.0)) * step,
          plan.cls);
      if (8.0 * step > 0.03 * before || !reserve(plan.id, t, t)) {
        continue;  // more than an ordinary move on this name
      }
      Bar& bar = plan.bars[t];
      bar.open = bar.high = bar.low = bar.close = moved;
      labels_.emplace_back(plan.id, bar.date, bar.date, "hn_quote_drift", "", "DQ403");
      ++done;
    }
    for (int done = 0, tries = 0; done < 1 && tries < 400; ++tries) {
      const std::size_t t = pick_bar(plan, 60);
      if (!carry(plan, t) || !carry(plan, t - 1)) {
        continue;
      }
      const double before = plan.bars[t - 1].close;
      const double step = grid_of(before, plan.cls);
      const double amount = round_to(before * rng_.uniform(0.005, 0.02), step);
      if (amount < 3.0 * step || !reserve(plan.id, t - 1, t)) {
        continue;
      }
      actions_.push_back(Action{
          .series = plan.id, .ex_date = plan.bars[t - 1].date, .split = false, .amount = amount});
      Bar& bar = plan.bars[t];
      bar.open = bar.high = bar.low = bar.close = round_price(before - amount, plan.cls);
      labels_.emplace_back(plan.id, bar.date, bar.date, "hn_dividend_mark", "", "DQ403");
      ++done;
    }
  }
}

void Generator::inject_real_flats(Pool& mid) {
  // Real flat days: on mid names under $8 whose bars nearby span six steps of the
  // grid or fewer, one price all day on about their volume. A typical day there
  // holds one price about one time in two hundred.
  for (int done = 0, tries = 0; done < 6 && tries < 2000; ++tries) {
    SeriesPlan& plan = any(mid);
    const std::size_t t = pick_bar(plan, 60);
    Bar& bar = plan.bars[t];
    if (!bar.present || bar.close >= 8.0 || bar.volume <= 0.0) {
      continue;
    }
    std::vector<double> spans;
    std::vector<double> volumes;
    for (std::size_t j = t - 20; j <= t + 20; ++j) {
      const Bar& b = plan.bars[j];
      if (j != t && b.present && b.volume > 0.0) {
        spans.push_back((b.high - b.low) / grid_of(bar.close, plan.cls));  // on its own grid
        volumes.push_back(b.volume);
      }
    }
    const auto median_of = [](std::vector<double> v) {
      const auto mid_it = v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2);
      std::nth_element(v.begin(), mid_it, v.end());
      return *mid_it;
    };
    if (spans.size() < 20 || median_of(spans) > 6.0 || !reserve(plan.id, t, t)) {
      continue;
    }
    bar.open = bar.high = bar.low = bar.close;
    bar.volume = std::round(median_of(volumes) * rng_.uniform(1.0, 1.2));
    labels_.emplace_back(plan.id, bar.date, bar.date, "hn_real_flat", "", "DQ107");
    ++done;
  }
}

void Generator::inject_dividend_cases(Pool& liquid) {
  // Special dividends, and slips of ten, among the liquid names' quarterly ones.
  std::vector<std::size_t> rows;
  const auto labelled = [this](const Action& a) {
    return std::any_of(labels_.begin(), labels_.end(), [&a](const Label& l) {
      return l.series == a.series && l.first == a.ex_date;
    });
  };
  for (std::size_t a = 0; a < actions_.size(); ++a) {
    if (!actions_[a].split && actions_[a].amount > 0.0 && !labelled(actions_[a])) {
      rows.push_back(a);
    }
  }
  std::map<std::string, SeriesPlan*> by_id;
  for (SeriesPlan* plan : liquid) {
    by_id[plan->id] = plan;
  }
  for (int done = 0, tries = 0; done < 8 && tries < 2000 && !rows.empty(); ++tries) {
    Action& dividend = actions_.at(
        rows.at(static_cast<std::size_t>(rng_.integer(0, static_cast<int>(rows.size()) - 1))));
    const auto it = by_id.find(dividend.series);
    if (it == by_id.end()) {
      continue;
    }
    SeriesPlan& plan = *it->second;
    std::size_t t = 0;
    while (t < plan.bars.size() && plan.bars[t].date < dividend.ex_date) {
      ++t;
    }
    if (t == 0 || t >= plan.bars.size() || !plan.bars[t - 1].present || !plan.bars[t].present ||
        !reserve(plan.id, t, t)) {
      continue;
    }
    const double before = plan.bars[t - 1].close;
    if (done < 6) {
      const double amount = round_to(dividend.amount * rng_.uniform(12.0, 40.0), 0.01);
      if (amount >= 0.5 * before) {
        continue;
      }
      dividend.amount = amount;
      // The price comes off by it, on a day that also moves 2-4% half the time.
      const double noise =
          rng_.chance(0.5) ? rng_.uniform(0.02, 0.04) * (rng_.chance(0.5) ? 1 : -1) : 0.0;
      const double factor = (before - amount) / before * (1.0 + noise);
      for (std::size_t j = t; j < plan.bars.size(); ++j) {
        scale_bar(plan.bars[j], factor, plan.cls);
      }
      labels_.emplace_back(plan.id, dividend.ex_date, dividend.ex_date, "hn_special_dividend", "",
                           "DQ705");
    } else {
      // A slip of ten, from an amount whose ten times is at least eleven times the
      // series' others' median amount and yield (DQ705 judges ten times off both).
      const auto close_before = [&plan](Date day) {
        double close = 0.0;
        for (const Bar& bar : plan.bars) {
          if (bar.date >= day) {
            break;
          }
          close = bar.present ? bar.close : close;
        }
        return close;
      };
      std::vector<double> amounts;
      std::vector<double> yields;
      for (const Action& a : actions_) {
        if (!a.split && a.series == dividend.series && a.ex_date != dividend.ex_date &&
            close_before(a.ex_date) > 0.0) {
          amounts.push_back(a.amount);
          yields.push_back(a.amount / close_before(a.ex_date));
        }
      }
      const auto median_of = [](std::vector<double> v) {
        const auto mid_it = v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2);
        std::nth_element(v.begin(), mid_it, v.end());
        return *mid_it;
      };
      const double slipped = round_to(dividend.amount * 10.0, 0.01);
      if (amounts.size() < 3 || slipped < 11.0 * median_of(amounts) ||
          slipped / before < 11.0 * median_of(yields)) {
        continue;
      }
      dividend.amount = round_to(dividend.amount * 10.0, 0.01);
      labels_.emplace_back(plan.id, dividend.ex_date, dividend.ex_date, "dividend_slip", "DQ705",
                           "");
    }
    ++done;
  }
}

void Generator::run(const Outputs& out) {
  const std::vector<Date> dates = sessions(Date::from_ymd(2015, 1, 2), 2000);
  const std::vector<Date> old_dates = sessions(Date::from_ymd(1998, 1, 2), 750);
  const std::size_t n = dates.size();
  // The market: a modest index, with one crash day and its aftermath.
  std::vector<double> market(n);
  double variance = 0.01 * 0.01;
  const auto crash = static_cast<std::size_t>(rng_.integer(300, static_cast<int>(n) - 300));
  for (std::size_t t = 0; t < n; ++t) {
    market[t] = std::sqrt(variance) * rng_.t4();
    if (t == crash) {
      market[t] = std::log(rng_.uniform(0.85, 0.9));
    }
    variance = 0.01 * 0.01 * 0.04 + 0.08 * market[t] * market[t] + 0.88 * variance;
  }
  labels_.emplace_back("*", dates[crash], dates[crash], "hn_crash", "", "DQ2");

  std::vector<SeriesPlan> universe;
  const auto add = [&](const char* prefix, int count, Class cls) {
    for (int i = 0; i < count; ++i) {
      SeriesPlan plan;
      std::ostringstream id;
      id << prefix << (i < 9 ? "0" : "") << (i + 1);
      plan.id = id.str();
      plan.cls = cls;
      switch (cls) {
        case Class::kLiquid:
          plan.price = rng_.log_uniform(20, 200);
          plan.vol = rng_.uniform(0.012, 0.025);
          plan.volume = rng_.log_uniform(5e5, 5e6);
          plan.beta = rng_.uniform(0.6, 1.3);
          break;
        case Class::kMid:
          plan.price = rng_.log_uniform(5, 40);
          plan.vol = rng_.uniform(0.025, 0.04);
          plan.volume = rng_.log_uniform(3e4, 3e5);
          plan.beta = rng_.uniform(0.6, 1.4);
          break;
        case Class::kThin:
          plan.price = rng_.log_uniform(1, 10);
          plan.vol = rng_.uniform(0.04, 0.06);
          plan.volume = rng_.log_uniform(300, 3000);
          plan.beta = rng_.uniform(0.3, 1.0);
          break;
        case Class::kPenny:
          plan.price = rng_.uniform(0.03, 0.09);
          plan.vol = rng_.uniform(0.03, 0.06);
          plan.volume = rng_.log_uniform(1e5, 1e6);
          plan.beta = 0.5;
          break;
        case Class::kSixteenths:
          plan.price = rng_.uniform(0.15, 0.5);
          plan.vol = rng_.uniform(0.03, 0.05);
          plan.volume = rng_.log_uniform(1e4, 1e5);
          plan.beta = 0.0;
          break;
        case Class::kFund:  // the newest-bar universe's (run_newest)
          break;
      }
      universe.push_back(std::move(plan));
    }
  };
  add("LIQ", 60, Class::kLiquid);
  add("MID", 30, Class::kMid);
  add("THN", 20, Class::kThin);
  add("PNY", 10, Class::kPenny);
  add("SXT", 5, Class::kSixteenths);
  for (SeriesPlan& plan : universe) {
    if (plan.cls == Class::kSixteenths) {
      // Histories of different lengths: five that stopped together would be a
      // failed load (DQ303).
      const std::vector<Date> own(
          old_dates.begin(),
          old_dates.begin() + rng_.integer(600, static_cast<int>(old_dates.size())));
      simulate(plan, own, std::vector<double>(own.size(), 0.0), own.size());
      labels_.emplace_back(plan.id, own.front(), own.back(), "hn_tick", "", "DQ2");
      // It stops long before the rest: stale as of the universe's last date.
      labels_.emplace_back(plan.id, own.back(), dates.back(), "series_ended", "DQ304", "");
    } else {
      simulate(plan, dates, market, crash);
    }
    if (plan.cls == Class::kPenny) {
      labels_.emplace_back(plan.id, dates.front(), dates.back(), "hn_tick", "", "DQ2");
    }
    if (plan.cls == Class::kThin) {
      labels_.emplace_back(plan.id, dates.front(), dates.back(), "hn_thin", "", "DQ20");
    }
  }
  inject(universe);
  rates(dates, out.points);
  {
    Pool liquid;
    for (SeriesPlan& plan : universe) {
      if (plan.cls == Class::kLiquid) {
        liquid.push_back(&plan);
      }
    }
    inject_family_split(liquid);
  }
  inject_actions(universe);
  inject_de14(universe);
  inject_moved_marks(universe);

  std::ostream& bars = out.bars;
  if (prefix_.empty()) {
    bars << "series,date,open,high,low,close,volume\n";
  }
  for (const SeriesPlan& plan : universe) {
    for (const Bar& bar : plan.bars) {
      if (!bar.present) {
        continue;
      }
      bars << prefix_ << plan.id << ',' << bar.date.to_string() << ','
           << price_text(bar.open, plan.cls) << ',' << price_text(bar.high, plan.cls) << ','
           << price_text(bar.low, plan.cls) << ',' << price_text(bar.close, plan.cls) << ','
           << dorq::format_number(bar.volume) << '\n';
    }
  }
  std::ostream& labels = out.labels;
  labels << "series,first,last,kind,expect,codes\n";
  for (const Label& l : labels_) {
    labels << l.series << ',' << l.first.to_string() << ',' << l.last.to_string() << ',' << l.kind
           << ',' << l.expect << ',' << l.codes << '\n';
  }
  // The same labels in dorq's label schema (doc/labels.md), for dorq calibrate and
  // dorq-eval: an expected code is a data error, or a context gap for a split the
  // data does not record; a hard negative is a market fact.
  for (const Label& l : labels_) {
    const bool context = l.expect == "DQ203" || l.expect == "DQ601";
    const char* cls = context ? "context_gap" : "data_error";
    if (l.expect.empty()) {
      cls = "market_fact";
    }
    out.labels_jsonl << R"({"series":")" << l.series << R"(","first":")" << l.first.to_string()
                     << R"(","last":")" << l.last.to_string() << R"(","class":")" << cls
                     << R"(","kind":")" << l.kind << '"';
    if (!l.expect.empty()) {
      out.labels_jsonl << R"(,"expect":")" << l.expect << '"';
    }
    if (!l.codes.empty()) {
      out.labels_jsonl << R"(,"codes":")" << l.codes << '"';
    }
    // Every synthetic label is the truth it was made from: verified (DE-02).
    out.labels_jsonl << R"(,"verified":true,"source":"dorq-synth"})" << '\n';
  }
  // fafnir's column names (core.corporate_action), as its export would write them.
  out.actions << "security_id,ex_date,action_type,split_numerator,split_denominator,"
                 "dividend_amount\n";
  for (const Action& a : actions_) {
    out.actions << a.series << ',' << a.ex_date.to_string() << ','
                << (a.split ? "split," + dorq::format_number(a.numerator) + ',' +
                                  dorq::format_number(a.denominator) + ','
                            : "dividend,,," + price_text(a.amount, Class::kLiquid))
                << '\n';
  }
  out.meta << "series,asset_type,peer_group,exchange\n";
  for (const SeriesPlan& plan : universe) {
    out.meta << plan.id << ',' << (plan.peer_group.empty() ? "equity" : "etf") << ','
             << plan.peer_group << ",XNYS\n";
  }
  for (int r = 1; r <= 8; ++r) {
    out.meta << "RAT0" << r << ",rate,,\n";
  }
  // The market factor as an index level.
  out.market << "date,value\n";
  double level = 100.0;
  for (std::size_t t = 0; t < n; ++t) {
    level *= std::exp(market[t]);
    out.market << dates[t].to_string() << ',' << dorq::format_number(round_to(level, 0.01)) << '\n';
  }
}

// ---------------------------------------------------------------------------
// The newest-bar universe (DE-13)

// Sessions the later view adds after the end view's last bar: more than
// provisional_bars, so nothing on the end view's last bars is provisional there.
constexpr int kLaterSessions = 10;

// A move of `size` (above 1), up or down, that is no clean split ratio: on the
// newest bars a real move or a bad print at 2:1 is a split by its size alone.
double off_ratio(Rng& rng, double lo, double hi) {
  static constexpr std::array<double, 4> kRatios = {1.25, 1.5, 2.0, 2.5};
  for (;;) {
    const double size = rng.log_uniform(lo, hi);
    if (std::none_of(kRatios.begin(), kRatios.end(),
                     [size](double r) { return std::fabs(std::log(size / r)) < 0.06; })) {
      return rng.chance(0.5) ? size : 1.0 / size;
    }
  }
}

// A wrong factor for a bad print on the newest bars: a decimal slip, or a
// plausible-looking wrong price. A slip is one series' on its night: several
// series off by x0.1 on one night are a cohort (DQ601), which the later view
// would report as one.
double newest_bad_factor(Rng& rng, std::size_t night,
                         std::set<std::pair<std::size_t, double>>& slips) {
  if (rng.chance(0.3)) {
    const double slip = rng.chance(0.5) ? 10.0 : 0.1;
    if (slips.insert({night, slip}).second) {
      return slip;
    }
  }
  return off_ratio(rng, 1.35, 2.5);
}

void Generator::newest_event(SeriesPlan& plan, std::size_t kind, std::size_t t, std::size_t end,
                             const std::vector<Date>& dates, NewestNights& nights) {
  // Splits on one night are each at a ratio no other series splits by that
  // night, so that none is a cohort (DQ601).
  static constexpr std::array<SplitShares, 5> kForward = {{{2, 1}, {3, 1}, {3, 2}, {4, 1}, {5, 1}}};
  static constexpr std::array<SplitShares, 5> kReverse = {
      {{1, 4}, {1, 5}, {1, 8}, {1, 10}, {1, 20}}};
  const std::size_t n = dates.size();
  const double prev = plan.bars[t - 1].close;
  auto& slips = nights.slips;
  switch (kind) {
    case 0: {  // a real jump: the bar trades to the new level on a surge of volume
      const double factor = off_ratio(rng_, 1.25, 2.0);
      for (std::size_t j = t; j < n; ++j) {
        scale_bar(plan.bars[j], factor, plan.cls);
      }
      Bar& bar = plan.bars[t];
      bar.open = round_price(prev * std::exp(rng_.uniform(0.2, 0.8) * std::log(bar.close / prev)),
                             plan.cls);
      bar.high =
          round_price(std::max(bar.open, bar.close) * (1.0 + rng_.uniform(0.002, 0.02)), plan.cls);
      bar.low =
          round_price(std::min(bar.open, bar.close) * (1.0 - rng_.uniform(0.002, 0.02)), plan.cls);
      // From half again the usual volume (news on a quiet fund) to twelve times.
      const double surge = rng_.log_uniform(1.5, 12.0);
      for (std::size_t j = t; j < n; ++j) {
        const double decay = std::pow(0.6, static_cast<double>(j - t));
        plan.bars[j].volume = std::round(plan.bars[j].volume * (1.0 + (surge - 1.0) * decay));
      }
      labels_.emplace_back(plan.id, dates[t], dates[t], "newest_jump", "", "DQ2");
      break;
    }
    case 1: {  // a split the data does not record
      const auto& ratios = prev >= 12.0 ? kForward : kReverse;
      auto pick = static_cast<std::size_t>(rng_.integer(0, 4));
      const auto factor_of = [&](std::size_t r) {
        return ratios.at(r).before / ratios.at(r).after;
      };
      for (int tries = 0; nights.splits.contains({t, factor_of(pick)}) && tries < 15; ++tries) {
        pick = (pick + 1) % ratios.size();
        if (pick == 0) {
          t = t == end - 2 ? end : t - 1;
        }
      }
      const double factor = factor_of(pick);
      nights.splits.insert({t, factor});
      for (std::size_t j = t; j < n; ++j) {
        scale_bar(plan.bars[j], factor, plan.cls);
        plan.bars[j].volume = std::round(plan.bars[j].volume / factor);
      }
      labels_.emplace_back(plan.id, dates[t], dates[t], "newest_split", "DQ203", "");
      break;
    }
    case 2: {  // a bad print of one or two bars, which the later view reverts from
      const std::size_t k = rng_.chance(0.6) ? 1 : 2;
      const double factor = newest_bad_factor(rng_, t, slips);
      for (std::size_t j = t; j < t + k; ++j) {
        scale_bar(plan.bars[j], factor, plan.cls);
        plan.bars[j].volume = std::round(plan.bars[j].volume * rng_.uniform(0.2, 1.0));
      }
      labels_.emplace_back(plan.id, dates[t], dates[t + k - 1], "newest_bad_print", "DQ201", "");
      break;
    }
    case 3: {  // a bad print with evidence in the bar itself
      const int how = nights.evident++ % 3;
      const char* expect = "DQ201|DQ202";
      if (how == 0) {  // it moved on no volume
        scale_bar(plan.bars[t], newest_bad_factor(rng_, t, slips), plan.cls);
        plan.bars[t].volume = 0.0;
      } else if (how == 1) {  // only the close is off: outside the bar's range
        plan.bars[t].close =
            round_price(plan.bars[t].close * newest_bad_factor(rng_, t, slips), plan.cls);
        expect = "DQ204|DQ201";
      } else {  // a price no security trades at
        scale_bar(plan.bars[t], 1e6, plan.cls);
        expect = "DQ202|DQ201";
      }
      labels_.emplace_back(plan.id, dates[t], dates[t], "newest_evident", expect, "");
      break;
    }
    default: {  // the level at the wrong scale from here on
      static constexpr std::array<double, 4> kScales = {100.0, 0.01, 1000.0, 0.001};
      auto pick = static_cast<std::size_t>(rng_.integer(0, 3));
      for (int tries = 0; tries < 4 && !slips.insert({t, kScales.at(pick)}).second; ++tries) {
        pick = (pick + 1) % kScales.size();  // one series per factor and night (DQ601)
      }
      const double factor = kScales.at(pick);
      for (std::size_t j = t; j < n; ++j) {
        scale_bar(plan.bars[j], factor, plan.cls);
      }
      labels_.emplace_back(plan.id, dates[t], dates[t], "newest_scale", "DQ202", "");
      break;
    }
  }
}

void Generator::run_newest(const NewestOutputs& out) {
  constexpr int kEndSessions = 320;
  const std::vector<Date> dates =
      sessions(Date::from_ymd(2024, 1, 2), kEndSessions + kLaterSessions);
  const std::size_t n = dates.size();
  const std::size_t end = kEndSessions - 1;  // the end view's last bar
  std::vector<double> market(n);
  double variance = 0.01 * 0.01;
  for (std::size_t t = 0; t < n; ++t) {
    market[t] = std::sqrt(variance) * rng_.t4();
    variance = 0.01 * 0.01 * 0.04 + 0.08 * market[t] * market[t] + 0.88 * variance;
  }

  std::vector<SeriesPlan> universe;
  const auto add = [&](const char* prefix, int count, Class cls) {
    for (int i = 0; i < count; ++i) {
      SeriesPlan plan;
      plan.id = std::string{prefix} + (i < 9 ? "0" : "") + std::to_string(i + 1);
      plan.cls = cls;
      if (cls == Class::kFund) {  // quiet funds, some of them low-priced (leveraged ETFs)
        plan.price = rng_.log_uniform(4, 120);
        plan.vol = rng_.uniform(0.004, 0.009);
        plan.volume = rng_.log_uniform(1e5, 2e6);
        plan.beta = rng_.uniform(0.3, 1.0);
      } else if (cls == Class::kMid) {
        plan.price = rng_.log_uniform(5, 40);
        plan.vol = rng_.uniform(0.025, 0.04);
        plan.volume = rng_.log_uniform(3e4, 3e5);
        plan.beta = rng_.uniform(0.6, 1.4);
      } else {
        plan.price = rng_.log_uniform(20, 200);
        plan.vol = rng_.uniform(0.012, 0.025);
        plan.volume = rng_.log_uniform(5e5, 5e6);
        plan.beta = rng_.uniform(0.6, 1.3);
      }
      universe.push_back(std::move(plan));
    }
  };
  add("NLQ", 40, Class::kLiquid);
  add("NFD", 40, Class::kFund);
  add("NMD", 20, Class::kMid);
  for (SeriesPlan& plan : universe) {
    simulate(plan, dates, market, n);
  }

  NewestNights nights;
  for (std::size_t i = 0; i < universe.size(); ++i) {
    // The event's first bar: the end view's last, or one or two before it.
    const std::size_t t = end - static_cast<std::size_t>(rng_.integer(0, 2));
    newest_event(universe[i], i % 5, t, end, dates, nights);
  }

  for (std::ostream* bars : {&out.end, &out.later}) {
    *bars << "series,date,open,high,low,close,volume\n";
  }
  for (const SeriesPlan& plan : universe) {
    for (std::size_t j = 0; j < n; ++j) {
      const Bar& bar = plan.bars[j];
      std::ostringstream row;
      row << plan.id << ',' << bar.date.to_string() << ',' << price_text(bar.open, plan.cls) << ','
          << price_text(bar.high, plan.cls) << ',' << price_text(bar.low, plan.cls) << ','
          << price_text(bar.close, plan.cls) << ',' << dorq::format_number(bar.volume) << '\n';
      if (j <= end) {
        out.end << row.str();
      }
      out.later << row.str();
    }
  }
  out.labels << "series,first,last,kind,expect,codes\n";
  for (const Label& l : labels_) {
    out.labels << l.series << ',' << l.first.to_string() << ',' << l.last.to_string() << ','
               << l.kind << ',' << l.expect << ',' << l.codes << '\n';
  }
}

// ---------------------------------------------------------------------------
// The provenance universe (DE-22)

// The split ratios a seam's level change can pass for (DQ203's common ones).
constexpr std::array<double, 4> kSplitLike = {1.25, 4.0 / 3.0, 1.5, 2.0};

void Generator::run_provenance(const ProvenanceOutputs& out) {
  constexpr int kSessions = 600;
  constexpr std::size_t kFirstLoad = 399;  // bars to here arrive in one first load
  const std::vector<Date> dates = sessions(Date::from_ymd(2020, 1, 2), kSessions);
  const std::size_t n = dates.size();
  std::vector<double> market(n);
  double variance = 0.01 * 0.01;
  for (std::size_t t = 0; t < n; ++t) {
    market[t] = std::sqrt(variance) * rng_.t4();
    variance = 0.01 * 0.01 * 0.04 + 0.08 * market[t] * market[t] + 0.88 * variance;
  }
  std::vector<SeriesPlan> universe;
  for (int i = 0; i < 60; ++i) {
    SeriesPlan plan;
    const bool mid = i >= 40;
    plan.id =
        std::string{mid ? "PMD" : "PLQ"} + (i % 40 < 9 ? "0" : "") + std::to_string(i % 40 + 1);
    plan.cls = mid ? Class::kMid : Class::kLiquid;
    plan.price = mid ? rng_.log_uniform(5, 40) : rng_.log_uniform(20, 200);
    plan.vol = mid ? rng_.uniform(0.025, 0.04) : rng_.uniform(0.012, 0.025);
    plan.volume = mid ? rng_.log_uniform(3e4, 3e5) : rng_.log_uniform(5e5, 5e6);
    plan.beta = rng_.uniform(0.6, 1.3);
    universe.push_back(std::move(plan));
  }
  for (SeriesPlan& plan : universe) {
    simulate(plan, dates, market, n);
  }
  // Every bar from vendor A, loaded the night after its session; the first
  // kFirstLoad + 1 sessions in one first load.
  std::vector<std::vector<std::string>> source(universe.size(),
                                               std::vector<std::string>(n, "vendorA"));
  std::vector<std::vector<Date>> loaded(universe.size(), std::vector<Date>(n));
  for (std::size_t i = 0; i < universe.size(); ++i) {
    for (std::size_t t = 0; t < n; ++t) {
      loaded[i][t] = Date::from_days(dates[std::max(t, kFirstLoad)].days() + 1);
    }
  }
  labels_.emplace_back("*", loaded[0][0], loaded[0][0], "hn_first_load", "", "DQ306");
  const auto factor = [this] {
    const double f = rng_.uniform(1.1, 1.5);
    return rng_.uniform(0.0, 1.0) < 0.5 ? f : 1.0 / f;
  };
  const auto rescale = [&](std::size_t i, std::size_t from, std::size_t to, double f,
                           const char* vendor) {
    for (std::size_t t = from; t < to; ++t) {
      Bar& bar = universe[i].bars[t];
      bar.open = round_price(bar.open * f, universe[i].cls);
      bar.high = round_price(bar.high * f, universe[i].cls);
      bar.low = round_price(bar.low * f, universe[i].cls);
      bar.close = round_price(bar.close * f, universe[i].cls);
      source[i][t] = vendor;
    }
  };
  // A free bar of series i in [lo, hi], 60 sessions clear of its earnings days.
  // Series whose earnings leave no such bar are passed over, so `next` moves on
  // to the first series that has one.
  std::size_t next = 0;
  const auto free_bar = [&](std::size_t& i, int lo, int hi, std::size_t span = 0) {
    for (;; ++i) {
      for (int attempt = 0; attempt < 200; ++attempt) {
        const auto t = static_cast<std::size_t>(rng_.integer(lo, hi));
        if (reserve(universe.at(i).id, t, t + span)) {
          return t;
        }
      }
    }
  };
  // A history stitched from two vendors: vendor B's bars before the seam, at
  // another level (×1.1-1.5 either way: under every outlier screen). One within 3%
  // of a split ratio is one vendor's history adjusted for a split the other's is
  // not, and DQ203 says so as rightly.
  const auto split_like = [](double f) {
    return std::any_of(kSplitLike.begin(), kSplitLike.end(), [f](double ratio) {
      return std::fabs(std::log(f * ratio)) <= 0.03 || std::fabs(std::log(f / ratio)) <= 0.03;
    });
  };
  for (int k = 0; k < 10; ++k, ++next) {
    const std::size_t seam = free_bar(next, 80, 520);
    rescale(next, 0, seam, factor(), "vendorB");
    const std::vector<Bar>& bars = universe[next].bars;
    labels_.emplace_back(
        universe[next].id, dates[seam], dates[seam], "source_seam",
        split_like(bars[seam].close / bars[seam - 1].close) ? "DQ205|DQ203" : "DQ205", "");
  }
  // An era of vendor B's bars at another level inside vendor A's history.
  for (int k = 0; k < 6; ++k, ++next) {
    const auto length = static_cast<std::size_t>(rng_.integer(20, 120));
    const std::size_t first = free_bar(next, 80, 420, length);
    const std::size_t last = first + length;
    rescale(next, first, last, factor(), "vendorB");
    labels_.emplace_back(universe[next].id, dates[first], dates[first], "source_era", "DQ205", "");
    labels_.emplace_back(universe[next].id, dates[last], dates[last], "source_era", "DQ205", "");
  }
  // A change of vendor with no change of level: no seam to report.
  for (int k = 0; k < 8; ++k, ++next) {
    const std::size_t at = free_bar(next, 80, 520);
    rescale(next, at, n, 1.0, "vendorC");
    labels_.emplace_back(universe[next].id, dates[at - 1], dates[at], "hn_source_switch", "",
                         "DQ2");
  }
  // A block of sessions filled late, on one night, as copies of the last close with
  // no volume: one load fault across the members.
  {
    const std::size_t block = 470;
    const auto sessions_late = static_cast<std::size_t>(rng_.integer(3, 5));
    const Date night = Date::from_days(dates[block + sessions_late + 2].days() + 1);
    for (int k = 0; k < 6; ++k, ++next) {
      SeriesPlan& plan = universe[next];
      for (std::size_t t = block; t < block + sessions_late; ++t) {
        const double prev = plan.bars[t - 1].close;
        plan.bars[t].open = plan.bars[t].high = plan.bars[t].low = plan.bars[t].close = prev;
        plan.bars[t].volume = 0.0;
        loaded[next][t] = night;
      }
    }
    labels_.emplace_back("*", night, night, "late_fill", "DQ306", "");
  }
  // Older bars of many series loaded again on one night, as they were: a vendor
  // batch with no pattern.
  {
    const Date night = Date::from_days(dates[540].days() + 1);
    for (std::size_t i = next; i < universe.size(); ++i) {
      for (std::size_t t = 420; t < 440; ++t) {
        loaded[i][t] = night;
      }
    }
    labels_.emplace_back("*", night, night, "hn_vendor_batch", "", "DQ306");
  }

  out.bars << "series,date,open,high,low,close,volume,source,loaded_on\n";
  out.plain << "series,date,open,high,low,close,volume\n";
  for (std::size_t i = 0; i < universe.size(); ++i) {
    const SeriesPlan& plan = universe[i];
    for (std::size_t t = 0; t < n; ++t) {
      const Bar& bar = plan.bars[t];
      if (!bar.present) {
        continue;
      }
      std::ostringstream row;
      row << plan.id << ',' << bar.date.to_string() << ',' << price_text(bar.open, plan.cls) << ','
          << price_text(bar.high, plan.cls) << ',' << price_text(bar.low, plan.cls) << ','
          << price_text(bar.close, plan.cls) << ',' << dorq::format_number(bar.volume);
      out.plain << row.str() << '\n';
      out.bars << row.str() << ',' << source[i][t] << ',' << loaded[i][t].to_string() << '\n';
    }
  }
  out.labels << "series,first,last,kind,expect,codes\n";
  for (const Label& l : labels_) {
    out.labels << l.series << ',' << l.first.to_string() << ',' << l.last.to_string() << ','
               << l.kind << ',' << l.expect << ',' << l.codes << '\n';
  }
}

// ---------------------------------------------------------------------------
// The classes universe (DE-32)

namespace classes {

// One class of securities: how it moves, and how often its data is wrong. Sizes are in
// a day's volatility, rates per bar.
struct Spec {
  const char* prefix;
  const char* asset_type;
  const char* leverage;  // meta.csv's; empty for none
  int count;
  double price_low, price_high;
  double volume_low, volume_high;
  double vol_low, vol_high;
  double jump_rate;  // real news: a move of jump_size volatilities, t-distributed
  double jump_size;
  double jump_fades;  // the share of jumps whose next session gives most of it back
  double bad_rate;    // a bad print
  double split_rate;  // a split the data does not record
};

constexpr std::array<Spec, 7> kSpecs = {{
    {"LRG", "equity", "", 90, 40, 300, 1e6, 8e6, 0.011, 0.02, 0.006, 5, 0.05, 0.0012, 0.0002},
    {"SML", "equity", "", 90, 6, 18, 1e5, 8e5, 0.025, 0.04, 0.002, 4, 0.0, 0.0012, 0.0004},
    {"MIC", "equity", "", 90, 0.6, 4, 2e4, 3e5, 0.05, 0.08, 0.030, 9, 0.40, 0.0012, 0.0008},
    {"IDX", "etf", "", 75, 30, 300, 5e5, 5e6, 0.006, 0.011, 0.001, 3, 0.0, 0.0012, 0.0001},
    {"LEV", "etf", "3", 75, 21, 90, 5e5, 5e6, 0.04, 0.07, 0.020, 8, 0.25, 0.0012, 0.0010},
    {"INV", "etf", "-2", 60, 21, 90, 2e5, 2e6, 0.02, 0.035, 0.002, 4, 0.0, 0.0012, 0.0010},
    {"CEF", "fund", "", 75, 8, 18, 3e4, 3e5, 0.005, 0.009, 0.001, 3, 0.0, 0.0012, 0.0},
}};

}  // namespace classes

// One series of a class: its bars, and its events' labels.
void Generator::class_series(const classes::Spec& spec, const std::string& id,
                             const std::vector<Date>& dates, std::ostream& bars) {
  const std::size_t n = dates.size();
  const auto event = [this, &id](Date first, Date last, const char* kind, const char* expect) {
    labels_.emplace_back(id, first, last, kind, expect, *expect == '\0' ? "DQ2" : "");
  };
  // Half are listed late in the window: a short history leans on its class.
  const std::size_t start =
      rng_.chance(0.5) ? n - static_cast<std::size_t>(rng_.integer(15, 80)) : 0;
  const double vol = rng_.log_uniform(spec.vol_low, spec.vol_high);
  const double volume = rng_.log_uniform(spec.volume_low, spec.volume_high);
  double level = std::log(rng_.log_uniform(spec.price_low, spec.price_high));
  double variance = vol * vol;
  double prev = std::exp(level);
  double fade = 0.0;
  double surge = 0.0;
  std::size_t free = start + 5;  // the next bar an event may take
  double split = 0.0;            // the log of the splits so far
  for (std::size_t t = start; t < n; ++t) {
    double r = std::sqrt(variance) * rng_.t4() + fade;
    const double ordinary = r;
    fade = 0.0;
    surge *= 0.7;
    // The last bar has an event on it more often: a nightly check judges that one.
    const double lift = t + 1 == n ? 25.0 : 1.0;
    const double u = rng_.uniform();
    const double jump_rate = spec.jump_rate * lift;
    const double bad_rate = spec.bad_rate * lift;
    const double split_rate = spec.split_rate * lift;
    double error = 0.0;
    double volume_step = 0.0;
    if (t >= free && u < jump_rate + bad_rate + split_rate) {
      free = t + 12;
      if (u < jump_rate) {
        const double size =
            std::clamp(spec.jump_size * vol * (0.5 + std::fabs(rng_.t4())), 0.0, 1.4);
        const double jump = rng_.chance(0.5) ? size : -size;
        r += jump;
        surge = rng_.chance(0.6) ? rng_.uniform(0.7, 2.5) : 0.0;
        fade = rng_.chance(spec.jump_fades) ? -jump * rng_.uniform(0.6, 1.0) : 0.0;
        event(dates[t], dates[std::min(t + 1, n - 1)], "hn_jump", "");
      } else if (u < jump_rate + bad_rate) {
        const double size = std::log(rng_.log_uniform(1.35, 2.5));
        error = rng_.chance(0.5) ? size : -size;
        event(dates[t], dates[t], "bad_print", "DQ201|DQ202|DQ203|DQ204|DQ601");
      } else {
        const bool reverse = std::exp(level) < 20.0 || *spec.leverage != '\0';
        static constexpr std::array<double, 3> kReverse = {4.0, 5.0, 10.0};
        static constexpr std::array<double, 3> kForward = {0.5, 1.0 / 3.0, 0.25};
        const double factor =
            (reverse ? kReverse : kForward).at(static_cast<std::size_t>(rng_.integer(0, 2)));
        volume_step = std::log(factor);
        event(dates[t], dates[t], "unreported_split", "DQ203|DQ601");
      }
    }
    split += volume_step;
    level += r + volume_step;
    prev *= std::exp(volume_step);
    variance =
        std::min(vol * vol * 0.03 + 0.06 * ordinary * ordinary + 0.91 * variance, 16.0 * vol * vol);
    const double spread = 0.5 * std::sqrt(variance) + 0.15 * std::fabs(r);
    const double wrong = std::exp(error);
    const double close = std::exp(level);
    const double open = prev * std::exp(rng_.uniform() * (level - std::log(prev)));
    const double high = std::max(open, close) * std::exp(std::fabs(rng_.normal()) * spread);
    const double low = std::min(open, close) * std::exp(-std::fabs(rng_.normal()) * spread);
    const Class cls = spec.price_high < 5.0 ? Class::kPenny : Class::kLiquid;
    const double c = round_price(close * wrong, cls);
    const double o = round_price(open * wrong, cls);
    bars << id << ',' << dates[t].to_string() << ',' << price_text(o, cls) << ','
         << price_text(std::max({round_price(high * wrong, cls), o, c}), cls) << ','
         << price_text(std::min({round_price(low * wrong, cls), o, c}), cls) << ','
         << price_text(c, cls) << ','
         << dorq::format_number(std::round(volume * std::exp(0.4 * rng_.normal() + surge - split)))
         << '\n';
    prev = close;
  }
}

void Generator::run_classes(const ClassesOutputs& out) {
  const std::vector<Date> dates = sessions(Date::from_ymd(2022, 1, 3), 420);
  out.bars << "series,date,open,high,low,close,volume\n";
  out.meta << "series,asset_type,leverage\n";
  for (const classes::Spec& spec : classes::kSpecs) {
    for (int i = 1; i <= spec.count; ++i) {
      const std::string id = std::string{spec.prefix} + (i < 10 ? "0" : "") + std::to_string(i);
      out.meta << id << ',' << spec.asset_type << ',' << spec.leverage << '\n';
      class_series(spec, id, dates, out.bars);
    }
  }
  out.labels << "series,first,last,kind,expect,codes\n";
  for (const Label& l : labels_) {
    const char* cls = l.kind == "unreported_split" ? "context_gap" : "data_error";
    if (l.expect.empty()) {
      cls = "market_fact";
    }
    out.labels << l.series << ',' << l.first.to_string() << ',' << l.last.to_string() << ','
               << l.kind << ',' << l.expect << ',' << l.codes << '\n';
    out.labels_jsonl << R"({"series":")" << l.series << R"(","first":")" << l.first.to_string()
                     << R"(","last":")" << l.last.to_string() << R"(","class":")" << cls
                     << R"(","kind":")" << l.kind << R"(",)"
                     << (l.expect.empty() ? R"("codes":")" + l.codes + "\""
                                          : R"("expect":")" + l.expect + "\"")
                     << R"(,"verified":true})" << '\n';
  }
}

// ---------------------------------------------------------------------------
// The feeds universe (DE-21)

void Generator::run_feeds(const FeedsOutputs& out) {
  constexpr int kSessions = 500;
  constexpr std::size_t kFamily = 4;  // funds a family has
  const std::vector<Date> dates = sessions(Date::from_ymd(2023, 1, 3), kSessions);
  const std::size_t n = dates.size();
  std::vector<double> market(n);
  double variance = 0.01 * 0.01;
  for (std::size_t t = 0; t < n; ++t) {
    market[t] = std::sqrt(variance) * rng_.t4();
    variance = 0.01 * 0.01 * 0.04 + 0.08 * market[t] * market[t] + 0.88 * variance;
  }
  // 40 thin funds on XARC in families of four, and 30 liquid names on XNAS.
  std::vector<SeriesPlan> universe;
  std::vector<double> no_trade;  // a fund's chance of no trade on a full session
  for (int i = 0; i < 40; ++i) {
    SeriesPlan plan;
    plan.id = std::string{"FND"} + (i < 9 ? "0" : "") + std::to_string(i + 1);
    plan.cls = Class::kFund;
    plan.peer_group = "fam" + std::string{i / 4 < 9 ? "0" : ""} + std::to_string(i / 4 + 1);
    plan.price = rng_.log_uniform(15, 80);
    plan.vol = rng_.uniform(0.004, 0.009);
    plan.volume = 1.0;  // set below, by its trades
    plan.beta = rng_.uniform(0.3, 1.0);
    universe.push_back(std::move(plan));
    no_trade.push_back(rng_.log_uniform(0.01, 0.2));
  }
  for (int i = 0; i < 30; ++i) {
    SeriesPlan plan;
    plan.id = std::string{"LQS"} + (i < 9 ? "0" : "") + std::to_string(i + 1);
    plan.cls = Class::kLiquid;
    plan.price = rng_.log_uniform(20, 200);
    plan.vol = rng_.uniform(0.012, 0.025);
    plan.volume = rng_.log_uniform(5e5, 5e6);
    plan.beta = rng_.uniform(0.6, 1.3);
    universe.push_back(std::move(plan));
  }
  for (SeriesPlan& plan : universe) {
    simulate(plan, dates, market, n);
  }
  // A session's trading intensity: half on a half day, 0.6 on three thin market
  // days that are not.
  std::vector<double> intensity(n, 1.0);
  for (std::size_t t = 0; t < n; ++t) {
    if (calendar_.is_half_day(dates[t])) {
      intensity[t] = 0.5;
      labels_.emplace_back("*", dates[t], dates[t], "hn_half_day", "", "DQ30");
    }
  }
  for (int k = 0; k < 3;) {
    const auto t = static_cast<std::size_t>(rng_.integer(60, static_cast<int>(n) - 60));
    if (intensity[t] != 1.0) {
      continue;
    }
    intensity[t] = 0.6;
    labels_.emplace_back("*", dates[t], dates[t], "hn_thin_day", "", "DQ30");
    ++k;
  }
  // A fund trades on a session with probability 1 - q^intensity (trades arrive
  // as a Poisson stream); with no trade the feed has no bar. Volume: about a
  // thousand shares a trade.
  for (std::size_t i = 0; i < no_trade.size(); ++i) {
    const double rate = -std::log(no_trade[i]);
    for (std::size_t t = 0; t < n; ++t) {
      Bar& bar = universe[i].bars[t];
      bar.present = t == 0 || !rng_.chance(std::exp(-rate * intensity[t]));
      bar.volume = std::round(1000.0 * rate * intensity[t] * std::exp(0.4 * rng_.normal()));
    }
  }
  // The last family splits 2:1 on the last bar, with nothing on file: every member
  // trades on the last two sessions.
  const std::size_t last = n - 1;
  const std::size_t family = universe.size() - 30 - kFamily;
  for (std::size_t i = family; i < family + kFamily; ++i) {
    Bar& bar = universe[i].bars[last];
    universe[i].bars[last - 1].present = true;
    bar.present = true;
    bar.open = round_price(bar.open * 0.5, Class::kFund);
    bar.high = round_price(bar.high * 0.5, Class::kFund);
    bar.low = round_price(bar.low * 0.5, Class::kFund);
    bar.close = round_price(bar.close * 0.5, Class::kFund);
    bar.volume *= 2.0;
    labels_.emplace_back(universe[i].id, dates[last], dates[last], "family_split", "DQ203", "");
  }
  labels_.emplace_back("*", dates[last], dates[last], "family_split", "DQ601", "");
  // Two partial feed outages: three sessions for eight funds, two for five,
  // outside the splitting family and clear of the hard negatives.
  std::vector<std::size_t> funds(family);
  for (std::size_t i = 0; i < family; ++i) {
    funds[i] = i;
  }
  for (const auto& [lo, hi, length, hit] :
       {std::tuple{150, 250, 3, 8}, std::tuple{300, 400, 2, 5}}) {
    std::size_t start = 0;
    for (;;) {
      start = static_cast<std::size_t>(rng_.integer(lo, hi));
      bool clear = true;
      for (std::size_t t = start - 2; t < start + static_cast<std::size_t>(length) + 2; ++t) {
        clear = clear && intensity[t] == 1.0;
      }
      if (clear) {
        break;
      }
    }
    const std::size_t end = start + static_cast<std::size_t>(length) - 1;
    for (int k = 0; k < hit; ++k) {
      const auto pick =
          static_cast<std::size_t>(rng_.integer(k, static_cast<int>(funds.size()) - 1));
      std::swap(funds[static_cast<std::size_t>(k)], funds[pick]);
    }
    std::vector<std::size_t> members(funds.begin(), funds.begin() + hit);
    std::sort(members.begin(), members.end());
    for (const std::size_t i : members) {
      for (std::size_t t = start; t <= end; ++t) {
        universe[i].bars[t].present = false;
      }
      universe[i].bars[end + 1].present = true;  // the feed is back
      // DQ303 names the fund as a member, and its DQ301 is at info (scored by
      // tests/synth_feeds_gate.cmake). One that trades on more than 95% of sessions
      // is one the dense test counts too.
      labels_.emplace_back(universe[i].id, dates[start], dates[end],
                           no_trade[i] >= 0.05 ? "feed_gap" : "feed_gap_dense", "DQ301", "");
    }
    labels_.emplace_back("*", dates[start], dates[end], "group_load_failure", "DQ303", "");
  }

  out.bars << "series,date,open,high,low,close,volume\n";
  for (const SeriesPlan& plan : universe) {
    for (const Bar& bar : plan.bars) {
      if (!bar.present) {
        continue;
      }
      out.bars << plan.id << ',' << bar.date.to_string() << ',' << price_text(bar.open, plan.cls)
               << ',' << price_text(bar.high, plan.cls) << ',' << price_text(bar.low, plan.cls)
               << ',' << price_text(bar.close, plan.cls) << ','
               << dorq::format_number(std::max(bar.volume, 100.0)) << '\n';
    }
  }
  out.meta << "series,asset_type,peer_group,exchange\n";
  for (const SeriesPlan& plan : universe) {
    const bool fund = plan.cls == Class::kFund;
    out.meta << plan.id << ',' << (fund ? "etf" : "equity") << ',' << plan.peer_group << ','
             << (fund ? "XARC" : "XNAS") << '\n';
  }
  out.labels << "series,first,last,kind,expect,codes\n";
  for (const Label& l : labels_) {
    out.labels << l.series << ',' << l.first.to_string() << ',' << l.last.to_string() << ','
               << l.kind << ',' << l.expect << ',' << l.codes << '\n';
  }
}

// ---------------------------------------------------------------------------
// Scoring

struct Result {
  std::string series;
  Date first;
  Date last;
  std::string code;
  std::string severity;
  std::string message;
  double p_error = 0.0;
  // A statement finding's period, version and item, from the CSV's statement
  // columns; empty when the finding names none.
  std::string statement;
  std::string period_type;
  std::string version;
  std::string item;
};

std::vector<std::vector<std::string>> read_csv(const std::string& path) {
  const std::ifstream in(path, std::ios::binary);
  if (!in) {
    throw std::runtime_error(path + ": cannot open the file");
  }
  std::ostringstream text;
  text << in.rdbuf();
  std::vector<std::vector<std::string>> rows;
  dorq::CsvParser parser(',');
  const auto on_record = [&rows](std::span<const std::string_view> fields, std::uint32_t) {
    rows.emplace_back(fields.begin(), fields.end());
  };
  parser.feed(text.str(), on_record);
  parser.finish(on_record);
  return rows;
}

std::size_t column(const std::vector<std::string>& header, std::string_view name) {
  const auto it = std::find(header.begin(), header.end(), name);
  if (it == header.end()) {
    throw std::runtime_error("no column \"" + std::string{name} + "\"");
  }
  return static_cast<std::size_t>(it - header.begin());
}

Date date_of(const std::string& text) {
  const auto date = dorq::parse_date(text);
  if (!date) {
    throw std::runtime_error("bad date \"" + text + "\"");
  }
  return *date;
}

// A statements label's period, version and item, for people: " income quarter v1
// revenue". Empty for a bars label.
std::string scope(const Label& l) {
  std::string out;
  for (const std::string* field : {&l.statement, &l.period_type, &l.version, &l.item}) {
    if (!field->empty()) {
      out += (field == &l.version ? " v" : " ") + *field;
    }
  }
  return out;
}

// A label's statement field against a result's: either may cover every value.
bool same(const std::string& label, const std::string& result) {
  return label.empty() || result.empty() || label == result;
}

bool overlaps(const Result& r, const Label& l, int slack_days) {
  if (l.series != "*" && l.series != r.series) {
    return false;
  }
  if (!same(l.statement, r.statement) || !same(l.period_type, r.period_type) ||
      !same(l.version, r.version) || !same(l.item, r.item)) {
    return false;
  }
  if (l.series == "*" && !l.expect.empty() && !r.series.empty()) {
    return false;  // a cross-sectional label wants the cross-sectional row
  }
  return r.first.days() <= l.last.days() + slack_days &&
         l.first.days() <= r.last.days() + slack_days;
}

// A label's expected code, or one of several ("DQ201|DQ202").
bool expects(const Label& l, const std::string& code) {
  std::string_view rest = l.expect;
  while (!rest.empty()) {
    const auto bar = rest.find('|');
    if (rest.substr(0, bar) == code) {
      return true;
    }
    rest = bar == std::string_view::npos ? std::string_view{} : rest.substr(bar + 1);
  }
  return false;
}

struct Gate {
  std::string code;
  std::string metric;
  double bound = 0.0;
};

std::vector<Gate> read_gates(const std::string& path) {
  std::vector<Gate> gates;
  std::ifstream in(path);
  if (!in) {
    throw std::runtime_error(path + ": cannot open the file");
  }
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line.front() == '#') {
      continue;
    }
    std::istringstream words(line);
    Gate gate;
    words >> gate.code >> gate.metric >> gate.bound;
    gates.push_back(gate);
  }
  return gates;
}

// A column's index, or nullopt when the header lacks it.
std::optional<std::size_t> optional_column(const std::vector<std::string>& header,
                                           std::string_view name) {
  const auto it = std::find(header.begin(), header.end(), name);
  if (it == header.end()) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(it - header.begin());
}

// A cell of an optional column, or empty.
std::string cell_of(const std::vector<std::string>& row, std::optional<std::size_t> col) {
  return col && *col < row.size() ? row[*col] : std::string{};
}

std::vector<Label> read_labels(const std::string& path) {
  std::vector<Label> labels;
  const auto rows = read_csv(path);
  const auto& h = rows.at(0);
  // A statements universe's labels name the period, version and item they cover.
  const auto statement = optional_column(h, "statement");
  const auto period_type = optional_column(h, "period_type");
  const auto version = optional_column(h, "version_no");
  const auto item = optional_column(h, "item");
  for (std::size_t i = 1; i < rows.size(); ++i) {
    const auto& row = rows[i];
    Label label(row.at(column(h, "series")), date_of(row.at(column(h, "first"))),
                date_of(row.at(column(h, "last"))), row.at(column(h, "kind")),
                row.at(column(h, "expect")), row.at(column(h, "codes")));
    label.statement = cell_of(row, statement);
    label.period_type = cell_of(row, period_type);
    label.version = cell_of(row, version);
    label.item = cell_of(row, item);
    labels.push_back(std::move(label));
  }
  return labels;
}

// dorq's --format csv output, at warn and above: precision and recall are
// measured there.
// The results of a CSV report. Info findings only where the caller asks for them.
std::vector<Result> read_results(const std::string& path, bool with_info = false) {
  std::vector<Result> results;
  const auto rows = read_csv(path);
  if (rows.empty()) {
    return results;
  }
  const auto& h = rows.at(0);
  // A statements run's CSV has these after the message.
  const auto statement = optional_column(h, "statement");
  const auto period_type = optional_column(h, "period_type");
  const auto version = optional_column(h, "version_no");
  const auto item = optional_column(h, "item");
  const auto p_error = optional_column(h, "p_error");
  for (std::size_t i = 1; i < rows.size(); ++i) {
    const auto& row = rows[i];
    Result r;
    if (const std::string p = cell_of(row, p_error); !p.empty()) {
      r.p_error = std::stod(p);
    }
    r.statement = cell_of(row, statement);
    r.period_type = cell_of(row, period_type);
    r.version = cell_of(row, version);
    r.item = cell_of(row, item);
    r.severity = row.at(column(h, "severity"));
    if (r.severity == "info" && !with_info) {
      continue;
    }
    r.series = row.at(column(h, "series"));
    r.first = date_of(row.at(column(h, "date")));
    const std::string& end = row.at(column(h, "end_date"));
    r.last = end.empty() ? r.first : date_of(end);
    r.code = row.at(column(h, "code"));
    r.message = row.at(column(h, "message"));
    results.push_back(std::move(r));
  }
  return results;
}

double ratio(int a, int b) { return b == 0 ? 1.0 : static_cast<double>(a) / b; }

std::string fixed3(double x) {
  std::ostringstream out;
  out.setf(std::ios::fixed);
  out.precision(3);
  out << x;
  return out.str();
}

constexpr int kSlack = 3;  // calendar days of slack in matching a date

// Results against labels.
class Tally {
 public:
  struct Counts {
    int reported = 0;
    int correct = 0;
    int other_fault = 0;
    int false_positive = 0;
    int labels = 0;
    int found = 0;
  };

  Tally(const std::vector<Label>& labels, const std::vector<Gate>& gates, bool verbose)
      : labels_(labels), gates_(gates), verbose_(verbose) {}

  void add(const Result& r) {
    Counts& c = by_code_[r.code];
    ++c.reported;
    bool correct = false;
    bool other = false;
    for (const Label& l : labels_) {
      if (!l.expect.empty() && overlaps(r, l, kSlack)) {
        (expects(l, r.code) ? correct : other) = true;
      }
    }
    if (correct) {
      ++c.correct;
    } else if (other) {
      ++c.other_fault;
    } else {
      ++c.false_positive;
      if (!hard_negative(r) && narrate(r.code)) {
        std::cout << "false positive: " << r.series << " " << r.first.to_string() << " " << r.code
                  << " " << r.message << "\n";
      }
    }
  }

  void recall(const std::vector<Result>& results) {
    for (const Label& l : labels_) {
      if (l.expect.empty()) {
        continue;
      }
      const std::string code = l.expect.substr(0, l.expect.find('|'));
      Counts& c = by_code_[code];
      ++c.labels;
      const bool found = std::any_of(results.begin(), results.end(), [&](const Result& r) {
        return expects(l, r.code) && overlaps(r, l, kSlack);
      });
      c.found += found ? 1 : 0;
      Counts& k = by_kind_[l.kind];
      ++k.labels;
      k.found += found ? 1 : 0;
      if (!found && narrate(code)) {
        std::cout << "missed (" << l.kind << "): " << l.series << " " << l.first.to_string() << ".."
                  << l.last.to_string() << scope(l) << " " << l.expect << "\n";
      }
    }
  }

  void print() {
    std::cout << "At warn and above. precision: the right code for an injected fault; fault\n"
                 "precision: any injected fault; recall: faults reported with the right code.\n\n"
                 "code    reported  right  other fault  false  precision  fault prec.  faults  "
                 "found  recall\n";
    for (const auto& [code, c] : by_code_) {
      std::string line = code;
      const auto cell = [&line](const std::string& text, std::size_t width) {
        line += std::string(width > text.size() ? width - text.size() : 1, ' ');
        line += text;
      };
      cell(std::to_string(c.reported), 11);
      cell(std::to_string(c.correct), 7);
      cell(std::to_string(c.other_fault), 13);
      cell(std::to_string(c.false_positive), 7);
      cell(fixed3(ratio(c.correct, c.reported)), 11);
      cell(fixed3(ratio(c.correct + c.other_fault, c.reported)), 13);
      cell(std::to_string(c.labels), 8);
      cell(std::to_string(c.found), 7);
      cell(fixed3(ratio(c.found, c.labels)), 8);
      std::cout << line << "\n";
    }
    std::cout << "\nfaults found with a code they expect, by kind:";
    for (const auto& [kind, k] : by_kind_) {
      std::cout << " " << kind << " " << k.found << "/" << k.labels;
    }
    std::cout << "\nhard negatives reported at warn or above:";
    std::set<std::string> kinds;
    for (const Label& l : labels_) {
      if (l.expect.empty()) {
        kinds.insert(l.kind);
      }
    }
    for (const std::string& kind : kinds) {
      std::cout << " " << kind << " " << hard_hits_[kind];
    }
    std::cout << "\n";
  }

  // The number of gates that fail, or -1 for a gate that names no metric dorq-synth knows.
  int failures() {
    int failed = 0;
    for (const Gate& gate : gates_) {
      const std::optional<double> value = metric(gate);
      if (!value) {
        std::cerr << "unknown metric \"" << gate.metric << "\" in the gates\n";
        return -1;
      }
      const bool ok = gate.metric == "max" ? *value <= gate.bound : *value >= gate.bound;
      if (!ok) {
        std::cout << "GATE FAILED: " << gate.code << " " << gate.metric << " "
                  << dorq::format_number(gate.bound) << " (got " << fixed3(*value) << ")\n";
        ++failed;
      }
    }
    return failed;
  }

 private:
  // With gates, the narration covers the codes they judge.
  [[nodiscard]] bool narrate(const std::string& code) const {
    return verbose_ &&
           (gates_.empty() || std::any_of(gates_.begin(), gates_.end(),
                                          [&](const Gate& g) { return g.code == code; }));
  }

  // Counts a false positive that overlaps a hard negative; true when one does.
  bool hard_negative(const Result& r) {
    bool hard = false;
    for (const Label& l : labels_) {
      if (!l.expect.empty() || !overlaps(r, l, 0) || !r.code.starts_with(l.codes)) {
        continue;
      }
      hard_hits_[l.kind] += hard ? 0 : 1;
      hard = true;
      if (verbose_) {
        std::cout << "hard negative (" << l.kind << "): " << r.series << " " << r.first.to_string()
                  << " " << r.code << " " << r.message << "\n";
      }
    }
    return hard;
  }

  std::optional<double> metric(const Gate& gate) {
    if (gate.metric == "max") {  // a code's reports, or a hard-negative kind's
      return gate.code.starts_with("DQ") ? by_code_[gate.code].reported : hard_hits_[gate.code];
    }
    if (!gate.code.starts_with("DQ")) {  // a fault kind: its labels found with a code they expect
      const Counts& k = by_kind_[gate.code];
      return gate.metric == "recall" ? std::optional<double>{ratio(k.found, k.labels)}
                                     : std::nullopt;
    }
    const Counts& c = by_code_[gate.code];
    if (gate.metric == "precision") {
      return ratio(c.correct, c.reported);
    }
    if (gate.metric == "fault_precision") {
      return ratio(c.correct + c.other_fault, c.reported);
    }
    if (gate.metric == "recall") {
      return ratio(c.found, c.labels);
    }
    return std::nullopt;
  }

  const std::vector<Label>& labels_;
  const std::vector<Gate>& gates_;
  bool verbose_ = false;
  std::map<std::string, Counts> by_code_;
  std::map<std::string, Counts> by_kind_;  // faults, by label kind: labels and found
  std::map<std::string, int> hard_hits_;   // by hard-negative kind
};

int score(const std::string& labels_path, const std::string& results_path,
          const std::string& gates_path, bool verbose) {
  const std::vector<Gate> gates = gates_path.empty() ? std::vector<Gate>{} : read_gates(gates_path);
  const std::vector<Label> labels = read_labels(labels_path);
  const std::vector<Result> results = read_results(results_path);
  Tally tally(labels, gates, verbose);
  for (const Result& r : results) {
    tally.add(r);
  }
  tally.recall(results);
  tally.print();
  const int failed = tally.failures();
  if (failed < 0) {
    return 2;
  }
  if (!gates.empty() && failed == 0) {
    std::cout << "all gates passed\n";
  }
  return failed == 0 ? 0 : 1;
}

// The precision of a ranking at a fixed recall (DE-32): results ordered by p_error, down
// to where that share of the labelled faults has a report. A fault counts at the largest
// p_error among the reports that overlap it; a report that overlaps none is false. The
// severity plays no part, so two fits compare whatever they report at warn.
double precision_at(const std::string& labels_path, const std::string& results_path,
                    double recall) {
  const std::vector<Label> labels = read_labels(labels_path);
  const std::vector<Result> results = read_results(results_path, true);
  std::vector<double> found;
  std::vector<double> wrong;
  std::vector<const Label*> faults;
  for (const Label& l : labels) {
    if (!l.expect.empty()) {
      faults.push_back(&l);
    }
  }
  found.assign(faults.size(), 0.0);
  for (const Result& r : results) {
    bool on_fault = false;
    for (std::size_t i = 0; i < faults.size(); ++i) {
      if (overlaps(r, *faults[i], 3)) {
        on_fault = true;
        found[i] = std::max(found[i], r.p_error);
      }
    }
    if (!on_fault) {
      wrong.push_back(r.p_error);
    }
  }
  if (found.empty()) {
    return 0.0;
  }
  std::sort(found.rbegin(), found.rend());
  const auto wanted = static_cast<std::size_t>(
      std::ceil(std::clamp(recall, 0.0, 1.0) * static_cast<double>(found.size())));
  const double floor = found.at(std::max<std::size_t>(wanted, 1) - 1);
  if (floor <= 0.0) {
    return 0.0;  // that share is never reached
  }
  const auto at_least = [floor](double p) { return p >= floor; };
  const auto right = static_cast<double>(std::count_if(found.begin(), found.end(), at_least));
  return right / (right + static_cast<double>(std::count_if(wrong.begin(), wrong.end(), at_least)));
}

// Copies JSON Lines text, with each number that has a fraction or an exponent
// rounded to `digits` significant digits. The last digit or two of such a number
// depend on the C library's log and exp (ADR 0001), so the bars golden test
// (tests/bars_golden.cmake) hashes this copy. Text inside strings and whole
// numbers are copied as they are.
std::string round_numbers(std::string_view text, int digits) {
  std::string out;
  out.reserve(text.size());
  bool in_string = false;
  for (std::size_t i = 0; i < text.size();) {
    const char c = text[i];
    if (in_string && c == '\\') {
      out += text.substr(i, 2);
      i += 2;
      continue;
    }
    if (c == '"') {
      in_string = !in_string;
    }
    if (in_string || (c != '-' && (c < '0' || c > '9'))) {
      out += c;
      ++i;
      continue;
    }
    const std::string_view token = text.substr(i, text.find_first_not_of("+-.0123456789Ee", i) - i);
    i += token.size();
    double value = 0.0;
    const auto [end, error] = std::from_chars(token.data(), token.data() + token.size(), value);
    if (error != std::errc{} || end != token.data() + token.size()) {
      throw std::runtime_error("not a number: " + std::string(token));
    }
    if (token.find_first_of(".Ee") == std::string_view::npos) {
      out += token;
      continue;
    }
    std::array<char, 64> buffer{};
    const auto written = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value,
                                       std::chars_format::general, digits);
    out.append(buffer.data(), written.ptr);
  }
  return out;
}

void print_precision(const std::string& labels, const std::string& results, double recall) {
  const double precision = precision_at(labels, results, recall);
  std::cout << dorq::format_number(std::round(1000.0 * precision) / 1000.0) << "\n";
}

int write_classes(const std::filesystem::path& out, std::uint64_t seed) {
  std::filesystem::create_directories(out);
  std::ofstream bars(out / "bars.csv", std::ios::binary);
  std::ofstream meta(out / "meta.csv", std::ios::binary);
  std::ofstream labels(out / "labels.csv", std::ios::binary);
  std::ofstream labels_jsonl(out / "labels.jsonl", std::ios::binary);
  Generator(seed).run_classes({bars, meta, labels, labels_jsonl});
  return bars && meta && labels && labels_jsonl ? 0 : 2;
}

// K universes' bars in one file, the series of copy i named "<i>_<id>": a large input
// for timing (doc/performance.md). Copy i uses seed N + i.
int write_bench(const std::string& out, std::uint64_t copies, std::uint64_t seed) {
  std::ofstream bars(out, std::ios::binary);
  std::ostringstream ignored;
  bars << "series,date,open,high,low,close,volume\n";
  for (std::uint64_t i = 0; i < copies; ++i) {
    ignored.str("");
    Generator(seed + i, std::to_string(i) + "_")
        .run({bars, ignored, ignored, ignored, ignored, ignored, ignored});
  }
  return bars ? 0 : 2;
}

int usage() {
  std::cerr << "usage: dorq-synth generate [--seed N] --out DIR\n"
               "       dorq-synth statements [--seed N] --out DIR\n"
               "       dorq-synth verify-statements --dir DIR --config F\n"
               "       dorq-synth newest [--seed N] --out DIR\n"
               "       dorq-synth provenance [--seed N] --out DIR\n"
               "       dorq-synth feeds [--seed N] --out DIR\n"
               "       dorq-synth classes [--seed N] --out DIR\n"
               "       dorq-synth score --labels F --results F [--gates F] [--verbose]\n"
               "       dorq-synth precision --labels F --results F --recall X\n"
               "       dorq-synth round --in F --out F [--digits N]\n"
               "       dorq-synth bench --copies K [--seed N] --out FILE\n";
  return 2;
}

}  // namespace

int main(int argc, char** argv) {
  const std::span<char*> argument_span(argv, static_cast<std::size_t>(argc));
  const std::vector<std::string> args(argument_span.begin(), argument_span.end());
  if (args.size() < 2) {
    return usage();
  }
  const auto value = [&args](std::string_view flag) -> std::optional<std::string> {
    for (std::size_t i = 2; i + 1 < args.size(); ++i) {
      if (args[i] == flag) {
        return args[i + 1];
      }
    }
    return std::nullopt;
  };
  try {
    if (args[1] == "generate") {
      const auto out = value("--out");
      if (!out) {
        return usage();
      }
      const std::uint64_t seed = std::stoull(value("--seed").value_or("1"));
      std::filesystem::create_directories(*out);
      std::ofstream bars(std::filesystem::path(*out) / "bars.csv", std::ios::binary);
      std::ofstream points(std::filesystem::path(*out) / "points.csv", std::ios::binary);
      std::ofstream labels(std::filesystem::path(*out) / "labels.csv", std::ios::binary);
      std::ofstream labels_jsonl(std::filesystem::path(*out) / "labels.jsonl", std::ios::binary);
      std::ofstream actions(std::filesystem::path(*out) / "actions.csv", std::ios::binary);
      std::ofstream meta(std::filesystem::path(*out) / "meta.csv", std::ios::binary);
      std::ofstream market(std::filesystem::path(*out) / "market.csv", std::ios::binary);
      Generator(seed).run({bars, points, labels, labels_jsonl, actions, meta, market});
      return 0;
    }
    if (args[1] == "newest") {
      const auto out = value("--out");
      if (!out) {
        return usage();
      }
      const std::uint64_t seed = std::stoull(value("--seed").value_or("1"));
      std::filesystem::create_directories(*out);
      std::ofstream end(std::filesystem::path(*out) / "end.csv", std::ios::binary);
      std::ofstream later(std::filesystem::path(*out) / "later.csv", std::ios::binary);
      std::ofstream labels(std::filesystem::path(*out) / "labels.csv", std::ios::binary);
      Generator(seed).run_newest({end, later, labels});
      return end && later && labels ? 0 : 2;
    }
    if (args[1] == "feeds") {
      const auto out = value("--out");
      if (!out) {
        return usage();
      }
      const std::uint64_t seed = std::stoull(value("--seed").value_or("1"));
      std::filesystem::create_directories(*out);
      std::ofstream bars(std::filesystem::path(*out) / "bars.csv", std::ios::binary);
      std::ofstream meta(std::filesystem::path(*out) / "meta.csv", std::ios::binary);
      std::ofstream labels(std::filesystem::path(*out) / "labels.csv", std::ios::binary);
      Generator(seed).run_feeds({bars, meta, labels});
      return bars && meta && labels ? 0 : 2;
    }
    if (args[1] == "classes") {
      const auto out = value("--out");
      return out ? write_classes(*out, std::stoull(value("--seed").value_or("1"))) : usage();
    }
    if (args[1] == "provenance") {
      const auto out = value("--out");
      if (!out) {
        return usage();
      }
      const std::uint64_t seed = std::stoull(value("--seed").value_or("1"));
      std::filesystem::create_directories(*out);
      std::ofstream bars(std::filesystem::path(*out) / "bars.csv", std::ios::binary);
      std::ofstream plain(std::filesystem::path(*out) / "plain.csv", std::ios::binary);
      std::ofstream labels(std::filesystem::path(*out) / "labels.csv", std::ios::binary);
      Generator(seed).run_provenance({bars, plain, labels});
      return bars && plain && labels ? 0 : 2;
    }
    if (args[1] == "statements") {
      const auto out = value("--out");
      if (!out) {
        return usage();
      }
      synth::generate_statements(std::stoull(value("--seed").value_or("1")), *out);
      return 0;
    }
    if (args[1] == "verify-statements") {
      const auto dir = value("--dir");
      const auto config = value("--config");
      if (!dir || !config) {
        return usage();
      }
      return synth::verify_statements(*dir, *config) == 0 ? 0 : 1;
    }
    if (args[1] == "bench") {
      const auto out = value("--out");
      const auto copies = value("--copies");
      if (!out || !copies) {
        return usage();
      }
      return write_bench(*out, std::stoull(*copies), std::stoull(value("--seed").value_or("1")));
    }
    if (args[1] == "round") {
      const auto in = value("--in");
      const auto out = value("--out");
      if (!in || !out) {
        return usage();
      }
      const int digits = std::stoi(value("--digits").value_or("10"));
      const std::ifstream source(*in, std::ios::binary);
      std::ostringstream text;
      text << source.rdbuf();
      std::ofstream rounded(*out, std::ios::binary);
      rounded << round_numbers(text.str(), digits);
      return source && rounded.flush() ? 0 : 2;
    }
    if (args[1] == "precision") {
      const auto labels = value("--labels");
      const auto results = value("--results");
      const auto recall = value("--recall");
      if (!labels || !results || !recall) {
        return usage();
      }
      print_precision(*labels, *results, std::stod(*recall));
      return 0;
    }
    if (args[1] == "score") {
      const auto labels = value("--labels");
      const auto results = value("--results");
      if (!labels || !results) {
        return usage();
      }
      const bool verbose = std::find(args.begin(), args.end(), "--verbose") != args.end();
      return score(*labels, *results, value("--gates").value_or(""), verbose);
    }
  } catch (const std::exception& error) {
    std::cerr << "dorq-synth: " << error.what() << "\n";
    return 2;
  }
  return usage();
}
