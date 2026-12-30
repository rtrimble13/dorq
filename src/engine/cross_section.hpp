#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "config/config.hpp"
#include "dorq/calendar.hpp"
#include "dorq/date.hpp"
#include "dorq/violation.hpp"
#include "engine/load_failure.hpp"
#include "price/model.hpp"

namespace dorq {

struct SeriesResult;

// A scored move near a clean split ratio, for DQ601: what it is, and the DQ203
// report it would become were its siblings to move with it.
struct PeerMove {
  Date date;
  std::string ratio;  // the nearest split ratio, "2:1"
  double factor = 1.0;
  std::string series;  // its display name
  std::string id;      // its id (the series column)
  std::string peer_group;
  std::array<double, kPriceHypotheses> posterior{};
  std::array<bool, kPriceHypotheses> considered{};
  bool provisional = false;
  // How far from the ratio a member's move may be: the model's slack on a clean
  // ratio and twice the series' ordinary move, at most 10%.
  double tolerance = 0.1;
  bool market_like = false;  // a violent session or a volume surge: a real move
  Violation split;           // DQ203, without its "; P(error)" ending
};

// A one-session move near a clean split ratio, for DQ601's base rate: within the
// series' tolerance of the ratio (in its band), or within three times it (beside
// the band).
struct BandMove {
  Date date;
  std::string ratio;  // "2:1"
  bool in_band = false;
};

// DE-21: a run of sessions a series has no bar on, as DQ301 judged it alone, kept
// for the latent load failure to raise.
struct RunNote {
  Date first;
  Date last;
  std::int32_t sessions = 0;
  float observed_density = 0.0F;
  float density = 0.0F;
  float median_volume = 0.0F;
  bool density_from_volume = false;
};

// One session of a run: its date, its run, its block's chance of no bar from a
// healthy feed (binned, engine/load_failure.hpp) and DQ301's posterior for it.
struct MissNote {
  Date date;
  std::uint32_t run = 0;
  std::uint8_t bin = 0;
  float own_p = 0.0F;
};

// What one series contributes to the cross-sectional checks.
struct CrossSummary {
  bool daily = false;   // only daily series take part
  bool cohort = false;  // DQ303 is enabled for this series
  bool stale = false;   // DQ304 is enabled for this series
  Date last;            // the last bar on a session
  double tail_density = 0.0;
  CoverageSettings coverage;
  // Sessions on which the series was expected: (first, last, nearby density).
  std::vector<std::tuple<Date, Date, double>> confident_ranges;
  std::vector<Date> confident_missing;
  // DQ303's latent load failure (DE-21): the series' group ("exchange=XNAS", or
  // empty for the whole input), its blocks' healthy densities, and its missed
  // sessions and runs (DQ301 raises them when the group's load failed).
  std::string load_group;
  std::vector<std::tuple<Date, Date, double>> blocks;
  bool missing_run = false;  // DQ301 is enabled for this series
  std::vector<RunNote> runs;
  std::vector<MissNote> misses;
  bool cohort_move = false;  // DQ601 is enabled for this series
  std::vector<PeerMove> moves;
  // DQ601's base rate: the sessions the series moved over one session, and those
  // moves near a split ratio.
  std::vector<Date> moved;
  std::vector<BandMove> band_moves;
  // DQ951 (statements): the days the series had a new observed version known, the
  // rows it had known (known_from, or loaded_on when later) each day, and its rows
  // with a finding at warn or above, by day and code.
  bool revision_cohort = false;
  std::vector<Date> revised;
  std::vector<std::pair<Date, std::int64_t>> known_rows;
  std::vector<std::tuple<Date, std::string, std::int64_t>> found;
  // DQ306 (bars with a load date, DE-22): its bars loaded each day in known_rows,
  // and in found, by load day, its reports at warn and above by code, and its
  // carries ("carry": a bar with no volume at the close before, on a series that
  // trades most sessions).
  bool load_cohort = false;
  // DQ952 (statements): the calendar quarters the series has, and those missing
  // between two it has.
  std::vector<Date> quarters;
  std::vector<Date> missing_quarters;
};

// DQ303 cohort-gap and DQ304 stale-feed. Fed every series' summary in input
// order; judged once all series are in, when the cohort dates and the as-of date
// are known. See doc/checks/DQ303.md and DQ304.md.
class CrossSection {
 public:
  CrossSection(const Calendar& calendar, CohortSettings cohort,
               const SeverityThresholds& thresholds, const CoverageSettings& coverage,
               std::optional<Date> as_of, GapReport gap_report = GapReport::kRun);

  void add(CrossSummary summary);

