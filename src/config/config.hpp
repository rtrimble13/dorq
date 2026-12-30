#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "config/model.hpp"
#include "dorq/calendar.hpp"
#include "dorq/date.hpp"
#include "dorq/frequency.hpp"
#include "dorq/series.hpp"
#include "dorq/violation.hpp"
#include "io/columns.hpp"
#include "io/reader.hpp"

namespace dorq {

enum class OutputFormat : std::uint8_t { kText, kJson, kJsonl, kCsv, kFafnir };

[[nodiscard]] std::optional<OutputFormat> parse_output_format(std::string_view text) noexcept;
[[nodiscard]] std::string_view to_string(OutputFormat format) noexcept;

// The range a series' values must lie in (DQ108), inclusive.
struct Bounds {
  double low = 0.0;
  double high = 0.0;
  auto operator<=>(const Bounds&) const = default;
};

// Settings for the DQ1xx checks.
struct IntegritySettings {
  // DQ102 on point series. Off by default: rates and spreads can be negative.
  bool positive_point_series = false;
  // DQ106: a close is "high precision" when it needs at least this many decimal
  // places and significant figures (see doc/checks/DQ106.md).
  int precision_high_decimals = 5;
  int precision_high_sig_figs = 5;
  int precision_min_segment = 20;       // rows on each side of a regime change
  double precision_min_contrast = 0.8;  // difference in the high-precision share
  // DQ107: a flat bar is expected where the bars nearby usually span this many
  // steps of the price grid or fewer (see doc/checks/DQ107.md).
  double flat_bar_steps = 3.0;
  // DQ107: with no ranged bar nearby, a series is pinned (a flat bar is ordinary)
  // when a grid step is under this share of the price and the closes nearby move
  // flat_bar_steps steps or fewer.
  double pinned_step_share = 0.002;
  // DQ107 and DQ501: a series whose median volume (on days with trading) is below
  // this many shares, or whose median dollar volume is below the second (0: no
  // floor), trades thinly enough that a flat bar or a repeated close is how
  // trading looks: reported at info. A flat bar on flat_bar_volume_multiple times
  // the median, and on at least the floors itself, stays at warn on any series.
  double flat_bar_min_median_volume = 5000.0;
  double flat_bar_min_median_dollar_volume = 0.0;
  double flat_bar_volume_multiple = 5.0;
  // DQ108: the range a value (a point series' value, a bar's close) must lie in;
  // none by default. A profile sets it, e.g. [-5, 25] for a 10-year yield.
  std::optional<Bounds> bounds = std::nullopt;
};

// A partial IntegritySettings: what one config table sets.
struct IntegrityPatch {
  std::optional<bool> positive_point_series;
  std::optional<int> precision_high_decimals;
  std::optional<int> precision_high_sig_figs;
  std::optional<int> precision_min_segment;
  std::optional<double> precision_min_contrast;
  std::optional<double> flat_bar_steps;
  std::optional<double> pinned_step_share;
  std::optional<double> flat_bar_min_median_volume;
  std::optional<double> flat_bar_min_median_dollar_volume;
  std::optional<double> flat_bar_volume_multiple;
  std::optional<Bounds> bounds;

  void apply_to(IntegritySettings& settings) const;
};

// Settings for the coverage checks (DQ3xx); doc/checks/DQ301.md explains the model.
struct CoverageSettings {
  Frequency frequency = Frequency::kAuto;  // kAuto: inferred from the dates
  int block_sessions = 60;                 // sessions per block of the local density estimate
  double outage_start = 1e-4;              // P(a feed outage starts on a given session)
  double outage_end = 0.05;                // P(an outage ends on a given session)
  double prior_density = 0.999;            // prior on the density the counts estimate
  double prior_strength = 2.0;             // its weight, in sessions
  double trade_size = 1000.0;              // volume per trade, for the density volume implies
  double sparse_density = 0.8;             // DQ302 below this
  int publication_lag = 1;                 // DQ304: latest sessions not yet expected
  CoverageModels model;                    // [coverage.model]
};

struct CoveragePatch {
  std::optional<Frequency> frequency;
  std::optional<int> block_sessions;
  std::optional<double> outage_start;
  std::optional<double> outage_end;
  std::optional<double> prior_density;
  std::optional<double> prior_strength;
  std::optional<double> trade_size;
  std::optional<double> sparse_density;
  std::optional<int> publication_lag;
  ConstantsPatch model;

