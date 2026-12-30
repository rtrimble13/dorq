#include "engine/engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "checks/check.hpp"
#include "checks/coverage.hpp"
#include "checks/coverage_model.hpp"
#include "checks/cross.hpp"
#include "checks/integrity.hpp"
#include "checks/price.hpp"
#include "checks/statement_rows.hpp"
#include "checks/statements.hpp"
#include "dorq/frequency.hpp"
#include "price/model.hpp"

namespace dorq {
namespace {

// DQ951's part of a statements series: the days it had new observed versions known,
// its rows known each day, and its rows with a finding at warn or above, by day and
// code. A report that folds several (DE-12) counts what it covers.
void summarize_revisions(const Series& series, const std::vector<Violation>& violations,
                         CrossSummary& summary) {
  const StatementRows& st = series.statements;
  summary.revision_cohort = true;
  std::map<Date, std::int64_t> rows;
  for (std::size_t r = 0; r < st.size(); ++r) {
    rows[known_of(series, r)] += 1;
    const bool observed =
        st.knowledge_source[r] == KnowledgeSource::kObserved ||
        (st.knowledge_source[r] == KnowledgeSource::kUnknown && st.version[r] > 1);
    if (observed) {
      summary.revised.push_back(st.known_from[r]);
    }
  }
  std::sort(summary.revised.begin(), summary.revised.end());
  summary.revised.erase(std::unique(summary.revised.begin(), summary.revised.end()),
                        summary.revised.end());
  summary.known_rows.assign(rows.begin(), rows.end());
  std::map<std::pair<Date, std::string>, std::int64_t> found;
  for (const Violation& v : violations) {
    if (v.period && v.known && v.severity >= Severity::kWarn) {
      found[{*v.known, std::string{v.check->code}}] += v.covers;
    }
  }
  for (const auto& [key, count] : found) {
    summary.found.emplace_back(key.first, key.second, count);
  }
}

// DQ306's part of a bars series with a load date (DE-22): its bars loaded each day,
// and by load day its reports at warn and above, by code, and its carries (no
// volume, at the close before) when it trades on most of its bars. Each report is
// dated by its bar's load day (`known`), which the cohort links by.
void summarize_loads(const Series& series, std::vector<Violation>& violations, double trading_share,
                     CrossSummary& summary) {
  summary.load_cohort = true;
  // The series' first load, the day its first bar was loaded, is its backfill: what
  // it holds is history's, not one night's, and it takes no part.
  std::optional<Date> first_load;
  for (const std::optional<Date>& day : series.loaded) {
    if (day) {
      first_load = day;
      break;
    }
  }
  // The day a bar counts for, or null: none, or its series' first load.
  const auto counted = [&first_load](const std::optional<Date>& day) -> const Date* {
    return day.has_value() && day != first_load ? &day.value() : nullptr;
  };
  std::map<Date, std::int64_t> rows;
  std::map<std::pair<Date, std::string>, std::int64_t> found;
  std::size_t traded = 0;
  for (std::size_t r = 0; r < series.size(); ++r) {
    if (const Date* day = counted(series.loaded[r])) {
      rows[*day] += 1;
    }
    if (series.has_volume && series.volume[r] > 0.0) {
      ++traded;
    }
  }
  const bool trades_most =
      series.has_volume &&
      static_cast<double>(traded) >= trading_share * static_cast<double>(series.size());
  if (trades_most) {
    for (std::size_t r = 1; r < series.size(); ++r) {
      const Date* day = counted(series.loaded[r]);
      if (day != nullptr && series.volume[r] == 0.0 && series.close[r] == series.close[r - 1]) {
        found[{*day, "carry"}] += 1;
      }
    }
  }
  for (Violation& v : violations) {
    if (!v.date) {
      continue;
    }
    const auto at = std::lower_bound(series.date.begin(), series.date.end(), *v.date);
    if (at == series.date.end() || *at != *v.date) {
      continue;
    }
    const auto r = static_cast<std::size_t>(at - series.date.begin());
    if (!series.loaded[r].has_value()) {
      continue;
    }
    v.known = series.loaded[r];
    const Date* day = counted(series.loaded[r]);
    if (day != nullptr && v.severity >= Severity::kWarn) {
      found[{*day, std::string{v.check->code}}] += 1;
    }
  }
  summary.known_rows.assign(rows.begin(), rows.end());
  for (const auto& [key, count] : found) {
    summary.found.emplace_back(key.first, key.second, count);
  }
}

const Calendar& default_calendar() {
  static const Calendar kXnys(CalendarKind::kXnys);
  return kXnys;
}

const Context& no_context() {
  static const Context kNone;
  return kNone;
}

// DQ601: how far from a split ratio a series' move may be and still count as one:
// the model's slack on a clean ratio, with twice the series' ordinary move, at most
// 10%.
// DQ951's part of a statements series, DQ306's of bars with a load date.
void summarize_cohorts(const Series& series, bool revisions, bool loads, double trading_share,
                       std::vector<Violation>& violations, CrossSummary& summary) {
  if (series.kind == SeriesKind::kStatements) {
    if (revisions) {
      summarize_revisions(series, violations, summary);
    }
  } else if (loads && series.has_loaded()) {
    summarize_loads(series, violations, trading_share, summary);
  }
}

// DQ952's part of a statements series: the quarters it has, and those missing.
void summarize_holes(const SeriesContext& context, bool enabled, CrossSummary& summary) {
  if (enabled) {
    QuarterHoles holes = quarter_holes(context);
    summary.quarters = std::move(holes.present);
    summary.missing_quarters = std::move(holes.missing);
  }
}

// DE-21: the group a series' load fails with, by [coverage] cohort_by's --meta
// fields: "exchange=XNAS,asset_type=etf"; empty for the whole input.
std::string load_group(const SeriesMeta* meta, const std::vector<std::string>& by) {
  std::string out;
  for (const std::string& field : by) {
    if (!out.empty()) {
      out += ",";
    }
    out += field;
    out += "=";
    if (meta == nullptr) {
      continue;
    }
    if (field == "exchange") {
      out += meta->exchange;
    } else if (field == "asset_type") {
      out += meta->asset_type;
    } else {
      out += meta->peer_group;
    }
  }
  return out;
}

// DE-21: the series' blocks, and each session it has no bar on with its block's
// chance of no bar binned; with DQ301 on, its runs as DQ301 judged them.
void summarize_misses(CoverageAnalysis& analysis, bool missing_run, CrossSummary& summary) {
  summary.missing_run = missing_run;
  std::size_t block = 0;
  for (std::size_t r = 0; r < analysis.runs.size(); ++r) {
    const MissingRun& run = analysis.runs[r];
    if (missing_run) {
      summary.runs.push_back({.first = run.first,
                              .last = run.last,
                              .sessions = run.sessions,
                              .observed_density = static_cast<float>(run.observed_density),
                              .density = static_cast<float>(run.density),
                              .median_volume = static_cast<float>(run.median_volume),
                              .density_from_volume = run.density_from_volume});
    }
    for (std::size_t k = 0; k < run.session_dates.size(); ++k) {
      const Date date = run.session_dates[k];
      while (block + 1 < analysis.blocks.size() && std::get<1>(analysis.blocks[block]) < date) {
        ++block;
      }
      const double density = analysis.blocks.empty() ? 1.0 : std::get<2>(analysis.blocks[block]);
      summary.misses.push_back({.date = date,
                                .run = static_cast<std::uint32_t>(r),
                                .bin = static_cast<std::uint8_t>(miss_bin(1.0 - density)),
                                .own_p = static_cast<float>(run.session_p[k])});
    }
  }
  summary.blocks = std::move(analysis.blocks);
}

double cohort_tolerance(const PriceSettings& settings, double most, double move_sd) {
  return std::min(most, 2.0 * std::hypot(settings.ratio_tolerance, move_sd));
}

bool enables(const Selection& selection, std::string_view code) {
  const Check* check = find_check(code);
  return check != nullptr && selection.enabled(check->info());
}

std::vector<std::string> concat(const std::vector<std::string>& a,
                                const std::vector<std::string>& b) {
  std::vector<std::string> out = a;
  out.insert(out.end(), b.begin(), b.end());
  return out;
}

}  // namespace

Engine::Engine(const Config& config, EngineOptions options, ResultSink& sink)
    : config_(config),
      options_(options),
      sink_(sink),
      calendar_(options.calendar != nullptr ? *options.calendar : default_calendar()),
      context_(options.context != nullptr ? *options.context : no_context()) {
  // The kinds whose results are held: those a cross-sectional check enabled under
  // the global selection, or under any profile's, applies to.
  const std::vector<std::string> select = concat(config.select, config.extend_select);
  std::vector<Selection> selections = {Selection(select, config.ignore)};
  for (const Profile& profile : config.profiles) {
    selections.emplace_back(concat(select, profile.select), concat(config.ignore, profile.ignore));
  }
  for (const Selection& selection : selections) {
    for (const char* code : {"DQ303", "DQ304", "DQ306", "DQ601", "DQ951", "DQ952"}) {
      if (!enables(selection, code)) {
        continue;
      }
      const Applies applies = find_check(code)->info().applies;
      for (const SeriesKind kind :
           {SeriesKind::kOhlcv, SeriesKind::kPoint, SeriesKind::kStatements}) {
        bool& hold = hold_for_.at(static_cast<std::size_t>(kind));
        hold = hold || applies_to(applies, kind);
      }
    }
  }
  market_days_ = context_.market.has_value() && enables(selections.front(), "DQ602");
  // A row of a context file belongs to no series' profile: the global selection.
  context_issues_ = !context_.issues.empty() && enables(selections.front(), "DQ109");
  if (std::find(hold_for_.begin(), hold_for_.end(), true) != hold_for_.end()) {
    cross_ = std::make_unique<CrossSection>(calendar_, config.cohort, config.severity,
                                            config.coverage, options.as_of, config.gap_report);
  }
  if (options_.threads > 1) {
    workers_.reserve(options_.threads);
    for (unsigned i = 0; i < options_.threads; ++i) {
      workers_.emplace_back([this] { worker_loop(); });
    }
  }
}

Engine::~Engine() {
  {
    const std::scoped_lock lock(mutex_);
    stopping_ = true;
  }
  work_ready_.notify_all();
  for (std::thread& worker : workers_) {
    if (worker.joinable()) {
      worker.join();
    }
  }
}

const Engine::Settings& Engine::settings_for(const Series& series) {
  const SeriesMeta* meta = context_.meta_for(series);
  std::string key = std::string{to_string(series.kind)};
  for (const Profile& profile : config_.profiles) {
    if (profile.matches(series, meta)) {
      key += "|" + profile.name;
    }
  }
  auto& slot = settings_[key];
  if (!slot) {
    slot = std::make_unique<Settings>();
    slot->integrity = config_.integrity;
    slot->coverage = config_.coverage;
    slot->price = config_.price;
    slot->statements = statements_for(config_, series, meta);
    std::vector<std::string> select = concat(config_.select, config_.extend_select);
    std::vector<std::string> ignore = config_.ignore;
    for (const Profile& profile : config_.profiles) {
      if (profile.matches(series, meta)) {
        select.insert(select.end(), profile.select.begin(), profile.select.end());
        ignore.insert(ignore.end(), profile.ignore.begin(), profile.ignore.end());
        profile.integrity.apply_to(slot->integrity);
        profile.coverage.apply_to(slot->coverage);
        profile.price.apply_to(slot->price);
      }
    }
    const Selection selection(select, ignore);
    const bool statements = series.kind == SeriesKind::kStatements;
    for (const Check* check : all_checks()) {
      const CheckInfo& info = check->info();
      if (!selection.enabled(info)) {
        continue;
      }
      // Statements and the other kinds share no check but DQ104 (ADR 0005): a
      // statements series takes no part in the bars' models or cross-sections.
      if (statements != (info.applies == Applies::kStatements) &&
          info.applies != Applies::kEveryKind) {
        continue;
      }
      if (info.code == "DQ301") {
        slot->missing_run = true;
      } else if (info.code == "DQ303") {
        slot->cohort = true;
      } else if (info.code == "DQ304") {
        slot->stale = true;
      } else if (info.code == "DQ601") {
        slot->cohort_move = true;
      } else if (info.code == "DQ951") {
        slot->revision_cohort = true;
      } else if (info.code == "DQ952") {
        slot->period_cohort = true;
      } else if (info.code == "DQ306") {
        slot->load_cohort = true;
      }
      if (info.code == "DQ301" || info.code == "DQ302" || info.code == "DQ303" ||
          info.code == "DQ304") {
        slot->coverage_model = true;
      }
      // The price checks, and the volume and stale checks that read its features.
      if ((info.code.starts_with("DQ2") && info.code != "DQ206") || info.code == "DQ401" ||
          info.code == "DQ402" || info.code == "DQ501" || info.code == "DQ601" ||
          (info.code.starts_with("DQ70") && info.code != "DQ705")) {
        slot->price_model = true;
      }
      if (info.code.starts_with("DQ91")) {
        slot->value_model = true;
      }
      if (info.code == "DQ921" || info.code == "DQ922") {
        slot->share_model = true;
      }
      if (info.cross_sectional ||
          (info.applies == Applies::kOhlcvOnly && series.kind != SeriesKind::kOhlcv)) {
        continue;
      }
      slot->checks.push_back(check);
    }
  }
  return *slot;
}

Engine::Processed Engine::process(Work& work) const {
  const Series& series = work.series;
  const Settings& settings = *work.settings;
  Processed out;
  SeriesResult& result = out.result;
  result.sequence = work.sequence;
  result.id = series.id;
  result.label = series.label;
  result.source = series.source;
  result.kind = series.kind;
  result.rows = series.size() + series.skipped_rows;  // the rows read

  const bool statements = series.kind == SeriesKind::kStatements;
  Frequency frequency = Frequency::kDaily;
  if (!statements) {
    frequency = settings.coverage.frequency == Frequency::kAuto ? infer_frequency(series.date)
                                                                : settings.coverage.frequency;
  }
  std::optional<StatementViews> views;
  if (statements) {
    views = build_statement_views(series, options_.as_of);
  }
  std::optional<CoverageAnalysis> analysis;
  if (frequency == Frequency::kDaily && settings.coverage_model) {
    analysis =
        analyze_coverage(series, calendar_, settings.coverage, config_.cohort.confident_density);
  }
  const SeriesActions* actions = context_.actions_for(series);
  const SeriesMeta* meta = context_.meta_for(series);
  std::optional<StatementValueAnalysis> values;
  if (statements && settings.value_model) {
    values = analyze_statement_values(series, *views, settings.statements,
                                      context_.have_items ? &context_.items : nullptr);
  }
  std::optional<StatementShareAnalysis> shares;
  if (statements && settings.share_model) {
    shares = analyze_statement_shares(series, *views, settings.statements, settings.price,
                                      context_.have_items ? &context_.items : nullptr,
                                      context_.actions_for(series), context_.have_actions);
  }
  std::optional<PriceAnalysis> price;
  if (settings.price_model) {
    price = analyze_prices(series, calendar_, settings.price,
                           {.bounds = settings.integrity.bounds,
                            .have_actions = context_.have_actions,
                            .actions = actions,
                            .tick_size = meta != nullptr ? meta->tick_size : std::nullopt,
                            .market = context_.market ? &*context_.market : nullptr,
                            .nav_priced = meta != nullptr && meta->nav_priced.value_or(false),
                            .cls = series_class(meta),
                            .trade_size = settings.coverage.trade_size});
  }
  const SeriesContext context{
      .series = series,
      .integrity = settings.integrity,
      .coverage = settings.coverage,
      .calendar = calendar_,
      .thresholds = config_.severity,
      .price = settings.price,
      .frequency = frequency,
      .analysis = analysis ? &*analysis : nullptr,
      .gap_report = config_.gap_report,
      .price_analysis = price ? &*price : nullptr,
      .have_actions = context_.have_actions,
      .actions = actions,
      .meta = meta,
      .statements = views ? &*views : nullptr,
      .statement_settings = &settings.statements,
      .items = context_.have_items ? &context_.items : nullptr,
      .values = values ? &*values : nullptr,
      .shares = shares ? &*shares : nullptr,
      .as_of = options_.as_of,
  };
  for (const Check* check : settings.checks) {
    check->run(context, result.violations);
  }

  CrossSummary& summary = out.summary;
  summary.cohort_move = settings.cohort_move;
  if (settings.cohort_move && price && price->applicable) {
    // DQ601: the scored moves near a clean split ratio, each with the DQ203 report
    // its siblings might make of it.
    const std::string peer_group = meta != nullptr ? meta->peer_group : std::string{};
    for (const PriceFinding& finding : price->findings) {
      const auto split = static_cast<std::size_t>(PriceHypothesis::kUnreportedSplit);
      // Not a move a split or a dividend on file explains (a fund family's year-end
      // distributions look like a family splitting together). A newest bar whose
      // fate is open takes part (DE-21): a family's split is clearest on its first
      // night, and its siblings are evidence the bars after it would give.
      const double explained =
          finding.posterior.at(static_cast<std::size_t>(PriceHypothesis::kExplainedSplit)) +
          finding.posterior.at(static_cast<std::size_t>(PriceHypothesis::kExplainedDividend)) +
          finding.posterior.at(static_cast<std::size_t>(PriceHypothesis::kPendingDistribution));
      if (finding.claimed || !finding.split || !finding.considered.at(split) || explained >= 0.5 ||
          std::fabs(std::log(finding.factor / finding.split->price_factor())) > 0.1) {
        continue;
      }
      PeerMove move;
      move.date = series.date[price->features.row[finding.bar]];
      move.ratio = finding.split->to_string();
      move.factor = finding.factor;
      move.series = series.display_name();
      move.id = series.id;
      move.peer_group = peer_group;
      move.posterior = finding.posterior;
      move.considered = finding.considered;
      move.provisional = finding.provisional;
      move.tolerance = cohort_tolerance(settings.price, config_.cohort.model.cohort.most_tolerance,
                                        price->move_sd[finding.bar]);
      move.market_like = finding.market_like();
      move.split = unreported_split_base(context, *price, finding);
      summary.moves.push_back(std::move(move));
    }
    // DQ601's base rate: each one-session move of a daily series, and those near a
    // split ratio, by its own tolerance.
    if (frequency == Frequency::kDaily && price->features.log_scale) {
      const PriceFeatures& f = price->features;
      for (std::size_t t = 1; t < f.size(); ++t) {
        if (f.elapsed[t] != 1) {
          continue;
        }
        const Date date = series.date[f.row[t]];
        summary.moved.push_back(date);
        const double r = std::log(series.close[f.row[t]] / series.close[f.row[t - 1]]);
        const double tolerance = cohort_tolerance(
            settings.price, config_.cohort.model.cohort.most_tolerance, price->move_sd[t]);
        for (const SplitRatio& ratio : settings.price.split_ratios) {
          const double off = std::fabs(r - std::log(ratio.price_factor()));
          if (off <= 3.0 * tolerance) {
            summary.band_moves.push_back({date, ratio.to_string(), off <= tolerance});
          }
        }
      }
    }
  }
  summarize_cohorts(series, settings.revision_cohort, settings.load_cohort,
                    config_.cohort.model.cohort.trading_share, result.violations, summary);
  summarize_holes(context, settings.period_cohort, summary);
  summary.cohort = settings.cohort;
  summary.stale = settings.stale;
  summary.coverage = settings.coverage;
  if (analysis && analysis->applicable) {
    summary.daily = true;
    summary.last = analysis->last;
    summary.tail_density = analysis->tail_density;
    summary.confident_ranges = std::move(analysis->confident_ranges);
    summary.confident_missing = std::move(analysis->confident_missing);
    if (settings.cohort) {
      summarize_misses(*analysis, settings.missing_run, summary);
      summary.load_group = load_group(meta, config_.cohort.by);
    }
  }
  return out;
}

namespace {

// DE-17: each bars or point-series report through its code's map, or capped at its
// ceiling without one ([calibration.codes], [calibration.ceiling]). The severity
// follows the new p_error but never rises above what the check set: a check's own
// caps (a pending finding, a thin series) hold. A report the map takes below
// `info` stays, at info: it was reported, and what it is worth is now said.
void calibrate_codes(std::vector<Violation>& violations, const CodeCalibration& calibration,
                     const SeverityThresholds& thresholds) {
  for (Violation& v : violations) {
    if (v.check == nullptr || v.rule || !CodeCalibration::applies(v.check->code)) {
      continue;
    }
    const double p = calibration.apply(v.check->code, v.p_error);
    if (p == v.p_error) {
      continue;
    }
    const Severity level = thresholds.for_probability(p).value_or(Severity::kInfo);
    v.severity = std::min(v.severity, level);
    if (calibration.mapped(v.check->code)) {
      v.message += "; calibrated P(error) = " + format_probability(p) + " (" +
                   std::string{v.check->code} + "'s map)";
    } else {
      v.message += "; P(error) held at " + format_probability(p) + " until " +
                   std::string{v.check->code} + " has a calibration map";
    }
    v.p_error = p;
  }
}

}  // namespace

void Engine::filter_and_send(SeriesResult&& result) {
  if (result.kind != SeriesKind::kStatements) {
    calibrate_codes(result.violations, config_.code_calibration, config_.severity);
  }
  drop_unreported(result);
  // By date (rows without one first, by line), then code. Stable, so a check's
  // own order breaks any remaining tie.
  std::stable_sort(result.violations.begin(), result.violations.end(),
                   [](const Violation& a, const Violation& b) {
                     if (a.date.has_value() != b.date.has_value()) {
                       return !a.date.has_value();
                     }
                     if (a.date && *a.date != *b.date) {
                       return *a.date < *b.date;
                     }
                     if (!a.date && a.line != b.line) {
                       return a.line < b.line;
                     }
                     // Statements: a finding on no one period first, then by
                     // statement, period type and version (a finding on a whole
                     // period before its versions'). Bars have no period.
                     if (a.period.has_value() != b.period.has_value()) {
                       return !a.period.has_value();
                     }
                     if (a.period) {
                       const auto key = [](const StatementPeriod& p) {
                         return std::tuple{p.statement, p.period_type, p.version.value_or(0)};
                       };
                       if (key(*a.period) != key(*b.period)) {
                         return key(*a.period) < key(*b.period);
                       }
                     }
                     return a.check->code < b.check->code;
                   });
  sink_.series_done(std::move(result));
}

void Engine::drop_unreported(SeriesResult& result) const {
  // --since keeps what is still active in the window: a violation spanning dates
  // (a stale feed, a gap, an era, a run) counts by its last date, so one that
  // began before the window and is still open stays reported, under its first
  // date. A caller deduplicating by that date sees one condition across runs.
  // A statement finding counts by when the versions it names became known (ADR
  // 0005): a restatement of an old period, loaded last night, is new.
  const bool statements = result.kind == SeriesKind::kStatements;
  std::erase_if(result.violations, [this, statements](const Violation& v) {
    if (v.severity < options_.min_severity) {
      return true;
    }
    if (!options_.since) {
      return false;
    }
    if (statements) {
      return v.known && *v.known < *options_.since;
    }
    return v.date && v.end_date.value_or(*v.date) < *options_.since;
  });
}

void Engine::deliver(Processed processed) {
  // Deliveries come in input order: once one series is held, so is every one after.
  if (!holding_ && hold_for_.at(static_cast<std::size_t>(processed.result.kind))) {
    holding_ = true;
  }
  if (holding_) {
    // The cross-section only removes, downgrades or adds violations, so what
    // would not be reported can go now: on a large input, most of what is held
    // is info (DQ502 carry bars) below --min-severity.
    drop_unreported(processed.result);
    processed.result.violations.shrink_to_fit();
    cross_->add(std::move(processed.summary));
    held_.push_back(std::move(processed.result));
    return;
  }
  filter_and_send(std::move(processed.result));
}

void Engine::submit(Series&& series) {
  if (series.kind == SeriesKind::kStatements) {
    saw_statements_ = true;
    if (!context_.meta.empty()) {
      seen_.insert(series.id);
    }
  }
  const Settings& settings = settings_for(series);
  Work work{next_sequence_++, std::move(series), &settings};
  if (workers_.empty()) {
    deliver(process(work));
    return;
  }
  {
    std::unique_lock lock(mutex_);
    // Bound what is held in memory: two series per worker, queued, being checked
    // or checked but waiting for an earlier one. Only this thread delivers, so it
    // delivers while it waits.
    while (in_flight_ >= 2 * workers_.size()) {
      result_ready_.wait(lock, [this] { return done_.contains(next_to_deliver_); });
      lock.unlock();
      deliver_ready();
      lock.lock();
    }
    ++in_flight_;
    queue_.push_back(std::move(work));
  }
  work_ready_.notify_one();
  deliver_ready();
}

void Engine::worker_loop() {
  while (true) {
    std::optional<Work> work;
    {
      std::unique_lock lock(mutex_);
      work_ready_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
      if (queue_.empty()) {
        return;  // stopping, nothing left
      }
      work.emplace(std::move(queue_.front()));
      queue_.pop_front();
    }
    Processed processed = process(*work);
    work.reset();  // free the series before taking the next
    {
      const std::scoped_lock lock(mutex_);
      done_.emplace(processed.result.sequence, std::move(processed));
    }
    result_ready_.notify_all();
  }
}

void Engine::deliver_ready() {
  while (true) {
    std::optional<Processed> processed;
    {
      const std::scoped_lock lock(mutex_);
      const auto it = done_.find(next_to_deliver_);
      if (it == done_.end()) {
        return;
      }
      processed.emplace(std::move(it->second));
      done_.erase(it);
      ++next_to_deliver_;
      --in_flight_;
    }
    deliver(std::move(*processed));
  }
}

void Engine::visit_meta_only() {
  if (!saw_statements_) {
    return;  // a bars input: the metadata's other series are not its business
  }
  for (const std::string& id : context_.meta_order) {
    if (seen_.contains(id)) {
      continue;
    }
    Series series;
    series.id = id;
    series.kind = SeriesKind::kStatements;
    submit(std::move(series));
  }
  seen_.clear();
}

void Engine::finish() {
  visit_meta_only();
  if (!workers_.empty()) {
    while (true) {
      {
        std::unique_lock lock(mutex_);
        result_ready_.wait(lock, [this] {
          return next_to_deliver_ == next_sequence_ || done_.contains(next_to_deliver_);
        });
        if (next_to_deliver_ == next_sequence_) {
          break;
        }
      }
      deliver_ready();
    }
  }
  std::vector<Violation> cohort;
  if (holding_) {
    cohort = cross_->finalize(held_);
    for (SeriesResult& result : held_) {
      filter_and_send(std::move(result));
    }
    held_.clear();
  }
  if (context_issues_) {
    for (const ContextIssue& issue : context_.issues) {
      SeriesResult result;
      result.sequence = next_sequence_;
      result.id = issue.series;
      result.source = issue.source;
      result.from_context = true;
      result.violations.push_back(bad_context_row(issue));
      filter_and_send(std::move(result));
    }
  }
  if (market_days_ && context_.market) {
    std::vector<Violation> days =
        market_days(context_.market.value(), calendar_, config_.price.model.price);
    cohort.insert(cohort.end(), std::make_move_iterator(days.begin()),
                  std::make_move_iterator(days.end()));
  }
  if (!cohort.empty()) {
    SeriesResult cross;
    cross.sequence = next_sequence_;
    cross.cross_sectional = true;
    cross.source = calendar_.description();
    cross.violations = std::move(cohort);
    filter_and_send(std::move(cross));
  }
}

std::optional<Date> Engine::as_of() const { return cross_ ? cross_->as_of() : std::nullopt; }

}  // namespace dorq
