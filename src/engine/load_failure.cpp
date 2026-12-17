#include "engine/load_failure.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace dorq {
namespace {

constexpr double kBinWidth = 0.25;  // in log10 q
constexpr double kLowestLog = -6.0;
// The grids the posterior is summed over: the session's intensity, in sd steps of
// its log, and the share of members a failure hits.
constexpr std::array<double, 9> kIntensitySteps = {-2.0, -1.5, -1.0, -0.5, 0.0, 0.5, 1.0, 1.5, 2.0};
// The share is uniform in its logit from 1e-4 to 0.999: one failure can hit three
// thin funds among thousands of series, or all of them.
constexpr std::size_t kHitSteps = 48;
constexpr double kLowestLogit = -9.2;
constexpr double kHighestLogit = 6.9;

double hit_step(std::size_t l) {
  const double x = kLowestLogit + (kHighestLogit - kLowestLogit) * (static_cast<double>(l) + 0.5) /
                                      static_cast<double>(kHitSteps);
  return 1.0 / (1.0 + std::exp(-x));
}

double log_sum_exp(double a, double b) {
  if (a == -std::numeric_limits<double>::infinity()) {
    return b;
  }
  if (b == -std::numeric_limits<double>::infinity()) {
    return a;
  }
  const double hi = std::max(a, b);
  return hi + std::log(std::exp(a - hi) + std::exp(b - hi));
}

}  // namespace

std::size_t miss_bin(double q) noexcept {
  if (!(q > 0.0)) {
    return 0;
  }
  const double index = std::floor((std::log10(q) - kLowestLog) / kBinWidth);
  return static_cast<std::size_t>(std::clamp(index, 0.0, static_cast<double>(kMissBins - 1)));
}

double bin_q(std::size_t bin) noexcept {
  return std::min(1.0 - 1e-9,
                  std::pow(10.0, kLowestLog + (static_cast<double>(bin) + 0.5) * kBinWidth));
}

FailureJudgement judge_failure(const SessionTally& tally, std::size_t span, double exposure,
                               const FailureModel& model) {
  FailureJudgement out;
  const std::array<std::int32_t, kMissBins>& missing = tally.missing.at(span - 1);
  for (std::size_t b = 0; b < kMissBins; ++b) {
    out.expected += tally.expected.at(b);
    out.missing += missing.at(b);
    out.expected_misses += tally.expected.at(b) * std::pow(bin_q(b), exposure);
  }
  const double minus_infinity = -std::numeric_limits<double>::infinity();
  // The intensity grid's weights: a normal density on the steps, normalised.
  std::array<double, kIntensitySteps.size()> log_weight{};
  double total_weight = 0.0;
  for (const double step : kIntensitySteps) {
    total_weight += std::exp(-0.5 * step * step);
  }
  for (std::size_t j = 0; j < kIntensitySteps.size(); ++j) {
    log_weight.at(j) =
        -0.5 * kIntensitySteps.at(j) * kIntensitySteps.at(j) - std::log(total_weight);
  }
  const double log_hit_prior = -std::log(static_cast<double>(kHitSteps));
  // log P(data | healthy) and log P(data | failed), and the failed posterior's
  // cells, by intensity and hit share.
  double log_healthy = minus_infinity;
  double log_failed = minus_infinity;
  std::array<std::array<double, kHitSteps>, kIntensitySteps.size()> cell{};
  std::array<std::array<double, kMissBins>, kIntensitySteps.size()> miss{};
  for (std::size_t j = 0; j < kIntensitySteps.size(); ++j) {
    // Each session's intensity is its own: over a span, their sum varies less.
    const double sd = model.thin_day_sd / std::sqrt(static_cast<double>(span));
    const double power = std::exp(sd * kIntensitySteps.at(j)) * exposure;
    double healthy = log_weight.at(j);
    for (std::size_t b = 0; b < kMissBins; ++b) {
      // No bar from a healthy feed: no trade, or an outage of the member's own.
      const double q = std::pow(bin_q(b), power);
      const double m = std::min(1.0 - 1e-12, 1.0 - (1.0 - q) * (1.0 - model.own_outage));
      miss.at(j).at(b) = m;
      const auto present = static_cast<double>(tally.expected.at(b) - missing.at(b));
      healthy += present * std::log1p(-m) + missing.at(b) * std::log(m);
    }
    log_healthy = log_sum_exp(log_healthy, healthy);
    for (std::size_t l = 0; l < kHitSteps; ++l) {
      const double pi = hit_step(l);
      double failed = log_weight.at(j) + log_hit_prior;
      for (std::size_t b = 0; b < kMissBins; ++b) {
        const double m = miss.at(j).at(b);
        const auto present = static_cast<double>(tally.expected.at(b) - missing.at(b));
        failed += present * (std::log1p(-pi) + std::log1p(-m)) +
                  missing.at(b) * std::log(pi + (1.0 - pi) * m);
      }
      cell.at(j).at(l) = failed;
      log_failed = log_sum_exp(log_failed, failed);
    }
  }
  const double log_odds =
      std::log(model.prior) - std::log1p(-model.prior) + log_failed - log_healthy;
  out.posterior = 1.0 / (1.0 + std::exp(-log_odds));
  for (std::size_t j = 0; j < kIntensitySteps.size(); ++j) {
    for (std::size_t l = 0; l < kHitSteps; ++l) {
      const double weight = std::exp(cell.at(j).at(l) - log_failed);
      const double pi = hit_step(l);
      out.hit_share += weight * pi;
      for (std::size_t b = 0; b < kMissBins; ++b) {
        const double m = miss.at(j).at(b);
        out.hit.at(b) += weight * pi / (pi + (1.0 - pi) * m);
      }
    }
  }
  return out;
}

}  // namespace dorq
