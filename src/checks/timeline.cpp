// DQ931 filing-date-implausible and DQ932 restatement-implausible: the knowledge
// timeline and revisions (fundamentals plan §4.4; doc/checks/DQ931.md, DQ932.md).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <numbers>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "checks/statement_rows.hpp"
#include "checks/statements.hpp"
#include "dorq/series.hpp"
#include "dorq/statement.hpp"
#include "statements/views.hpp"

namespace dorq {
namespace {

constexpr double kNegInf = -std::numeric_limits<double>::infinity();

double normal_log_pdf(double x, double mean, double sd) {
  const double z = (x - mean) / sd;
  return -0.5 * z * z - std::log(sd) - 0.5 * std::log(2.0 * std::numbers::pi);
}

double log_add(double a, double b) {
  if (a == kNegInf) {
    return b;
  }
  if (b == kNegInf) {
    return a;
  }
  const double m = std::max(a, b);
  return m + std::log(std::exp(a - m) + std::exp(b - m));
}

template <std::size_t N>
std::array<double, N> softmax(const std::array<double, N>& log) {
  std::array<double, N> p{};
  const double top = *std::max_element(log.begin(), log.end());
  double sum = 0.0;
  for (std::size_t h = 0; h < N; ++h) {
    p.at(h) = std::exp(log.at(h) - top);
    sum += p.at(h);
  }
  for (double& v : p) {
    v /= sum;
  }
  return p;
}

// The median of a non-empty vector, reordering it.
double median_of(std::vector<double>& v) {
  const auto mid = v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2);
  std::nth_element(v.begin(), mid, v.end());
  return *mid;
}

// ---------------------------------------------------------------------------
// DQ931: filing dates.

constexpr double kMinLag = 7.0;        // days: no filing comes sooner after its period ends
constexpr double kFloorPenalty = 2.0;  // nats a day below kMinLag cost an ordinary lag
constexpr double kLagFloorSd = 7.0;    // days: the least spread of an issuer's own lags (DE-33)
constexpr double kLateWindow = 180.0;  // a late filing lags its usual by up to this
constexpr double kAmendmentWindow = 400.0;
// The priors of a late filing, one recorded too early and an amendment's date are
// [statements.priors]' filing_* (0.01, 0.002 and 0.002), which `dorq calibrate` fits.
constexpr std::size_t kOwnLags = 12;  // the issuer's nearest filings of a form, each side
constexpr std::size_t kMinOwnLags = 4;

enum class Form : std::uint8_t { k10Q, k10K };

const char* form_text(Form form) { return form == Form::k10K ? "10-K" : "10-Q"; }

// The SEC's deadlines, as a prior where the issuer has too few filings of its own:
// 40 to 45 days for a 10-Q, 60 to 90 for a 10-K.
constexpr double kDeadline10Q = 42.0;
constexpr double kDeadline10K = 75.0;
constexpr double kDeadlineSd = 15.0;

enum class FilingHypothesis : std::uint8_t { kOrdinary, kLateFiling, kMisdatedEarly, kAmendment };
constexpr std::array<const char*, 4> kFilingNames{"ordinary", "late_filing", "misdated_early",
                                                  "misdated_amendment"};

// One filing: a period's first version, filed, known from one date.
struct Filing {
  std::size_t row = 0;  // the income statement's row where it has one
  Form form = Form::k10Q;
  PeriodType type = PeriodType::kQuarter;
  Date end;
  Date known;
  double lag = 0.0;
};

// A year, and a year's last quarter (a quarter ending the day a year does), are known
// from the 10-K. By the dates, not the label, so that a mislabelled quarter is still
// a 10-Q; by the label (Q4) only in a series with no years to go by.
Form form_of(const Series& s, std::size_t r, const std::vector<Date>& year_ends) {
  const StatementRows& st = s.statements;
  if (st.period_type[r] == PeriodType::kAnnual) {
    return Form::k10K;
  }
  if (year_ends.empty()) {
    return st.fiscal_period[r] == FiscalPeriod::kQ4 ? Form::k10K : Form::k10Q;
  }
  return std::binary_search(year_ends.begin(), year_ends.end(), s.date[r]) ? Form::k10K
                                                                           : Form::k10Q;
}

// The series' filings: each period's first version that was filed, one filing per
// period type and knowledge date, in period order.
std::vector<Filing> filings_of(const Series& s) {
  const StatementRows& st = s.statements;
  std::vector<Date> year_ends;
  for (std::size_t r = 0; r < st.size(); ++r) {
    if (st.period_type[r] == PeriodType::kAnnual) {
      year_ends.push_back(s.date[r]);
    }
  }
  std::sort(year_ends.begin(), year_ends.end());
  // The first version of each period: (date, statement, type) -> row.
  std::map<std::tuple<std::int32_t, int, int>, std::size_t> first;
  for (std::size_t r = 0; r < st.size(); ++r) {
    const auto key = std::make_tuple(s.date[r].days(), static_cast<int>(st.statement[r]),
                                     static_cast<int>(st.period_type[r]));
    const auto [it, fresh] = first.emplace(key, r);
    if (!fresh && st.version[r] < st.version[it->second]) {
      it->second = r;
    }
  }
  std::map<std::tuple<std::int32_t, int, std::int32_t>, Filing> by;
  for (const auto& [key, r] : first) {
    if (st.knowledge_source[r] != KnowledgeSource::kFiled) {
      continue;  // a date the loader estimated or observed is no filing date
    }
    const auto filing_key = std::make_tuple(s.date[r].days(), static_cast<int>(st.period_type[r]),
                                            st.known_from[r].days());
    Filing f{r,
             form_of(s, r, year_ends),
             st.period_type[r],
             s.date[r],
             st.known_from[r],
             static_cast<double>(st.known_from[r].days() - s.date[r].days())};
    const auto [it, fresh] = by.emplace(filing_key, f);
    if (!fresh && st.statement[r] == Statement::kIncome) {
      it->second.row = r;
    }
  }
  std::vector<Filing> out;
  out.reserve(by.size());
  for (auto& [key, f] : by) {
    out.push_back(f);
  }
  return out;
}

// The issuer's usual lag for a filing's form: the median and spread of its nearest
// filings of that form, the filing itself left out.
struct UsualLag {
  double median = 0.0;
  double sd = 0.0;
  bool own = false;  // from the issuer's filings, not the deadlines
};

UsualLag usual_lag(const std::vector<Filing>& filings, std::size_t k) {
  std::vector<std::size_t> same;
  for (std::size_t j = 0; j < filings.size(); ++j) {
    if (j != k && filings[j].form == filings[k].form) {
      same.push_back(j);
    }
  }
  // The nearest kOwnLags on each side, by period end.
  const auto split = std::partition_point(
      same.begin(), same.end(), [&](std::size_t j) { return filings[j].end < filings[k].end; });
  const auto before = static_cast<std::size_t>(split - same.begin());
  const std::size_t from = before > kOwnLags ? before - kOwnLags : 0;
  const std::size_t to = std::min(same.size(), before + kOwnLags);
  std::vector<double> lags;
  for (std::size_t j = from; j < to; ++j) {
    lags.push_back(filings[same[j]].lag);
  }
  UsualLag usual;
  if (lags.size() < kMinOwnLags) {
    usual.median = filings[k].form == Form::k10K ? kDeadline10K : kDeadline10Q;
    usual.sd = kDeadlineSd;
    return usual;
  }
  usual.own = true;
  usual.median = median_of(lags);
  for (double& x : lags) {
    x = std::fabs(x - usual.median);
  }
  usual.sd = std::max(kLagFloorSd, 1.4826 * median_of(lags));
  return usual;
}

// The log density of Student's t with 4 degrees of freedom.
double student_log_pdf(double z) { return std::log(0.375) - 2.5 * std::log1p(0.25 * z * z); }

// The log density of a lag under each hypothesis.
std::array<double, 4> lag_log_likelihoods(double x, const UsualLag& usual) {
  const double m = usual.median;
  const double s = usual.sd;
  std::array<double, 4> ll{};
  // DE-33: a filing well before the usual lag is rare and real (a change of filer
  // status, a year with little to audit): Student t below the median. A filing well
  // after it is late_filing's.
  ll[0] = x < m ? student_log_pdf((x - m) / s) - std::log(s) : normal_log_pdf(x, m, s);
  if (x < kMinLag) {
    ll[0] -= kFloorPenalty * (kMinLag - x);  // below any filer's lag
  }
  ll[1] = x > m && x <= m + kLateWindow ? -std::log(kLateWindow) : kNegInf;
  // The period end, a press release's date, or another day well before any filing.
  const double early_top = std::max(10.0, m - 2.0 * s);
  const double uniform = x >= 0.0 && x <= early_top ? -std::log(early_top) : kNegInf;
  ll[2] = log_add(std::log(0.7) + normal_log_pdf(x, 0.0, 2.0), std::log(0.3) + uniform);
  ll[3] = x > m && x <= m + kAmendmentWindow ? -std::log(kAmendmentWindow) : kNegInf;
  return ll;
}

// Known after the next period of its type: likely for an amendment's date, rare for a
// late filing, and next to never otherwise.
std::array<double, 4> successor_log_likelihoods(bool after) {
  constexpr std::array<double, 4> kAfter{0.001, 0.02, 1e-4, 0.9};
  std::array<double, 4> ll{};
  for (std::size_t h = 0; h < 4; ++h) {
    ll.at(h) = std::log(after ? kAfter.at(h) : 1.0 - kAfter.at(h));
  }
  return ll;
}

Violation filing_violation(const CheckInfo& info, const SeriesContext& context, const Filing& f,
                           const UsualLag& usual, const Filing* next,
                           const std::array<double, 4>& p) {
  const Series& s = context.series;
  Violation v = statement_finding(info, s, f.row, true);
  const double p_early = p[2];
  const double p_amendment = p[3];
  v.p_error = p_early + p_amendment;
  const auto lag = static_cast<std::int64_t>(f.lag);
  const std::string usual_text =
      usual.own ? "this issuer's usual " + std::to_string(std::llround(usual.median)) + " days"
                : "the " + std::string(form_text(f.form)) + " deadline";
  const std::string head = "known from " + f.known.to_string() + ", " + std::to_string(lag) +
                           " day" + (lag == 1 ? "" : "s") + " after the period ends, against " +
                           usual_text + " (" + form_text(f.form) + ")";
  if (v.p_error < 0.5 && p[1] >= 0.5) {
    v.classification = Classification::kMarketFact;
    v.message = head + ": a late filing, a filing fact";
  } else if (p_early >= p_amendment) {
    v.message = head +
                ": too early for a filing (the period end or a press release's date), so "
                "every backtest knows the figures too soon";
  } else {
    v.message = head + ": an amendment's date taken for the original's";
    if (next != nullptr) {
      v.message += ", known after the next period (" + next->end.to_string() + ", known from " +
                   next->known.to_string() + ")";
    }
  }
  v.detail.push_back({"lag_days", lag});
  v.detail.push_back({"usual_lag_days", usual.median});
  v.detail.push_back({"usual_lag_sd", usual.sd});
  v.detail.push_back({"form", std::string{form_text(f.form)}});
  v.detail.push_back({"known_from", f.known.to_string()});
  if (next != nullptr) {
    v.detail.push_back({"next_known_from", next->known.to_string()});
  }
  for (std::size_t h = 0; h < 4; ++h) {
    v.hypotheses.push_back({kFilingNames.at(h), p.at(h)});
  }
  SuggestedAction action{"check_filing_date", {}, {}};
  action.fields.push_back({"fiscal_date", f.end.to_string()});
  action.fields.push_back({"known_from", f.known.to_string()});
  action.text = "check the filing date of the " + std::string(form_text(f.form)) + " for " +
                f.end.to_string() + " against the SEC's record";
  v.suggested_action = std::move(action);
  return v;
}

// ---------------------------------------------------------------------------
// DQ932: restatements.

// What a revision's changes make: nothing in particular; a power of ten; a sign; two
// values swapped; a total moved while its terms hold; an amount moved from one item
// to another, the totals kept (a reclassification); or no amount kept, and most
// moved far (another period's row, or another company's).
enum class Pattern : std::uint8_t { kNone, kPower, kSign, kSwap, kTotalOnly, kOffset, kReplaced };

// A pattern's chance under a restatement, and under a version stored wrong.
constexpr std::array<double, 7> kPatternRestated{0.485, 1e-4, 1e-3, 1e-3, 1e-2, 0.5, 5e-3};
constexpr std::array<double, 7> kPatternError{0.15, 0.3, 0.15, 0.1, 0.14, 0.01, 0.15};
constexpr std::size_t kReplacedItems = 5;    // a replaced row has this many amounts or more,
constexpr double kReplacedMove = 0.3;        // most of them moved this far, in logs
constexpr double kVersionErrorPrior = 0.01;  // each of a new version and an old one wrong
constexpr double kFitFloorSd = 0.02;         // the least spread of an item about its neighbours
constexpr double kRestatedSd = 0.25;         // how far a restatement moves an item (DE-31)
constexpr double kOffScale = 30.0;           // how far off a version stored wrong sits, in spreads

constexpr std::array<const char*, 3> kRevisionNames{"restatement", "new_version_error",
                                                    "old_version_error"};

// How well a version's values sit with the periods around them, in spreads: Normal
// with a fat tail for a version that is right, broad for one stored wrong.
double fits(double z) {
  return log_add(std::log(0.9) + normal_log_pdf(z, 0.0, 1.0),
                 std::log(0.1) + normal_log_pdf(z, 0.0, 5.0));
}
double off(double z) { return -std::log(kOffScale) - 2.0 * std::log1p(z / kOffScale); }

// The money items DQ932 compares: all of them without --items, and with it the
// flows and stocks (share counts and per-share values move with splits).
std::vector<bool> money_items(const StatementRows& st, const std::vector<LineItem>* items) {
  std::vector<bool> money(st.item_names.size(), items == nullptr);
  if (items == nullptr) {
    return money;
  }
  for (std::size_t k = 0; k < st.item_names.size(); ++k) {
    for (const LineItem& item : *items) {
      if (item.column == st.item_names[k]) {
        money[k] = item.item_class == ItemClass::kFlow || item.item_class == ItemClass::kStock;
      }
    }
  }
  return money;
}

bool differs(double a, double b) {
  if (std::isnan(a) || std::isnan(b)) {
    return std::isnan(a) != std::isnan(b);
  }
  return std::fabs(a - b) > 0.5 + 1e-9 * std::max(std::fabs(a), std::fabs(b));
}

bool same_value(double a, double b) {
  return !std::isnan(a) && !std::isnan(b) &&
         std::fabs(a - b) <= 0.5 + 1e-6 * std::max(std::fabs(a), std::fabs(b));
}

// What a revision did to a row: its changed items and the pattern they make.
struct Revision {
  std::vector<std::size_t> changed;  // items
  Pattern pattern = Pattern::kNone;
  int power = 0;
  std::vector<std::size_t> pattern_items;  // the items the pattern names
};

std::optional<std::size_t> item_index(const StatementRows& st, const std::string& name) {
  const auto it = std::find(st.item_names.begin(), st.item_names.end(), name);
  if (it == st.item_names.end()) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(it - st.item_names.begin());
}

// A total that moved while every one of its terms held.
std::optional<std::size_t> total_only(const StatementRows& st, const StatementSettings& settings,
                                      std::size_t a, std::size_t b,
                                      const std::vector<bool>& changed) {
  for (const Identity& identity : settings.identities) {
    if (identity.left.size() != 1) {
      continue;  // no one total
    }
    const std::optional<std::size_t> total = item_index(st, identity.left.front().item);
    if (!total || !changed[*total] || std::isnan(st.items[*total][a]) ||
        std::isnan(st.items[*total][b])) {
      continue;
    }
    bool held = !identity.right.empty();
    for (const IdentityTerm& term : identity.right) {
      const std::optional<std::size_t> k = item_index(st, term.item);
      held = held && k && !changed[*k] && !std::isnan(st.items[*k][a]);
    }
    if (held) {
      return total;
    }
  }
  return std::nullopt;
}

// Whether a revision kept none of the row's amounts, and moved most of them far. A
// restatement leaves some as they were (a business sold, the net income; a
// reclassification, the totals), or moves them all by a few per cent; a row that
// belongs to another period or company does neither.
bool replaced(const StatementRows& st, std::size_t a, std::size_t b,
              const std::vector<bool>& changed, const std::vector<bool>& money) {
  std::vector<double> moves;
  for (std::size_t k = 0; k < st.item_names.size(); ++k) {
    const double x = st.items[k][a];
    const double y = st.items[k][b];
    if (!money[k] || !std::isfinite(x) || x == 0.0) {
      continue;
    }
    if (!changed[k]) {
      return false;
    }
    if (std::isfinite(y) && y != 0.0) {
      moves.push_back(std::fabs(std::log(std::fabs(y / x))));
    }
  }
  return moves.size() >= kReplacedItems && median_of(moves) >= kReplacedMove;
}

Revision revision_of(const Series& s, std::size_t a, std::size_t b, const std::vector<bool>& money,
                     const StatementSettings& settings) {
  const StatementRows& st = s.statements;
  Revision rev;
  std::vector<bool> changed(st.item_names.size(), false);
  for (std::size_t k = 0; k < st.item_names.size(); ++k) {
    if (money[k] && differs(st.items[k][a], st.items[k][b])) {
      changed[k] = true;
      rev.changed.push_back(k);
    }
  }
  if (rev.changed.empty()) {
    return rev;
  }
  // A power of ten that most of the changed items share.
  std::map<int, std::vector<std::size_t>> powers;
  std::vector<std::size_t> signs;
  for (const std::size_t k : rev.changed) {
    const double x = st.items[k][a];
    const double y = st.items[k][b];
    if (std::isnan(x) || std::isnan(y) || x == 0.0 || y == 0.0) {
      continue;
    }
    if (same_value(-x, y)) {
      signs.push_back(k);
      continue;
    }
    const double e = std::log10(std::fabs(y / x));
    const double power = std::round(e);
    if (power != 0.0 && std::fabs(e - power) < 0.01 && (x > 0.0) == (y > 0.0)) {
      powers[static_cast<int>(power)].push_back(k);
    }
  }
  const std::size_t most = std::max<std::size_t>(1, (rev.changed.size() * 4 + 4) / 5);
  for (auto& [power, ks] : powers) {
    if (ks.size() >= most) {
      rev.pattern = Pattern::kPower;
      rev.power = power;
      rev.pattern_items = ks;
      return rev;
    }
  }
  if (!signs.empty() && signs.size() >= most) {
    rev.pattern = Pattern::kSign;
    rev.pattern_items = signs;
    return rev;
  }
  // Two items whose values changed places.
  for (std::size_t i = 0; i < rev.changed.size(); ++i) {
    for (std::size_t j = i + 1; j < rev.changed.size(); ++j) {
      const std::size_t p = rev.changed[i];
      const std::size_t q = rev.changed[j];
      if (same_value(st.items[p][b], st.items[q][a]) &&
          same_value(st.items[q][b], st.items[p][a])) {
        rev.pattern = Pattern::kSwap;
        rev.pattern_items = {p, q};
        return rev;
      }
    }
  }
  if (const std::optional<std::size_t> total = total_only(st, settings, a, b, changed)) {
    rev.pattern = Pattern::kTotalOnly;
    rev.pattern_items = {*total};
    return rev;
  }
  // Two items that moved by the same amount, one up and one down.
  for (std::size_t i = 0; i < rev.changed.size(); ++i) {
    for (std::size_t j = i + 1; j < rev.changed.size(); ++j) {
      const std::size_t p = rev.changed[i];
      const std::size_t q = rev.changed[j];
      const double dp = st.items[p][b] - st.items[p][a];
      const double dq = st.items[q][b] - st.items[q][a];
      if (std::isfinite(dp) && std::isfinite(dq) && dp != 0.0 &&
          std::fabs(dp + dq) <= 1.0 + 1e-3 * (std::fabs(dp) + std::fabs(dq))) {
        rev.pattern = Pattern::kOffset;
        rev.pattern_items = {p, q};
        return rev;
      }
    }
  }
  if (replaced(st, a, b, changed, money)) {
    rev.pattern = Pattern::kReplaced;
    rev.pattern_items = rev.changed;
  }
  return rev;
}

// A restated version beside periods that were not restated with it (DE-31): it is
// off them by what the restatement moved, a few per cent as often as a business's
// share of the company (kRestatedSd), `width` spreads of the item.
double fits_unrestated(double z, double width) {
  return std::log(0.5) + log_add(fits(z), normal_log_pdf(z, 0.0, width));
}

// A line of a view: one statement and period type, by fiscal date.
using Lines = std::map<std::pair<int, int>, std::vector<std::size_t>>;

Lines lines_of(const Series& s, const std::vector<std::size_t>& view) {
  Lines lines;
  for (const std::size_t r : view) {
    lines[{static_cast<int>(s.statements.statement[r]),
           static_cast<int>(s.statements.period_type[r])}]
        .push_back(r);
  }
  return lines;
}

// An item's scale on a line: its median magnitude, so that asinh(x / scale) reads
// large values on the log scale and keeps signs and zeros.
double scale_of(const StatementRows& st, const std::vector<std::size_t>& line, std::size_t k) {
  std::vector<double> sizes;
  for (const std::size_t r : line) {
    const double x = st.items[k][r];
    if (std::isfinite(x) && x != 0.0) {
      sizes.push_back(std::fabs(x));
    }
  }
  return sizes.empty() ? 1.0 : std::max(1.0, median_of(sizes));
}

// The value the periods around position p of a line predict for item k: the median
// of the two either side, the period itself left out; NaN with fewer than two.
// With `last`, of the two before alone: what the newest period known has.
double predicted(const StatementRows& st, const std::vector<std::size_t>& line, std::size_t p,
                 std::size_t k, bool last) {
  std::vector<double> around;
  for (std::size_t q = p >= 2 ? p - 2 : 0; q <= std::min(line.size() - 1, last ? p : p + 2); ++q) {
    if (q != p && std::isfinite(st.items[k][line[q]])) {
      around.push_back(st.items[k][line[q]]);
    }
  }
  if (around.size() < 2) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  return median_of(around);
}

// How far an item's values sit from what their neighbours predict, along the line:
// the spread of the line's own residuals, on the asinh scale.
double fit_sd(const StatementRows& st, const std::vector<std::size_t>& line, std::size_t k,
              double scale, bool last) {
  std::vector<double> residuals;
  for (std::size_t p = 0; p < line.size(); ++p) {
    const double x = st.items[k][line[p]];
    const double e = predicted(st, line, p, k, last);
    if (std::isfinite(x) && std::isfinite(e)) {
      residuals.push_back(std::fabs(std::asinh(x / scale) - std::asinh(e / scale)));
    }
  }
  if (residuals.size() < 4) {
    return 0.1;
  }
  return std::max(kFitFloorSd, 1.4826 * median_of(residuals));
}

// The two versions' distance from the periods around them, in spreads, each in a
// view it belongs to (DE-31): the new version against the periods as known the day it
// became known, and the old one against them as known on its own day and as last
// known while it was in force, the nearer (its first day has no later periods, and
// by its last a neighbour may be restated, or stored wrong). A restatement that moves
// a whole year (a reclassification) fits both; a version stored wrong fits neither.
// Over the changed items that have a prediction; nullopt when none has.
struct Fit {
  double old_z = 0.0;
  double new_z = 0.0;
  // Not every period beside the new version was reported or restated with it: some
  // are of an older vintage, which a restatement leaves behind. How far one moves
  // the item, in its spreads.
  bool mixed = false;
  double width = 1.0;
};

// The series' lines as known at a date, each date's built once.
class Vintages {
 public:
  explicit Vintages(const Series& s) : series_(&s) {}
  const Lines& at(Date date) {
    const auto [it, added] = lines_.try_emplace(date);
    if (added) {
      it->second = lines_of(*series_, known_at(*series_, date));
    }
    return it->second;
  }