  void apply_to(CoverageSettings& settings) const;
};

// A split of `shares_after` new shares for `shares_before` old ones ("2:1"): the
// price is multiplied by shares_before / shares_after. A reverse split is "1:10".
struct SplitRatio {
  int shares_after = 1;
  int shares_before = 1;

  [[nodiscard]] double price_factor() const noexcept {
    return static_cast<double>(shares_before) / shares_after;
  }
  [[nodiscard]] std::string to_string() const;
  auto operator<=>(const SplitRatio&) const = default;
};

[[nodiscard]] std::optional<SplitRatio> parse_split_ratio(std::string_view text) noexcept;

// How a point series' values become the scale its moves are judged on: the log
// (moves are ratios; every value must be positive) or the difference (moves are
// changes; rates and spreads that cross zero). `auto` takes the log when every
// value is positive. Bars (OHLCV) are always on the log scale.
enum class Transform : std::uint8_t { kAuto, kLog, kDiff };

[[nodiscard]] std::optional<Transform> parse_transform(std::string_view text) noexcept;
[[nodiscard]] std::string_view to_string(Transform transform) noexcept;

// The hypotheses' prior weights per candidate bar (plan section 4.3), normalized
// over the hypotheses that apply to it. `dorq calibrate` (M6) will fit them.
struct PricePriors {
  double market_move = 0.90;
  double bad_print = 0.05;
  double bad_close = 0.01;         // OHLC bars only
  double unreported_split = 0.02;  // bars with volume only
  double scale_error = 0.02;
  double tick_move = 0.01;
  double history_segment = 0.05;  // only after a gap of segment_gap sessions
  // With --actions: a split on file between the bar and the one before explains
  // the move (bars with volume only).
  double explained_split = 0.9;
  // With --actions: a cash dividend on file between the bar and the one before,
  // larger than an ordinary move, came off the price (bars only).
  double explained_dividend = 0.9;
  // A NAV-priced fund (--meta nav_priced) falling 2-35% with no dividend on file
  // that explains it, and holding there: a distribution not yet on file. Doubled
  // from September to December, when funds pay their capital gains.
  double pending_distribution = 0.05;
  // With --actions: a split on file being wrong (misdated, not in the bars, the
  // wrong ratio, applied twice; DQ701-DQ704), shared among the four. Per split.
  double split_on_file_error = 0.06;
  // DQ501: the prior chance that a run of repeated closes starting at a bar is a
  // stale feed rather than an unchanged price (per bar, not normalized with the rest).
  double stale_run = 3e-5;
  // DE-14, per bar and not normalized with the rest. DQ403: a traded bar's volume
  // lost (the field dropped, the bar kept). An indicative quote: a mark that moved
  // on a day with no trade, on a series that always trades; a series that trades
  // less adds the chance of a day with no trade, e^-(trades a day).
  double lost_volume = 1e-3;
  double indicative_quote = 1e-4;
  // DQ107: a traded bar whose open, high and low were overwritten with its close.
  double copied_bar = 1e-3;
  // DQ705: a dividend ten times off its series' others being a slip (an amount
  // stored at the wrong scale) rather than a special dividend or a cut.
  double dividend_slip = 0.5;
};

// [price.classes] (DE-32): what differs for one class of series. A class is a name of
// four parts, "etf/3x/20+/liquid": the --meta asset type ("unknown" without one), the
// size of its leverage (1x, 2x, 3x), its median price (<1, <5, <20, 20+) and its median
// dollar volume (thin under 100,000, else liquid). `dorq calibrate` writes them. A value
// not set is the global one.
struct PriceClass {
  std::optional<double> volatility;  // a day's, before the series' own returns
  std::optional<double> jump_prob;
  std::optional<double> jump_scale;
  bool operator==(const PriceClass&) const = default;
};
using PriceClasses = std::map<std::string, PriceClass, std::less<>>;

// The class of a series (features.hpp gives one its medians). `leverage` is --meta's, or
// 1; a NaN dollar volume is not thin.
[[nodiscard]] std::string price_class_name(std::string_view asset_type, double leverage,
                                           double median_price, double median_dollar_volume);
// Whether `name` is one price_class_name gives.
[[nodiscard]] bool is_price_class_name(std::string_view name);

// Settings for the price action checks (DQ2xx); doc/checks/DQ201.md explains the
// model.
struct PriceSettings {
  double candidate_tail_prob = 1e-3;  // screen bars whose return is this improbable
  double floor_move = 0.5;            // and every move of 50% or more, either way
  int revert_max_bars = 5;            // the longest bad print: bars before the series reverts
  int volume_window = 40;             // bars either side for volume levels
  // A bar whose log range, log(high / low), is this many times the median of the
  // bars before it is a violent session: a real move trades through its range;
  // a value at the wrong scale, or a split, shows the old bar times a constant.
  double violent_range = 5.0;
  double ratio_tolerance = 0.01;  // slack on a clean ratio, on the log scale
  std::vector<SplitRatio> split_ratios = {{2, 1},  {3, 1},  {3, 2},  {4, 1},  {5, 1},  {5, 4},
                                          {8, 1},  {10, 1}, {15, 1}, {20, 1}, {1, 2},  {1, 3},
                                          {1, 4},  {1, 5},  {1, 8},  {1, 10}, {1, 15}, {1, 20},
                                          {1, 25}, {1, 30}, {1, 40}, {1, 50}, {1, 100}};
  int provisional_bars = 3;  // fewer bars after a candidate than this: provisional
  // A bad print's block of k bars has prior weight proportional to this to the k
  // (DE-13: `dorq calibrate` fits it, and revert_max_bars, to the labels' blocks).
  double block_decay = 0.5;
  // The most a pending finding reports at (DE-13): a provisional one whose case
  // rests on bars not yet in, with no evidence from the bar itself to settle it.
  // kWarn is how 0.14 reported every provisional finding.
  Severity provisional_severity = Severity::kInfo;
  int segment_gap = 60;               // sessions without a bar before a history segment
  double volatility_discount = 0.97;  // the forgetting factor of the volatility estimate
  double tail_dof = 4.0;              // degrees of freedom of the return distribution
  double jump_prob = 0.03;            // a real move's chance of being a jump
  double jump_scale = 6.0;            // a jump's scale, in ordinary returns
  double min_price = 1e-5;            // prices outside [min, max] are implausible
  double max_price = 1e6;
  Transform transform = Transform::kAuto;  // point series only
  // DQ705: a dividend ten times off the others is corroborated when the close on
  // its ex-date is within the larger of these of the close before less the
  // amount: a share of that close, and a share of the amount.
  double dividend_tolerance = 0.015;
  double dividend_amount_tolerance = 0.25;
  // DQ403 (DE-14): an indicative quote's mark lands within about this many steps of
  // the price grid of the last close (a normal sd); and the class rate of such
  // marks weighs this many bars against the series' own. quote_follow is the share
  // of quotes that follow the value instead (a fresh bid-ask midpoint, whose move
  // is an ordinary one).
  double quote_steps = 1.0;
  double quote_strength = 50.0;
  double quote_follow = 0.5;
  // Where the bars change source (DE-22, a `source` column): a move is a candidate
  // at this two-sided tail probability, and the change is a Bayes factor of
  // source_seam_bf for another source's history or a scale (and for a bad print when
  // the source comes back within a block) against a real move; source_era_bf more
  // when a later seam undoes the move.
  double seam_tail_prob = 0.05;
  double source_seam_bf = 30.0;
  double source_era_bf = 10.0;
  PricePriors priors;
  PriceModels model;  // [price.model]: the constants of the models (DE-35)
  PriceClasses classes;
  // [calibration] p_error_map (from `dorq calibrate`): a monotone map from the
  // model's p_error to a calibrated one, as (raw, calibrated) knots in rising
  // order, interpolated linearly. Empty: p_error as the model computes it.
  std::vector<std::pair<double, double>> p_error_map;
};

// A partial PriceSettings: what one [price] or [priors] table sets.
struct PricePatch {
  std::optional<double> candidate_tail_prob;
  std::optional<double> floor_move;
  std::optional<int> revert_max_bars;
  std::optional<int> volume_window;
  std::optional<double> violent_range;
  std::optional<double> ratio_tolerance;
  std::optional<std::vector<SplitRatio>> split_ratios;
  std::optional<int> provisional_bars;
  std::optional<double> block_decay;
  std::optional<Severity> provisional_severity;
  std::optional<int> segment_gap;
  std::optional<double> volatility_discount;
  std::optional<double> tail_dof;
  std::optional<double> jump_prob;
  std::optional<double> jump_scale;
  std::optional<double> min_price;
  std::optional<double> max_price;
  std::optional<Transform> transform;
  std::optional<double> dividend_tolerance;
  std::optional<double> dividend_amount_tolerance;
  std::optional<double> quote_steps;
  std::optional<double> quote_strength;
  std::optional<double> quote_follow;
  std::optional<double> seam_tail_prob;
  std::optional<double> source_seam_bf;
  std::optional<double> source_era_bf;
  ConstantsPatch model;
  PriceClasses classes;
  // [priors]
  std::optional<double> market_move;
  std::optional<double> bad_print;
  std::optional<double> bad_close;
  std::optional<double> unreported_split;
  std::optional<double> scale_error;
  std::optional<double> tick_move;
  std::optional<double> history_segment;
  std::optional<double> explained_split;
  std::optional<double> explained_dividend;
  std::optional<double> pending_distribution;
  std::optional<double> split_on_file_error;
  std::optional<double> stale_run;
  std::optional<double> lost_volume;
  std::optional<double> indicative_quote;
  std::optional<double> copied_bar;
  std::optional<double> dividend_slip;

