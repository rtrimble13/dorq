#include "statements/views.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <utility>

namespace dorq {
namespace {

bool same_period(const Series& series, std::size_t a, std::size_t b) {
  const StatementRows& rows = series.statements;
  return series.date[a] == series.date[b] && rows.statement[a] == rows.statement[b] &&
         rows.period_type[a] == rows.period_type[b];
}

bool known_on(const StatementRows& rows, std::size_t i, Date date) {
  const std::optional<Date>& known_to = rows.known_to[i];
  return rows.known_from[i] <= date && (!known_to || date < *known_to);
}

// Each period's rows, first to last, given to `period`. The series is sorted by
// fiscal date, statement, period type and version, so a period's versions are
// together and in order.
template <typename Period>
void each_period(const Series& series, Period period) {
  std::size_t start = 0;
  while (start < series.size()) {
    std::size_t end = start + 1;
    while (end < series.size() && same_period(series, end, start)) {
      ++end;
    }
    period(start, end);
    start = end;
  }
}

}  // namespace

StatementViews build_statement_views(const Series& series, std::optional<Date> as_of) {
  StatementViews views;
  const StatementRows& rows = series.statements;
  each_period(series, [&](std::size_t start, std::size_t end) {
    views.first_reported.push_back(start);
    for (std::size_t i = end; i > start; --i) {
      if (as_of ? known_on(rows, i - 1, *as_of) : !rows.known_to[i - 1].has_value()) {
        views.in_force.push_back(i - 1);
        break;
      }
    }
  });
  return views;
}

std::vector<std::size_t> known_at(const Series& series, Date date) {
  std::vector<std::size_t> view;
  each_period(series, [&](std::size_t start, std::size_t end) {
    if (const std::optional<std::size_t> r = version_on(series.statements, {start, end}, date)) {
      view.push_back(*r);
    }
  });
  return view;
}

std::optional<std::size_t> version_on(const StatementRows& rows,
                                      std::pair<std::size_t, std::size_t> versions, Date date) {
  for (std::size_t i = versions.second; i > versions.first; --i) {
    if (known_on(rows, i - 1, date)) {
      return i - 1;
    }
  }
  return std::nullopt;
}

Date last_in_force(const StatementRows& rows, std::size_t row, std::optional<Date> next) {
  const std::optional<Date> end = rows.known_to[row] ? rows.known_to[row] : next;
  const Date from = rows.known_from[row];
  return end ? std::max(from, Date::from_days(end->days() - 1)) : from;
}

std::pair<std::size_t, std::size_t> versions_of(const Series& series, std::size_t row) {
  std::size_t first = row;
  while (first > 0 && same_period(series, first - 1, row)) {
    --first;
  }
  std::size_t last = row + 1;
  while (last < series.size() && same_period(series, last, row)) {
    ++last;
  }
  return {first, last};
}

}  // namespace dorq