 private:
  const Series* series_;
  std::map<Date, Lines> lines_;
};

// A period's place on the line of its statement and period type in one view.
struct Place {
  const std::vector<std::size_t>* line = nullptr;
  std::size_t at = 0;
  bool last = false;  // the newest period known
};

std::optional<Place> place(const Series& s, const Lines& lines, std::size_t r) {
  const StatementRows& st = s.statements;
  const auto it =
      lines.find({static_cast<int>(st.statement[r]), static_cast<int>(st.period_type[r])});
  if (it == lines.end()) {
    return std::nullopt;
  }
  const std::vector<std::size_t>& line = it->second;
  const auto at =
      std::find_if(line.begin(), line.end(), [&](std::size_t q) { return s.date[q] == s.date[r]; });
  if (at == line.end()) {
    return std::nullopt;
  }
  return Place{&line, static_cast<std::size_t>(at - line.begin()), std::next(at) == line.end()};
}

// Whether a period beside the place was neither reported nor restated the day its
// own version became known.
bool beside_unrestated(const StatementRows& st, const Place& p) {
  const std::vector<std::size_t>& line = *p.line;
  for (std::size_t q = p.at >= 2 ? p.at - 2 : 0; q <= std::min(line.size() - 1, p.at + 2); ++q) {
    if (st.known_from[line[q]] != st.known_from[line[p.at]]) {
      return true;
    }
  }
  return false;
}

// A value's distance from what its line's neighbours predict, in the line's
// spreads, and the spread.
struct Offset {
  double z = 0.0;
  double sd = 1.0;
};

std::optional<Offset> off_line(const StatementRows& st, const Place& p, std::size_t k, double x) {
  const double e = predicted(st, *p.line, p.at, k, p.last);
  if (!std::isfinite(x) || !std::isfinite(e)) {
    return std::nullopt;
  }
  const double scale = scale_of(st, *p.line, k);
  const double sd = fit_sd(st, *p.line, k, scale, p.last);
  return Offset{std::fabs(std::asinh(x / scale) - std::asinh(e / scale)) / sd, sd};
}

// A version's distance from one view of the periods around it, over most of the
// changed items (the lower median): an amount moved to an item that was 0 is off its
// own history whatever the version, and a row stored wrong is off on nearly all.
std::optional<Offset> version_offset(const Series& s, const std::optional<Place>& at, std::size_t r,
                                     const std::vector<std::size_t>& changed) {
  if (!at) {
    return std::nullopt;
  }
  const StatementRows& st = s.statements;
  std::vector<Offset> offsets;
  for (const std::size_t k : changed) {
    if (const std::optional<Offset> x = off_line(st, *at, k, st.items[k][r])) {
      offsets.push_back(*x);
    }
  }
  if (offsets.empty()) {
    return std::nullopt;
  }
  const auto middle = offsets.begin() + static_cast<std::ptrdiff_t>((offsets.size() - 1) / 2);
  std::nth_element(offsets.begin(), middle, offsets.end(), [](const Offset& x, const Offset& y) {
    return std::tie(x.z, x.sd) < std::tie(y.z, y.sd);
  });
  return *middle;
}

std::optional<Fit> fit_of(const Series& s, Vintages& vintages, std::size_t a, std::size_t b,
                          const std::vector<std::size_t>& changed) {
  const StatementRows& st = s.statements;
  const std::optional<Place> beside = place(s, vintages.at(st.known_from[b]), b);
  if (!beside) {
    return std::nullopt;
  }
  const std::optional<Offset> fresh = version_offset(s, beside, b, changed);
  std::optional<Offset> old;
  for (const Date day : {st.known_from[a], last_in_force(st, a, st.known_from[b])}) {
    const std::optional<Offset> x = version_offset(s, place(s, vintages.at(day), a), a, changed);
    if (x && (!old || x->z < old->z)) {
      old = x;
    }
  }
  if (!fresh || !old) {
    return std::nullopt;
  }
  return Fit{old->z, fresh->z, beside_unrestated(st, *beside),
             std::max(1.0, kRestatedSd / fresh->sd)};
}

std::string power_text(int power) {
  if (power >= 0) {
    return "x1" + std::string(static_cast<std::size_t>(power), '0');
  }
  return "x0." + std::string(static_cast<std::size_t>(-power - 1), '0') + "1";
}

std::string pattern_text(const StatementRows& st, const Revision& rev, bool from_new) {
  const std::size_t n = rev.changed.size();
  const std::string items = std::to_string(n) + " item" + (n == 1 ? "" : "s");
  switch (rev.pattern) {
    case Pattern::kPower:
      return "by " + power_text(from_new ? rev.power : -rev.power) + " on " +
             std::to_string(rev.pattern_items.size()) + " of " + items;
    case Pattern::kSign:
      return "by a sign on " + std::to_string(rev.pattern_items.size()) + " of " + items;
    case Pattern::kSwap:
      return "with " + st.item_names[rev.pattern_items[0]] + " and " +
             st.item_names[rev.pattern_items[1]] + " swapped";
    case Pattern::kTotalOnly:
      return "in its total " + st.item_names[rev.pattern_items[0]] + " while its terms hold";
    case Pattern::kOffset:
      return "with an amount moved between " + st.item_names[rev.pattern_items[0]] + " and " +
             st.item_names[rev.pattern_items[1]];
    case Pattern::kReplaced:
      return "on every amount (" + items + ")";
    case Pattern::kNone:
      break;
  }
  return "on " + items;
}

const char* pattern_name(Pattern p) {
  switch (p) {
    case Pattern::kPower:
      return "power_of_ten";
    case Pattern::kSign:
      return "sign";
    case Pattern::kSwap:
      return "swap";
    case Pattern::kTotalOnly:
      return "total_only";
    case Pattern::kOffset:
      return "offset";
    case Pattern::kReplaced:
      return "replaced";
    case Pattern::kNone:
      break;
  }
  return "none";
}

// For a power of ten: how far each version's magnitudes sit from each item's usual
// magnitude on its line, in powers of ten (the median over the pattern's items).
// A version at x1000 is three powers off whatever the item's swings; the other sits
// at its item's level. Decisive where the periods around cannot be (a cash flow
// that crosses zero predicts near nothing).
struct Magnitude {
  double old_off = 0.0;
  double new_off = 0.0;
};

std::optional<Magnitude> magnitude_of(const Series& s, const Lines& lines, std::size_t a,
                                      std::size_t b, const Revision& rev) {
  if (rev.pattern != Pattern::kPower) {
    return std::nullopt;
  }
  const StatementRows& st = s.statements;
  const auto it =
      lines.find({static_cast<int>(st.statement[b]), static_cast<int>(st.period_type[b])});
  if (it == lines.end()) {
    return std::nullopt;
  }
  std::vector<double> old_off;
  std::vector<double> new_off;
  for (const std::size_t k : rev.pattern_items) {
    // The item's usual magnitude: the median of its other periods' on the line.
    std::vector<double> sizes;
    for (const std::size_t r : it->second) {
      const double x = st.items[k][r];
      if (s.date[r] != s.date[b] && std::isfinite(x) && x != 0.0) {
        sizes.push_back(std::fabs(x));
      }
    }
    if (sizes.size() < 4) {
      continue;
    }
    const double usual = median_of(sizes);
    old_off.push_back(std::fabs(std::log10(std::fabs(st.items[k][a]) / usual)));
    new_off.push_back(std::fabs(std::log10(std::fabs(st.items[k][b]) / usual)));
  }
  if (old_off.empty()) {
    return std::nullopt;
  }
  return Magnitude{median_of(old_off), median_of(new_off)};
}

std::array<double, 3> revision_posterior(const Revision& rev, const std::optional<Fit>& fit,
                                         const std::optional<Magnitude>& magnitude) {
  const auto pattern = static_cast<std::size_t>(rev.pattern);
  std::array<double, 3> log{};
  log[0] = std::log(1.0 - 2.0 * kVersionErrorPrior) + std::log(kPatternRestated.at(pattern));
  log[1] = std::log(kVersionErrorPrior) + std::log(kPatternError.at(pattern));
  log[2] = log[1];
  if (fit) {
    // A restatement's own size explains a new version off its neighbours only where
    // the change names no other cause: a business sold swaps no two amounts, and
    // moves no total alone.
    const bool sized = rev.pattern == Pattern::kNone || rev.pattern == Pattern::kOffset;
    log[0] += fits(fit->old_z) +
              (fit->mixed && sized ? fits_unrestated(fit->new_z, fit->width) : fits(fit->new_z));
    log[1] += fits(fit->old_z) + off(fit->new_z);
    log[2] += off(fit->old_z) + fits(fit->new_z);
  }
  if (magnitude) {
    // The wrong version sits the pattern's power from the item's usual magnitude,
    // the right one within half a power of it (an item's own range), give or take.
    constexpr double kSd = 0.5;
    const double k = std::fabs(static_cast<double>(rev.power));
    const double old_usual = normal_log_pdf(magnitude->old_off, 0.0, kSd);
    const double new_usual = normal_log_pdf(magnitude->new_off, 0.0, kSd);
    log[0] += old_usual + new_usual;
    log[1] += old_usual + normal_log_pdf(magnitude->new_off, k, kSd);
    log[2] += normal_log_pdf(magnitude->old_off, k, kSd) + new_usual;
  }
  return softmax(log);
}

Violation revision_violation(const CheckInfo& info, const SeriesContext& context, std::size_t a,
                             std::size_t b, const Revision& rev, const std::optional<Fit>& fit,
                             const std::array<double, 3>& p, Severity severity) {
  const Series& s = context.series;
  const StatementRows& st = s.statements;
  const bool old_wrong = p[2] > p[1];
  Violation v = statement_finding(info, s, old_wrong ? a : b, true);
  v.severity = severity;
  v.p_error = p[1] + p[2];
  const std::string old_name = version_text(st.version[a]);
  const std::string new_name = version_text(st.version[b]);
  if (old_wrong) {
    const Date to = st.known_to[a].value_or(st.known_from[b]);
    v.message = old_name + ", in force from " + st.known_from[a].to_string() + " to " +
                to.to_string() + ", differs from the restated " + new_name + " " +
                pattern_text(st, rev, false) + "; " + new_name +
                (fit ? " agrees with the periods around it and " + old_name + " does not"
                     : " is likelier the right one") +
                ": the old version was wrong while in force";
    v.detail.push_back({"in_force_from", st.known_from[a].to_string()});
    v.detail.push_back({"in_force_to", to.to_string()});
  } else {
    v.message = new_name + ", known from " + st.known_from[b].to_string() + ", differs from " +
                old_name + " " + pattern_text(st, rev, true) +
                (fit ? ", against the periods around it" : "") + ": the new version is wrong";
  }
  v.detail.push_back({"pattern", std::string{pattern_name(rev.pattern)}});
  v.detail.push_back({"items_changed", static_cast<std::int64_t>(rev.changed.size())});
  if (rev.pattern == Pattern::kPower) {
    v.detail.push_back({"power", static_cast<std::int64_t>(rev.power)});  // new = old x 10^power
  }
  v.detail.push_back({"old_version", static_cast<std::int64_t>(st.version[a])});
  v.detail.push_back({"new_version", static_cast<std::int64_t>(st.version[b])});
  if (fit) {
    v.detail.push_back({"old_off_neighbours", fit->old_z});
    v.detail.push_back({"new_off_neighbours", fit->new_z});
    v.detail.push_back({"neighbours_restated", !fit->mixed});
  }
  for (std::size_t h = 0; h < 3; ++h) {
    v.hypotheses.push_back({kRevisionNames.at(h), p.at(h)});
  }
  SuggestedAction action{"check_filing", {}, {}};
  action.fields.push_back({"fiscal_date", s.date[b].to_string()});
  action.fields.push_back({"version_no", static_cast<std::int64_t>(st.version[old_wrong ? a : b])});
  action.text = "check " + (old_wrong ? old_name : new_name) + " of " + s.date[b].to_string() +
                " against its filing";
  v.suggested_action = std::move(action);
  return v;
}

// Where a report sits: its fiscal date, statement, period type and version.
std::tuple<Date, Statement, PeriodType, std::int32_t> place_of(const Violation& v) {
  const StatementPeriod p = v.period.value_or(StatementPeriod{});
  return {v.date.value_or(Date{}), p.statement, p.period_type, p.version.value_or(0)};
}

// "balance_sheet quarter 2015-06-30 v2": a period's version, for a list.
std::string member_text(const Violation& v) {
  const auto [date, statement, type, version] = place_of(v);
  std::string text = std::string{to_string(statement)} + " " + std::string{to_string(type)} + " " +
                     date.to_string();
  if (version > 0) {
    text += " " + version_text(version);
  }
  return text;
}

// DQ932 by the day the new version became known (DE-12): a vendor's batch that
// restates several periods wrong, or corrects several wrong ones, is one condition.
// One report: the strongest's model, on the first period of the day (its date,
// line and period), keyed with the day as `known_from`, the others in its message
// and detail.restated.
Violation fold_day(Date day, std::vector<Violation> found) {
  std::stable_sort(found.begin(), found.end(), [](const Violation& a, const Violation& b) {
    return place_of(a) < place_of(b);
  });
  std::size_t best = 0;
  std::optional<Date> known;
  std::vector<const Violation*> members;
  for (std::size_t k = 0; k < found.size(); ++k) {
    if (found[k].p_error > found[best].p_error) {
      best = k;
    }
    known = std::max(known, found[k].known);  // an absent date orders first
    members.push_back(&found[k]);
  }
  std::vector<std::string> others;
  std::string listing;
  for (std::size_t k = 0; k < found.size(); ++k) {
    const std::string text = member_text(found[k]);
    listing += (listing.empty() ? "" : ",") + text;
    if (k != best) {
      others.push_back(text);
    }
  }
  const std::uint32_t covers = covers_of(members, known);
  const std::optional<Date> date = found.front().date;
  const std::uint32_t line = found.front().line;
  const std::optional<StatementPeriod> period = found.front().period;
  Violation v = std::move(found[best]);
  v.date = date;
  v.line = line;
  v.period = period;
  v.known = known;
  v.covers = covers;
  v.key.push_back({"known_from", day.to_string()});
  v.detail.push_back({"known_from", day.to_string()});
  if (!others.empty()) {
    v.message += "; so do " + std::to_string(others.size()) + " other period" +
                 (others.size() == 1 ? "" : "s") + " restated on " + day.to_string() + ": " +
                 and_list(others);
    v.detail.push_back({"periods", static_cast<std::int64_t>(members.size())});
    v.detail.push_back({"restated", listing});
  }
  return v;
}

}  // namespace

