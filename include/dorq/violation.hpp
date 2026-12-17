#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "dorq/date.hpp"
#include "dorq/series.hpp"

namespace dorq {

enum class Severity : std::uint8_t { kInfo = 0, kWarn = 1, kError = 2 };

[[nodiscard]] std::string_view to_string(Severity severity) noexcept;
[[nodiscard]] std::optional<Severity> parse_severity(std::string_view text) noexcept;

// What kind of problem a violation describes (plan section 1.1).
enum class Classification : std::uint8_t {
  kDataError,   // the stored value is wrong
  kMarketFact,  // anomalous but correct
  kContextGap,  // correct, but context needed to explain it is missing
};

[[nodiscard]] std::string_view to_string(Classification classification) noexcept;

// The input series a check is applicable to.
enum class Applies : std::uint8_t {
  kTimeSeries,  // bars and point series
  kOhlcvOnly,   // bars only
  kStatements,  // statements only (DQ9xx)
  kEveryKind,   // every kind: bars, point series and statements (DQ104)
};

// Whether a check that applies to `applies` runs on a series of `kind`.
[[nodiscard]] bool applies_to(Applies applies, SeriesKind kind) noexcept;
// The kinds, for list-checks: "ohlcv,point", "ohlcv", "statements" or "all".
[[nodiscard]] std::string_view to_string(Applies applies) noexcept;

// A check's identity and documentation (doc/adr/0003-check-codes.md).
struct CheckInfo {
  std::string_view code;     // DQ101
  std::string_view name;     // ohlc-bounds
  std::string_view summary;  // one line, for list-checks
  Severity default_severity = Severity::kError;
  Applies applies = Applies::kTimeSeries;
  // Judged across all series at the end of a run (DQ303, DQ304), not per series.
  bool cross_sectional = false;
};

// One value in a violation's `detail` object. Keys keep the order checks add them
// in, so output is stable.
using DetailValue = std::variant<std::string, double, std::int64_t, bool>;

struct DetailField {
  std::string key;
  DetailValue value;
};

// A hypothesis's posterior probability, for the checks that compare explanations.
struct HypothesisProbability {
  std::string_view name;
  double probability = 0.0;
};

// One term of the evidence behind a violation: a feature, its value, and its log
// Bayes factor for the reported explanation against the innocent one.
struct Evidence {
  std::string feature;
  DetailValue value;
  double log_bf = 0.0;
  std::string note;  // e.g. "nearest split 4:1"; empty when there is nothing to add
};

// What the caller could do about a violation: dorq never changes data itself
// (doc/adr/0001). `kind` is e.g. "delete_bars", "add_split", "rescale".
struct SuggestedAction {
  std::string kind;
  std::vector<DetailField> fields;
  std::string text;  // for people: "add split 4:1 ex 2020-08-31"
};

struct Violation {
  const CheckInfo* check = nullptr;
  Severity severity = Severity::kError;
  Classification classification = Classification::kDataError;
  // Probability that this is a data error. Deterministic checks report 1.
  double p_error = 1.0;
  // A finding certain by a rule the row breaks (a negative dividend), in a check
  // whose other findings are judgements: [calibration.codes] and
  // [calibration.ceiling] leave it alone (DE-17), as they leave the rule checks.
  bool rule = false;
  std::optional<Date> date;      // absent only for a row whose date was unusable
  std::optional<Date> end_date;  // for a violation spanning a run of dates
  std::uint32_t line = 0;        // the source line, when one row is at fault
  std::string message;
  std::vector<DetailField> detail;
  // Judged with fewer bars after it than the model needs; re-evaluated on a
  // later run (plan section 4.3, "the newest bars").
  bool provisional = false;
  std::vector<HypothesisProbability> hypotheses;
  std::vector<Evidence> evidence;
  std::optional<SuggestedAction> suggested_action;
  // Fields of `record_key` beside the date: what tells two rows of one check,
  // series and date apart (DQ601's ratio). Empty for most checks.
  std::vector<DetailField> key;
  // Statements: the statement, period and version the finding is about (with its
  // date, the fiscal date); nullopt for a finding on no one period (DR-0902).
  std::optional<StatementPeriod> period;
  // Statements: the newest knowledge date (known_from or loaded_on) of the
  // versions it names. --since keeps a statement finding unless this is before
  // the date (ADR 0005); one without it is always kept.
  std::optional<Date> known;
  // Statements: the reports this one stands for that are known on `known`, at warn
  // or above (DE-12). One condition is one report; DQ951 still counts a day's
  // findings by what they cover.
  std::uint32_t covers = 1;
};

}  // namespace dorq
