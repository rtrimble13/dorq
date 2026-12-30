#pragma once

#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

#include "dorq/date.hpp"
#include "dorq/series.hpp"

namespace dorq {

// The rows of a statements series that the checks read (ADR 0005), as indexes
// into its rows, in their order: by fiscal date, then statement and period type.
// Every version is every row. A period is a statement, a period type and a fiscal
// date.
struct StatementViews {
  // Each period's version in force at the as-of date: known_from on or before it,
  // and known_to after it (or none). With no as-of date, each period's open
  // version (no known_to): on an input of every current version, the view at its
  // latest knowledge date. Where more than one qualifies (versions that do not
  // chain, which DQ901 reports), the highest version. A period with none is not
  // in the view.
  std::vector<std::size_t> in_force;
  // Each period's earliest version, normally version 1: what a reader saw before
  // any restatement.
  std::vector<std::size_t> first_reported;
};

[[nodiscard]] StatementViews build_statement_views(const Series& series, std::optional<Date> as_of);

// Each period's version as known at a date (DE-31): what a reader saw that day,
// one vintage of the series. Indexes into its rows, in their order; a period first
// known later, or with no version in force that day, is not in it.
[[nodiscard]] std::vector<std::size_t> known_at(const Series& series, Date date);

// A period's version as known at a date, of its versions [first, last): the highest
// in force that day, or none.
[[nodiscard]] std::optional<std::size_t> version_on(const StatementRows& rows,
                                                    std::pair<std::size_t, std::size_t> versions,
                                                    Date date);

// The last day a version was in force: the day before its known_to, or, with none,
// before `next`, the day the version after it became known. Never before its own
// known_from. The view that day is the last one the version belongs to.
[[nodiscard]] Date last_in_force(const StatementRows& rows, std::size_t row,
                                 std::optional<Date> next);

// The versions of a row's period: indexes [first, last), in order of version.
[[nodiscard]] std::pair<std::size_t, std::size_t> versions_of(const Series& series,
                                                              std::size_t row);

}  // namespace dorq
