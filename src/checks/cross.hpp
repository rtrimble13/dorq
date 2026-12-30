#pragma once

#include <vector>

#include "checks/check.hpp"
#include "context/context.hpp"
#include "dorq/calendar.hpp"

namespace dorq {

// DQ6xx: cross-sectional evidence. Judged once every series is in
// (engine/cross_section.cpp); see doc/checks/DQ601.md and DQ602.md.

// DQ601: many series move by the same clean ratio on the same date.
class CohortMove final : public Check {
 public:
  [[nodiscard]] const CheckInfo& info() const noexcept override;
  void run(const SeriesContext& /*context*/, std::vector<Violation>& /*out*/) const override {}
};

// DQ602: info, a day the market reference moved far beyond its usual range, on
// which every series' ordinary move is wider.
class MarketDay final : public Check {
 public:
  [[nodiscard]] const CheckInfo& info() const noexcept override;
  void run(const SeriesContext& /*context*/, std::vector<Violation>& /*out*/) const override {}
};

// DQ951: many statements series revised on one day, or carrying one finding in
// versions loaded the same day, beyond the base rate (engine/cross_section.cpp;
// doc/checks/DQ951.md).
class RevisionCohort final : public Check {
 public:
  [[nodiscard]] const CheckInfo& info() const noexcept override;
  void run(const SeriesContext& /*context*/, std::vector<Violation>& /*out*/) const override {}
};

// DQ952: many statements series with no row for one quarter, beyond the base rate: a
// hole in the vendor's data (DE-34; engine/cross_section.cpp; doc/checks/DQ952.md).
class PeriodGapCohort final : public Check {
 public:
  [[nodiscard]] const CheckInfo& info() const noexcept override;
  void run(const SeriesContext& /*context*/, std::vector<Violation>& /*out*/) const override {}
};

// DQ306: many series carrying one pattern in bars loaded the same day, beyond the
// base rate: a load fault (DE-22; engine/cross_section.cpp; doc/checks/DQ306.md).
// Needs a load-date column on the bars.
class LoadCohort final : public Check {
 public:
  [[nodiscard]] const CheckInfo& info() const noexcept override;
  void run(const SeriesContext& /*context*/, std::vector<Violation>& /*out*/) const override {}
};

// The DQ602 reports for a market reference: each day its move is at least [price.model]
// market_day standard deviations of its own recent moves.
[[nodiscard]] std::vector<Violation> market_days(const MarketSeries& market,
                                                 const Calendar& calendar, const PriceModel& model);

}  // namespace dorq