const CheckInfo& FilingDateImplausible::info() const noexcept {
  static const CheckInfo kInfo{
      .code = "DQ931",
      .name = "filing-date-implausible",
      .summary =
          "a filing date judged against the issuer's own lags and the SEC's deadlines: "
          "too early (a look-ahead), or an amendment's date taken for the original's",
      .default_severity = Severity::kWarn,
      .applies = Applies::kStatements,
  };
  return kInfo;
}

void FilingDateImplausible::run(const SeriesContext& context, std::vector<Violation>& out) const {
  const Series& s = context.series;
  if (s.kind != SeriesKind::kStatements) {
    return;
  }
  const std::vector<Filing> filings = filings_of(s);
  for (std::size_t k = 0; k < filings.size(); ++k) {
    const Filing& f = filings[k];
    if (f.lag < 0.0) {
      continue;  // known before the period ends: DQ901's
    }
    // The next period of the same type.
    const Filing* next = nullptr;
    for (std::size_t j = k + 1; j < filings.size(); ++j) {
      if (filings[j].type == f.type && filings[j].end > f.end) {
        next = &filings[j];
        break;
      }
    }
    const UsualLag usual = usual_lag(filings, k);
    std::array<double, 4> log = lag_log_likelihoods(f.lag, usual);
    const StatementPriors& sp = context.statement_config().priors;
    const std::array<double, 4> priors{1.0 - sp.filing_late - sp.filing_early - sp.filing_amendment,
                                       sp.filing_late, sp.filing_early, sp.filing_amendment};
    const std::array<double, 4> after =
        successor_log_likelihoods(next != nullptr && f.known > next->known);
    for (std::size_t h = 0; h < 4; ++h) {
      log.at(h) += std::log(priors.at(h)) + (next != nullptr ? after.at(h) : 0.0);
    }
    const std::array<double, 4> p = softmax(log);
    const double p_error = context.statement_config().calibration.apply(info().code, p[2] + p[3]);
    std::optional<Severity> severity = context.thresholds.for_probability(p_error);
    if (severity && p[3] > p[2] && *severity == Severity::kError) {
      severity = Severity::kWarn;  // an amendment's date makes a backtest late, not early
    }
    if (!severity && p[1] >= 0.5) {
      severity = Severity::kInfo;  // a late filing: a filing fact
    }
    if (!severity) {
      continue;
    }
    Violation v = filing_violation(info(), context, f, usual, next, p);
    v.severity = *severity;
    v.p_error = p_error;
    out.push_back(std::move(v));
  }
}

