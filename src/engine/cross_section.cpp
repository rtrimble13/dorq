#include "engine/cross_section.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "checks/check.hpp"
#include "checks/coverage.hpp"
#include "checks/coverage_model.hpp"
#include "checks/price.hpp"
#include "checks/statements.hpp"
#include "core/text.hpp"
#include "dorq/number.hpp"
#include "engine/engine.hpp"
#include "stats/robust.hpp"
#include "stats/special.hpp"

namespace dorq {
namespace {

const Date kFirstDay = Date::from_ymd(1800, 1, 1);
const Date kLastDay = Date::from_ymd(2200, 12, 31);
// Days from 1800-01-01 to 2200-12-31, the range dorq's dates live in.
std::size_t day_count() noexcept {
  return static_cast<std::size_t>(std::int64_t{kLastDay.days()} - kFirstDay.days() + 1);
}

bool covers(const Violation& v, Date date) {
  if (!v.date) {
    return false;
  }
  return *v.date <= date && date <= v.end_date.value_or(*v.date);
}

}  // namespace

CrossSection::CrossSection(const Calendar& calendar, CohortSettings cohort,
                           const SeverityThresholds& thresholds, const CoverageSettings& coverage,
                           std::optional<Date> as_of, GapReport gap_report)
    : calendar_(calendar),
      cohort_(std::move(cohort)),
      thresholds_(thresholds),
      coverage_(coverage),
      as_of_given_(as_of.has_value()),
      gap_report_(gap_report),
      expected_(day_count() + 1, 0),
      missing_(day_count() + 1, 0),
      healthy_misses_(day_count() + 1, 0.0),
      moved_(day_count() + 1, 0) {
  if (as_of) {
    as_of_ = calendar.session_on_or_before(*as_of);
  }
}

std::size_t CrossSection::slot(Date date) noexcept {
  return static_cast<std::size_t>(std::clamp(date, kFirstDay, kLastDay).days() - kFirstDay.days());
}

void CrossSection::add(CrossSummary summary) {
  for (PeerMove& move : summary.moves) {
    moves_.emplace_back(tails_.size(), std::move(move));
  }
  summary.moves.clear();
  for (const Date date : summary.moved) {
    moved_[slot(date)] += 1;
  }
  for (BandMove& move : summary.band_moves) {
    const auto day = static_cast<std::int32_t>(slot(move.date));
    bands_[{std::move(move.ratio), day}].at(move.in_band ? 0 : 1) += 1;
  }
  summary.moved.clear();
  summary.band_moves.clear();
  // DE-21: the series' blocks and misses, tallied in its group by session.
  std::size_t group = 0;
  if (summary.daily && summary.cohort) {
    const auto [it, added] = group_index_.try_emplace(summary.load_group, groups_.size());
    if (added) {
      group_names_.push_back(summary.load_group);
      groups_.emplace_back();
    }
    group = it->second;
    GroupDays& days = groups_[group];
    for (const auto& [first, last, density] : summary.blocks) {
      const std::size_t bin = miss_bin(1.0 - density);
      days.at(first.days()).expected.at(bin) += 1;
      days.at(last.days() + 1).expected.at(bin) -= 1;
    }
    // A run of k sessions with no bar has no bar on every span of up to kMaxSpan
    // sessions inside it, tallied from the span's first session.
    const std::vector<MissNote>& misses = summary.misses;
    for (std::size_t a = 0; a < misses.size(); ++a) {
      SessionTally& tally = days.at(misses[a].date.days());
      for (std::size_t span = 1; span <= kMaxSpan && a + span <= misses.size() &&
                                 misses[a + span - 1].run == misses[a].run;
           ++span) {
        tally.missing.at(span - 1).at(misses[a].bin) += 1;
      }
    }
  }
  series_group_.push_back(group);
  CrossSummary tail = summary;
  tail.confident_ranges.clear();
  tail.confident_missing.clear();
  tail.blocks.clear();
  if (!tail.missing_run) {
    tail.misses.clear();
  }
  tails_.push_back(std::move(tail));
  if (!summary.daily) {
    return;
  }
  if (!as_of_given_ && (!as_of_ || summary.last > *as_of_)) {
    as_of_ = summary.last;
  }
  if (!summary.cohort) {
    return;
  }
  for (const auto& [first, last, density] : summary.confident_ranges) {
    expected_[slot(first)] += 1;
    expected_[slot(last) + 1] -= 1;
    healthy_misses_[slot(first)] += 1.0 - density;
    healthy_misses_[slot(last) + 1] -= 1.0 - density;
  }
  for (const Date date : summary.confident_missing) {
    missing_[slot(date)] += 1;
  }
}

// DQ601: moves by the same clean ratio on the same date. Within a peer group a
// sibling moving with a series is strong evidence that both split: families of
// funds split together, and an unrelated move matching a sibling's ratio to the
// day is rare. kSiblingBf is that evidence, as a Bayes factor for
// unreported_split; it can turn a DQ209 into a DQ203.
constexpr double kSiblingBf = 100.0;

void CrossSection::sibling_evidence(std::size_t i, const std::vector<std::size_t>& members,
                                    std::vector<SeriesResult>& results) const {
  const auto& [index, move] = moves_[i];
  const auto split = static_cast<std::size_t>(PriceHypothesis::kUnreportedSplit);
  const auto siblings = std::count_if(members.begin(), members.end(), [&](std::size_t j) {
    return j != i && !move.peer_group.empty() && moves_[j].second.peer_group == move.peer_group &&
           moves_[j].first != index;
  });
  if (siblings == 0 || !move.considered.at(split) || index >= results.size()) {
    return;
  }
  std::array<double, kPriceHypotheses> posterior{};
  double total = 0.0;
  for (std::size_t h = 0; h < kPriceHypotheses; ++h) {
    posterior.at(h) = move.posterior.at(h) * (h == split ? kSiblingBf : 1.0);
    total += posterior.at(h);
  }
  double p_error = 0.0;
  std::size_t best = split;
  for (std::size_t h = 0; h < kPriceHypotheses; ++h) {
    posterior.at(h) /= total;
    if (is_error(static_cast<PriceHypothesis>(h))) {
      p_error += posterior.at(h);
      best = posterior.at(h) > posterior.at(best) ? h : best;
    }
  }
  const auto severity = thresholds_.for_probability(p_error);
  if (best != split || !severity) {
    return;
  }
  // The series' own report of this bar gives way to the DQ203.
  std::erase_if(results[index].violations, [&move](const Violation& v) {
    return v.date == move.date && v.check->code.starts_with("DQ20") && v.check->code != "DQ206";
  });
  Violation v = move.split;
  v.p_error = std::min(p_error, 1.0);
  v.severity = move.provisional ? std::min(severity.value(), Severity::kWarn) : severity.value();
  v.message += "; P(error) = " + format_probability(v.p_error);
  if (move.provisional) {
    v.message += ", provisional";
  }
  v.hypotheses.clear();
  for (std::size_t h = 0; h < kPriceHypotheses; ++h) {
    if (move.considered.at(h)) {
      v.hypotheses.push_back({to_string(static_cast<PriceHypothesis>(h)), posterior.at(h)});
    }
  }
  v.evidence.push_back(
      {"peer_group", std::int64_t{siblings}, std::log(kSiblingBf),
       std::to_string(siblings) + " in " + move.peer_group + " move by the same ratio that day"});
  results[index].violations.push_back(std::move(v));
}

double CrossSection::base_rate(Date date, const std::string& ratio) const {
  // The input's own dates either side, up to kNearby each way within kSpan days:
  // the band's mean count on them is what chance puts there on a day like these.
  constexpr int kNearby = 10;
  constexpr int kSpan = 30;
  const auto count = [&](std::size_t day, std::size_t which) {
    const auto it = bands_.find({ratio, static_cast<std::int32_t>(day)});
    return it == bands_.end() ? 0 : it->second.at(which);
  };
  const std::size_t at = slot(date);
  double total = 0.0;
  int days = 0;
  for (const int step : {-1, 1}) {
    int found = 0;
    for (int off = 1; off <= kSpan && found < kNearby; ++off) {
      const std::int64_t day = static_cast<std::int64_t>(at) + std::int64_t{step} * off;
      if (day < 0 || day >= static_cast<std::int64_t>(moved_.size()) ||
          moved_[static_cast<std::size_t>(day)] == 0) {
        continue;
      }
      total += count(static_cast<std::size_t>(day), 0);
      ++found;
    }
    days += found;
  }
  const double nearby = days > 0 ? total / days : 0.0;
  // Beside the band on the day itself: two widths of it each side, so half the
  // count is the rate one band's width gets. A day the whole market moves fills
  // these too.
  const double beside = 0.5 * count(at, 1);
  constexpr double kFloor = 1e-3;  // no day's rate is zero
  return std::max({nearby, beside, kFloor});
}

Violation CrossSection::cohort_violation(Date date, const std::string& ratio,
                                         const std::vector<std::size_t>& members) const {
  constexpr std::size_t kNamesShown = 6;
  const PeerMove& first = moves_[members.front()].second;
  const bool family =
      !first.peer_group.empty() && std::all_of(members.begin(), members.end(), [&](std::size_t j) {
        return moves_[j].second.peer_group == first.peer_group;
      });
  std::string names;
  std::string ids;  // every member, for a reader matching the row to its series
  std::vector<double> factors;
  for (std::size_t m = 0; m < members.size(); ++m) {
    factors.push_back(moves_[members[m]].second.factor);
    if (m < kNamesShown) {
      names += (m == 0 ? "" : ", ") + moves_[members[m]].second.series;
    }
    ids += (m == 0 ? "" : ",") + moves_[members[m]].second.id;
  }
  if (members.size() > kNamesShown) {
    names += " and " + std::to_string(members.size() - kNamesShown) + " more";
  }
  const double factor = stats::median(std::move(factors));
  Violation v;
  v.check = &find_check("DQ601")->info();
  v.severity = Severity::kWarn;
  v.classification = family ? Classification::kContextGap : Classification::kDataError;
  v.date = date;
  v.message = std::to_string(members.size()) + " series move ×" +
              format_number(std::round(factor * 1e4) / 1e4) + " (≈ a " + ratio + " split) on " +
              date.to_string() + ": " + names +
              (family ? "; all of peer group " + first.peer_group +
                            ": a family splitting together, with no split on file"
                      : ": a vendor's mass adjustment, or splits the actions file is missing");
  v.detail = {{"series_moving", static_cast<std::int64_t>(members.size())},
              {"ratio", ratio},
              {"factor", factor},
              {"members", ids}};
  // Two cohorts on one date (a 2:1 and a 3:2) are two conditions.
  v.key = {{"ratio", ratio}};
  if (family) {
    v.detail.push_back({"peer_group", first.peer_group});
  }
  return v;
}

std::vector<Violation> CrossSection::cohort_moves(std::vector<SeriesResult>& results) {
  std::vector<Violation> out;
  std::map<std::pair<Date, std::string>, std::vector<std::size_t>> groups;
  for (std::size_t i = 0; i < moves_.size(); ++i) {
    groups[{moves_[i].second.date, moves_[i].second.ratio}].push_back(i);
  }
  const auto min_series = static_cast<std::size_t>(cohort_.min_series);
  for (const auto& [key, members] : groups) {
    for (const std::size_t i : members) {
      sibling_evidence(i, members, results);
    }
    if (members.size() < min_series) {
      continue;
    }
    const std::string& group = moves_[members.front()].second.peer_group;
    const bool family = !group.empty() && std::all_of(members.begin(), members.end(), [&](auto j) {
      return moves_[j].second.peer_group == group;
    });
    if (family) {
      // A family splitting together, with nothing on file: as before.
      out.push_back(cohort_violation(key.first, key.second, members));
      continue;
    }
    // Unrelated series: each member's move within its tolerance of the ratio, and
    // not a real move by its own evidence; then more of them than chance puts in
    // the ratio's band that day.
    const double ratio = std::log(parse_split_ratio(key.second)->price_factor());
    std::vector<std::size_t> kept;
    std::string dropped;
    for (const std::size_t j : members) {
      const PeerMove& move = moves_[j].second;
      if (std::fabs(std::log(move.factor) - ratio) > move.tolerance) {
        continue;
      }
      if (move.market_like) {
        dropped += (dropped.empty() ? "" : ",") + move.id;
        continue;
      }
      kept.push_back(j);
    }
    if (kept.size() < min_series) {
      continue;
    }
    const double rate = base_rate(key.first, key.second);
    const double p = stats::poisson_upper_tail(static_cast<std::int64_t>(kept.size()), rate);
    if (p > cohort_.move_max_tail) {
      continue;
    }
    Violation v = cohort_violation(key.first, key.second, kept);
    v.message += "; chance puts about " + format_number(std::round(rate * 100.0) / 100.0) +
                 " in that band on a day like it (p = " + significant(p, 2) + ")";
    v.detail.push_back({"base_rate", rate});
    v.detail.push_back({"p_value", p});
    v.detail.push_back({"members_dropped_as_market", dropped});
    out.push_back(std::move(v));
  }
  return out;
}

namespace {

constexpr double kRevisionMaxTail = 1e-4;  // DQ951, as DQ601's
constexpr std::size_t kMembersShown = 6;

// A code that many series carry in rows known the same day.
struct FindingCohort {
  std::string code;
  std::int64_t rows = 0;
  double expected = 0.0;
  double p = 1.0;
  std::vector<std::size_t> members;
};

// One day's DQ951: the series revised beyond the base rate, and the findings.
struct DayCohort {
  std::vector<std::size_t> revised;
  double revision_rate = 0.0;
  double revision_p = 1.0;
  std::vector<FindingCohort> findings;
};

std::string member_names(const std::vector<SeriesResult>& results,
                         const std::vector<std::size_t>& members) {
  std::string names;
  for (std::size_t m = 0; m < members.size() && m < kMembersShown; ++m) {
    names += (m == 0 ? "" : ", ") + results[members[m]].id;
  }
  if (members.size() > kMembersShown) {
    names += " and " + std::to_string(members.size() - kMembersShown) + " more";
  }
  return names;
}

Violation cohort_report(Date day, const DayCohort& cohort,
                        const std::vector<SeriesResult>& results) {
  Violation v;
  v.check = &find_check("DQ951")->info();
  v.date = day;
  std::vector<std::size_t> members = cohort.revised;
  for (const FindingCohort& f : cohort.findings) {
    members.insert(members.end(), f.members.begin(), f.members.end());
  }
  std::sort(members.begin(), members.end());
  members.erase(std::unique(members.begin(), members.end()), members.end());
  std::string ids;
  for (const std::size_t i : members) {
    ids += (ids.empty() ? "" : ",") + results[i].id;
  }
  std::string revised;
  if (!cohort.revised.empty()) {
    revised = std::to_string(cohort.revised.size()) + " series revised on " + day.to_string() +
              ", against about " + format_number(std::round(cohort.revision_rate * 10.0) / 10.0) +
              " on a day with revisions (p = " + significant(cohort.revision_p, 2) + ")";
    v.detail.push_back({"series_revised", static_cast<std::int64_t>(cohort.revised.size())});
    v.detail.push_back({"base_rate", cohort.revision_rate});
    v.detail.push_back({"p_value", cohort.revision_p});
  }
  if (cohort.findings.empty()) {
    v.severity = Severity::kInfo;
    v.classification = Classification::kMarketFact;
    v.p_error = 0.0;
    v.message = revised + ": a vendor batch or a backfill, not " +
                std::to_string(cohort.revised.size()) +
                " separate events: " + member_names(results, cohort.revised);
  } else {
    v.severity = Severity::kWarn;
    v.classification = Classification::kDataError;
    std::string codes;
    std::string found;
    double p = 1.0;
    for (const FindingCohort& f : cohort.findings) {
      codes += (codes.empty() ? "" : ",") + f.code;
      found += (found.empty() ? "" : "; ") + std::to_string(f.members.size()) + " carry " + f.code +
               " (" + std::to_string(f.rows) + " rows, against about " +
               significant(f.expected, 2) + ", p = " + significant(f.p, 2) + ")";
      p = std::min(p, f.p);
    }
    v.p_error = 1.0 - p;
    v.message = std::to_string(members.size()) + " series in rows known on " + day.to_string() +
                ": " + found + (revised.empty() ? "" : "; " + revised) +
                ": a load fault, not separate findings: " + member_names(results, members);
    v.detail.push_back({"codes", codes});
  }
  v.detail.push_back({"members", ids});
  return v;
}

// A member's reports a cohort explains: on rows known that day, of its codes (a
// revision cohort's: DQ932 and DQ903). Each is linked to the cohort; a finding
// cohort's DQ932 and DQ903 reports, one condition reported once, go to info, as a
// DQ303 cohort's members do.
void link_members(Date day, const DayCohort& cohort, std::vector<SeriesResult>& results) {
  const auto link = [&](std::size_t i, const std::string& code, bool downgrade) {
    for (Violation& v : results[i].violations) {
      if (v.check->code != code || v.known != day) {
        continue;
      }
      v.detail.push_back({"cohort_date", day.to_string()});
      if (downgrade && (code == "DQ932" || code == "DQ903")) {
        v.severity = Severity::kInfo;
        v.message += "; part of the DQ951 cohort on " + day.to_string();
      }
    }
  };
  for (const std::size_t i : cohort.revised) {
    link(i, "DQ932", false);
    link(i, "DQ903", false);
  }
  for (const FindingCohort& f : cohort.findings) {
    for (const std::size_t i : f.members) {
      link(i, f.code, true);
    }
  }
}

}  // namespace

// DQ951: revisions by the day their versions became known, tested against the
// count on the input's other days with revisions; and findings by the day their
// rows became known, against the rate per row on the other days, so that a first
// load holding all of history is no cohort of its findings.
std::vector<Violation> CrossSection::revision_cohorts(std::vector<SeriesResult>& results) const {
  std::map<Date, std::vector<std::size_t>> revised;
  std::map<Date, std::int64_t> rows;
  std::map<std::pair<std::string, Date>, FindingCohort> found;
  std::map<std::string, std::int64_t> found_total;
  std::int64_t rows_total = 0;
  std::size_t revisions = 0;
  for (std::size_t i = 0; i < tails_.size() && i < results.size(); ++i) {
    const CrossSummary& t = tails_[i];
    if (!t.revision_cohort) {
      continue;
    }
    for (const Date day : t.revised) {
      revised[day].push_back(i);
      ++revisions;
    }
    for (const auto& [day, n] : t.known_rows) {
      rows[day] += n;
      rows_total += n;
    }
    for (const auto& [day, code, n] : t.found) {
      FindingCohort& f = found[{code, day}];
      f.code = code;
      f.rows += n;
      f.members.push_back(i);
      found_total[code] += n;
    }
  }
  const auto min_series = static_cast<std::size_t>(cohort_.min_series);
  std::map<Date, DayCohort> days;
  for (const auto& [day, members] : revised) {
    if (members.size() < min_series || revised.size() < 2) {
      continue;
    }
    const double rate = std::max(1e-3, static_cast<double>(revisions - members.size()) /
                                           static_cast<double>(revised.size() - 1));
    const double p = stats::poisson_upper_tail(static_cast<std::int64_t>(members.size()), rate);
    if (p <= kRevisionMaxTail) {
      DayCohort& d = days[day];
      d.revised = members;
      d.revision_rate = rate;
      d.revision_p = p;
    }
  }
  for (auto& [key, f] : found) {
    const Date day = key.second;
    const std::int64_t others = rows_total - rows[day];
    if (f.members.size() < min_series || others <= 0) {
      continue;
    }
    // The code's rate per row on the other days, half a finding added so that a
    // clean rest of the input is no certainty.
    const double rate =
        (static_cast<double>(found_total[f.code] - f.rows) + 0.5) / static_cast<double>(others);
    f.expected = rate * static_cast<double>(rows[day]);
    f.p = stats::poisson_upper_tail(f.rows, f.expected);
    if (f.p <= kRevisionMaxTail) {
      days[day].findings.push_back(std::move(f));
    }
  }
  std::vector<Violation> out;
  for (const auto& [day, cohort] : days) {
    out.push_back(cohort_report(day, cohort, results));
    link_members(day, cohort, results);
  }
  return out;
}

namespace {

// A member's DQ941 reports a DQ952 cohort explains, each quarter it finds missing
// being one a cohort misses: one condition reported once, at info, linked to it.
void link_holes(const std::vector<Date>& quarters, SeriesResult& result) {
  for (Violation& v : result.violations) {
    if (v.check->code != "DQ941" || !v.date ||
        std::none_of(v.detail.begin(), v.detail.end(), [](const DetailField& f) {
          const auto* hypothesis = std::get_if<std::string>(&f.value);
          return f.key == "hypothesis" && hypothesis != nullptr &&
                 (*hypothesis == "missing_period" || *hypothesis == "annual_only");
        })) {
      continue;
    }
    if (!v.period || v.period->period_type != PeriodType::kQuarter) {
      continue;  // a year missing is its own
    }
    const Date first = calendar_quarter(*v.date);
    const Date last = calendar_quarter(v.end_date.value_or(*v.date));
    const auto from = std::lower_bound(quarters.begin(), quarters.end(), first);
    const auto to = std::upper_bound(quarters.begin(), quarters.end(), last);
    constexpr double kQuarterDays = 91.3;
    const auto span = std::lround((last.days() - first.days()) / kQuarterDays) + 1;
    if (from == to || to - from < span) {
      continue;
    }
    v.severity = Severity::kInfo;
    v.classification = Classification::kDataError;  // the vendor's hole, whoever files
    v.message += "; part of the DQ952 cohort on " + from->to_string();
    v.detail.push_back({"cohort_date", from->to_string()});
  }
}

}  // namespace

// DQ952 (DE-34): the series missing each calendar quarter, among those that have a
// quarter either side of it, against the rate on the input's other quarters.
std::vector<Violation> CrossSection::period_cohorts(std::vector<SeriesResult>& results) const {
  struct Quarter {
    std::int64_t expected = 0;
    std::vector<std::size_t> missing;
  };
  std::map<Date, Quarter> quarters;
  std::int64_t expected_total = 0;
  std::int64_t missing_total = 0;
  for (std::size_t i = 0; i < tails_.size() && i < results.size(); ++i) {
    const CrossSummary& t = tails_[i];
    for (const Date quarter : t.quarters) {
      ++quarters[quarter].expected;
    }
    for (const Date quarter : t.missing_quarters) {
      Quarter& q = quarters[quarter];
      ++q.expected;
      if (q.missing.empty() || q.missing.back() != i) {
        q.missing.push_back(i);
      }
    }
    expected_total += static_cast<std::int64_t>(t.quarters.size() + t.missing_quarters.size());
    missing_total += static_cast<std::int64_t>(t.missing_quarters.size());
  }
  std::vector<Violation> out;
  std::vector<Date> dates;
  for (const auto& [date, q] : quarters) {
    const auto k = static_cast<std::int64_t>(q.missing.size());
    const std::int64_t others = expected_total - q.expected;
    if (k < cohort_.min_series || others <= 0) {
      continue;
    }
    // Half a hole added, so that a clean rest of the input is no certainty.
    const double rate =
        (static_cast<double>(missing_total - k) + 0.5) / static_cast<double>(others);
    const double expected = rate * static_cast<double>(q.expected);
    const double tail = stats::poisson_upper_tail(k, expected);
    if (tail > kRevisionMaxTail) {
      continue;
    }
    dates.push_back(date);
    std::string ids;
    for (const std::size_t i : q.missing) {
      ids += (ids.empty() ? "" : ",") + results[i].id;
    }
    Violation v;
    v.check = &find_check("DQ952")->info();
    v.severity = Severity::kWarn;
    v.classification = Classification::kDataError;
    v.date = date;
    v.p_error = 1.0 - tail;
    v.message = with_commas(k) + " of " + with_commas(q.expected) +
                " series have no quarter ending about " + date.to_string() +
                ", between quarters they have, against about " + significant(expected, 2) +
                " (p = " + significant(tail, 2) + "): a hole in the vendor's data, not " +
                with_commas(k) + " separate gaps: " + member_names(results, q.missing);
    v.detail = {{"series_missing", k},
                {"series_expected", q.expected},
                {"expected_missing", expected},
                {"p_value", tail},
                {"members", ids}};
    out.push_back(std::move(v));
  }
  if (!dates.empty()) {
    for (std::size_t i = 0; i < tails_.size() && i < results.size(); ++i) {
      if (!tails_[i].missing_quarters.empty()) {
        link_holes(dates, results[i]);
      }
    }
  }
  return out;
}

// DQ306 (DE-22): bars by the day they were loaded, each pattern (a code at warn and
// above, or "carry") against its rate per bar on the input's other load days, as
// DQ951 judges a statements day's findings. A first load holding all of history
// carries most of the bars, so it is no cohort of its own patterns.
std::vector<Violation> CrossSection::load_cohorts(std::vector<SeriesResult>& results) const {
  std::map<Date, std::int64_t> rows;
  std::map<std::pair<std::string, Date>, FindingCohort> found;
  std::map<std::string, std::int64_t> found_total;
  std::int64_t rows_total = 0;
  for (std::size_t i = 0; i < tails_.size() && i < results.size(); ++i) {
    const CrossSummary& t = tails_[i];
    if (!t.load_cohort) {
      continue;
    }
    for (const auto& [day, n] : t.known_rows) {
      rows[day] += n;
      rows_total += n;
    }
    for (const auto& [day, code, n] : t.found) {
      FindingCohort& f = found[{code, day}];
      f.code = code;
      f.rows += n;
      f.members.push_back(i);
      found_total[code] += n;
    }
  }
  const auto min_series = static_cast<std::size_t>(cohort_.min_series);
  std::map<Date, std::vector<FindingCohort>> days;
  for (auto& [key, f] : found) {
    const Date day = key.second;
    const std::int64_t others = rows_total - rows[day];
    if (f.members.size() < min_series || others <= 0) {
      continue;
    }
    const double rate =
        (static_cast<double>(found_total[f.code] - f.rows) + 0.5) / static_cast<double>(others);
    f.expected = rate * static_cast<double>(rows[day]);
    f.p = stats::poisson_upper_tail(f.rows, f.expected);
    if (f.p <= kRevisionMaxTail) {
      days[day].push_back(std::move(f));
    }
  }
  std::vector<Violation> out;
  for (const auto& [day, findings] : days) {
    Violation v;
    v.check = &find_check("DQ306")->info();
    v.date = day;
    v.severity = Severity::kWarn;
    v.classification = Classification::kDataError;
    std::vector<std::size_t> members;
    std::string codes;
    std::string what;
    double p = 1.0;
    for (const FindingCohort& f : findings) {
      members.insert(members.end(), f.members.begin(), f.members.end());
      codes += (codes.empty() ? "" : ",") + f.code;
      const std::string pattern = f.code == "carry"
                                      ? "carry the close before with no volume, on series that "
                                        "trade most sessions"
                                      : "carry " + f.code;
      what += (what.empty() ? "" : "; ") + std::to_string(f.members.size()) + " " + pattern + " (" +
              std::to_string(f.rows) + " bars, against about " + significant(f.expected, 2) +
              ", p = " + significant(f.p, 2) + ")";
      p = std::min(p, f.p);
    }
    std::sort(members.begin(), members.end());
    members.erase(std::unique(members.begin(), members.end()), members.end());
    std::string ids;
    for (const std::size_t i : members) {
      ids += (ids.empty() ? "" : ",") + results[i].id;
    }
    v.p_error = 1.0 - p;
    v.message = std::to_string(members.size()) + " series in bars loaded on " + day.to_string() +
                ": " + what +
                ": a load fault, not separate findings: " + member_names(results, members);
    v.detail.push_back({"codes", codes});
    v.detail.push_back({"members", ids});
    out.push_back(std::move(v));
    // Each member's reports on bars loaded that day, of the cohort's codes, name it.
    for (const FindingCohort& f : findings) {
      for (const std::size_t i : f.members) {
        for (Violation& m : results[i].violations) {
          if (m.known == day &&
              (m.check->code == f.code || (f.code == "carry" && m.check->code == "DQ502"))) {
            m.detail.push_back({"cohort_date", day.to_string()});
            m.message += "; part of the DQ306 cohort loaded on " + day.to_string();
          }
        }
      }
    }
  }
  return out;
}

SessionTally& CrossSection::GroupDays::at(std::int32_t day) {
  if (days.empty()) {
    base = day;
  }
  if (day < base) {
    days.insert(days.begin(), static_cast<std::size_t>(base - day), SessionTally{});
    base = day;
  }
  const auto index = static_cast<std::size_t>(day - base);
  if (index >= days.size()) {
    days.resize(index + 1);
  }
  return days[index];
}

namespace {

// The P(hit) above which a series is named a failed load's member.
constexpr double kMemberHit = 0.5;

// The most probable failures first (the longer on a tie), then those clear of
// every one kept; in date order.
std::vector<CrossSection::GroupFailure> keep_clear(
    std::vector<CrossSection::GroupFailure> candidates) {
  using Failure = CrossSection::GroupFailure;
  std::stable_sort(candidates.begin(), candidates.end(), [](const Failure& a, const Failure& b) {
    if (a.judgement.posterior != b.judgement.posterior) {
      return a.judgement.posterior > b.judgement.posterior;
    }
    return a.span > b.span;
  });
  std::vector<Failure> kept;
  for (Failure& c : candidates) {
    const bool clear = std::none_of(kept.begin(), kept.end(), [&c](const Failure& k) {
      return c.first <= k.last && k.first <= c.last;
    });
    if (clear) {
      kept.push_back(std::move(c));
    }
  }
  std::sort(kept.begin(), kept.end(),
            [](const Failure& a, const Failure& b) { return a.first < b.first; });
  return kept;
}

// What healthy feeds leave missing over a span at a thin day's intensity, one sd
// below the usual: a candidate span must beat it.
double thin_day_misses(const SessionTally& tally, std::size_t span, double exposure,
                       const FailureModel& model) {
  const double power =
      std::exp(-model.thin_day_sd / std::sqrt(static_cast<double>(span))) * exposure;
  double thin_day = 0.0;
  for (std::size_t b = 0; b < kMissBins; ++b) {
    thin_day += tally.expected.at(b) * (std::pow(bin_q(b), power) + model.own_outage);
  }
  return thin_day;
}

}  // namespace

FailureModel CrossSection::failure_model() const {
  return {.prior = cohort_.failure_prior,
          .thin_day_sd = cohort_.thin_day_sd,
          .own_outage = coverage_.outage_start / (coverage_.outage_start + coverage_.outage_end)};
}

// Every span of 1 to kMaxSpan sessions from the session `i` days after the
// group's base whose members with no bar on all of it beat what a thin day's
// healthy feeds leave, judged; those at info or above.
void CrossSection::span_candidates(std::size_t g, std::size_t i, const SessionTally& tally,
                                   const std::vector<Date>& skip,
                                   std::vector<GroupFailure>& out) const {
  const FailureModel model = failure_model();
  const Date first = Date::from_days(groups_[g].base + static_cast<std::int32_t>(i));
  Date last = first;
  double exposure = 0.0;
  for (std::size_t span = 1; span <= kMaxSpan; ++span) {
    if (span > 1) {
      const auto next = calendar_.next_session(last);
      if (!next) {
        return;
      }
      last = *next;
    }
    exposure += calendar_.is_half_day(last) ? 0.5 : 1.0;
    std::int32_t missing = 0;
    for (std::size_t b = 0; b < kMissBins; ++b) {
      missing += tally.missing.at(span - 1).at(b);
    }
    if (missing < cohort_.min_series) {
      return;  // a longer span has no more
    }
    if (stats::poisson_upper_tail(missing, thin_day_misses(tally, span, exposure, model)) > 0.05) {
      continue;
    }
    const FailureJudgement judgement = judge_failure(tally, span, exposure, model);
    if (!thresholds_.for_probability(judgement.posterior)) {
      continue;
    }
    // A span the dense test reported already: that cohort's members are its own,
    // and DQ303 reports it once.
    const bool reported =
        std::any_of(skip.begin(), skip.end(), [&](Date d) { return first <= d && d <= last; });
    out.push_back({.group = g,
                   .first = first,
                   .last = last,
                   .span = span,
                   .judgement = judgement,
                   .members = {},
                   .reported = reported});
  }
}

std::vector<CrossSection::GroupFailure> CrossSection::find_failures(
    const std::vector<Date>& skip) const {
  std::vector<GroupFailure> failures;
  for (std::size_t g = 0; g < groups_.size(); ++g) {
    const GroupDays& group = groups_[g];
    std::vector<GroupFailure> candidates;
    SessionTally running;  // the expected members, summed from the differences
    for (std::size_t i = 0; i < group.days.size(); ++i) {
      SessionTally tally = group.days[i];
      for (std::size_t b = 0; b < kMissBins; ++b) {
        running.expected.at(b) += tally.expected.at(b);
        tally.expected.at(b) = running.expected.at(b);
      }
      if (calendar_.is_session(Date::from_days(group.base + static_cast<std::int32_t>(i)))) {
        span_candidates(g, i, tally, skip, candidates);
      }
    }
    std::vector<GroupFailure> kept = keep_clear(std::move(candidates));
    failures.insert(failures.end(), std::make_move_iterator(kept.begin()),
                    std::make_move_iterator(kept.end()));
  }
  return failures;
}

// One series' runs: a run with no bar over all of a failure's sessions was
// probably hit by it, as well as by any outage of its own. Both ways: a report
// inside the failure's sessions is its member's, at info (DQ303 reports it once),
// however dense or thin the series; a longer run is the series' own outage, made
// more probable by the failure.
void CrossSection::raise_member(std::size_t s, const FailureIndex& on,
                                std::vector<GroupFailure>& failures,
                                std::vector<SeriesResult>& results) const {
  const CrossSummary& t = tails_[s];
  struct Raised {
    double own = 0.0;
    double p = 0.0;
    std::optional<std::size_t> failure;
  };
  // Per run, or per session as [coverage] report says: the highest P and the
  // failure that raised it.
  std::map<std::pair<std::uint32_t, std::int32_t>, Raised> raised;
  std::vector<std::size_t> named;  // the failures this series is a member of
  for (const MissNote& miss : t.misses) {
    double hit = 0.0;
    std::optional<std::size_t> by;
    const auto it = on.find({series_group_[s], miss.date.days()});
    // A failure the dense test reported: its members are that cohort's.
    if (it != on.end() && !failures[it->second].reported) {
      GroupFailure& failure = failures[it->second];
      const RunNote* run = t.missing_run ? &t.runs[miss.run] : nullptr;
      // Without its runs (DQ301 off), the miss on the failure's first session
      // stands for the run.
      const bool all = run != nullptr ? run->first <= failure.first && failure.last <= run->last
                                      : miss.date == failure.first;
      if (all) {
        hit = failure.judgement.posterior * failure.judgement.hit.at(miss.bin);
        by = it->second;
        if (failure.judgement.hit.at(miss.bin) >= kMemberHit &&
            std::find(named.begin(), named.end(), it->second) == named.end()) {
          named.push_back(it->second);
          failure.members.push_back(s);
        }
      }
    }
    const auto own = static_cast<double>(miss.own_p);
    const double p = 1.0 - (1.0 - own) * (1.0 - hit);
    const std::int32_t at = gap_report_ == GapReport::kRun ? -1 : miss.date.days();
    Raised& r = raised[{miss.run, at}];
    r.own = std::max(r.own, own);
    if (p > r.p) {
      r.p = p;
      r.failure = by ? by : r.failure;
    }
  }
  if (!t.missing_run) {
    return;
  }
  for (const auto& [key, r] : raised) {
    if (r.failure) {
      raise_report(s, t.runs[key.first], key.second, r.own, r.p, failures[*r.failure], results);
    }
  }
}

// A member's DQ301 report (a run, or with `day` >= 0 one session of it) with the
// failure in its posterior: `p` against `own` alone.
void CrossSection::raise_report(std::size_t s, const RunNote& run, std::int32_t day, double own,
                                double p, const GroupFailure& failure,
                                std::vector<SeriesResult>& results) const {
  const bool whole = day < 0;
  const Date first = whole ? run.first : Date::from_days(day);
  const Date last = whole ? run.last : first;
  const bool member = failure.first <= first && last <= failure.last;
  auto severity = thresholds_.for_probability(p);
  if (!severity || (!member && thresholds_.for_probability(own) == severity)) {
    return;
  }
  if (member) {
    severity = Severity::kInfo;
  }
  // DQ301's own report of it, if it made one, gives way to the raised one.
  std::erase_if(results[s].violations,
                [&](const Violation& v) { return v.check->code == "DQ301" && v.date == first; });
  Violation v =
      missing_run_violation(*severity,
                            {.first = first,
                             .last = last,
                             .sessions = whole ? run.sessions : 1,
                             .run_first = run.first,
                             .run_last = run.last,
                             .observed_density = static_cast<double>(run.observed_density),
                             .density = static_cast<double>(run.density),
                             .density_from_volume = run.density_from_volume,
                             .median_volume = static_cast<double>(run.median_volume)},
                            p);
  const std::string& name = group_names_[failure.group];
  std::string load = "the failed load of ";
  load += name.empty() ? std::string{"the input"} : name;
  load += " on " + failure.first.to_string();
  if (failure.last != failure.first) {
    load += ".." + failure.last.to_string();
  }
  if (member) {
    v.message += "; part of the DQ303 cohort on " + failure.first.to_string() + " (" + load + ")";
  } else {
    v.message += "; with " + load + " (DQ303)";
  }
  v.message += ", against " + format_probability(own) + " alone";
  v.detail.push_back({"p_own", own});
  v.detail.push_back({"cohort_date", failure.first.to_string()});
  if (!name.empty()) {
    v.detail.push_back({"cohort_group", name});
  }
  results[s].violations.push_back(std::move(v));
}

Violation CrossSection::failure_violation(const GroupFailure& failure,
                                          const std::vector<SeriesResult>& results) const {
  const FailureJudgement& j = failure.judgement;
  const std::string& name = group_names_[failure.group];
  Violation v;
  v.check = &find_check("DQ303")->info();
  // A candidate is at info or above (span_candidates).
  v.severity = thresholds_.for_probability(j.posterior).value_or(Severity::kInfo);
  v.date = failure.first;
  if (failure.last != failure.first) {
    v.end_date = failure.last;
  }
  v.p_error = j.posterior;
  v.message = with_commas(j.missing) + " of " + with_commas(j.expected) + " series";
  if (!name.empty()) {
    v.message += " in " + name;
  }
  v.message += " have no bar on ";
  v.message +=
      failure.span == 1 ? std::string{"this session"} : std::to_string(failure.span) + " sessions";
  v.message += ", where healthy feeds would leave ";
  v.message += j.expected_misses < 0.05
                   ? std::string{"under 0.1"}
                   : "about " + format_number(std::round(j.expected_misses * 10.0) / 10.0);
  v.message += ", thin ones included; P(failed load) = " + format_probability(j.posterior) +
               ": one failed load, not " + with_commas(j.missing) + " separate gaps";
  if (!failure.members.empty()) {
    v.message += ": " + member_names(results, failure.members);
  }
  std::string ids;
  for (std::size_t m = 0; m < failure.members.size(); ++m) {
    ids += (m == 0 ? "" : ",") + results[failure.members[m]].id;
  }
  v.detail = {{"series_missing", std::int64_t{j.missing}},
              {"series_expected", std::int64_t{j.expected}},
              {"expected_missing", j.expected_misses},
              {"sessions", static_cast<std::int64_t>(failure.span)},
              {"p_failed_load", j.posterior},
              {"share_hit", j.hit_share},
              {"members", ids},
              {"calendar", calendar_.description()}};
  if (!name.empty()) {
    v.detail.push_back({"group", name});
    v.key = {{"group", name}};
  }
  return v;
}

std::vector<Violation> CrossSection::group_failures(std::vector<SeriesResult>& results,
                                                    const std::vector<Date>& skip) const {
  std::vector<GroupFailure> failures = find_failures(skip);
  if (failures.empty()) {
    return {};
  }
  // The failure each group's sessions belong to.
  FailureIndex on;
  for (std::size_t f = 0; f < failures.size(); ++f) {
    for (Date d = failures[f].first; d <= failures[f].last; d = Date::from_days(d.days() + 1)) {
      on[{failures[f].group, d.days()}] = f;
    }
  }
  for (std::size_t s = 0; s < tails_.size() && s < results.size(); ++s) {
    if (tails_[s].daily && tails_[s].cohort) {
      raise_member(s, on, failures, results);
    }
  }
  std::vector<Violation> out;
  for (const GroupFailure& failure : failures) {
    if (!failure.reported) {
      out.push_back(failure_violation(failure, results));
    }
  }
  return out;
}

std::vector<Violation> CrossSection::finalize(std::vector<SeriesResult>& results) {
  std::vector<Violation> cohort_violations = cohort_moves(results);
  std::vector<Violation> revisions = revision_cohorts(results);
  std::vector<Violation> holes = period_cohorts(results);
  revisions.insert(revisions.end(), std::make_move_iterator(holes.begin()),
                   std::make_move_iterator(holes.end()));
  std::vector<Violation> loads = load_cohorts(results);
  revisions.insert(revisions.end(), std::make_move_iterator(loads.begin()),
                   std::make_move_iterator(loads.end()));
  cohort_violations.insert(cohort_violations.end(), std::make_move_iterator(revisions.begin()),
                           std::make_move_iterator(revisions.end()));
  // A series that stops before the as-of date was expected on the session after
  // its last bar. Counting that session lets a load that failed for many series on
  // the latest night show up as a cohort, like any other.
  std::vector<std::optional<Date>> stopped(tails_.size());
  for (std::size_t i = 0; i < tails_.size(); ++i) {
    const CrossSummary& t = tails_[i];
    if (!t.daily || !as_of_) {
      continue;
    }
    const auto next = calendar_.next_session(t.last);
    if (!next || *next > *as_of_ ||
        calendar_.sessions_between(*next, *as_of_) <= t.coverage.publication_lag) {
      continue;
    }
    stopped[i] = next;
    if (t.cohort && t.tail_density > cohort_.confident_density) {
      expected_[slot(*next)] += 1;
      expected_[slot(*next) + 1] -= 1;
      healthy_misses_[slot(*next)] += 1.0 - t.tail_density;
      healthy_misses_[slot(*next) + 1] -= 1.0 - t.tail_density;
      missing_[slot(*next)] += 1;
    }
  }

  // Cohort dates: more missing series than healthy feeds and independent outages
  // explain.
  const double stationary_outage =
      coverage_.outage_start / (coverage_.outage_start + coverage_.outage_end);
  std::vector<Date> cohort_dates;
  std::int32_t expected = 0;
  double healthy = 0.0;
  for (std::size_t d = 0; d < day_count(); ++d) {
    expected += expected_[d];
    healthy += healthy_misses_[d];
    const std::int32_t k = missing_[d];
    if (k < cohort_.min_series) {
      continue;
    }
    double lambda = std::max(0.0, healthy) + expected * stationary_outage;
    const Date day = Date::from_days(kFirstDay.days() + static_cast<std::int32_t>(d));
    if (calendar_.is_half_day(day)) {
      // A half day's healthy misses: q^0.5 each, at most sqrt(n * sum q) in all.
      lambda = std::max(
          lambda, std::sqrt(std::max(0.0, healthy) * expected) + expected * stationary_outage);
    }
    const double tail = stats::poisson_upper_tail(k, lambda);
    if (tail > cohort_.max_tail) {
      continue;
    }
    const Date date = Date::from_days(kFirstDay.days() + static_cast<std::int32_t>(d));
    cohort_dates.push_back(date);
    const CheckInfo& info = find_check("DQ303")->info();
    Violation v;
    v.check = &info;
    v.severity = Severity::kError;
    v.date = date;
    v.p_error = 1.0 - tail;
    const double share = expected > 0 ? static_cast<double>(k) / expected : 1.0;
    v.message = with_commas(k) + " of " + with_commas(expected) +
                " series that have a bar on nearly every session have none on this one, where "
                "healthy feeds would explain about " +
                format_number(std::round(lambda * 10.0) / 10.0) + "; ";
    v.message += share >= 0.9
                     ? "nearly every series is missing: the calendar may be wrong for this "
                       "date (an unlisted closure?), or the whole load failed"
                     : "a failed load, not " + with_commas(k) + " separate gaps";
    v.detail = {{"series_missing", std::int64_t{k}},
                {"series_expected", std::int64_t{expected}},
                {"expected_missing", lambda},
                {"tail_probability", tail},
                {"calendar", calendar_.description()}};
    cohort_violations.push_back(std::move(v));
  }
  std::vector<Violation> groups = group_failures(results, cohort_dates);
  cohort_violations.insert(cohort_violations.end(), std::make_move_iterator(groups.begin()),
                           std::make_move_iterator(groups.end()));
  const auto in_cohort = [&cohort_dates](Date date) {
    return std::binary_search(cohort_dates.begin(), cohort_dates.end(), date);
  };
  const auto cohort_note = [](Violation& v, Date date) {
    v.severity = Severity::kInfo;
    v.message += "; part of the DQ303 cohort on " + date.to_string();
    v.detail.push_back({"cohort_date", date.to_string()});
  };

  for (std::size_t i = 0; i < results.size() && i < tails_.size(); ++i) {
    SeriesResult& result = results[i];
    const CrossSummary& t = tails_[i];
    // DQ301 runs a cohort explains: every session missing is a cohort date. A long
    // run that merely contains one is still its own outage.
    if (!cohort_dates.empty()) {
      for (Violation& v : result.violations) {
        // Not a report the latent failure raised (DE-21): a thin member the dense
        // test did not count.
        if (v.check->code != "DQ301" || !v.date ||
            std::any_of(v.detail.begin(), v.detail.end(),
                        [](const DetailField& f) { return f.key == "p_own"; })) {
          continue;
        }
        const auto covered = std::count_if(cohort_dates.begin(), cohort_dates.end(),
                                           [&v](Date date) { return covers(v, date); });
        const int sessions = calendar_.sessions_between(*v.date, v.end_date.value_or(*v.date));
        if (covered > 0 && covered >= sessions) {
          const auto it = std::find_if(cohort_dates.begin(), cohort_dates.end(),
                                       [&v](Date date) { return covers(v, date); });
          cohort_note(v, *it);
        }
      }
    }
    // DQ304.
    if (!t.stale || !stopped[i]) {
      continue;
    }
    const Date first_missing = *stopped[i];
    const int k = calendar_.sessions_between(first_missing, *as_of_) - t.coverage.publication_lag;
    const double p = tail_outage_probability(k, t.tail_density, t.coverage);
    const auto severity = thresholds_.for_probability(p);
    if (!severity) {
      continue;
    }
    const CheckInfo& info = find_check("DQ304")->info();
    Violation v;
    v.check = &info;
    v.severity = *severity;
    v.date = first_missing;
    v.end_date = *as_of_;
    v.p_error = p;
    v.message =
        "no bar since " + t.last.to_string() + ": " + std::to_string(k) + " session" +
        (k == 1 ? "" : "s") + " missing as of " + as_of_->to_string() +
        (t.coverage.publication_lag > 0
             ? " (allowing " + std::to_string(t.coverage.publication_lag) + " for publication lag)"
             : std::string{}) +
        ", for a series with a bar on " + percent(t.tail_density) +
        " of recent sessions; P(feed outage) = " + format_probability(p);
    // The date is the first missing session, whatever the as-of date: the key a
    // caller deduplicates by stays the same while the feed stays stopped.
    v.detail = {{"last_date", t.last.to_string()},
                {"as_of", as_of_->to_string()},
                {"sessions_missing", std::int64_t{k}},
                {"recent_density", t.tail_density},
                {"p_outage", p},
                {"first_missing", first_missing.to_string()},
                {"active_through", as_of_->to_string()}};
    if (in_cohort(first_missing)) {
      cohort_note(v, first_missing);
    }
    result.violations.push_back(std::move(v));
  }
  return cohort_violations;
}

}  // namespace dorq
