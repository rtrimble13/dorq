#pragma once

// The constants of dorq's models (DE-35): each check's evidence weights, spreads and
// screens, which a config file, a profile and `dorq calibrate --constants` can set.
// The priors have sections of their own ([priors] and [statements.priors]).
//
// A group is a struct of doubles (or arrays of them), one TOML table. Its `each`
// calls f(key, value, span) for every member in order, which is what reads, writes,
// patches and fits it; `complete` fails the build when a member is left out.
//
// Not here: numerical guards, iteration counts, how many bars or periods a window
// takes, and facts (a month's days, a power of ten).

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dorq {

// What values a constant may take, and the scale a fit moves it on. The spans keep the
// constants that go together in order and their sums under 1, whatever is set.
struct ConstantSpan {
  enum class Scale : std::uint8_t {
    kProbability,  // by its log odds
    kPositive,     // by its log
    kEvidence,     // as it is: a log Bayes factor, or a log ratio
  };
  double low = 0.0;
  double high = 0.0;
  Scale scale = Scale::kPositive;
};

inline constexpr ConstantSpan kProbabilitySpan{1e-12, 1.0 - 1e-9,
                                               ConstantSpan::Scale::kProbability};
inline constexpr ConstantSpan kPositiveSpan{1e-9, 1e9, ConstantSpan::Scale::kPositive};
inline constexpr ConstantSpan kEvidenceSpan{-50.0, 50.0, ConstantSpan::Scale::kEvidence};

// ---------------------------------------------------------------------------
// Bars and point series.

// [price.model]: the price action model (DQ2xx), DQ501's runs and the splits on file
// (DQ701 to DQ704). doc/checks/DQ201.md explains it.
struct PriceModel {
  // The volatility every move is judged on. A return more than `clip` standard
  // deviations from zero updates the estimate as if it were exactly that many; the
  // class prior counts as class_weight returns against the series' own, and the
  // filters start from start_weight returns' worth of it.
  double clip = 4.0;
  double class_weight = 10.0;
  double start_weight = 10.0;
  // The class prior: a day's volatility at a median price under 1, under 5, under 20
  // and above, times thin_volatility where the median dollar volume is under 100,000.
  static constexpr double kThinDollarVolume = 1e5;
  std::array<double, 4> class_volatility = {0.08, 0.045, 0.03, 0.02};
  double thin_volatility = 1.5;
  // Beta, with --market: a series' own regression on it, shrunk toward 1 by this many
  // market-sized returns; locally, discounted either side of each bar. A return more
  // than beta_outlier robust standard deviations out says nothing about it.
  double beta_weight = 20.0;
  double beta_discount = 0.99;
  double beta_outlier = 5.0;
  // How far a series' beta on the day may be from the estimate: the residual of a
  // market move m carries an error of about this times m (DQ602).
  double beta_error = 0.5;
  // DQ602: the forgetting factor of the market's own volatility.
  double market_discount = 0.97;
  double market_day = 5.0;  // ... and a day it moves this many standard deviations
  // A print at the bid or the ask: about this share of the grid step.
  double bounce = 0.7;

  // The return. A history segment's: the log ratio between two unrelated prices.
  double segment_spread = 1.2;
  // A scale error's: these weights on 10, 100, ... either way (they sum to 1), and
  // scale_broad on a ratio that is no power of ten.
  double scale_broad = 0.001;
  std::array<double, 6> scale_powers = {0.5, 0.3, 0.1, 0.05, 0.03, 0.02};
  // A split's direction by the price before it: every split a reverse one at $5, a
  // forward one at $40, log-linear between, and at least this chance of either.
  double split_reverse_price = 5.0;
  double split_forward_price = 40.0;
  double split_least = 0.05;
  // A distribution not yet on file: a drop between these shares.
  double distribution_least = 0.02;
  double distribution_most = 0.35;
  // A bad value of a point series, on its value scale: the log ratio of the moves'
  // size after to before, when the units do not change.
  double noise_spread = 0.7;
  // After a real move volatility rises, by about this share of the move's size (the
  // square root of a GARCH model's reaction coefficient, about 0.06).
  double aftershock = 0.25;

  // The bar. P(close outside [low, high]): of a genuine bar, a bad print, a bad close.
  double range_genuine = 1e-3;
  double range_bad_print = 0.05;
  double range_bad_close = 0.9;
  // P(a violent session), a range [price] violent_range times the usual: ordinary;
  // more for a surprising real move; a value at the wrong scale; a bad print; a
  // split's first session; another security's first bar.
  double violent_ordinary = 0.02;
  double violent_surprise = 0.1;
  double violent_scale = 0.01;
  double violent_bad_print = 0.05;
  double violent_split = 0.1;
  double violent_segment = 0.05;

  // The volume. P(none on the day) of a genuine bar and of a bad value.
  double no_trade_genuine = 0.002;
  double no_trade_error = 0.05;
  // Logs, against the usual: on the day of a surprising real move, and of a bad print.
  double surge = 1.0;
  double bad_print_volume = -0.3;
  // How far a level drifts over a few months; after a split, share volume follows the
  // ratio more closely than that; another security's may be anywhere.
  double volume_drift = 0.5;
  double split_volume_drift = 0.3;
  double segment_volume_drift = 2.0;
  // News can draw ten to ten thousand times the usual volume, which then decays over
  // days: the share of surprising real moves that do, and the log ratio on the day and
  // after it, each give or take a spread.
  double surge_share = 0.15;
  double surge_day = 4.0;
  double surge_day_spread = 2.5;
  double surge_after = 2.5;
  double surge_after_spread = 2.0;
  // The log level after a move, against before, that counts as a surge (DQ601).
  double surge_shift = 1.6094379124341003;  // log 5
  // A volume base under this share of [coverage] trade_size is none: a round lot.
  double round_lot = 0.1;

  // The history. P(a round price) of a new listing, and of any bar; the prices.
  std::array<double, 5> listing_prices = {10.0, 20.0, 25.0, 50.0, 100.0};
  double listing_round = 0.3;
  double listing_round_chance = 0.01;
  // P(the prices' decimals change) without a new segment or a scale.
  double precision_change = 0.1;
  // How far the volatility moves, on the log scale, across an ordinary bar, and into
  // another security's history.
  double volatility_shift = 0.35;
  double segment_volatility_shift = 1.0;
  // A gap means another security's history on a series that trades on this share of
  // sessions; a sparser one weighs less.
  double density_reference = 0.95;
  double density_floor = 0.01;
  // A pending finding is reported in full only where the bar's own evidence reaches
  // this log Bayes factor (DE-13).
  double own_bar_support = std::numbers::ln10;

  // DQ501: a price this many grid steps wide, or fewer, is coarse and seldom moves;
  // a quiet day carries at least this share of a day's variance; the model's chance
  // of an unchanged close counts as this many bars.
  double coarse_steps = 20.0;
  double least_activity = 0.01;
  double stale_weight = 10.0;

  // DQ701 to DQ704. The bars move by a split's ratio alone, or by it and a dividend of
  // the same day on either basis; a wrong ratio is the right one inverted this often.
  double ratio_alone = 0.25;
  double each_basis = 0.375;
  double inverted = 0.3;
  // An era of bars left unadjusted: the volume levels either side of the split differ
  // by this much (log), and the era is nearer the one before by the margin.
  double era_level_gap = 1.0;
  double era_margin = 0.5;

  template <class Self, class F>
  static constexpr void each(Self& m, const F& f) {
    constexpr ConstantSpan kDiscount{0.5, 0.999999, ConstantSpan::Scale::kProbability};
    f("clip", m.clip, kPositiveSpan);
    f("class_weight", m.class_weight, kPositiveSpan);
    f("start_weight", m.start_weight, kPositiveSpan);
    f("class_volatility", m.class_volatility, kPositiveSpan);
    f("thin_volatility", m.thin_volatility, kPositiveSpan);
    f("beta_weight", m.beta_weight, kPositiveSpan);
    f("beta_discount", m.beta_discount, kDiscount);
    f("beta_outlier", m.beta_outlier, kPositiveSpan);
    f("beta_error", m.beta_error, kPositiveSpan);
    f("market_discount", m.market_discount, kDiscount);
    f("market_day", m.market_day, kPositiveSpan);
    f("bounce", m.bounce, kPositiveSpan);
    f("segment_spread", m.segment_spread, kPositiveSpan);
    f("scale_broad", m.scale_broad, kProbabilitySpan);
    f("scale_powers", m.scale_powers, kProbabilitySpan);
    f("split_reverse_price", m.split_reverse_price,
      ConstantSpan{1e-6, 14.0, ConstantSpan::Scale::kPositive});
    f("split_forward_price", m.split_forward_price,
      ConstantSpan{15.0, 1e9, ConstantSpan::Scale::kPositive});
    f("split_least", m.split_least, ConstantSpan{1e-6, 0.499, ConstantSpan::Scale::kProbability});
    f("distribution_least", m.distribution_least, kProbabilitySpan);
    f("distribution_most", m.distribution_most, kProbabilitySpan);
    f("noise_spread", m.noise_spread, kPositiveSpan);
    f("aftershock", m.aftershock, kPositiveSpan);
    f("range_genuine", m.range_genuine, kProbabilitySpan);
    f("range_bad_print", m.range_bad_print, kProbabilitySpan);
    f("range_bad_close", m.range_bad_close, kProbabilitySpan);
    f("violent_ordinary", m.violent_ordinary,
      ConstantSpan{1e-12, 0.49, ConstantSpan::Scale::kProbability});
    f("violent_surprise", m.violent_surprise,
      ConstantSpan{1e-12, 0.49, ConstantSpan::Scale::kProbability});
    f("violent_scale", m.violent_scale, kProbabilitySpan);
    f("violent_bad_print", m.violent_bad_print, kProbabilitySpan);
    f("violent_split", m.violent_split, kProbabilitySpan);
    f("violent_segment", m.violent_segment, kProbabilitySpan);
    f("no_trade_genuine", m.no_trade_genuine, kProbabilitySpan);
    f("no_trade_error", m.no_trade_error, kProbabilitySpan);
    f("surge", m.surge, kEvidenceSpan);
    f("bad_print_volume", m.bad_print_volume, kEvidenceSpan);
    f("volume_drift", m.volume_drift, kPositiveSpan);
    f("split_volume_drift", m.split_volume_drift, kPositiveSpan);
    f("segment_volume_drift", m.segment_volume_drift, kPositiveSpan);
    f("surge_share", m.surge_share, kProbabilitySpan);
    f("surge_day", m.surge_day, kEvidenceSpan);
    f("surge_day_spread", m.surge_day_spread, kPositiveSpan);
    f("surge_after", m.surge_after, kEvidenceSpan);
    f("surge_after_spread", m.surge_after_spread, kPositiveSpan);
    f("surge_shift", m.surge_shift, kEvidenceSpan);
    f("round_lot", m.round_lot, kPositiveSpan);
    f("listing_prices", m.listing_prices, kPositiveSpan);
    f("listing_round", m.listing_round, kProbabilitySpan);
    f("listing_round_chance", m.listing_round_chance, kProbabilitySpan);
    f("precision_change", m.precision_change, kProbabilitySpan);
    f("volatility_shift", m.volatility_shift, kPositiveSpan);
    f("segment_volatility_shift", m.segment_volatility_shift, kPositiveSpan);
    f("density_reference", m.density_reference, kProbabilitySpan);
    f("density_floor", m.density_floor, kProbabilitySpan);
    f("own_bar_support", m.own_bar_support, kEvidenceSpan);
    f("coarse_steps", m.coarse_steps, kPositiveSpan);
    f("least_activity", m.least_activity, kProbabilitySpan);
    f("stale_weight", m.stale_weight, kPositiveSpan);
    f("ratio_alone", m.ratio_alone, kProbabilitySpan);
    f("each_basis", m.each_basis, kProbabilitySpan);
    f("inverted", m.inverted, kProbabilitySpan);
    f("era_level_gap", m.era_level_gap, kPositiveSpan);
    f("era_margin", m.era_margin, kPositiveSpan);
  }
};

// [price.model.split_weights]: rough frequencies of US splits, by ratio. Forward 2:1
// dominates, and reverse splits of 1:10, 1:5 and 1:20 are the usual penny-stock
// repair. Relative to each other, over [price] split_ratios; a ratio not listed here
// takes `other`.
struct SplitWeights {
  static constexpr std::array<std::string_view, 23> kRatios = {
      "2:1", "3:1", "3:2", "4:1",  "5:1",  "5:4",  "8:1",  "10:1", "15:1", "20:1", "1:2",  "1:3",
      "1:4", "1:5", "1:8", "1:10", "1:15", "1:20", "1:25", "1:30", "1:40", "1:50", "1:100"};
  std::array<double, 23> ratios = {0.30,  0.05,  0.06, 0.03, 0.015, 0.01, 0.005, 0.01,
                                   0.002, 0.005, 0.03, 0.02, 0.02,  0.06, 0.01,  0.12,
                                   0.015, 0.05,  0.02, 0.01, 0.005, 0.02, 0.01};
  double other = 0.005;

  template <class Self, class F>
  static constexpr void each(Self& m, const F& f) {
    for (std::size_t i = 0; i < kRatios.size(); ++i) {
      f(kRatios.at(i), m.ratios.at(i), kProbabilitySpan);
    }
    f("other", m.other, kProbabilitySpan);
  }
};

// [price.model.volume]: the volume steps and spikes (DQ401, DQ402).
struct VolumeModel {
  double step_prior = 0.05;       // a volume step being an error, per step found
  double step_scale = 0.5;        // natural steps: Student t (4 dof) of this scale
  double step_screen = 0.5878;    // log 1.8: smaller steps are not judged
  double ratio_tolerance = 0.05;  // an error's step about its clean ratio
  // DE-17: the moves' sd goes as the volume's ratio to this power on a real change in
  // trading, for this share of them (the rest leave the moves alone), give or take.
  double volatility_elasticity = 0.5;
  double volatility_follows = 0.25;
  double volatility_spread = 0.35;
  double spike_screen = std::numbers::ln10;  // log 10: smaller spikes are not judged
  double spike_spreads = 4.0;                // nor those under this many spreads
  double spike_quiet = 1.5;                  // |move| under this many sd is no move
  double spike_prior = 0.1;                  // a spike without a move being an error
  double spike_scale = 1.0;                  // real ones: exponential above the screen

  template <class Self, class F>
  static constexpr void each(Self& m, const F& f) {
    f("step_prior", m.step_prior, kProbabilitySpan);
    f("step_scale", m.step_scale, kPositiveSpan);
    f("step_screen", m.step_screen, kPositiveSpan);
    f("ratio_tolerance", m.ratio_tolerance, kPositiveSpan);
    f("volatility_elasticity", m.volatility_elasticity, kPositiveSpan);
    f("volatility_follows", m.volatility_follows, kProbabilitySpan);
    f("volatility_spread", m.volatility_spread, kPositiveSpan);
    f("spike_screen", m.spike_screen, kPositiveSpan);
    f("spike_spreads", m.spike_spreads, kPositiveSpan);
    f("spike_quiet", m.spike_quiet, kPositiveSpan);
    f("spike_prior", m.spike_prior, kProbabilitySpan);
    f("spike_scale", m.spike_scale, kPositiveSpan);
  }
};

// [price.model.volume_ratios]: how often a volume in the wrong units is off by each
// ratio, either way: hundreds and thousands of shares, millions, and a split applied
// (or not) to the volume, once or twice. They sum to 1.
struct VolumeRatios {
  static constexpr std::array<std::string_view, 11> kNames = {
      "100", "1000", "10", "4", "1000000", "9", "2", "16", "25", "3", "5"};
  static constexpr std::array<double, 11> kRatios = {100.0, 1000.0, 10.0, 4.0, 1e6, 9.0,
                                                     2.0,   16.0,   25.0, 3.0, 5.0};
  std::array<double, 11> weights = {0.30, 0.20, 0.12, 0.10, 0.05, 0.05,
                                    0.05, 0.03, 0.03, 0.03, 0.04};

  template <class Self, class F>
  static constexpr void each(Self& m, const F& f) {
    for (std::size_t i = 0; i < kNames.size(); ++i) {
      f(kNames.at(i), m.weights.at(i), kProbabilitySpan);
    }
  }
};

// [price.model.dividends]: a dividend stored at the wrong scale (DQ705).
struct DividendModel {
  double screen = 10.0;                                 // this many times off the usual, either way
  double slip_broad = 0.1;                              // slips that are no power of ten
  double slip_spread = 0.05;                            // the least spread of a slip's log ratio
  std::array<double, 3> slip_powers = {0.6, 0.3, 0.1};  // 10, 100 and 1,000; they sum to 1
  double accrual_share = 5.0;  // a daily accrual is at most the usual over this

  template <class Self, class F>
  static constexpr void each(Self& m, const F& f) {
    f("screen", m.screen, ConstantSpan{1.0, 1e9, ConstantSpan::Scale::kPositive});
    f("slip_broad", m.slip_broad, kProbabilitySpan);
    f("slip_spread", m.slip_spread, kPositiveSpan);
    f("slip_powers", m.slip_powers, kProbabilitySpan);
    f("accrual_share", m.accrual_share, kPositiveSpan);
  }
};

// [price.model] and its tables.
struct PriceModels {
  PriceModel price;
  SplitWeights split_weights;
  VolumeModel volume;
  VolumeRatios volume_ratios;
  DividendModel dividends;

  template <class Self, class F>
  static constexpr void groups(Self& m, const F& f) {
    f("", m.price);
    f("split_weights", m.split_weights);
    f("volume", m.volume);
    f("volume_ratios", m.volume_ratios);
    f("dividends", m.dividends);
  }
};

// [coverage.model]: DQ301's density and DQ305's dates.
struct CoverageModel {
  // P(no bar | a healthy feed) from the volume, kept between these: an all-day halt is
  // rare even on the most liquid name, not impossible.
  double least_no_trade = 1e-6;
  double most_no_trade = 0.999;
  // Volume lifts the density only where the counts show a bar on this share of
  // sessions: below it trades are lumpy, and the counts are the better guide.
  double volume_from = 0.9;
  double weekday_noise = 0.01;  // DQ305: bars that fit no weekday pattern
  double weekday_shift = 0.01;  // DQ305: the prior of a shift, per direction

  template <class Self, class F>
  static constexpr void each(Self& m, const F& f) {
    f("least_no_trade", m.least_no_trade,
      ConstantSpan{1e-12, 0.5, ConstantSpan::Scale::kProbability});
    f("most_no_trade", m.most_no_trade,
      ConstantSpan{0.5, 1.0 - 1e-9, ConstantSpan::Scale::kProbability});
    f("volume_from", m.volume_from, kProbabilitySpan);
    f("weekday_noise", m.weekday_noise, kProbabilitySpan);
    f("weekday_shift", m.weekday_shift,
      ConstantSpan{1e-12, 0.499, ConstantSpan::Scale::kProbability});
  }
};

struct CoverageModels {
  CoverageModel coverage;

  template <class Self, class F>
  static constexpr void groups(Self& m, const F& f) {
    f("", m.coverage);
  }
};

// [coverage.cohort_model]: the cross-sectional checks (DQ303, DQ601, DQ951, DQ952,
// DQ306). For the whole input, not per profile.
struct CohortModel {
  // DQ601: a sibling (--meta peer_group) moving by the same split ratio on the same
  // day, as a Bayes factor for an unreported split.
  double sibling_bf = 100.0;
  double least_rate = 1e-3;  // DQ601: no day's rate of moves near a ratio is under this
  // DQ306, DQ951 and DQ952: the Poisson tail probability at or below which findings
  // known the same day are one load.
  double load_max_tail = 1e-4;
  double member = 0.5;  // DQ303: P(hit) at which a series is a failed load's member
  // DQ306: a series that trades on this share of its bars carries none as a rule.
  double trading_share = 0.8;
  // DQ601: two series' moves are one ratio within this at most, on the log scale.
  double most_tolerance = 0.1;

  template <class Self, class F>
  static constexpr void each(Self& m, const F& f) {
    f("sibling_bf", m.sibling_bf, kPositiveSpan);
    f("least_rate", m.least_rate, kPositiveSpan);
    f("load_max_tail", m.load_max_tail, kProbabilitySpan);
    f("member", m.member, kProbabilitySpan);
    f("trading_share", m.trading_share, kProbabilitySpan);
    f("most_tolerance", m.most_tolerance, kPositiveSpan);
  }
};

struct CohortModels {
  CohortModel cohort;

  template <class Self, class F>
  static constexpr void groups(Self& m, const F& f) {
    f("", m.cohort);
  }
};

// ---------------------------------------------------------------------------
// Statements. A weight is a log Bayes factor unless it says otherwise.

// [statements.model.identities]: DQ903 and DQ904 (doc/checks/DQ903.md).
struct IdentityModel {
  double persistent = 4.0;        // the gap is the neighbouring periods' gap
  double not_persistent = -2.0;   // ... it is not
  double neighbours_break = 3.0;  // it fails in every neighbour too, by another amount
  double explained = 3.0;         // an explained_by item is reported in the period
  // The gap is a term, twice one, or one at a power of ten: at most `match`. A field
  // error leaves the pattern this often (match_power); the series' own breaks do in a
  // share its others show, shrunk toward chance_match. No match weighs a field error
  // down by no_match (DE-11). The gap must be the term to match_share of the
  // identity's tolerance.
  double match = 4.0;
  double match_power = 0.5;
  double chance_match = 0.02;
  double no_match = -1.0;
  double match_share = 0.05;
  // The next or the last period's gap cancels this one, to within cancel_window of it:
  // likewise.
  double cancel = 6.0;
  double cancel_power = 0.9;
  double chance_cancel = 0.01;
  double cancel_window = 0.02;
  double chance_weight = 20.0;  // the breaks chance_match and chance_cancel count as
  // The gap sits among the series' other gaps, within gap_spread robust spreads, or
  // apart from them.
  double gap_fits = 2.0;
  double gap_apart = -1.0;
  double gap_spread = 2.5;
  double other_holds = 6.0;  // another version holds, with the same total
  double no_other_holds = -4.0;

  template <class Self, class F>
  static constexpr void each(Self& m, const F& f) {
    f("persistent", m.persistent, kEvidenceSpan);
    f("not_persistent", m.not_persistent, kEvidenceSpan);
    f("neighbours_break", m.neighbours_break, kEvidenceSpan);
    f("explained", m.explained, kEvidenceSpan);
    f("match", m.match, kEvidenceSpan);
    f("match_power", m.match_power, kProbabilitySpan);
    f("chance_match", m.chance_match, kProbabilitySpan);
    f("no_match", m.no_match, kEvidenceSpan);
    f("match_share", m.match_share, kPositiveSpan);
    f("cancel", m.cancel, kEvidenceSpan);
    f("cancel_power", m.cancel_power, kProbabilitySpan);
    f("chance_cancel", m.chance_cancel, kProbabilitySpan);
    f("cancel_window", m.cancel_window, kPositiveSpan);
    f("chance_weight", m.chance_weight, kPositiveSpan);
    f("gap_fits", m.gap_fits, kEvidenceSpan);
    f("gap_apart", m.gap_apart, kEvidenceSpan);
    f("gap_spread", m.gap_spread, kPositiveSpan);
    f("other_holds", m.other_holds, kEvidenceSpan);
    f("no_other_holds", m.no_other_holds, kEvidenceSpan);
  }

  bool operator==(const IdentityModel&) const = default;
};

// [statements.model.values]: the value model, DQ911 to DQ913 (doc/checks/DQ911.md).
struct ValueModel {
  double tail_dof = 5.0;           // the prediction's: tails heavier than normal
  double screen_tail = 1e-3;       // a value this improbable is a candidate
  double screen_ratio = 5.0;       // and one this many times both neighbours
  double power_tolerance = 0.3;    // a unit step is this near a power of ten (log10)
  double bad_scale = 1.0;          // a bad value's spread about the prediction (asinh scale)
  double unusual = 4.0;            // |residual| / scale: another item that moved too
  double outlier = 5.0;            // ... and one left out of the next pass's predictions
  double moves_with_others = 3.0;  // other items of the row moved too: a real event
  double moves_alone = 1.0;
  double row_moved = 8.0;        // against a single wrong value
  double subtotal_moves = 6.0;   // a subtotal of the row moved by the same amount
  double holds = 4.0;            // the level holds in the next period: a real step
  double reverts = 1.0;          // the next period goes back
  double identity_repair = 4.0;  // an identity fails, and holds with the repair
  double identity_holds = 6.0;   // an identity holds with the stored value
  double quarter_repair = 3.0;   // the year's quarters sum to it once repaired
  double quarter_holds = 2.0;
  double sign_history = 2.0;  // the item has the other sign in nearly every period
  double paired_era = 0.98;   // P(unit_error) of a run between two unit steps
  double open_era = 0.85;     // ... of one step with no step back

  template <class Self, class F>
  static constexpr void each(Self& m, const F& f) {
    f("tail_dof", m.tail_dof, ConstantSpan{1.0, 1000.0, ConstantSpan::Scale::kPositive});
    f("screen_tail", m.screen_tail, kProbabilitySpan);
    f("screen_ratio", m.screen_ratio, kPositiveSpan);
    f("power_tolerance", m.power_tolerance, kPositiveSpan);
    f("bad_scale", m.bad_scale, kPositiveSpan);
    f("unusual", m.unusual, kPositiveSpan);
    f("outlier", m.outlier, kPositiveSpan);
    f("moves_with_others", m.moves_with_others, kEvidenceSpan);
    f("moves_alone", m.moves_alone, kEvidenceSpan);
    f("row_moved", m.row_moved, kEvidenceSpan);
    f("subtotal_moves", m.subtotal_moves, kEvidenceSpan);
    f("holds", m.holds, kEvidenceSpan);
    f("reverts", m.reverts, kEvidenceSpan);
    f("identity_repair", m.identity_repair, kEvidenceSpan);
    f("identity_holds", m.identity_holds, kEvidenceSpan);
    f("quarter_repair", m.quarter_repair, kEvidenceSpan);
    f("quarter_holds", m.quarter_holds, kEvidenceSpan);
    f("sign_history", m.sign_history, kEvidenceSpan);
    f("paired_era", m.paired_era, kProbabilitySpan);
    f("open_era", m.open_era, kProbabilitySpan);
  }

  bool operator==(const ValueModel&) const = default;
};

// [statements.model.structure]: the quarterly structure, DQ914 to DQ916, and DQ902's
// bounds.
struct StructureModel {
  double bound_slack = 0.001;        // DQ902: a bound fails by more than this share
  double copy_prior = 0.001;         // DQ914: a row copied from the one before
  double absent_prior = 0.002;       // DQ916: a value the vendor wrote 0 for
  double never_absent_prior = 0.05;  // ... of an item in never_absent
  double at_level = 1.0;             // a zero's neighbours at the item's usual level
  double subtotals_still = 2.0;      // subtotals that would show the drop did not move
  // DQ915's rules: P(cumulative) where two thirds of the flows sum to the year's, or
  // fewer; and P(the year in a quarter's row), likewise.
  double cumulative_most = 0.97;
  double cumulative_some = 0.9;
  double year_most = 0.95;
  double year_some = 0.9;
  double report = 0.2;  // below this, no finding

  template <class Self, class F>
  static constexpr void each(Self& m, const F& f) {
    f("bound_slack", m.bound_slack, kPositiveSpan);
    f("copy_prior", m.copy_prior, kProbabilitySpan);
    f("absent_prior", m.absent_prior, kProbabilitySpan);
    f("never_absent_prior", m.never_absent_prior, kProbabilitySpan);
    f("at_level", m.at_level, kEvidenceSpan);
    f("subtotals_still", m.subtotals_still, kEvidenceSpan);
    f("cumulative_most", m.cumulative_most, kProbabilitySpan);
    f("cumulative_some", m.cumulative_some, kProbabilitySpan);
    f("year_most", m.year_most, kProbabilitySpan);
    f("year_some", m.year_some, kProbabilitySpan);
    f("report", m.report, kProbabilitySpan);
  }

  bool operator==(const StructureModel&) const = default;
};

// [statements.model.shares]: the share counts, DQ921 and DQ922 (doc/checks/DQ921.md).
// Steps and spreads are on the log scale.
struct ShareModel {
  double step_sd = 0.02;       // a clean step measured: rounding, an average not quite restated
  double cap_sd = 0.25;        // the market cap's move between two filings, without a line's own
  double cap_floor = 0.05;     // the least a line's market cap spread is taken to be
  double cap_tail = 0.15;      // the share of market cap moves from the fat tail
  double large_sd = 0.35;      // an offering's step
  double large_wide = 0.5;     // the share of large real steps of any size (DE-33)
  double large_share = 0.05;   // the share of a count's steps that are large real ones
  double least_step = 0.22;    // log 1.25: smaller steps are issuance
  double match = 0.06;         // a step at a split's ratio, to within this
  double match_most = 0.25;    // ... widened by a line's own real steps, at most this
  double same = 0.1;           // two steps of one cause, to within this
  double fold_most = 0.2;      // ... at most this
  double split_rate = 0.04;    // splits missing from the actions, a year
  double terms_prior = 0.01;   // DQ921: a count in other split terms
  double unit_prior = 0.002;   // DQ921: a count in other units
  double period_prior = 0.01;  // DQ922: a period's count stored wrong
  double pair_sd = 0.05;       // DQ922: weighted average against outstanding

  template <class Self, class F>
  static constexpr void each(Self& m, const F& f) {
    f("step_sd", m.step_sd, kPositiveSpan);
    f("cap_sd", m.cap_sd, kPositiveSpan);
    f("cap_floor", m.cap_floor, kPositiveSpan);
    f("cap_tail", m.cap_tail, kProbabilitySpan);
    f("large_sd", m.large_sd, kPositiveSpan);
    f("large_wide", m.large_wide, kProbabilitySpan);
    f("large_share", m.large_share, kProbabilitySpan);
    f("least_step", m.least_step, kPositiveSpan);
    f("match", m.match, kPositiveSpan);
    f("match_most", m.match_most, kPositiveSpan);
    f("same", m.same, kPositiveSpan);
    f("fold_most", m.fold_most, kPositiveSpan);
    f("split_rate", m.split_rate, ConstantSpan{1e-9, 10.0, ConstantSpan::Scale::kPositive});
    f("terms_prior", m.terms_prior, ConstantSpan{1e-12, 0.3, ConstantSpan::Scale::kProbability});
    f("unit_prior", m.unit_prior, ConstantSpan{1e-12, 0.3, ConstantSpan::Scale::kProbability});
    f("period_prior", m.period_prior, ConstantSpan{1e-12, 0.3, ConstantSpan::Scale::kProbability});
    f("pair_sd", m.pair_sd, kPositiveSpan);
  }

  bool operator==(const ShareModel&) const = default;
};

// [statements.model.filings]: the filing dates, DQ931 (doc/checks/DQ931.md), and the
// lag DQ941 and DQ943 expect a filing after.
struct FilingModel {
  double least_lag = 7.0;      // days: no filing comes sooner after its period ends
  double early_penalty = 2.0;  // a log Bayes factor a day under least_lag
  // An issuer's own usual lag has at least this spread (DE-33); with too few filings of
  // its own, the SEC's deadlines give it: 40 to 45 days for a 10-Q, 60 to 90 for a 10-K.
  double least_spread = 7.0;
  double quarter_lag = 42.0;
  double annual_lag = 75.0;
  double lag_spread = 15.0;
  double late_window = 180.0;  // a late filing lags its usual by up to this
  double amendment_window = 400.0;
  // A date recorded too early: the period's end give or take early_spread days, or,
  // this often, another day well before any filing.
  double early_elsewhere = 0.3;
  double early_spread = 2.0;
  // P(known after the next period of its type): an ordinary filing, a late one, one
  // recorded too early, and an amendment's date.
  std::array<double, 4> after_next = {0.001, 0.02, 1e-4, 0.9};

  template <class Self, class F>
  static constexpr void each(Self& m, const F& f) {
    f("least_lag", m.least_lag, kPositiveSpan);
    f("early_penalty", m.early_penalty, kPositiveSpan);
    f("least_spread", m.least_spread, kPositiveSpan);
    f("quarter_lag", m.quarter_lag, kPositiveSpan);
    f("annual_lag", m.annual_lag, kPositiveSpan);
    f("lag_spread", m.lag_spread, kPositiveSpan);
    f("late_window", m.late_window, kPositiveSpan);
    f("amendment_window", m.amendment_window, kPositiveSpan);
    f("early_elsewhere", m.early_elsewhere, kProbabilitySpan);
    f("early_spread", m.early_spread, kPositiveSpan);
    f("after_next", m.after_next, kProbabilitySpan);
  }

  bool operator==(const FilingModel&) const = default;
};

// [statements.model.restatements]: two versions of a period, DQ932
// (doc/checks/DQ932.md).
struct RestatementModel {
  double version_error_prior = 0.01;  // each of a new version and an old one wrong
  // How often a restatement, and a version stored wrong, leaves each pattern: none, a
  // power of ten, a sign, two rows swapped, a total alone, offsetting items, and a row
  // replaced. Each sums to about 1.
  std::array<double, 7> pattern_restated = {0.485, 1e-4, 1e-3, 1e-3, 1e-2, 0.5, 5e-3};
  std::array<double, 7> pattern_error = {0.15, 0.3, 0.15, 0.1, 0.14, 0.01, 0.15};
  double replaced_move = 0.3;  // most of a replaced row's items moved this far, in logs
  double least_spread = 0.02;  // the least spread of an item about its neighbours
  double restated_sd = 0.25;   // how far a restatement moves an item (DE-31)
  // A version that is right sits a standard normal's spread from its neighbours, or,
  // this share of the time, one of tail_sd; one stored wrong, about off_scale of them.
  double tail_share = 0.1;
  double tail_sd = 5.0;
  double off_scale = 30.0;
  double magnitude_sd = 0.5;  // an item's own range about its usual magnitude (log10)

  template <class Self, class F>
  static constexpr void each(Self& m, const F& f) {
    f("version_error_prior", m.version_error_prior,
      ConstantSpan{1e-12, 0.499, ConstantSpan::Scale::kProbability});
    f("pattern_restated", m.pattern_restated, kProbabilitySpan);
    f("pattern_error", m.pattern_error, kProbabilitySpan);
    f("replaced_move", m.replaced_move, kPositiveSpan);
    f("least_spread", m.least_spread, kPositiveSpan);
    f("restated_sd", m.restated_sd, kPositiveSpan);
    f("tail_share", m.tail_share, kProbabilitySpan);
    f("tail_sd", m.tail_sd, kPositiveSpan);
    f("off_scale", m.off_scale, kPositiveSpan);
    f("magnitude_sd", m.magnitude_sd, kPositiveSpan);
  }

  bool operator==(const RestatementModel&) const = default;
};

// [statements.model.sequence]: the periods, DQ941 to DQ943.
struct SequenceModel {
  double uncovered = 0.1;     // DQ941: period_annual_only's share without the annual rows
  double mislabel = 0.8;      // DQ941: P(error) of a period out of its fiscal cycle
  double stale_prior = 0.02;  // DQ943: a filing missing from the input
  // DQ943: the filings every issuer has late now and then, with this many times its
  // usual spread.
  double late_share = 0.1;
  double late_spread = 4.0;
  double least_spread = 4.0;  // days: the least spread of an issuer's usual lag here

  template <class Self, class F>
  static constexpr void each(Self& m, const F& f) {
    f("uncovered", m.uncovered, kProbabilitySpan);
    f("mislabel", m.mislabel, kProbabilitySpan);
    f("stale_prior", m.stale_prior, kProbabilitySpan);
    f("late_share", m.late_share, kProbabilitySpan);
    f("late_spread", m.late_spread, kPositiveSpan);
    f("least_spread", m.least_spread, kPositiveSpan);
  }

  bool operator==(const SequenceModel&) const = default;
};

// [statements.model.*].
struct StatementModels {
  IdentityModel identities;
  ValueModel values;
  StructureModel structure;
  ShareModel shares;
  FilingModel filings;
  RestatementModel restatements;
  SequenceModel sequence;

  template <class Self, class F>
  static constexpr void groups(Self& m, const F& f) {
    f("identities", m.identities);
    f("values", m.values);
    f("structure", m.structure);
    f("shares", m.shares);
    f("filings", m.filings);
    f("restatements", m.restatements);
    f("sequence", m.sequence);
  }

  bool operator==(const StatementModels&) const = default;
};

// ---------------------------------------------------------------------------

// A member's values: one, or an array's.
constexpr std::span<double> constant_values(double& value) noexcept { return {&value, 1}; }
constexpr std::span<const double> constant_values(const double& value) noexcept {
  return {&value, 1};
}
template <std::size_t N>
constexpr std::span<double> constant_values(std::array<double, N>& values) noexcept {
  return values;
}
template <std::size_t N>
constexpr std::span<const double> constant_values(const std::array<double, N>& values) noexcept {
  return values;
}

// Whether `each` visits every member of a group: the values it visits fill the struct.
template <class Group>
constexpr bool complete() {
  const Group group{};
  std::size_t count = 0;
  Group::each(group, [&count](std::string_view, const auto& value, ConstantSpan) {
    count += constant_values(value).size();
  });
  return count * sizeof(double) == sizeof(Group);
}
static_assert(complete<PriceModel>() && complete<SplitWeights>() && complete<VolumeModel>() &&
              complete<VolumeRatios>() && complete<DividendModel>() && complete<CoverageModel>() &&
              complete<CohortModel>() && complete<IdentityModel>() && complete<ValueModel>() &&
              complete<StructureModel>() && complete<ShareModel>() && complete<FilingModel>() &&
              complete<RestatementModel>() && complete<SequenceModel>());

// Calls f(table, key, values, span) for every constant of `models`, in order: `table`
// is the group's TOML table under the models' own ("" for that itself).
template <class Models, class F>
constexpr void each_constant(Models& models, const F& f) {
  Models::groups(models, [&f](std::string_view table, auto& group) {
    group.each(group, [&f, table](std::string_view key, auto& value, ConstantSpan span) {
      f(table, key, constant_values(value), span);
    });
  });
}

// What a config table sets of a set of models: by "table.key" ("key" in the models'
// own table), its values.
using ConstantsPatch = std::map<std::string, std::vector<double>, std::less<>>;

[[nodiscard]] inline std::string constant_name(std::string_view table, std::string_view key) {
  return table.empty() ? std::string{key} : std::string{table} + "." + std::string{key};
}

template <class Models>
void apply_constants(const ConstantsPatch& patch, Models& models) {
  if (patch.empty()) {
    return;
  }
  each_constant(models, [&patch](std::string_view table, std::string_view key,
                                 std::span<double> values, ConstantSpan) {
    const auto it = patch.find(constant_name(table, key));
    for (std::size_t i = 0; it != patch.end() && i < values.size(); ++i) {
      values[i] = it->second.at(i);
    }
  });
}

// The constants of `models` that differ from `from`: all of them with `all`.
template <class Models>
[[nodiscard]] ConstantsPatch constants_patch(const Models& models, const Models& from = {},
                                             bool all = false) {
  ConstantsPatch before;
  each_constant(from, [&before](std::string_view table, std::string_view key,
                                std::span<const double> values, ConstantSpan) {
    before[constant_name(table, key)] = {values.begin(), values.end()};
  });
  ConstantsPatch out;
  each_constant(models, [&](std::string_view table, std::string_view key,
                            std::span<const double> values, ConstantSpan) {
    const std::string name = constant_name(table, key);
    const std::vector<double> now(values.begin(), values.end());
    if (all || now != before[name]) {
      out[name] = now;
    }
  });
  return out;
}

}  // namespace dorq
