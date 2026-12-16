#include <cmath>
#include <cstddef>
#include <cstdint>

#include <doctest/doctest.h>

#include "engine/load_failure.hpp"

using dorq::bin_q;
using dorq::FailureModel;
using dorq::judge_failure;
using dorq::miss_bin;
using dorq::SessionTally;

namespace {

// `n` members at a chance of no bar of `q`, `missing` of them with no bar over the
// first `span` sessions.
SessionTally tally(double q, std::int32_t n, std::int32_t missing, std::size_t span) {
  SessionTally t;
  t.expected.at(miss_bin(q)) = n;
  t.missing.at(span - 1).at(miss_bin(q)) = missing;
  return t;
}

}  // namespace

TEST_CASE("miss bins: a quarter of a decade wide, from 1e-6 to 1") {
  CHECK(miss_bin(1e-9) == 0);
  CHECK(miss_bin(1.0) == dorq::kMissBins - 1);
  for (std::size_t b = 0; b < dorq::kMissBins; ++b) {
    CHECK(miss_bin(bin_q(b)) == b);
  }
  CHECK(miss_bin(0.05) < miss_bin(0.2));
}

TEST_CASE("a failed load: thin members missing together beyond a thin day") {
  const FailureModel model;
  // 40 funds that miss 10% of sessions: 4 a day, 2 days running about 0.4. Eight
  // with no bar for three sessions is a failed load.
  const auto failed = judge_failure(tally(0.1, 40, 8, 3), 3, 3.0, model);
  CHECK(failed.posterior > 0.99);
  CHECK(failed.expected == 40);
  CHECK(failed.missing == 8);
  CHECK(failed.expected_misses < 0.5);
  CHECK(failed.hit_share == doctest::Approx(0.2).epsilon(0.5));
  CHECK(failed.hit.at(miss_bin(0.1)) > 0.9);
  // Four missing one session is what a thin day leaves.
  const auto thin = judge_failure(tally(0.1, 40, 4, 1), 1, 1.0, model);
  CHECK(thin.posterior < 0.05);
  // On a half day (exposure 0.5) more of them miss on a healthy feed: q^0.5.
  const auto healthy = judge_failure(tally(0.1, 40, 14, 1), 1, 0.5, model);
  const auto full = judge_failure(tally(0.1, 40, 14, 1), 1, 1.0, model);
  CHECK(healthy.posterior < full.posterior);
  CHECK(healthy.posterior < 0.5);
}

TEST_CASE("the prior and the thin-day sd move the posterior the way they should") {
  const SessionTally t = tally(0.1, 40, 7, 2);
  const auto base = judge_failure(t, 2, 2.0, FailureModel{});
  const auto rarer = judge_failure(t, 2, 2.0, FailureModel{.prior = 1e-4});
  const auto wilder = judge_failure(t, 2, 2.0, FailureModel{.thin_day_sd = 1.0});
  CHECK(rarer.posterior < base.posterior);
  CHECK(wilder.posterior < base.posterior);
  // No member missing: below the prior (a failure may hit almost none).
  CHECK(judge_failure(tally(0.1, 40, 0, 1), 1, 1.0, FailureModel{}).posterior < 0.01);
}