const CheckInfo& RestatementImplausible::info() const noexcept {
  static const CheckInfo kInfo{
      .code = "DQ932",
      .name = "restatement-implausible",
      .summary =
          "a new version that differs from the one before it by a power of ten, a sign, "
          "two fields swapped or a total alone: the new version wrong, or the old one",
      .default_severity = Severity::kWarn,
      .applies = Applies::kStatements,
  };
  return kInfo;
}

void RestatementImplausible::run(const SeriesContext& context, std::vector<Violation>& out) const {
  const Series& s = context.series;
  if (s.kind != SeriesKind::kStatements || context.statements == nullptr ||
      context.statement_settings == nullptr) {
    return;
  }
  const StatementRows& st = s.statements;
  const std::vector<bool> money = money_items(st, context.items);
  // Each period's versions, in the order they became known.
  std::map<std::tuple<std::int32_t, int, int>, std::vector<std::size_t>> periods;
  for (std::size_t r = 0; r < st.size(); ++r) {
    periods[{s.date[r].days(), static_cast<int>(st.statement[r]),
             static_cast<int>(st.period_type[r])}]
        .push_back(r);
  }
  Vintages vintages(s);
  // DE-12: the reports by the day their new version became known, and whether the
  // old version or the new one is wrong.
  std::map<std::pair<Date, bool>, std::vector<Violation>> by_day;
  for (auto& [key, versions] : periods) {
    if (versions.size() < 2) {
      continue;
    }
    std::stable_sort(versions.begin(), versions.end(), [&](std::size_t a, std::size_t b) {
      return std::tuple{st.known_from[a], st.version[a]} <
             std::tuple{st.known_from[b], st.version[b]};
    });
    for (std::size_t i = 1; i < versions.size(); ++i) {
      const std::size_t a = versions[i - 1];
      const std::size_t b = versions[i];
      const Revision rev = revision_of(s, a, b, money, *context.statement_settings);
      if (rev.changed.empty()) {
        continue;
      }
      // Each version against the periods as known with it (DE-31).
      const std::optional<Fit> fit = fit_of(s, vintages, a, b, rev.changed);
      const std::array<double, 3> p =
          revision_posterior(rev, fit, magnitude_of(s, vintages.at(st.known_from[b]), a, b, rev));
      const double p_error = context.statement_config().calibration.apply(info().code, p[1] + p[2]);
      const std::optional<Severity> severity = context.thresholds.for_probability(p_error);
      if (!severity) {
        continue;
      }
      Violation v = revision_violation(info(), context, a, b, rev, fit, p, *severity);
      v.p_error = p_error;
      // It names both versions: it is news when the newer became known.
      v.known = std::max(known_of(s, a), known_of(s, b));
      by_day[{st.known_from[b], p[2] > p[1]}].push_back(std::move(v));
    }
  }
  for (auto& [key, found] : by_day) {
    out.push_back(fold_day(key.first, std::move(found)));
  }
}

}  // namespace dorq