  // A jump_prob, jump_scale or class volatility set here also replaces the classes' own,
  // and then the classes set here are added.
  void apply_to(PriceSettings& settings) const;
};

// How a DQ301 run is reported: one violation per run, or one per missing session
// (the grain of fafnir's `gap` flags).
enum class GapReport : std::uint8_t { kRun, kSession };

// The cross-sectional checks (DQ303, DQ304); global, not per profile.
struct CohortSettings {
  int min_series = 3;               // DQ303: fewest missing series that make a cohort
  double max_tail = 1e-6;           // DQ303: Poisson tail probability at or below which
  double confident_density = 0.95;  // a series is expected on a session above this
  // DQ601: Poisson tail probability, given the day's rate of moves near the
  // ratio, at or below which unrelated series moving by it are a cohort.
  double move_max_tail = 1e-4;
  // DQ303's latent load failure (DE-21): the groups a load fails for, by --meta
  // field (exchange, asset_type, peer_group); none, the whole input. A group's
  // prior probability of failing on a session, and the spread (sd of the log) of a
  // session's trading intensity against the usual: a thin market day.
  std::vector<std::string> by;
  double failure_prior = 0.01;
  double thin_day_sd = 0.3;
  CohortModels model;  // [coverage.cohort_model]
};

// Probability thresholds that turn p_error into a severity.
struct SeverityThresholds {
  double info = 0.2;  // below this, nothing is reported
  double warn = 0.6;
  double error = 0.9;

