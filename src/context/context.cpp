#include "context/context.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "core/text.hpp"
#include "dorq/number.hpp"
#include "io/csv.hpp"
#include "io/input_error.hpp"

namespace dorq {
namespace {

using Row = std::span<const std::string_view>;

// An error that already names the file and line.
class TableError : public InputError {
 public:
  using InputError::InputError;
};
using RowFn = std::function<void(Row fields, std::uint32_t line)>;
using HeaderFn = std::function<void(const std::vector<std::string>& names, std::uint32_t line)>;

// Reads a CSV or TSV table: the delimiter is whichever of tab and comma the
// header line has more of.
void read_table(std::istream& in, const std::string& source, const HeaderFn& on_header,
                const RowFn& on_row) {
  std::ostringstream buffer;
  buffer << in.rdbuf();
  const std::string text = buffer.str();
  const std::string_view first_line = std::string_view{text}.substr(0, text.find('\n'));
  const char delimiter = std::count(first_line.begin(), first_line.end(), '\t') >
                                 std::count(first_line.begin(), first_line.end(), ',')
                             ? '\t'
                             : ',';
  bool have_header = false;
  CsvParser parser(delimiter);
  const CsvParser::RecordFn on_record = [&](Row fields, std::uint32_t line) {
    if (!have_header) {
      on_header(std::vector<std::string>(fields.begin(), fields.end()), line);
      have_header = true;
      return;
    }
    on_row(fields, line);
  };
  try {
    parser.feed(text, on_record);
    parser.finish(on_record);
  } catch (const TableError&) {
    throw;
  } catch (const InputError& error) {
    throw InputError(source + ": " + error.what());
  }
  if (!have_header) {
    throw InputError(source + " is empty");
  }
}

[[noreturn]] void fail(const std::string& source, std::uint32_t line, const std::string& what) {
  throw TableError(source + (line > 0 ? " line " + std::to_string(line) : "") + ": " + what);
}

std::string_view cell(Row fields, int col) {
  return col >= 0 && static_cast<std::size_t>(col) < fields.size()
             ? trim(fields[static_cast<std::size_t>(col)])
             : std::string_view{};
}

constexpr std::array<std::string_view, 5> kSeries = {"series", "securityid", "id", "symbol",
                                                     "ticker"};

// A field that should hold a positive number: its value (nullopt for an empty
// cell), or else what is wrong with it.
struct Positive {
  std::optional<double> value;
  std::string problem;  // empty when the field is usable
};

Positive positive(Row fields, int col, std::string_view what) {
  const std::string_view text = cell(fields, col);
  const ParsedNumber number = parse_number(text);
  if (number.status == ParsedNumber::Status::kMissing) {
    return {};
  }
  if (number.status != ParsedNumber::Status::kOk || !(number.value > 0.0)) {
    return {
        .value = std::nullopt,
        .problem = std::string{what} + " \"" + std::string{text} + "\" is not a positive number"};
  }
  return {.value = number.value, .problem = {}};
}

// What a ContextIssue names its file by (see there).
std::string file_name(const std::string& source) {
  return std::filesystem::path(source).filename().string();
}

}  // namespace

std::string SplitAction::ratio_text() const {
  return format_number(numerator) + ":" + format_number(denominator);
}

std::optional<double> MarketSeries::log_level_on(Date when) const {
  const auto it = std::upper_bound(date.begin(), date.end(), when);
  if (it == date.begin()) {
    return std::nullopt;
  }
  return log_level[static_cast<std::size_t>(it - date.begin()) - 1];
}

const SeriesActions* Context::actions_for(const Series& series) const {
  if (auto it = actions.find(series.id); it != actions.end()) {
    return &it->second;
  }
  if (!series.label.empty()) {
    if (auto it = actions.find(series.label); it != actions.end()) {
      return &it->second;
    }
  }
  return nullptr;
}

const SeriesMeta* Context::meta_for(const Series& series) const {
  if (auto it = meta.find(series.id); it != meta.end()) {
    return &it->second;
  }
  if (!series.label.empty()) {
    if (auto it = meta.find(series.label); it != meta.end()) {
      return &it->second;
    }
  }
  return nullptr;
}

const LineItem* Context::item(std::string_view column) const {
  const auto it = std::find_if(items.begin(), items.end(), [column](const LineItem& item) {
    return iequals(item.column, column);
  });
  return it != items.end() ? &*it : nullptr;
}

std::vector<std::string> Context::item_names() const {
  std::vector<std::string> names;
  names.reserve(items.size());
  for (const LineItem& item : items) {
    names.push_back(item.column);
  }
  return names;
}

namespace {

// One usable row of an actions file.
struct ActionRow {
  std::string series;
  std::optional<SplitAction> split;
  std::optional<DividendAction> dividend;
  bool added_by_repair = false;  // --restore-actions: a row the repair added
};

// Reads an actions table, handing each usable row to `on_row`; rows that cannot be
// used go to `context.issues`.
void read_action_rows(std::istream& in, const std::string& source, Context& context,
                      const std::function<void(ActionRow&&)>& on_row) {
  constexpr std::array<std::string_view, 4> kDate = {"exdate", "date", "effectivedate",
                                                     "tradedate"};
  constexpr std::array<std::string_view, 3> kType = {"type", "actiontype", "kind"};
  constexpr std::array<std::string_view, 2> kNumerator = {"numerator", "splitnumerator"};
  constexpr std::array<std::string_view, 2> kDenominator = {"denominator", "splitdenominator"};
  constexpr std::array<std::string_view, 3> kAmount = {"amount", "dividendamount", "dividend"};
  constexpr std::array<std::string_view, 1> kAdded = {"addedbyrepair"};
  int series_col = -1;
  int date_col = -1;
  int type_col = -1;
  int numerator_col = -1;
  int denominator_col = -1;
  int amount_col = -1;
  int added_col = -1;
  const std::string name = file_name(source);
  read_table(
      in, source,
      [&](const std::vector<std::string>& names, std::uint32_t line) {
        series_col = find_column(names, kSeries);
        date_col = find_column(names, kDate);
        type_col = find_column(names, kType);
        numerator_col = find_column(names, kNumerator);
        denominator_col = find_column(names, kDenominator);
        amount_col = find_column(names, kAmount);
        added_col = find_column(names, kAdded);
        if (series_col < 0 || date_col < 0 || type_col < 0) {
          fail(source, line,
               "an actions file needs series, ex_date and type columns (or security_id, "
               "ex_date and action_type)");
        }
      },
      [&](Row fields, std::uint32_t line) {
        // A row that cannot be used is skipped and reported (DQ109): one bad row
        // must not cost the run every other check.
        ActionRow row;
        row.series = std::string{cell(fields, series_col)};
        const std::string_view date_text = cell(fields, date_col);
        const auto date = parse_date(date_text);
        const auto skip = [&](const std::string& what) {
          context.issues.push_back({.series = row.series,
                                    .source = name,
                                    .line = line,
                                    .date = date,
                                    .severity = Severity::kError,
                                    .message = what + "; the row is skipped"});
        };
        if (row.series.empty()) {
          skip("the series is empty");
          return;
        }
        if (!date) {
          skip("ex_date \"" + std::string{date_text} + "\" is not a date");
          return;
        }
        if (const std::string_view added = cell(fields, added_col); !added.empty()) {
          if (!parse_bool(added, row.added_by_repair)) {
            skip("added_by_repair \"" + std::string{added} + "\" is not true or false");
            return;
          }
        }
        const std::string type = normalize_name(cell(fields, type_col));
        if (type == "split") {
          const Positive numerator = positive(fields, numerator_col, "numerator");
          const Positive denominator = positive(fields, denominator_col, "denominator");
          if (!numerator.problem.empty() || !denominator.problem.empty()) {
            skip(numerator.problem.empty() ? denominator.problem : numerator.problem);
            return;
          }
          if (!numerator.value || !denominator.value) {
            skip("a split needs a numerator and a denominator");
            return;
          }
          row.split = SplitAction{*date, *numerator.value, *denominator.value, line};
        } else if (type == "dividend") {
          // Any number: a zero or negative amount is DQ705's to report, not an
          // unusable row. fafnir's core.corporate_action allows a zero.
          const std::string_view text = cell(fields, amount_col);
          const ParsedNumber amount = parse_number(text);
          if (amount.status == ParsedNumber::Status::kMissing) {
            skip("a dividend needs an amount");
            return;
          }
          if (amount.status != ParsedNumber::Status::kOk) {
            skip("amount \"" + std::string{text} + "\" is not a number");
            return;
          }
          row.dividend = DividendAction{*date, amount.value, line};
        } else {
          skip("type \"" + std::string{cell(fields, type_col)} + "\" is not split or dividend");
          return;
        }
        on_row(std::move(row));
      });
}

void sort_actions(Context& context) {
  for (auto& [id, actions] : context.actions) {
    std::stable_sort(
        actions.splits.begin(), actions.splits.end(),
        [](const SplitAction& a, const SplitAction& b) { return a.ex_date < b.ex_date; });
    std::stable_sort(
        actions.dividends.begin(), actions.dividends.end(),
        [](const DividendAction& a, const DividendAction& b) { return a.ex_date < b.ex_date; });
  }
}

}  // namespace

void read_actions(std::istream& in, const std::string& source, Context& context) {
  context.have_actions = true;
  read_action_rows(in, source, context, [&context](const ActionRow& row) {
    SeriesActions& actions = context.actions[row.series];
    if (row.split) {
      actions.splits.push_back(*row.split);
    } else if (row.dividend) {
      actions.dividends.push_back(*row.dividend);
    }
  });
  sort_actions(context);
}

void restore_actions(std::istream& in, const std::string& source, Context& context) {
  context.have_actions = true;
  std::vector<ActionRow> rows;
  read_action_rows(in, source, context,
                   [&rows](ActionRow&& row) { rows.push_back(std::move(row)); });
  // Every key the file names (series, ex-date and type) is taken out first, so the
  // file's rows for a key replace the --actions rows for it, however many of each.
  for (const ActionRow& row : rows) {
    const auto it = context.actions.find(row.series);
    if (it == context.actions.end()) {
      continue;
    }
    if (row.split) {
      std::erase_if(it->second.splits,
                    [&row](const SplitAction& s) { return s.ex_date == row.split->ex_date; });
    } else if (row.dividend) {
      std::erase_if(it->second.dividends,
                    [&row](const DividendAction& d) { return d.ex_date == row.dividend->ex_date; });
    }
  }
  for (const ActionRow& row : rows) {
    if (row.added_by_repair) {
      continue;  // not on file before the repair
    }
    SeriesActions& actions = context.actions[row.series];
    if (row.split) {
      actions.splits.push_back(*row.split);
    } else if (row.dividend) {
      actions.dividends.push_back(*row.dividend);
    }
  }
  sort_actions(context);
}

namespace {

// The meta's columns for a security's trading life and its statements (DQ94x).
struct LifeColumns {
  int currency = -1;
  int first = -1;
  int last = -1;
  int active = -1;
  int is_delisted = -1;
  int delisted = -1;
  int sector = -1;
  int industry = -1;
  int expected = -1;
  int first_quarter = -1;
};

// "3", "-1" or "2x": a fund's daily multiple of its index (DE-32).
void read_leverage(std::string_view text, SeriesMeta& meta,
                   const std::function<void(const std::string&)>& note) {
  const bool suffix = text.ends_with('x') || text.ends_with('X');
  const ParsedNumber number = parse_number(suffix ? text.substr(0, text.size() - 1) : text);
  if (number.status == ParsedNumber::Status::kMissing) {
    return;
  }
  constexpr double kMost = 10.0;
  if (number.status != ParsedNumber::Status::kOk || number.value == 0.0 ||
      std::fabs(number.value) > kMost) {
    note("leverage \"" + std::string{text} +
         "\" is not a multiple between -10 and 10, other than 0; it is left unset");
    return;
  }
  meta.leverage = number.value;
}

void read_life(Row fields, const LifeColumns& c, SeriesMeta& meta,
               const std::function<void(const std::string&)>& note) {
  std::string currency{cell(fields, c.currency)};
  std::transform(currency.begin(), currency.end(), currency.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
  meta.currency = std::move(currency);
  // A timestamp is read as its day.
  const auto date = [&](int col, const char* what) -> std::optional<Date> {
    const std::string_view text = cell(fields, col);
    if (text.empty()) {
      return std::nullopt;
    }
    const std::optional<Date> d = parse_date(text.substr(0, 10));
    if (!d) {
      note(std::string{what} + " \"" + std::string{text} + "\" is not a date; it is left unset");
    }
    return d;
  };
  const auto flag = [&](int col, const char* what) -> std::optional<bool> {
    const std::string_view text = cell(fields, col);
    bool value = false;
    if (text.empty()) {
      return std::nullopt;
    }
    if (parse_bool(text, value)) {
      return value;
    }
    note(std::string{what} + " \"" + std::string{text} +
         "\" is not true or false; it is left unset");
    return std::nullopt;
  };
  meta.first_trade = date(c.first, "first_trade_date");
  meta.last_trade = date(c.last, "last_trade_date");
  meta.delisted = date(c.delisted, "delisted_date");
  meta.active = flag(c.active, "active");
  if (!meta.active) {
    if (const std::optional<bool> gone = flag(c.is_delisted, "is_delisted")) {
      meta.active = !*gone;
    }
  }
  meta.sector = std::string{cell(fields, c.sector)};
  meta.industry = std::string{cell(fields, c.industry)};
  meta.statements_expected = flag(c.expected, "statements_expected");
  if (!meta.statements_expected && c.first_quarter >= 0) {
    // fafnir's vendor master: the first fiscal quarter with fundamentals, or none.
    meta.statements_expected = !cell(fields, c.first_quarter).empty();
  }
}

}  // namespace

void read_meta(std::istream& in, const std::string& source, Context& context) {
  constexpr std::array<std::string_view, 2> kAssetType = {"assettype", "type"};
  constexpr std::array<std::string_view, 2> kNav = {"navpriced", "nav"};
  constexpr std::array<std::string_view, 2> kTick = {"ticksize", "tick"};
  constexpr std::array<std::string_view, 2> kPeer = {"peergroup", "family"};
  constexpr std::array<std::string_view, 2> kLeverage = {"leverage", "leveragefactor"};
  constexpr std::array<std::string_view, 3> kExchange = {"exchange", "exchangecode", "mic"};
  // fafnir's core.security and core.vendor_security names beside dorq's.
  constexpr std::array<std::string_view, 3> kCurrency = {"currency", "tradingcurrency",
                                                         "tradecurrency"};
  constexpr std::array<std::string_view, 4> kFirstTrade = {"firsttradedate", "firstpricedate",
                                                           "firsttrade", "ipodate"};
  constexpr std::array<std::string_view, 3> kLastTrade = {"lasttradedate", "lastpricedate",
                                                          "lasttrade"};
  constexpr std::array<std::string_view, 3> kActive = {"active", "isactivelytrading", "isactive"};
  constexpr std::array<std::string_view, 1> kIsDelisted = {"isdelisted"};
  constexpr std::array<std::string_view, 3> kDelisted = {"delisteddate", "delistedon",
                                                         "delistdate"};
  constexpr std::array<std::string_view, 2> kSector = {"sector", "sectorname"};
  constexpr std::array<std::string_view, 2> kIndustry = {"industry", "industryname"};
  constexpr std::array<std::string_view, 2> kExpected = {"statementsexpected", "hasstatements"};
  constexpr std::array<std::string_view, 1> kFirstQuarter = {"firstquarter"};
  int series_col = -1;
  int asset_col = -1;
  int nav_col = -1;
  int tick_col = -1;
  int peer_col = -1;
  int leverage_col = -1;
  int exchange_col = -1;
  int currency_col = -1;
  int first_col = -1;
  int last_col = -1;
  int active_col = -1;
  int is_delisted_col = -1;
  int delisted_col = -1;
  int sector_col = -1;
  int industry_col = -1;
  int expected_col = -1;
  int first_quarter_col = -1;
  context.have_meta = true;
  const std::string name = file_name(source);
  read_table(
      in, source,
      [&](const std::vector<std::string>& names, std::uint32_t line) {
        series_col = find_column(names, kSeries);
        asset_col = find_column(names, kAssetType);
        nav_col = find_column(names, kNav);
        tick_col = find_column(names, kTick);
        peer_col = find_column(names, kPeer);
        leverage_col = find_column(names, kLeverage);
        exchange_col = find_column(names, kExchange);
        currency_col = find_column(names, kCurrency);
        first_col = find_column(names, kFirstTrade);
        last_col = find_column(names, kLastTrade);
        active_col = find_column(names, kActive);
        is_delisted_col = find_column(names, kIsDelisted);
        delisted_col = find_column(names, kDelisted);
        sector_col = find_column(names, kSector);
        industry_col = find_column(names, kIndustry);
        expected_col = find_column(names, kExpected);
        first_quarter_col = find_column(names, kFirstQuarter);
        if (series_col < 0) {
          fail(source, line, "a metadata file needs a series column (or security_id)");
        }
      },
      [&](Row fields, std::uint32_t line) {
        // As for actions, what cannot be used is reported (DQ109) and the run
        // goes on: at warn, since a series loses no more than a profile match
        // or its tick.
        const std::string id{cell(fields, series_col)};
        const auto note = [&](const std::string& what) {
          context.issues.push_back({.series = id,
                                    .source = name,
                                    .line = line,
                                    .date = std::nullopt,
                                    .severity = Severity::kWarn,
                                    .message = what});
        };
        if (id.empty()) {
          note("the series is empty; the row is skipped");
          return;
        }
        if (context.meta.contains(id)) {
          note("series \"" + id + "\" appears twice; the row is skipped, and the first kept");
          return;
        }
        SeriesMeta meta;
        meta.asset_type = normalize_name(cell(fields, asset_col));
        if (const std::string_view nav = cell(fields, nav_col); !nav.empty()) {
          bool value = false;
          if (parse_bool(nav, value)) {
            meta.nav_priced = value;
          } else {
            note("nav_priced \"" + std::string{nav} + "\" is not true or false; it is left unset");
          }
        }
        const Positive tick = positive(fields, tick_col, "tick_size");
        if (tick.problem.empty()) {
          meta.tick_size = tick.value;
        } else {
          note(tick.problem + "; it is left unset");
        }
        read_leverage(cell(fields, leverage_col), meta, note);
        meta.peer_group = std::string{cell(fields, peer_col)};
        meta.exchange = std::string{cell(fields, exchange_col)};
        read_life(fields,
                  {currency_col, first_col, last_col, active_col, is_delisted_col, delisted_col,
                   sector_col, industry_col, expected_col, first_quarter_col},
                  meta, note);
        context.meta.emplace(id, std::move(meta));
        context.meta_order.push_back(id);
      });
}

void read_items(std::istream& in, const std::string& source, Context& context) {
  constexpr std::array<std::string_view, 4> kColumn = {"column", "columnname", "item", "itemname"};
  constexpr std::array<std::string_view, 1> kStatement = {"statement"};
  constexpr std::array<std::string_view, 2> kClass = {"itemclass", "class"};
  constexpr std::array<std::string_view, 2> kSign = {"signconvention", "sign"};
  constexpr std::array<std::string_view, 2> kSubtotal = {"issubtotal", "subtotal"};
  int column_col = -1;
  int statement_col = -1;
  int class_col = -1;
  int sign_col = -1;
  int subtotal_col = -1;
  context.have_items = true;
  const std::string name = file_name(source);
  read_table(
      in, source,
      [&](const std::vector<std::string>& names, std::uint32_t line) {
        column_col = find_column(names, kColumn);
        statement_col = find_column(names, kStatement);
        class_col = find_column(names, kClass);
        sign_col = find_column(names, kSign);
        subtotal_col = find_column(names, kSubtotal);
        if (column_col < 0 || statement_col < 0 || class_col < 0 || sign_col < 0) {
          fail(source, line,
               "an items file needs column, statement, item_class and sign_convention columns "
               "(as ref.statement_line_item has them)");
        }
      },
      [&](Row fields, std::uint32_t line) {
        // An item left out is a column the statements' checks do not read: at
        // error, as for a split on file.
        const std::string column{cell(fields, column_col)};
        const auto skip = [&](const std::string& what, Severity severity) {
          context.issues.push_back({.series = {},
                                    .source = name,
                                    .line = line,
                                    .date = std::nullopt,
                                    .severity = severity,
                                    .message = what});
        };
        if (column.empty()) {
          skip("the item's column is empty; the row is skipped", Severity::kError);
          return;
        }
        if (context.item(column) != nullptr) {
          skip("item \"" + column + "\" appears twice; the row is skipped, and the first kept",
               Severity::kWarn);
          return;
        }
        const std::string_view statement_text = cell(fields, statement_col);
        const std::string_view class_text = cell(fields, class_col);
        const std::string_view sign_text = cell(fields, sign_col);
        const auto statement = parse_statement(statement_text);
        const auto item_class = parse_item_class(class_text);
        const auto sign = parse_sign_convention(sign_text);
        std::string problem;
        if (!statement) {
          problem = "statement \"" + std::string{statement_text} +
                    "\" is not income, balance_sheet or cash_flow";
        } else if (!item_class) {
          problem = "item_class \"" + std::string{class_text} +
                    "\" is not flow, stock, share_count, per_share or memo";
        } else if (!sign) {
          problem = "sign_convention \"" + std::string{sign_text} +
                    "\" is not positive_is_inflow, positive_is_outflow or signed";
        }
        if (!problem.empty()) {
          skip("item \"" + column + "\": " + problem + "; the row is skipped", Severity::kError);
          return;
        }
        LineItem item{.column = column,
                      .statement = *statement,
                      .item_class = *item_class,
                      .sign = *sign,
                      .is_subtotal = false,
                      .line = line};
        if (const std::string_view subtotal = cell(fields, subtotal_col); !subtotal.empty()) {
          if (!parse_bool(subtotal, item.is_subtotal)) {
            skip("item \"" + column + "\": is_subtotal \"" + std::string{subtotal} +
                     "\" is not true or false; it is left false",
                 Severity::kWarn);
          }
        }
        context.items.push_back(std::move(item));
      });
}

MarketSeries make_market(const Series& series) {
  MarketSeries market;
  market.name = series.display_name();
  for (std::size_t i = 0; i < series.size(); ++i) {
    const double value = series.close[i];
    if (!std::isfinite(value) || value <= 0.0 ||
        (!market.date.empty() && market.date.back() == series.date[i])) {
      continue;
    }
    market.date.push_back(series.date[i]);
    market.log_level.push_back(std::log(value));
  }
  if (market.date.size() < 2) {
    throw InputError(series.source + ": the market series needs at least two positive values");
  }
  return market;
}

}  // namespace dorq
