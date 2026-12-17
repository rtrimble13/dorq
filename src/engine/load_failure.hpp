#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace dorq {

// DQ303's latent load failure (DE-21; doc/checks/DQ303.md, "A group's failed
// load"). For one group of series and one session: did the group's load fail,
// given every expected member's chance of no bar from a healthy feed?
//
// A series' chance of no bar on a session, q, is kept in bins of log10 q, a
// quarter wide from 1e-6 to 1: the members of a group on a session are tallied by
// bin, which is all the posterior needs.
inline constexpr std::size_t kMissBins = 24;

[[nodiscard]] std::size_t miss_bin(double q) noexcept;
[[nodiscard]] double bin_q(std::size_t bin) noexcept;  // the bin's centre

// One group's members from one session: those expected (a bar on the session is
// within their window), and, for spans of 1 to kMaxSpan sessions from it, those
// with no bar on any session of the span.
inline constexpr std::size_t kMaxSpan = 5;
struct SessionTally {
  std::array<std::int32_t, kMissBins> expected{};
  std::array<std::array<std::int32_t, kMissBins>, kMaxSpan> missing{};
};

struct FailureModel {
  double prior = 0.01;        // P(a group's load fails on a session)
  double thin_day_sd = 0.3;   // sd of the log of a session's trading intensity
  double own_outage = 0.002;  // P(a member is in an outage of its own), as DQ303's
};

struct FailureJudgement {
  double posterior = 0.0;        // P(the group's load failed over the span)
  double expected_misses = 0.0;  // a healthy feed's, at the usual intensity
  std::int32_t expected = 0;
  std::int32_t missing = 0;
  // Given the load failed: the share of members it hit (posterior mean), and the
  // probability that a member of each bin with no bar was one of them.
  double hit_share = 0.0;
  std::array<double, kMissBins> hit{};
};

// The posterior that the load failed for a group over a span of `span` sessions
// from a session, against misses independent but for the trading intensity, which
// moves every member's chance of no trade together (a thin market day: q becomes
// q^s, s log-normal with sd thin_day_sd). A failed load hits each member with
// probability π, uniform in its logit from 1e-4 to 0.999: a partial outage is
// still one; a member it hits has no bar on any session of the span. Each
// session's intensity is drawn apart, so over a span of n sessions the sd of the
// log of their mean is about thin_day_sd / sqrt(n). `exposure`
// is the span's trading time in full sessions (a half day is 0.5): a member with
// no bar on all of it has, from a healthy feed, probability q^(s × exposure).
[[nodiscard]] FailureJudgement judge_failure(const SessionTally& tally, std::size_t span,
                                             double exposure, const FailureModel& model);

}  // namespace dorq