  // The severity for a probability, or nullopt when it is below `info`.
  [[nodiscard]] std::optional<Severity> for_probability(double p) const noexcept;
};

// A term of an identity: a line item, added or subtracted.
struct IdentityTerm {
  std::string item;
  bool negative = false;
  bool operator==(const IdentityTerm&) const = default;
};

// A named accounting identity over line items (doc/statements.md): the left side's
// terms sum to the right side's, as "total_assets = total_liabilities +
// total_equity_parent".
struct Identity {
  std::string name;
  std::vector<IdentityTerm> left;
  std::vector<IdentityTerm> right;

  // The equation, written with single spaces: "a = b + c - d".
  [[nodiscard]] std::string to_string() const;
  bool operator==(const Identity&) const = default;
};

// Parses an identity's equation: item names joined by + and -, with one '='
// between the two sides. Returns an error message, or empty.
[[nodiscard]] std::string parse_identity(std::string_view text, Identity& out);

// One line item at most another, as "total_current_assets <= total_assets".
struct ItemBound {
  std::string lesser;
  std::string greater;

  [[nodiscard]] std::string to_string() const;  // "a <= b"
  bool operator==(const ItemBound&) const = default;
};

// Parses "a <= b". Returns an error message, or empty.
[[nodiscard]] std::string parse_item_bound(std::string_view text, ItemBound& out);

// [statements.priors]: the statement models' priors, which `dorq calibrate` fits
// (DR-0911; doc/calibration.md): the value model's (DQ911 to DQ919), the identity
// model's (DQ903) and the filing-date model's (DQ931).
struct StatementPriors {
  // The prior probability that any one value is wrong in each way. A real change as
  // large as an error is as likely as the item's own history says: as often as its
  // other values stray as far.
  double bad_value = 0.001;
  double unit_error = 0.0002;
  double sign_error = 0.0002;
  // The class prior on an item's period-to-period scale, on the asinh scale (about
  // a log): flows (income and cash flow) and stocks (the balance sheet).
  double flow_scale = 0.08;
  double stock_scale = 0.05;
  double prior_weight = 6.0;  // in periods, against the item's own residuals
  // DQ903: the prior weights of a gap's four explanations, relative to each other,
  // for a series that breaks at [statements] break_rate (exp of the log weights the
  // model shipped with: -1.4, -3, -1.05, -1.05). Until 0.17.0 identity_version_error
  // was identity_reclassification, a filing fact; the old key still reads.
  double identity_structural = 0.2465969639416065;
  double identity_version_error = 0.049787068367863944;
  double identity_field_error = 0.3499377491111553;
  double identity_unexplained = 0.3499377491111553;
  // DQ931: the prior probability that a filing is late, recorded too early (the
  // period's end), or an amendment's date. An ordinary filing has the rest.
  double filing_late = 0.01;
  double filing_early = 0.002;
  double filing_amendment = 0.002;
  // DQ941 (DE-34), relative to each other: that a period between two the input has is
  // missing from it; that the issuer reported only the year (for a hole the annual
  // rows cover; a tenth of this for one they do not); and that the issuer reports
  // this far apart, which each further gap of the same length makes likelier.
  double period_missing = 0.01;
  double period_annual_only = 0.03;
  double period_cadence = 0.0002;

