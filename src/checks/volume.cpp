#include "checks/volume.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "checks/coverage.hpp"
#include "checks/price.hpp"
#include "core/text.hpp"
#include "dorq/number.hpp"
#include "price/model.hpp"
#include "price/tick.hpp"
#include "stats/robust.hpp"
#include "stats/special.hpp"
#include "stats/student_t.hpp"

namespace dorq {
namespace {

using H = PriceHypothesis;

double log_normal_pdf(double x, double mean, double sd) noexcept {
  const double z = (x - mean) / sd;
  return -0.5 * z * z - std::log(sd) - 0.5 * std::log(2.0 * std::numbers::pi);
}

// Ratios a volume error multiplies by, with prior weights: a change of units
// (shares to hundreds or thousands), a decimal slip, and volume adjusted for a
// split once too often (by the split ratio, or its square: ADR 0004).
struct CleanRatio {
  double ratio = 1.0;
  double weight = 0.0;
};
constexpr std::array<CleanRatio, 11> kVolumeRatios = {{{100.0, 0.30},
                                                       {1000.0, 0.20},
                                                       {10.0, 0.12},
                                                       {4.0, 0.10},
                                                       {1e6, 0.05},
                                                       {9.0, 0.05},
                                                       {2.0, 0.05},
                                                       {16.0, 0.03},
                                                       {25.0, 0.03},
                                                       {3.0, 0.03},
                                                       {5.0, 0.04}}};

// log density of a log-ratio under an error at a clean ratio, either way.
double clean_ratio_ll(double log_ratio, double sd) {
  double total = -std::numeric_limits<double>::infinity();
  for (const CleanRatio& c : kVolumeRatios) {
    for (const double sign : {-1.0, 1.0}) {
      total = stats::log_add(total, std::log(c.weight / 2.0) +
                                        log_normal_pdf(log_ratio, sign * std::log(c.ratio), sd));
    }
  }
  return total;
}

// The nearest clean ratio, as "×100" or "×1/100".
std::string nearest_ratio(double log_ratio) {
  double best = 1.0;
  for (const CleanRatio& c : kVolumeRatios) {
    if (std::fabs(std::fabs(log_ratio) - std::log(c.ratio)) <
        std::fabs(std::fabs(log_ratio) - std::log(best))) {
      best = c.ratio;
    }
  }
  return log_ratio >= 0.0 ? "×" + format_number(best) : "×1/" + format_number(best);
}

// The traded bars of a series' price features: feature index and log volume.
struct Traded {
  std::vector<std::size_t> bar;
  std::vector<double> log_volume;
};

Traded traded_bars(const Series& s, const PriceFeatures& f) {
  Traded t;
  for (std::size_t i = 0; i < f.size(); ++i) {
    const double v = s.volume[f.row[i]];
    if (std::isfinite(v) && v > 0.0) {
      t.bar.push_back(i);
      t.log_volume.push_back(std::log(v));
    }
  }
  return t;
}

double median_of(const std::vector<double>& values, std::size_t from, std::size_t to) {
  return stats::median({values.begin() + static_cast<std::ptrdiff_t>(from),
                        values.begin() + static_cast<std::ptrdiff_t>(to)});
}

double mad_of(const std::vector<double>& values, std::size_t from, std::size_t to) {
  return stats::mad(std::span<const double>(values).subspan(from, to - from));
}

// The share of a window's values that count as independent: (1 - rho) / (1 + rho)
// with rho the lag-1 autocorrelation of [from, mid) and [mid, to), each about its
// own median.
double effective_share(const std::vector<double>& values, std::size_t from, std::size_t mid,
                       std::size_t to) {
  double cross = 0.0;
  double square = 0.0;
  for (const auto& [a, b] : {std::pair{from, mid}, std::pair{mid, to}}) {
    const double centre = median_of(values, a, b);
    for (std::size_t i = a; i < b; ++i) {
      const double x = values[i] - centre;
      square += x * x;
      if (i > a) {
        cross += x * (values[i - 1] - centre);
      }
    }
  }
  const double rho = square > 0.0 ? std::clamp(cross / square, 0.0, 0.9) : 0.0;
  return (1.0 - rho) / (1.0 + rho);
}

// A step in the volume level, at traded bar k.
struct Shift {
  std::size_t k = 0;       // the first traded bar after the step
  std::size_t end = 0;     // the last traded bar of an era (two opposite steps)
  double log_ratio = 0.0;  // median after / before
  double p_error = 0.0;
  bool era = false;
};

constexpr double kShiftErrorPrior = 0.05;  // a volume step being an error, per step found
constexpr double kNaturalScale = 0.5;      // natural shifts: Student t (4 dof), this scale
constexpr double kScreen = 0.5878;         // log 1.8: steps smaller than this are not judged
constexpr double kRatioTolerance = 0.05;   // an error's step about its clean ratio

// DE-17: the volume-volatility relation a real change in trading follows. The
// moves' sd scales about as the square root of the volume's ratio; a stock's own
// elasticity varies about it, and volatility also changes on its own.
constexpr double kVolatilityElasticity = 0.5;
// The share of real changes whose moves follow the volume; the rest (an index
// inclusion, a market maker joining or leaving) leave the moves alone, as a change
// of units does. Moves that follow the volume speak strongly for a real change;
// moves that do not, only weakly for an error (at most 1 / (1 - 0.25) = 4/3).
constexpr double kVolatilityFollows = 0.25;
constexpr double kVolatilityDispersion = 0.35;  // natural spread of the log sd ratio
constexpr double kVolatilityNoise = 1.17;       // sd of log MAD of n normal values, times sqrt(n)
constexpr std::size_t kMinVolatilityMoves = 10;

// The log ratio of the robust sd of the moves (per session) on the traded bars
// after a step to those before it, and its standard error; nullopt with too few
// moves either side.
struct VolatilityStep {
  double log_ratio = 0.0;
  double se = 0.0;
};

std::optional<VolatilityStep> volatility_step(const PriceFeatures& f, const Traded& t,
                                              std::size_t best, std::size_t window) {
  std::vector<double> before;
  std::vector<double> after;
  for (std::size_t i = best - window; i < best + window; ++i) {
    const std::size_t bar = t.bar[i];
    if (bar == 0 || i == best) {
      continue;  // no move into the first bar; the step's own move is the question
    }
    const double move = f.ret[bar] / std::sqrt(static_cast<double>(f.elapsed[bar]));
    if (std::isfinite(move)) {
      (i < best ? before : after).push_back(move);
    }
  }
  if (before.size() < kMinVolatilityMoves || after.size() < kMinVolatilityMoves) {
    return std::nullopt;
  }
  const double sb = stats::mad(before);
  const double sa = stats::mad(after);
  if (!(sb > 0.0) || !(sa > 0.0)) {
    return std::nullopt;
  }
  return VolatilityStep{std::log(sa / sb),
                        kVolatilityNoise * std::sqrt(1.0 / static_cast<double>(before.size()) +
                                                     1.0 / static_cast<double>(after.size()))};
}

std::vector<Shift> find_shifts(const Series& s, const PriceAnalysis& analysis, std::size_t window) {
  std::vector<Shift> shifts;
  const Traded t = traded_bars(s, analysis.features);
  const std::size_t m = t.log_volume.size();
  if (m < 2 * window + 1) {
    return shifts;
  }
  std::vector<double> prefix(m + 1, 0.0);
  for (std::size_t i = 0; i < m; ++i) {
    prefix[i + 1] = prefix[i] + t.log_volume[i];
  }
  const auto mean = [&](std::size_t from, std::size_t to) {
    return (prefix[to] - prefix[from]) / static_cast<double>(to - from);
  };
  const auto w = static_cast<double>(window);
  for (std::size_t k = window; k + window <= m;) {
    if (std::fabs(mean(k, k + window) - mean(k - window, k)) < kScreen) {
      ++k;
      continue;
    }
    // The strongest step in this stretch of candidates.
    std::size_t best = k;
    double best_d = 0.0;
    std::size_t j = k;
    for (; j + window <= m; ++j) {
      const double d = mean(j, j + window) - mean(j - window, j);
      if (std::fabs(d) < kScreen) {
        break;
      }
      if (std::fabs(d) > std::fabs(best_d)) {
        best_d = d;
        best = j;
      }
    }
    k = j + 1;
    const double after = median_of(t.log_volume, best, best + window);
    const double before = median_of(t.log_volume, best - window, best);
    const double dv = after - before;
    // A median of n values is off by about 1.25 sd / sqrt(n), with n the effective
    // count: volume runs in spells, so neighbouring days tell less than two.
    const double n_eff = w * effective_share(t.log_volume, best - window, best, best + window);
    const double noise =
        std::hypot(1.25 * mad_of(t.log_volume, best - window, best) / std::sqrt(n_eff),
                   1.25 * mad_of(t.log_volume, best, best + window) / std::sqrt(n_eff));
    // A step the price explains is a split's (DQ203), not volume's.
    std::vector<double> price_before;
    std::vector<double> price_after;
    for (std::size_t i = best - window; i < best + window; ++i) {
      (i < best ? price_before : price_after).push_back(analysis.features.y[t.bar[i]]);
    }
    const double dp = stats::median(price_after) - stats::median(price_before);
    const std::size_t bar = t.bar[best];
    const bool price_moved =
        std::any_of(analysis.findings.begin(), analysis.findings.end(), [&](const PriceFinding& f) {
          return f.bar + 2 >= bar && f.bar <= bar + 2 && f.p_error >= 0.5 &&
                 (f.hypothesis == H::kUnreportedSplit || f.hypothesis == H::kScaleError ||
                  f.hypothesis == H::kHistorySegment);
        });
    if (price_moved || (std::fabs(dp) > 0.3 && std::fabs(dv + dp) < 0.3)) {
      continue;
    }
    double natural = std::log1p(-kShiftErrorPrior) +
                     stats::student_t_log_pdf(dv, 4.0, std::hypot(kNaturalScale, noise));
    double error =
        std::log(kShiftErrorPrior) + clean_ratio_ll(dv, std::hypot(kRatioTolerance, noise));
    // DE-17: whether the price's volatility follows the volume. A change of units
    // multiplies every volume and leaves the moves alone; a real change in how much
    // a stock trades often comes with a change in how much it moves, its sd about
    // the square root of the volume's ratio (the volume clock). The log ratio of
    // the moves' robust sd after and before is weighed under each.
    if (const auto step = volatility_step(analysis.features, t, best, window)) {
      const double spread = std::hypot(step->se, kVolatilityDispersion);
      const double same = log_normal_pdf(step->log_ratio, 0.0, spread);
      natural +=
          stats::log_add(std::log(kVolatilityFollows) +
                             log_normal_pdf(step->log_ratio, kVolatilityElasticity * dv, spread),
                         std::log1p(-kVolatilityFollows) + same);
      error += same;
    }
    Shift shift;
    shift.k = best;
    shift.end = best;
    shift.log_ratio = dv;
    shift.p_error = std::exp(error - stats::log_add(error, natural));
    shifts.push_back(shift);
  }
  // Two opposite steps bound an era at the wrong scale: report it once.
  std::vector<Shift> out;
  for (std::size_t i = 0; i < shifts.size(); ++i) {
    Shift a = shifts[i];
    const Shift& b = i + 1 < shifts.size() ? shifts[i + 1] : a;
    if (i + 1 < shifts.size() && a.p_error >= 0.5 && b.p_error >= 0.5 &&
        (a.log_ratio > 0.0) != (b.log_ratio > 0.0) &&
        nearest_ratio(a.log_ratio) == nearest_ratio(-b.log_ratio)) {
      a.end = shifts[i + 1].k - 1;
      a.era = true;
      a.p_error = std::max(a.p_error, shifts[i + 1].p_error);
      ++i;
    }
    out.push_back(a);
  }
  // Back to rows' feature indices.
  for (Shift& shift : out) {
    shift.k = t.bar[shift.k];
    shift.end = t.bar[shift.end];
  }
  return out;
}

// DQ403's pieces.

// Whether a bar is one price (open = high = low = close), where it has all four.
std::optional<bool> one_price(const Series& s, std::size_t i) {
  if (!std::isfinite(s.open[i]) || !std::isfinite(s.high[i]) || !std::isfinite(s.low[i]) ||
      !std::isfinite(s.close[i])) {
    return std::nullopt;
  }
  return s.open[i] == s.close[i] && s.high[i] == s.close[i] && s.low[i] == s.close[i];
}

// How often the series' traded bars are one price, (one-price + 1/2) / (traded +
// 1): a lost volume's bar is a traded day's.
double traded_one_price_share(const Series& s) {
  double flat = 0.0;
  double ranged = 0.0;
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (!std::isfinite(s.volume[i]) || s.volume[i] <= 0.0) {
      continue;
    }
    if (const auto one = one_price(s, i)) {
      (*one ? flat : ranged) += 1.0;
    }
  }
  return (flat + 0.5) / (flat + ranged + 1.0);
}

// The dividends on file that went ex in [from, to].
double dividends_between(const SeriesActions* actions, const Date& from, const Date& to) {
  if (actions == nullptr) {
    return 0.0;
  }
  const auto& dividends = actions->dividends;
  auto d =
      std::lower_bound(dividends.begin(), dividends.end(), from,
                       [](const DividendAction& a, const Date& day) { return a.ex_date < day; });
  double total = 0.0;
  for (; d != dividends.end() && d->ex_date <= to; ++d) {
    total += std::max(d->amount, 0.0);
  }
  return total;
}

// Whether a split on file in (from, to] explains a close's move by its ratio.
bool split_explains(const SeriesActions* actions, const Date& from, const Date& to, double ratio) {
  return actions != nullptr &&
         std::any_of(actions->splits.begin(), actions->splits.end(), [&](const SplitAction& a) {
           return a.ex_date > from && a.ex_date <= to &&
                  std::fabs(std::log(ratio / a.price_factor())) < 0.05;
         });
}

// A bar with no volume whose close moved at least half a grid step.
struct ZeroVolumeMove {
  std::size_t row = 0;
  std::size_t prev = 0;
  double grid = 0.0;
  double from = 0.0;      // the close the move is measured from
  double dividend = 0.0;  // the dividends taken off the close before for it
};

struct ZeroVolumeScan {
  std::vector<ZeroVolumeMove> moves;
  std::size_t carries = 0;  // bars with no volume that repeat the close: a mark that held
  std::size_t with_volume = 0;
};

// The series' moves on zero volume, with their grid steps; its carry bars; and
// how many bars carry a volume at all.
//
// A move is measured from the close before, or from it less the dividends that
// went ex since that close was set (by the bar that traded or moved to it),
// whichever is nearer: a feed that carries a mark across an ex-date and then
// marks it down by the dividend has not seen a trade, nor lost one. A split on
// file between the two bars explains a move by its ratio: the feed carried the
// last close, adjusted.
ZeroVolumeScan scan_zero_volume(const SeriesContext& context, double written) {
  const Series& s = context.series;
  const SeriesActions* actions = context.actions;
  ZeroVolumeScan scan;
  std::size_t previous = s.size();
  std::size_t set_at = s.size();  // the bar that set the close before
  for (std::size_t i = 0; i < s.size(); ++i) {
    const double c = s.close[i];
    if (!std::isfinite(c)) {
      continue;
    }
    if (std::isfinite(s.volume[i])) {
      ++scan.with_volume;
    }
    const bool untraded = s.volume[i] == 0.0;
    if (previous < s.size() && untraded && s.date[i] != s.date[previous]) {
      const double before = s.close[previous];
      const double tick = context.meta_tick().value_or(tick_size(s.date[i], std::fabs(c)));
      const double grid = std::max(tick, written);
      const double dividend =
          set_at < s.size() ? dividends_between(actions, s.date[set_at], s.date[i]) : 0.0;
      const double less = before - dividend;
      const bool from_less = dividend > 0.0 && less > 0.0 &&
                             std::fabs(c - less) < std::fabs(c - before) &&
                             std::fabs(c - before) >= 0.5 * grid;
      const double from = from_less ? less : before;
      if (split_explains(actions, s.date[previous], s.date[i], c / before)) {
        // neither a move nor a carry
      } else if (std::fabs(c - from) >= 0.5 * grid) {
        scan.moves.push_back({i, previous, grid, from, from_less ? dividend : 0.0});
      } else {
        ++scan.carries;
      }
    }
    // The close is set by a bar that traded, or that moved it; a bar with no
    // volume that repeats it carries it.
    if (previous >= s.size() || !untraded || c != s.close[previous]) {
      set_at = i;
    }
    previous = i;
  }
  return scan;
}

}  // namespace

