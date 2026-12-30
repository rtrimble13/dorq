#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "calibrate/labels.hpp"
#include "config/config.hpp"
#include "context/context.hpp"
#include "dorq/calendar.hpp"
#include "dorq/date.hpp"
#include "dorq/series.hpp"

namespace dorq {

// `dorq calibrate --constants` (DE-35; doc/calibration.md, "The models' constants"):
// fits the constants of [price.model], [coverage.model] and [statements.model] to the
// labels. No check's posterior is a smooth function of its constants that another could
// share, so the fit asks only what every check gives: its reports. For each setting
// tried, the checks run on the labelled series, and the loss is the reports' log loss: a
// fault label costs -log of the largest p_error among the reports it covers and names (a
// miss costs a floor), and a report the labels call innocent costs -log(1 - p_error). One
// constant moves at a time, by steps on its own scale, under a prior centred on the
// configured value. The result is kept only where the held-out series agree.

struct ConstantsOptions {
  // Reports no label covers count as innocent, as for the priors' fit.
  bool clean_unlabelled = false;
  double holdout = 0.3;  // the share of series held out, by id hash: more than 0
  unsigned threads = 1;
  std::optional<Date> as_of;
  // The tables to fit, by section ("statements.model.identities"); empty: all.
  std::vector<std::string> sections;
};

struct ConstantMove {
  std::string section;  // "price.model.volume"
  std::string key;
  double before = 0.0;
  double after = 0.0;
};

struct ConstantsReport {
  std::size_t constants = 0;        // tried
  std::size_t runs = 0;             // of the checks over the training series
  std::size_t faults = 0;           // training fault labels, and reports judged innocent
  std::size_t innocent = 0;         // ... as configured
  std::size_t test_outcomes = 0;    // held-out fault labels and innocent reports
  std::vector<ConstantMove> moves;  // what the training series ask for
  double loss_before = 0.0;         // on the training series
  double loss_after = 0.0;
  double test_loss_before = 0.0;  // on the held-out ones
  double test_loss_after = 0.0;
  bool kept = false;  // the held-out loss is lower, on enough outcomes
};

// The sections `--constants` can name, for a statements input or for the others.
[[nodiscard]] std::vector<std::string> constant_sections(bool statements);

// Fits the constants, and where they are kept sets them in `config`.
[[nodiscard]] ConstantsReport fit_constants(const std::vector<Series>& series,
                                            const std::vector<Label>& labels, Config& config,
                                            const Calendar& calendar, const Context& context,
                                            const ConstantsOptions& options);

// The constants kept, as TOML tables, with the fit in comments.
// `without` is a table left out, for constant_lines to give its keys elsewhere.
[[nodiscard]] std::string constants_toml(const ConstantsReport& report,
                                         const std::string& without = {});

// The constants kept of one table, a line each, but for the key `except`.
[[nodiscard]] std::string constant_lines(const ConstantsReport& report, const std::string& section,
                                         const std::string& except);

// The fit summarised for people.
[[nodiscard]] std::string constants_summary(const ConstantsReport& report);

}  // namespace dorq
