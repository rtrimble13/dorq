#pragma once

#include <vector>

#include "checks/check.hpp"

namespace dorq {

// DQ105 and DQ206 (calendar), and DQ3xx (coverage). See doc/checks/.

// DQ105
class NonSessionBar final : public Check {
 public:
  [[nodiscard]] const CheckInfo& info() const noexcept override;
  void run(const SeriesContext& context, std::vector<Violation>& out) const override;
};

// DQ206
class DateShift final : public Check {
 public:
  [[nodiscard]] const CheckInfo& info() const noexcept override;
  void run(const SeriesContext& context, std::vector<Violation>& out) const override;
};

// DQ301
class MissingRunCheck final : public Check {
 public:
  [[nodiscard]] const CheckInfo& info() const noexcept override;
  void run(const SeriesContext& context, std::vector<Violation>& out) const override;
};

// DQ302
class SparseSeries final : public Check {
 public:
  [[nodiscard]] const CheckInfo& info() const noexcept override;
  void run(const SeriesContext& context, std::vector<Violation>& out) const override;
};

// DQ303: judged across series by the engine (src/engine/cross_section.cpp).
class CohortGap final : public Check {
 public:
  [[nodiscard]] const CheckInfo& info() const noexcept override;
  void run(const SeriesContext& /*context*/, std::vector<Violation>& /*out*/) const override {}
};

// DQ304: judged at the end of a run, against the as-of date.
class StaleFeed final : public Check {
 public:
  [[nodiscard]] const CheckInfo& info() const noexcept override;
  void run(const SeriesContext& /*context*/, std::vector<Violation>& /*out*/) const override {}
};

// DQ305
class FrequencyGap final : public Check {
 public:
  [[nodiscard]] const CheckInfo& info() const noexcept override;
  void run(const SeriesContext& context, std::vector<Violation>& out) const override;
};

// "0.97"; ">0.99" or "<0.01" when rounding would claim certainty.
[[nodiscard]] std::string format_probability(double p);

// What DQ301 says about a run of sessions with no bar, or one session of it: the
// run, what the series looks like nearby, and P(feed outage) `p`.
struct MissingRunFacts {
  Date first;  // the sessions reported
  Date last;
  int sessions = 1;
  Date run_first;  // the whole run
  Date run_last;
  double observed_density = 0.0;
  double density = 0.0;  // healthy
  bool density_from_volume = false;
  double median_volume = 0.0;
};
[[nodiscard]] Violation missing_run_violation(Severity severity, const MissingRunFacts& facts,
                                              double p);

}  // namespace dorq