// ---------------------------------------------------------------------------
// DQ401 volume-scale-shift

const CheckInfo& VolumeScaleShift::info() const noexcept {
  static const CheckInfo kInfo{
      .code = "DQ401",
      .name = "volume-scale-shift",
      .summary = "the volume level steps by a clean ratio with no price change to explain it",
      .default_severity = Severity::kError,
      .applies = Applies::kOhlcvOnly,
  };
  return kInfo;
}

void VolumeScaleShift::run(const SeriesContext& context, std::vector<Violation>& out) const {
  const Series& s = context.series;
  if (!s.has_volume || context.price_analysis == nullptr || !context.price_analysis->applicable) {
    return;
  }
  const PriceAnalysis& analysis = *context.price_analysis;
  const auto window = static_cast<std::size_t>(context.price.volume_window);
  for (const Shift& shift : find_shifts(s, analysis, window)) {
    const auto severity = context.thresholds.for_probability(shift.p_error);
    if (!severity) {
      continue;
    }
    const std::size_t row = analysis.features.row[shift.k];
    const std::size_t end_row = analysis.features.row[shift.end];
    const double factor = std::exp(shift.log_ratio);
    Violation v;
    v.check = &info();
    v.severity = *severity;
    v.p_error = shift.p_error;
    v.date = s.date[row];
    v.line = s.line[row];
    if (shift.era) {
      v.end_date = s.date[end_row];
    }
    v.message = std::string{shift.era ? "volume is " : "volume level steps to "} + "×" +
                significant(factor, 4) + " (≈ " + nearest_ratio(shift.log_ratio) + ")" +
                (shift.era ? " the level either side," : std::string{}) +
                " with no price change to explain it: a change of units, or volume adjusted "
                "for a split; P(error) = " +
                format_probability(shift.p_error);
    v.detail = {{"volume_ratio", factor}, {"nearest_ratio", nearest_ratio(shift.log_ratio)}};
    SuggestedAction action;
    action.kind = "rescale_volume";
    const std::string last =
        shift.era ? s.date[end_row].to_string() : s.date[s.size() - 1].to_string();
    action.fields = {{"first", s.date[row].to_string()}, {"last", last}, {"factor", 1.0 / factor}};
    action.text = "rescale the volume of " + s.date[row].to_string() + ".." + last + " by ×" +
                  significant(1.0 / factor, 4) + ", or re-fetch it";
    v.suggested_action = std::move(action);
    out.push_back(std::move(v));
  }
}