  bool operator==(const StatementPriors&) const = default;
};

// [statements.calibration]: monotone maps from a statement check's p_error to the
// rate at which labelled findings were errors, from `dorq calibrate`: one per
// sub-family (DQ90x to DQ94x; DR-0911), and one per code that had enough labels
// (DE-02), which a code's findings use before its sub-family's. An empty map leaves
// p_error as the model gives it.
struct StatementCalibration {
  static constexpr std::size_t kFamilies = 5;  // DQ90x, DQ91x, DQ92x, DQ93x, DQ94x
  using Map = std::vector<std::pair<double, double>>;
  std::string version;
  std::array<Map, kFamilies> maps;
  std::map<std::string, Map, std::less<>> codes;  // by code ("DQ903")

  // The sub-family of a statement code (DQ903 -> 0), or nullopt for another code.
  [[nodiscard]] static std::optional<std::size_t> family(std::string_view code) noexcept;
  // Whether a code's p_error goes through its map: a model's or a scored rule's
  // (DQ903, DQ904, DQ911 to DQ916, DQ919, DQ921, DQ922, DQ931, DQ932, DQ942), not a
  // rule's fixed one (DQ901, DQ902, DQ941, DQ943, DQ944) nor DQ95x's.
  [[nodiscard]] static bool mapped(std::string_view code) noexcept;
  // Whether a code is a rule with a fixed p_error that also reports a raw score, a
  // monotone function of its own evidence (detail.score): DQ902, DQ904 and DQ941
  // (DE-02). Only the code's own map takes the score.
  [[nodiscard]] static bool scored(std::string_view code) noexcept;
  // Whether a code may have a map of its own: a mapped or a scored one.
  [[nodiscard]] static bool takes_code_map(std::string_view code) noexcept;
  // p_error through the code's own map, else its sub-family's, for a mapped code.
  // A scored code's own map is for its score (apply_score), so here it takes only
  // its sub-family's.
  [[nodiscard]] double apply(std::string_view code, double p) const noexcept;
  // A scored code's score through its own map, or nullopt when it has none.
  [[nodiscard]] std::optional<double> apply_score(std::string_view code,
                                                  double score) const noexcept;
  // p through sub-family f's map (DQ90x is 0).
  [[nodiscard]] double apply_family(std::size_t f, double p) const noexcept;
  // p through `map`: linear between knots, flat beyond them; p itself when empty.
  [[nodiscard]] static double through(const Map& map, double p) noexcept;
  [[nodiscard]] bool empty() const noexcept;
  bool operator==(const StatementCalibration&) const = default;
};

// [calibration] settings that only `dorq calibrate` reads (DE-02): what a fit makes
// of a label that is not verified (`verified` false or absent), and the fewest
// observations a statement code needs for a map of its own. They change no check's
// output, and enter config_hash only when set.
struct CalibrationSettings {
  enum class Unverified : std::uint8_t { kExclude, kWeight, kInclude };
  Unverified unverified = Unverified::kExclude;
  double unverified_weight = 1.0;  // with kWeight: in (0, 1]
  std::size_t min_code_observations = 50;
  bool operator==(const CalibrationSettings&) const = default;
};

// [calibration.codes] and [calibration.ceiling] (DE-17): what a report of a bars or
// point-series check (DQ1xx to DQ8xx) is worth, by its code. A code with a map of
// its own reports its p_error through it: `dorq calibrate` fits one on the labels
// for each code with min_code_observations points. A code without one reports at
// most its ceiling: a structural verdict whose posterior saturates is not certain
// until labels show it is. Applied to every report after the checks have run, so
// a price code's map takes the p_error as reported (after [calibration]
// p_error_map). A severity is never raised by either: the check's own caps hold.
struct CodeCalibration {
  using Map = std::vector<std::pair<double, double>>;
  std::map<std::string, Map, std::less<>> codes;       // by code ("DQ501")
  std::map<std::string, double, std::less<>> ceiling;  // by code: the most without a map