  // Adds DQ304 violations to `results` (one per series, in the same order as the
  // summaries were added), downgrades the DQ301/DQ304 violations a cohort
  // explains, reports a split DQ601's siblings make probable, and returns the
  // DQ303 and DQ601 violations.
  [[nodiscard]] std::vector<Violation> finalize(std::vector<SeriesResult>& results);

  // The as-of date used: the one given, or the latest session with a bar.
  [[nodiscard]] std::optional<Date> as_of() const noexcept { return as_of_; }

  // A failed load, judged (DE-21): its group, its sessions and what the model
  // concluded.
  struct GroupFailure {
    std::size_t group = 0;
    Date first;
    Date last;
    std::size_t span = 1;
    FailureJudgement judgement;
    std::vector<std::size_t> members;  // series it probably hit
    bool reported = false;             // on a session the dense test's DQ303 reports
  };

 private:
  [[nodiscard]] static std::size_t slot(Date date) noexcept;

  const Calendar& calendar_;
  CohortSettings cohort_;
  SeverityThresholds thresholds_;
  CoverageSettings coverage_;
  std::optional<Date> as_of_;
  bool as_of_given_ = false;

  // DQ601 (doc/checks/DQ601.md).
  [[nodiscard]] std::vector<Violation> cohort_moves(std::vector<SeriesResult>& results);
  // DQ951 (doc/checks/DQ951.md).
  [[nodiscard]] std::vector<Violation> revision_cohorts(std::vector<SeriesResult>& results) const;
  // DQ952 (doc/checks/DQ952.md).
  [[nodiscard]] std::vector<Violation> period_cohorts(std::vector<SeriesResult>& results) const;
  // DQ306 (doc/checks/DQ306.md).
  [[nodiscard]] std::vector<Violation> load_cohorts(std::vector<SeriesResult>& results) const;
  // DQ303's latent load failure per group and session, and the DQ301 reports it
  // raises (DE-21). Sessions in `skip` are the dense test's cohorts already.
  [[nodiscard]] std::vector<Violation> group_failures(std::vector<SeriesResult>& results,
                                                      const std::vector<Date>& skip) const;
  // Its parts: the failures per group; the DQ301 reports of one series they raise;
  // and a failure's DQ303.
  using FailureIndex = std::map<std::pair<std::size_t, std::int32_t>, std::size_t>;
  [[nodiscard]] FailureModel failure_model() const;
  void span_candidates(std::size_t g, std::size_t i, const SessionTally& tally,
                       const std::vector<Date>& skip, std::vector<GroupFailure>& out) const;
  [[nodiscard]] std::vector<GroupFailure> find_failures(const std::vector<Date>& skip) const;
  void raise_member(std::size_t s, const FailureIndex& on, std::vector<GroupFailure>& failures,
                    std::vector<SeriesResult>& results) const;
  void raise_report(std::size_t s, const RunNote& run, std::int32_t day, double own, double p,
                    const GroupFailure& failure, std::vector<SeriesResult>& results) const;
  [[nodiscard]] Violation failure_violation(const GroupFailure& failure,
                                            const std::vector<SeriesResult>& results) const;
  void sibling_evidence(std::size_t i, const std::vector<std::size_t>& members,
                        std::vector<SeriesResult>& results) const;
  [[nodiscard]] Violation cohort_violation(Date date, const std::string& ratio,
                                           const std::vector<std::size_t>& members) const;
  // The moves within the band of `ratio` that chance puts on `date`: the mean count
  // on the input's nearby dates, or the count beside the band that day, the larger.
  [[nodiscard]] double base_rate(Date date, const std::string& ratio) const;

  GapReport gap_report_ = GapReport::kRun;
  std::vector<CrossSummary> tails_;  // per series, in order (ranges dropped)
  // DE-21: per group, by day from `base`, its members expected (as differences:
  // +1 on a block's first day, -1 after its last) and missing, by bin.
  struct GroupDays {
    std::int32_t base = 0;
    std::vector<SessionTally> days;
    SessionTally& at(std::int32_t day);
  };
  std::vector<std::string> group_names_;
  std::map<std::string, std::size_t> group_index_;
  std::vector<GroupDays> groups_;
  std::vector<std::size_t> series_group_;  // per series in tails_
  // DQ601: every series' moves, with the series' index.
  std::vector<std::pair<std::size_t, PeerMove>> moves_;
  // Per day, as difference arrays: series expected, series missing, and the
  // misses a healthy feed would explain.
  std::vector<std::int32_t> expected_;
  std::vector<std::int32_t> missing_;
  std::vector<double> healthy_misses_;
  // DQ601: per day, the series that moved over one session; per ratio and day, the
  // moves in its band and beside it.
  std::vector<std::int32_t> moved_;
  std::map<std::pair<std::string, std::int32_t>, std::array<std::int32_t, 2>> bands_;
};

}  // namespace dorq