// ---------------------------------------------------------------------------
// DQ402 volume-spike-no-move

const CheckInfo& VolumeSpikeNoMove::info() const noexcept {
  static const CheckInfo kInfo{
      .code = "DQ402",
      .name = "volume-spike-no-move",
      .summary = "info: volume ten times or more its usual level on a day the price did not move",
      .default_severity = Severity::kInfo,
      .applies = Applies::kOhlcvOnly,
  };
  return kInfo;
}

void VolumeSpikeNoMove::run(const SeriesContext& context, std::vector<Violation>& out) const {
  const Series& s = context.series;
  if (!s.has_volume || context.price_analysis == nullptr || !context.price_analysis->applicable) {
    return;
  }
  const PriceAnalysis& analysis = *context.price_analysis;
  const auto window = static_cast<std::size_t>(context.price.volume_window);
  const Traded t = traded_bars(s, analysis.features);
  const std::size_t m = t.log_volume.size();
  if (m <= window) {
    return;
  }
  // Bars a volume step (DQ401) explains: its era, and the window after it, while
  // the trailing median still holds the other level.
  std::vector<std::pair<std::size_t, std::size_t>> explained;
  for (const Shift& shift : find_shifts(s, analysis, window)) {
    if (shift.p_error >= 0.5) {
      explained.emplace_back(shift.k, shift.end + window);
    }
  }
  constexpr double kSpike = std::numbers::ln10;  // ×10
  constexpr double kQuiet = 1.5;                 // |move| below this many sd is no move
  constexpr double kSpikePrior = 0.1;            // a volume spike without a move being an error
  constexpr double kSpikeScale = 1.0;            // real spikes: log ratio above 10x, exponential
  double sum = 0.0;
  for (std::size_t i = 0; i < window; ++i) {
    sum += t.log_volume[i];
  }
  for (std::size_t k = window; k < m; sum += t.log_volume[k] - t.log_volume[k - window], ++k) {
    // A cheap screen on the trailing mean, then the trailing median.
    if (t.log_volume[k] - sum / static_cast<double>(window) < kSpike - 0.5) {
      continue;
    }
    const double usual = median_of(t.log_volume, k - window, k);
    const double spread = std::max(0.3, mad_of(t.log_volume, k - window, k));
    const double lr = t.log_volume[k] - usual;
    const std::size_t bar = t.bar[k];
    if (lr < kSpike || lr / spread < 4.0 || std::fabs(analysis.move_z[bar]) >= kQuiet ||
        std::any_of(explained.begin(), explained.end(), [bar](const auto& range) {
          return bar >= range.first && bar <= range.second;
        })) {
      continue;
    }
    // A recording error lands on a clean ratio; a real spike anywhere above 10x.
    const double real =
        std::log1p(-kSpikePrior) - std::log(kSpikeScale) - (lr - kSpike) / kSpikeScale;
    const double error = std::log(kSpikePrior) + clean_ratio_ll(lr, 0.1);
    const double p = std::exp(error - stats::log_add(error, real));
    const std::size_t row = analysis.features.row[bar];
    Violation v;
    v.check = &info();
    v.severity = Severity::kInfo;
    v.classification = p >= 0.5 ? Classification::kDataError : Classification::kMarketFact;
    v.p_error = p;
    v.date = s.date[row];
    v.line = s.line[row];
    v.message = "volume " + whole_number(s.volume[row]) + " is ×" + significant(std::exp(lr), 3) +
                " the usual " + whole_number(std::exp(usual)) + ", on a day the " +
                std::string{field_name(Field::kClose, s.kind)} + " moved " +
                significant(std::fabs(analysis.move_z[bar]), 2) +
                " standard deviations; P(error) = " + format_probability(p);
    v.detail = {{"volume", s.volume[row]},
                {"median_volume", std::exp(usual)},
                {"move_sd", analysis.move_z[bar]}};
    out.push_back(std::move(v));
  }
}