  // The defaults: a ceiling of 0.85 (warn under the default thresholds) on the
  // structural verdicts, DQ107 and DQ701 to DQ704; no maps.
  [[nodiscard]] static CodeCalibration defaults();
  // Whether a code may have a map or a ceiling: a bars or point-series check.
  [[nodiscard]] static bool applies(std::string_view code) noexcept;
  // What becomes of a report's p: through the code's map; else capped at its
  // ceiling; else p.
  [[nodiscard]] double apply(std::string_view code, double p) const noexcept;
  // Whether the code has a map of its own.
  [[nodiscard]] bool mapped(std::string_view code) const noexcept;
  bool operator==(const CodeCalibration&) const = default;
};

// `unverified` as the config file writes it: "exclude", "include" or "weight:0.5".
[[nodiscard]] std::string unverified_text(const CalibrationSettings& settings);

// [statements]: the judgements the statement checks make (doc/statements.md). What
// an item is comes from --items; these are the settings a check applies to them.
// A profile may set any of them but [statements.calibration] (StatementPatch).
struct StatementSettings {
  std::vector<Identity> identities;       // sorted by name
  std::vector<std::string> nonnegative;   // items that cannot be negative
  std::vector<std::string> never_absent;  // items a reporting company always carries
  std::vector<std::string> null_is_zero;  // items an identity reads as 0 where NULL
  std::vector<ItemBound> bounds;          // items at most others
  double identity_share = 0.005;          // an identity holds within this share of its scale
  double tie_floor = 1e6;                 // or within this much of the reporting currency
  double cash_tie_share = 0.02;           // the change in cash, within this share of the balance
  std::pair<int, int> quarter_spacing = {56, 126};   // days between consecutive quarter ends
  std::pair<int, int> year_spacing = {300, 430};     // and year ends
  Date coverage_floor = Date::from_ymd(1998, 1, 1);  // no period is expected before this
  // DQ914: a row that repeats the period before it on at least this many items.
  int copy_min_items = 5;
  // DQ903: by identity name (sorted), the items whose non-zero value in a period
  // explains that identity's gap there, as noncontrolling interests' income explains
  // the balance sheet's.
  std::vector<std::pair<std::string, std::vector<std::string>>> explained_by;
  // DQ904's cash tie: the balance sheet's cash and the cash flow's net change in
  // it, or empty for none.
  std::vector<std::string> cash_tie;
  // From this day the cash flow's cash includes restricted cash (ASU 2016-18) and
  // the balance sheet's need not: a gap within this share of the balance is that.
  Date restricted_cash_from = Date::from_ymd(2018, 1, 1);
  double restricted_cash_share = 0.10;
  // DQ903 and DQ904 (DE-11). A break that is no error, a filing fact, comes at a
  // series' own rate for the identity or tie and period type: its breaks in the
  // other periods, shrunk toward the cross-section's rate by break_rate_strength
  // periods of it. The cross-section's rate is break_rates' for the name ("cash"
  // and "quarter_sum" for DQ904's ties), else break_rate, which is also the rate
  // the identity priors are weighed at.
  double break_rate = 0.05;
  double break_rate_strength = 8.0;
  std::vector<std::pair<std::string, double>> break_rates;  // sorted by name
  // Whether a break nothing explains counts toward p_error. By default it does not:
  // a data error is a stored value that differs from its source, and only evidence
  // says one does (a term, a cancelling pair, a clean history, another version).
  bool unexplained_is_error = false;
  // A chronic break, in at least chronic_share of at least chronic_min_periods
  // periods of a type, is also reported once for the series: at warn when its
  // median gap is at least chronic_warn_share of the scale, else at info.
  double chronic_share = 0.75;
  int chronic_min_periods = 8;
  double chronic_warn_share = 0.5;
  StatementPriors priors;
  StatementModels model;  // [statements.model.*]: the constants of the models (DE-35)
  StatementCalibration calibration;
  // Set by `dorq calibrate` alone, never by a file: report every candidate the
  // value model judges, a real change too, so that the fit sees the innocent ones.
  bool report_all = false;