// ---------------------------------------------------------------------------
// DQ403 move-on-zero-volume

const CheckInfo& MoveOnZeroVolume::info() const noexcept {
  static const CheckInfo kInfo{
      .code = "DQ403",
      .name = "move-on-zero-volume",
      .summary = "a price change on a bar with no volume, where the series rarely has one",
      .default_severity = Severity::kWarn,
      .applies = Applies::kOhlcvOnly,
  };
  return kInfo;
}

void MoveOnZeroVolume::run(const SeriesContext& context, std::vector<Violation>& out) const {
  const Series& s = context.series;
  if (!s.has_volume) {
    return;
  }
  std::vector<std::uint8_t> decimals;
  std::vector<double> traded;  // the volumes of bars that traded
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (std::isfinite(s.close[i])) {
      decimals.push_back(s.close_decimals[i]);
    }
    if (std::isfinite(s.volume[i]) && s.volume[i] > 0.0) {
      traded.push_back(s.volume[i]);
    }
  }
  const double written = written_grid(std::move(decimals));
  const double flat_share = traded_one_price_share(s);
  const ZeroVolumeScan scan = scan_zero_volume(context, written);
  const std::vector<ZeroVolumeMove>& moves = scan.moves;
  const std::size_t carries = scan.carries;
  const std::size_t with_volume = scan.with_volume;
  if (moves.empty()) {
    return;
  }
  // DE-14: a move on zero volume is one of three.
  // - A lost volume: a traded bar whose volume the feed dropped. An error, of
  //   prior lost_volume per bar, whose move is an ordinary one.
  // - An indicative quote: a mark posted on a day with no trade, within about
  //   quote_steps of the grid of the last close, or, quote_follow of the time,
  //   following the value (an ordinary move). Its class rate is a floor for a
  //   series that always trades, plus the chance of a day with no trade,
  //   e^-(trades a day) at the median traded volume over [coverage] trade_size; at
  //   most a half. The series' own rate, its other bars with no volume within a
  //   quote's reach (carry bars, which repeat the close, among them: marks that
  //   held), is shrunk to it with quote_strength bars.
  // - The feed's habit: a feed that reports no volume on some days that traded.
  //   Its moves are ordinary ones. Its rate is the series' other zero-volume moves
  //   beyond a quote's reach, shrunk to the same floor.
  // Each also weighs the bar's range (0.24.0): see below.
  const PriceSettings& price = context.price;
  const double trades = traded.empty() ? 0.0
                                       : stats::median(std::move(traded)) /
                                             std::max(context.coverage.trade_size, 1e-9);
  const double class_rate = std::min(0.5, price.priors.indicative_quote + std::exp(-trades));
  const double reach = 2.0 * price.quote_steps;  // in grid steps
  const auto quote_like = [&s, reach](const ZeroVolumeMove& m) {
    return std::fabs(s.close[m.row] - m.from) <= reach * m.grid;
  };
  const auto small = static_cast<double>(carries) +
                     static_cast<double>(std::count_if(moves.begin(), moves.end(), quote_like));
  const double large = static_cast<double>(moves.size()) - (small - static_cast<double>(carries));
  const double bars = std::max(static_cast<double>(with_volume) - 1.0, 0.0) + price.quote_strength;
  const double others = static_cast<double>(moves.size()) - 1.0;
  // An ordinary move's sd at the bar: the price model's, where it scored the bar;
  // else the series' typical daily move.
  const PriceAnalysis* analysis = context.price_analysis;
  std::vector<std::size_t> feature_of(s.size(), s.size());
  if (analysis != nullptr && analysis->applicable && analysis->features.log_scale) {
    for (std::size_t t = 0; t < analysis->features.size(); ++t) {
      feature_of[analysis->features.row[t]] = t;
    }
  }
  std::vector<double> returns;
  for (std::size_t i = 1; i < s.size(); ++i) {
    if (std::isfinite(s.volume[i]) && s.volume[i] > 0.0 && s.close[i] > 0.0 &&
        s.close[i - 1] > 0.0) {
      returns.push_back(std::fabs(std::log(s.close[i] / s.close[i - 1])));
    }
  }
  const double typical = returns.empty() ? 0.0 : 1.4826 * stats::median(std::move(returns));
  constexpr double kT4Scale = 0.7071067811865476;  // a Student t with 4 dof of sd 1
  for (const ZeroVolumeMove& m : moves) {
    const double c = s.close[m.row];
    const double before = m.from;
    if (!(c > 0.0) || !(before > 0.0)) {
      continue;  // a price of zero or less is DQ102's
    }
    const double r = std::log(c / before);
    const double step = m.grid / before;  // a grid step, on the log scale
    const std::size_t t = feature_of[m.row];
    double sd = t < s.size() && analysis->move_sd[t] > 0.0 ? analysis->move_sd[t] : typical;
    sd = std::max(sd, 0.7 * step);  // an ordinary move includes the bid-ask bounce
    const bool own_small = quote_like(m);
    const double quote_rate =
        (small - (own_small ? 1.0 : 0.0) + price.quote_strength * class_rate) / bars;
    const double habit_rate =
        (large - (own_small ? 0.0 : 1.0) + price.quote_strength * price.priors.indicative_quote) /
        bars;
    const double ordinary = stats::student_t_log_pdf(r, 4.0, kT4Scale * sd);
    double lost = std::log(price.priors.lost_volume) + ordinary;
    double habit = std::log(habit_rate) + ordinary;
    // A quote holds near the last close, or follows the value (a fresh bid-ask
    // midpoint): a move of an ordinary size.
    const double held = std::log1p(-std::min(price.quote_follow, 1.0 - 1e-12)) +
                        log_normal_pdf(r, 0.0, price.quote_steps * step);
    const double follows = std::log(std::max(price.quote_follow, 1e-300)) + ordinary;
    double quote = std::log(quote_rate) + stats::log_add(held, follows);
    // The bar's range. A mark is one price; a traded day is one price as often as
    // the series' traded bars are. A bar with a range traded: no quote explains it.
    const std::optional<bool> flat = one_price(s, m.row);
    if (flat.has_value() && *flat) {
      lost += std::log(flat_share);
      habit += std::log(flat_share);
    } else if (flat.has_value()) {
      lost += std::log1p(-flat_share);
      habit += std::log1p(-flat_share);
      quote = -std::numeric_limits<double>::infinity();
    }
    const double others_weight = std::isfinite(quote) ? stats::log_add(habit, quote) : habit;
    const double p = std::exp(lost - stats::log_add(lost, others_weight));
    const auto severity = context.thresholds.for_probability(p);
    if (!severity) {
      continue;
    }
    const double steps = std::fabs(c - before) / m.grid;
    // The likeliest of the three, and how the message names it.
    std::string_view hypothesis = "lost_volume";
    std::string_view verdict = "a lost volume, more than an indicative quote or the feed's habit";
    if (p < 0.5 && std::isfinite(quote) && quote >= habit) {
      hypothesis = "indicative_quote";
      verdict = "an indicative quote more than a lost volume";
    } else if (p < 0.5) {
      hypothesis = "feed_habit";
      verdict = "the feed's habit more than a lost volume";
    }
    Violation v;
    v.check = &info();
    v.severity = *severity;
    v.classification = p >= 0.5 ? Classification::kDataError : Classification::kMarketFact;
    v.p_error = p;
    v.date = s.date[m.row];
    v.line = s.line[m.row];
    const std::string from = m.dividend > 0.0
                                 ? significant(s.close[m.prev], 6) + " less the dividend of " +
                                       significant(m.dividend, 6) + " gone ex since, " +
                                       significant(before, 6)
                                 : significant(before, 6);
    v.message = "close " + from + "→" + significant(c, 6) + " on zero volume, " +
                significant(steps, 3) + (significant(steps, 3) == "1" ? " step" : " steps") +
                " of the " + format_number(m.grid) + " grid where an ordinary move is " +
                significant(sd * 100.0, 2) + "%: " + std::string{verdict} +
                ", on a series that trades about " + significant(trades, 2) +
                " times a day, with " + with_commas(static_cast<long long>(others)) +
                " other such bars of " + with_commas(static_cast<long long>(with_volume)) +
                "; P(error) = " + format_probability(p);
    v.detail = {{"close", c},
                {"previous_close", s.close[m.prev]},
                {"other_zero_volume_moves", static_cast<std::int64_t>(others)},
                {"grid_steps", steps},
                {"move_sd", sd},
                {"trades_a_day", trades},
                {"quote_rate", quote_rate},
                {"habit_rate", habit_rate},
                {"hypothesis", std::string{hypothesis}}};
    if (flat.has_value()) {
      v.detail.push_back({"one_price", *flat});
      v.detail.push_back({"traded_one_price_share", flat_share});
    }
    if (m.dividend > 0.0) {
      v.detail.push_back({"dividend", m.dividend});
    }
    SuggestedAction action;
    action.kind = "refetch_bar";
    action.fields = {{"date", s.date[m.row].to_string()}, {"field", std::string{"volume"}}};
    action.text = "re-fetch the bar of " + s.date[m.row].to_string();
    v.suggested_action = std::move(action);
    out.push_back(std::move(v));
  }
}

}  // namespace dorq