  // The cross-section's rate of breaks that are no error, for an identity or tie.
  [[nodiscard]] double break_rate_for(std::string_view name) const noexcept;
  // Each line item the settings name, with where: ("identities.balance_sheet",
  // "total_assets"), for checking them against --items.
  [[nodiscard]] std::vector<std::pair<std::string, std::string>> named_items() const;
  bool operator==(const StatementSettings&) const = default;
};

// A partial StatementSettings: what a profile's [statements] table sets (DE-35).
struct StatementPatch {
  // The values set, over the defaults: identities, explained_by and break_rates hold
  // only the names the profile gives.
  StatementSettings values;
  std::set<std::string, std::less<>> keys;  // which are set: "break_rate", "priors.bad_value"
  ConstantsPatch model;

  // As an included file would: identities, explained_by and break_rates are added to
  // the others by name, and everything else replaces.
  void apply_to(StatementSettings& settings) const;
  [[nodiscard]] bool empty() const noexcept { return keys.empty() && model.empty(); }
};

struct SeriesMeta;

// Settings that apply to the series a profile matches. Profiles are applied in
// name order, so where two match and disagree the later name wins. Every match
// key given must hold; one on a --meta field never holds for a series the
// metadata file does not list.
struct Profile {
  std::string name;
  std::optional<SeriesKind> match_kind;
  std::vector<std::string> match_series;      // series ids; empty matches any
  std::vector<std::string> match_asset_type;  // --meta fields; empty matches any
  std::optional<bool> match_nav_priced;
  std::vector<std::string> match_exchange;
  std::vector<std::string> match_peer_group;
  std::vector<std::string> match_sector;  // --meta's sector, matched ignoring case
  std::vector<double> match_leverage;     // --meta's leverage, sign and all
  std::vector<std::string> select;        // added to the selection
  std::vector<std::string> ignore;        // added to the ignores
  IntegrityPatch integrity;
  CoveragePatch coverage;
  PricePatch price;
  StatementPatch statements;

  [[nodiscard]] bool matches(const Series& series, const SeriesMeta* meta = nullptr) const;
  [[nodiscard]] bool matches_on_meta() const noexcept {
    return !match_asset_type.empty() || match_nav_priced.has_value() || !match_exchange.empty() ||
           !match_peer_group.empty() || !match_sector.empty() || !match_leverage.empty();
  }
};

struct Config {
  std::vector<std::string> select = {"DQ"};
  std::vector<std::string> extend_select;
  std::vector<std::string> ignore;
  Severity min_severity = Severity::kWarn;
  std::optional<Severity> fail_on = Severity::kWarn;  // nullopt: never fail
  OutputFormat format = OutputFormat::kText;
  int threads = 0;  // 0: one per core
  KindOption kind = KindOption::kAuto;
  InputFormat input_format = InputFormat::kAuto;
  ColumnOverrides columns;
  IntegritySettings integrity;
  CoverageSettings coverage;
  PriceSettings price;
  GapReport gap_report = GapReport::kRun;
  CohortSettings cohort;
  SeverityThresholds severity;
  CalendarKind calendar = CalendarKind::kXnys;
  std::filesystem::path calendar_file;  // optional reference calendar
  // A digest of the calendar file's content, when it has been read. config_hash
  // covers this rather than the path: the same sessions from another directory
  // are the same settings (fafnir writes the file to a fresh temporary directory
  // on every run).
  std::string calendar_digest;
  std::string calendar_exchange;
  std::vector<Profile> profiles;  // sorted by name
  std::string fafnir_table = "core.daily_price";
  // [fafnir.tables]: a statement finding's table_name, by its statement (indexed
  // by Statement); a statement finding on no one statement takes fafnir_table.
  std::array<std::string, 3> fafnir_statement_tables = {
      "core.income_statement", "core.balance_sheet", "core.cash_flow_statement"};
  StatementSettings statements;
  // A digest of the --items file's content, when one is given: config_hash covers
  // it, as it covers a reference calendar's (ADR 0005).
  std::string items_digest;
  // [calibration] version: names the calibration in use (`dorq calibrate`).
  std::string calibration_version;
  CalibrationSettings calibration;
  // [calibration.codes] and [calibration.ceiling] (DE-17).
  CodeCalibration code_calibration = CodeCalibration::defaults();

  // Where the settings came from; empty when nothing was read.
  std::filesystem::path source;
};

// A config file that cannot be used: unreadable, invalid TOML, an unknown key, a
// wrong type. Maps to exit status 2.
class ConfigError : public std::runtime_error {
 public:
  explicit ConfigError(const std::string& message) : std::runtime_error(message) {}
};

// Finds the config file for `start`: the first dorq.toml, or pyproject.toml with
// a [tool.dorq] table, in `start` or a parent directory, stopping at a directory
// that holds .git; then $XDG_CONFIG_HOME/dorq/dorq.toml (or ~/.config/dorq/...).
[[nodiscard]] std::optional<std::filesystem::path> discover_config(
    const std::filesystem::path& start);

// Reads a config file over the defaults. A top-level `include` (a path, or a list
// of them, relative to the file) is read first, so the file's own keys override
// what it includes. Throws ConfigError.
[[nodiscard]] Config load_config(const std::filesystem::path& path);

// Parses config text (TOML) over the defaults; `name` is used in errors.
[[nodiscard]] Config parse_config(std::string_view text, const std::string& name,
                                  bool is_pyproject);

// The effective configuration as TOML, every key present.
[[nodiscard]] std::string to_toml(const Config& config);

// [statements] for one series: the global settings, with each matching profile's over
// them in name order (DE-35).
[[nodiscard]] StatementSettings statements_for(const Config& config, const Series& series,
                                               const SeriesMeta* meta);

// A short, stable hash of the settings that can change what is reported:
// selection, severity threshold, input interpretation, check settings, profiles.
// Not the output format, thread count or exit-code policy.
[[nodiscard]] std::string config_hash(const Config& config);

// A profile's [profiles.NAME.match] table, as TOML, for a file `dorq calibrate` writes.
[[nodiscard]] std::string profile_match_toml(const Profile& profile);
// ... and its [profiles.NAME.priors] table.
[[nodiscard]] std::string profile_priors_toml(const std::string& name, const PricePatch& patch);

// A median price's place in [price.model] class_volatility.
[[nodiscard]] std::size_t price_level(double median_price) noexcept;

// The starter file `dorq config init` writes.
[[nodiscard]] std::string starter_config();

}  // namespace dorq
