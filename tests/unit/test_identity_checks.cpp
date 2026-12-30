// M9, DR-0905: DQ903 identity-break and DQ904 period-tie, through the CLI, and the
// [statements] settings they read (explained_by, cash_tie, restricted cash).

#include <algorithm>
#include <array>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <doctest/doctest.h>

#include "config/config.hpp"
#include "dorq/date.hpp"
#include "test_support.hpp"

using dorq::test::contains;
using dorq::test::count_matching;
using dorq::test::Result;
using dorq::test::run_in;
using dorq::test::TempDir;
using dorq::test::write_file;

namespace {

// The lines of `text` that hold `needle`.
std::vector<std::string> lines_with(const std::string& text, const std::string& needle) {
  std::vector<std::string> out;
  std::istringstream in(text);
  for (std::string line; std::getline(in, line);) {
    if (contains(line, needle)) {
      out.push_back(line);
    }
  }
  return out;
}

std::string field_of(const std::string& line, const std::string& name) {
  const std::string open = "\"" + name + "\":\"";
  const auto from = line.find(open);
  if (from == std::string::npos) {
    return {};
  }
  const auto start = from + open.size();
  return line.substr(start, line.find('"', start) - start);
}

// A JSON Lines record's record_key, as written.
std::string record_key(const std::string& line) {
  const auto at = line.find(R"("record_key":)");
  return at == std::string::npos ? std::string{}
                                 : line.substr(at + 13, line.find('}', at) - at - 12);
}

// "SERIES {record_key}" of each report of `code`, sorted.
std::vector<std::string> reports_of(const std::string& out, const std::string& code) {
  std::vector<std::string> got;
  for (const std::string& line : lines_with(out, R"("code":")" + code + "\"")) {
    got.push_back(field_of(line, "series") + " " + record_key(line));
  }
  std::sort(got.begin(), got.end());
  return got;
}

// The report of `code` on `series` whose record_key holds `needle`.
std::string report(const std::string& out, const std::string& code, const std::string& series,
                   const std::string& needle) {
  for (const std::string& line : lines_with(out, R"("code":")" + code + "\"")) {
    if (field_of(line, "series") == series && contains(record_key(line), needle)) {
      return line;
    }
  }
  return {};
}

constexpr std::array<const char*, 5> kQuarters{"2010-03-31", "2010-06-30", "2010-09-30",
                                               "2010-12-31", "2011-03-31"};

// ---------------------------------------------------------------------------
// DQ903

constexpr const char* kIdentityHeader =
    "security_id,statement,period_type,fiscal_date,fiscal_year,fiscal_period,version_no,"
    "known_from,known_to,knowledge_source,filing_date,total_assets,total_liabilities,"
    "total_equity_parent,net_income_noncontrolling\n";

// "Q3" for a quarter ending in September.
std::string quarter_of(const std::string& date) {
  return "Q" + std::to_string(std::stoi(date.substr(5, 2)) / 3);
}

// A quarterly balance sheet, version 1 unless `version` says otherwise.
std::string sheet(const std::string& id, const std::string& date, const std::string& assets,
                  const std::string& liabilities, const std::string& equity,
                  const std::string& version = "1,2013-01-01,") {
  return id + ",balance_sheet,quarter," + date + "," + date.substr(0, 4) + "," + quarter_of(date) +
         "," + version + ",,," + assets + "," + liabilities + "," + equity + ",\n";
}

// Five quarters that hold (10bn = 6bn + 4bn), but where `odd` replaces one.
std::string five_quarters(const std::string& id, std::size_t at, const std::string& odd) {
  std::string text;
  for (std::size_t q = 0; q < 5; ++q) {
    text += q == at ? odd : sheet(id, kQuarters.at(q), "10000000000", "6000000000", "4000000000");
  }
  return text;
}

std::string identity_rows() {
  std::string text = kIdentityHeader;
  // A field error: total_liabilities in thousands in one quarter.
  text += five_quarters("FIELD", 2,
                        sheet("FIELD", kQuarters.at(2), "10000000000", "6000000", "4000000000"));
  // ... and equity with its sign flipped.
  text += five_quarters("SIGN", 1,
                        sheet("SIGN", kQuarters.at(1), "10000000000", "6000000000", "-4000000000"));
  // Structural: the same gap (say, temporary equity) in every quarter.
  for (const char* q : kQuarters) {
    text += sheet("STRUCT", q, "10000000000", "6000000000", "3700000000");
  }
  // One quarter's gap, with noncontrolling interests reported in it.
  text += five_quarters("NCI", 2,
                        sheet("NCI", kQuarters.at(2), "10000000000", "6000000000", "3750000000"));
  text += "NCI,income,quarter,2010-09-30,2010,,1,2013-01-01,,,,,,,50000000\n";
  // A reclassification: v1 breaks, and v2, with the same total, holds.
  text += five_quarters("RECLASS", 2,
                        sheet("RECLASS", kQuarters.at(2), "10000000000", "6300000000", "4000000000",
                              "1,2013-01-01,2013-06-01") +
                            sheet("RECLASS", kQuarters.at(2), "10000000000", "6000000000",
                                  "4000000000", "2,2013-06-01,"));
  // Unexplained: one quarter's gap that no term gives; and a NULL term, not judged.
  text += five_quarters(
      "UNEXPL", 2, sheet("UNEXPL", kQuarters.at(2), "10000000000", "6000000000", "3700000000"));
  text += sheet("UNEXPL", "2011-06-30", "10000000000", "1", "");
  return text;
}

constexpr const char* kIdentityConfig =
    "[statements]\n"
    "[statements.identities]\n"
    "balance_sheet = \"total_assets = total_liabilities + total_equity_parent\"\n"
    "[statements.explained_by]\n"
    "balance_sheet = [\"net_income_noncontrolling\"]\n";

// ---------------------------------------------------------------------------
// DQ904

constexpr const char* kTieHeader =
    "security_id,statement,period_type,fiscal_date,fiscal_year,fiscal_period,version_no,"
    "known_from,known_to,knowledge_source,filing_date,cash_and_equivalents,net_change_in_cash,"
    "revenue,cost_of_revenue\n";

std::string tie_row(const std::string& id, const std::string& statement, const std::string& type,
                    const std::string& date, const std::string& fiscal_year,
                    const std::string& items) {
  return id + "," + statement + "," + type + "," + date + "," + fiscal_year + ",,1,2020-01-01,,,," +
         items + "\n";
}

std::string cash(const std::string& id, const std::string& date, const std::string& balance) {
  return tie_row(id, "balance_sheet", "quarter", date, date.substr(0, 4), balance + ",,,");
}

std::string flow(const std::string& id, const std::string& date, const std::string& change) {
  return tie_row(id, "cash_flow", "quarter", date, date.substr(0, 4), "," + change + ",,");
}

std::string income(const std::string& id, const std::string& type, const std::string& date,
                   const std::string& fiscal_year, const std::string& revenue) {
  // Cost of revenue is 500M a quarter, and 2bn a year.
  return tie_row(id, "income", type, date, fiscal_year,
                 ",," + revenue + (type == "annual" ? ",2000000000" : ",500000000"));
}

std::string tie_rows() {
  std::string text = kTieHeader;
  // One cash flow off: the change since 2010-03-31 is 100M, the flow says 300M. A
  // balance sheet nine months after the last is beyond the spacing, so not tied.
  text += cash("CASH", "2009-12-31", "1000000000");
  const std::array<const char*, 4> balances{"1100000000", "1200000000", "1300000000", "1400000000"};
  for (std::size_t q = 0; q < 4; ++q) {
    text += cash("CASH", kQuarters.at(q), balances.at(q));
    text += flow("CASH", kQuarters.at(q), q == 1 ? "300000000" : "100000000");
  }
  text += cash("CASH", "2011-09-30", "5000000000");
  text += flow("CASH", "2011-09-30", "100000000");
  // One balance sheet's cash out of line with both flows around it: one report.
  text += cash("PAIR", "2009-12-31", "1000000000");
  for (std::size_t q = 0; q < 4; ++q) {
    text += cash("PAIR", kQuarters.at(q), q == 1 ? "1500000000" : balances.at(q));
    text += flow("PAIR", kQuarters.at(q), "100000000");
  }
  // Restricted cash: a 5% gap is a break in 2017, and within its share from 2018.
  const std::array<std::pair<const char*, const char*>, 5> restricted{
      {{"2017-06-30", ""},
       {"2017-09-30", "0"},
       {"2017-12-31", "50000000"},
       {"2018-03-31", "50000000"},
       {"2018-06-30", "-50000000"}}};
  for (const auto& [date, change] : restricted) {
    text += cash("RESTR", date, "1000000000");
    if (std::string{change}.empty()) {
      continue;
    }
    text += flow("RESTR", date, change);
  }
  // FY2010: Q3's revenue stored twice over. FY2011: the year is wrong.
  const std::array<const char*, 4> fy2010{"1000000000", "1100000000", "2400000000", "1300000000"};
  const std::array<const char*, 4> fy2011{"1000000000", "1050000000", "1100000000", "1150000000"};
  const std::array<const char*, 4> q2011{"2011-03-31", "2011-06-30", "2011-09-30", "2011-12-31"};
  for (std::size_t q = 0; q < 4; ++q) {
    text += income("QSUM", "quarter", kQuarters.at(q), "2010", fy2010.at(q));
    text += income("QSUM", "quarter", q2011.at(q), "2011", fy2011.at(q));
  }
  text += income("QSUM", "annual", "2010-12-31", "2010", "4600000000");
  text += income("QSUM", "annual", "2011-12-31", "2011", "5300000000");
  // Six years that sum, so that the series' history shows its quarters do (DE-11).
  for (int year = 2014; year <= 2019; ++year) {
    const std::string fy = std::to_string(year);
    for (const char* end : {"-03-31", "-06-30", "-09-30", "-12-31"}) {
      text += income("QSUM", "quarter", fy + end, fy, "1000000000");
    }
    text += income("QSUM", "annual", fy + "-12-31", fy, "4000000000");
  }
  // fafnir#217's shape: a change of fiscal year leaves FY2012 with two years in
  // force, a transition period and the year. Not judged, though nothing sums.
  for (const char* date : {"2012-03-31", "2012-06-30", "2012-09-30", "2012-12-31"}) {
    text += income("QSUM", "quarter", date, "2012", "1000000000");
  }
  text += income("QSUM", "annual", "2012-06-30", "2012", "9000000000");
  text += income("QSUM", "annual", "2012-12-31", "2012", "9000000000");
  // FY2013 has three quarters: not judged.
  for (const char* date : {"2013-03-31", "2013-06-30", "2013-09-30"}) {
    text += income("QSUM", "quarter", date, "2013", "1000000000");
  }
  text += income("QSUM", "annual", "2013-12-31", "2013", "9000000000");
  return text;
}

constexpr const char* kTieItems =
    "column,statement,item_class,sign_convention,is_subtotal\n"
    "cash_and_equivalents,balance_sheet,stock,signed,false\n"
    "net_change_in_cash,cash_flow,flow,signed,true\n"
    "revenue,income,flow,positive_is_inflow,false\n"
    "cost_of_revenue,income,flow,positive_is_outflow,false\n";

constexpr const char* kTieConfig =
    "[statements]\n"
    "cash_tie = [\"cash_and_equivalents\", \"net_change_in_cash\"]\n";

// The record_key's period type, for a quarter.
std::string quarter_key() { return R"("period_type":"quarter",)"; }

}  // namespace

TEST_CASE("DQ903: a gap is weighed as structural, another version's, a field error or none") {
  const TempDir dir;
  write_file(dir.path() / "s.csv", identity_rows());
  write_file(dir.path() / "st.toml", kIdentityConfig);
  const std::string file = (dir.path() / "s.csv").string();
  const std::string config = (dir.path() / "st.toml").string();
  const Result r =
      run_in(dir.path(), {"--config", config.c_str(), "--select", "DQ903", "--show-info",
                          "--format", "jsonl", "--exit-zero", file.c_str()});
  INFO(r.err);
  REQUIRE(r.status == 0);
  const std::string sheet_key = R"({"statement":"balance_sheet",)" + quarter_key();
  const std::string q3 = R"("fiscal_date":"2010-09-30","version_no":1,"identity":"balance_sheet")";
  std::vector<std::string> expected{
      "FIELD " + sheet_key + q3 + R"(,"item":"total_liabilities"})",
      "NCI " + sheet_key + q3 + "}",
      "RECLASS " + sheet_key + q3 + "}",
      "SIGN " + sheet_key +
          R"("fiscal_date":"2010-06-30","version_no":1,"identity":"balance_sheet","item":"total_equity_parent"})",
      "UNEXPL " + sheet_key + q3 + "}",
  };
  for (const char* q : kQuarters) {
    expected.push_back("STRUCT " + sheet_key + R"("fiscal_date":")" + q +
                       R"(","version_no":1,"identity":"balance_sheet"})");
  }
  std::sort(expected.begin(), expected.end());
  CHECK(reports_of(r.out, "DQ903") == expected);

  // A field error names its field, at the severity its probability gives, with
  // the item to check.
  const std::string field = report(r.out, "DQ903", "FIELD", "2010-09-30");
  CHECK(contains(field,
                 "balance_sheet is off by 5994000000 (tolerance 50000000): the gap is "
                 "total_liabilities stored at x0.001"));
  CHECK(contains(field, R"("severity":"error")"));
  CHECK(contains(field, R"("classification":"data_error")"));
  CHECK(contains(field, R"("suggested_action":{"kind":"check_item","item":"total_liabilities")"));
  CHECK(contains(field, R"("field":"total_liabilities")"));
  CHECK(contains(field, R"("neighbours_gap":0)"));
  CHECK(contains(report(r.out, "DQ903", "SIGN", "2010-06-30"),
                 "the gap is twice total_equity_parent: its sign"));

  // Filing facts are info: the company's structure, with NCI or without.
  for (const std::string& line : lines_with(r.out, R"("series":"STRUCT")")) {
    CHECK(contains(line, "as in the periods around it"));
    CHECK(contains(line, R"("severity":"info")"));
    CHECK(contains(line, R"("classification":"market_fact")"));
  }
  const std::string nci = report(r.out, "DQ903", "NCI", "2010-09-30");
  CHECK(contains(nci, "net_income_noncontrolling is reported in the period"));
  CHECK(contains(nci, R"("severity":"info")"));
  // Another version of the period holds, with the same total: this version's
  // stored values are not its source's (DE-11; a reclassification, a filing fact,
  // before 0.17.0).
  const std::string reclass = report(r.out, "DQ903", "RECLASS", "2010-09-30");
  CHECK(contains(reclass, "another version holds, with the same total_assets"));
  CHECK(contains(reclass, R"("severity":"error")"));
  CHECK(contains(reclass, R"("classification":"data_error")"));
  CHECK(contains(reclass, R"("version_error":)"));

  // Unexplained: no term, no cancelling period, too short a history to call the
  // series clean. No evidence says a stored value differs from its source, so it
  // is a filing fact by default (DE-11), with what the series' history says. The
  // NULL term is not judged.
  const std::string unexplained = report(r.out, "DQ903", "UNEXPL", "2010-09-30");
  CHECK(
      contains(unexplained, "no term explains it, and the series breaks in 0 of 4 other quarters"));
  CHECK(contains(unexplained, R"("severity":"info")"));
  CHECK(contains(unexplained, R"("classification":"market_fact")"));
  CHECK(contains(unexplained, R"("suggested_action":null)"));
  CHECK(contains(unexplained, R"("breaks":0,"periods":4)"));
  CHECK_FALSE(contains(r.out, "2011-06-30"));

  // [statements] unexplained_is_error counts it as an error, as before 0.17.0.
  write_file(dir.path() / "error.toml",
             "[statements]\nunexplained_is_error = true\n" +
                 std::string{kIdentityConfig}.substr(std::string_view{"[statements]\n"}.size()));
  const std::string error_config = (dir.path() / "error.toml").string();
  const Result as_error =
      run_in(dir.path(), {"--config", error_config.c_str(), "--select", "DQ903", "--show-info",
                          "--format", "jsonl", "--exit-zero", file.c_str()});
  REQUIRE(as_error.status == 0);
  const std::string counted = report(as_error.out, "DQ903", "UNEXPL", "2010-09-30");
  CHECK(contains(counted, R"("classification":"data_error")"));
  CHECK(contains(counted, R"("severity":"error")"));

  // The text line names the identity and the period's version.
  const Result text = run_in(
      dir.path(), {"--config", config.c_str(), "--select", "DQ903", "--exit-zero", file.c_str()});
  CHECK(contains(text.out,
                 "FIELD  2010-09-30 Q3 FY2010 balance_sheet v1  DQ903 error  "
                 "identity-break  balance_sheet is off by 5994000000"));

  // No identities, nothing to judge.
  const Result none =
      run_in(dir.path(), {"--isolated", "--select", "DQ903", "--exit-zero", file.c_str()});
  CHECK(count_matching(none.out, "DQ903") == 0);
}

TEST_CASE("DQ903: explained_by must name a configured identity") {
  const TempDir dir;
  write_file(dir.path() / "s.csv", identity_rows());
  write_file(dir.path() / "st.toml",
             "[statements.identities]\n"
             "balance_sheet = \"total_assets = total_liabilities + total_equity_parent\"\n"
             "[statements.explained_by]\n"
             "balance = [\"net_income_noncontrolling\"]\n");
  const std::string file = (dir.path() / "s.csv").string();
  const std::string config = (dir.path() / "st.toml").string();
  const Result r = run_in(dir.path(), {"--config", config.c_str(), file.c_str()});
  CHECK(r.status == 2);
  CHECK(contains(r.err,
                 "statements.explained_by names the identity \"balance\", which "
                 "statements.identities does not define"));
}

TEST_CASE("DQ903: a null_is_zero term is 0 where NULL, as fafnir's cash flow tie reads it") {
  const TempDir dir;
  // No fx effect on file: two years that tie with it read as 0, and one that does
  // not tie either way.
  write_file(dir.path() / "s.csv",
             "security_id,statement,period_type,fiscal_date,fiscal_year,fiscal_period,"
             "version_no,known_from,net_change_in_cash,net_cash_operating,net_cash_investing,"
             "net_cash_financing,fx_effect_on_cash\n"
             "FX,cash_flow,annual,2010-12-31,2010,FY,1,2011-03-01,100000000,500000000,"
             "-300000000,-100000000,\n"
             "FX,cash_flow,annual,2011-12-31,2011,FY,1,2012-03-01,90000000,500000000,"
             "-300000000,-100000000,-10000000\n"
             "FX,cash_flow,annual,2012-12-31,2012,FY,1,2013-03-01,400000000,500000000,"
             "-300000000,-100000000,\n");
  const std::string identity =
      "[statements.identities]\n"
      "cash_flow = \"net_change_in_cash = net_cash_operating + net_cash_investing + "
      "net_cash_financing + fx_effect_on_cash\"\n";
  write_file(dir.path() / "zero.toml",
             "[statements]\nnull_is_zero = [\"fx_effect_on_cash\"]\n" + identity);
  write_file(dir.path() / "plain.toml", identity);
  const std::string file = (dir.path() / "s.csv").string();
  const std::string zero = (dir.path() / "zero.toml").string();
  const std::string plain = (dir.path() / "plain.toml").string();
  const Result r = run_in(dir.path(), {"--config", zero.c_str(), "--select", "DQ903", "--show-info",
                                       "--format", "jsonl", "--exit-zero", file.c_str()});
  INFO(r.err);
  const std::vector<std::string> got = reports_of(r.out, "DQ903");
  REQUIRE(got.size() == 1);
  CHECK(contains(got.front(), R"("fiscal_date":"2012-12-31")"));
  CHECK(contains(r.out, "cash_flow is off by 300000000"));
  // Without it, a NULL term leaves the identity unjudged on that row.
  const Result unjudged = run_in(dir.path(), {"--config", plain.c_str(), "--select", "DQ903",
                                              "--show-info", "--exit-zero", file.c_str()});
  CHECK(count_matching(unjudged.out, "DQ903") == 0);
}

TEST_CASE("DQ904: the cash tie, restricted cash, and a year's quarters against the year") {
  const TempDir dir;
  write_file(dir.path() / "s.csv", tie_rows());
  write_file(dir.path() / "items.csv", kTieItems);
  write_file(dir.path() / "st.toml", kTieConfig);
  const std::string file = (dir.path() / "s.csv").string();
  const std::string items = (dir.path() / "items.csv").string();
  const std::string config = (dir.path() / "st.toml").string();
  const Result r =
      run_in(dir.path(), {"--config", config.c_str(), "--items", items.c_str(), "--select", "DQ904",
                          "--show-info", "--format", "jsonl", "--exit-zero", file.c_str()});
  INFO(r.err);
  REQUIRE(r.status == 0);
  const std::vector<std::string> expected{
      R"(CASH {"statement":"cash_flow",)" + quarter_key() +
          R"("fiscal_date":"2010-06-30","version_no":1,"tie":"cash"})",
      R"(PAIR {"statement":"balance_sheet",)" + quarter_key() +
          R"("fiscal_date":"2010-06-30","version_no":1,"tie":"cash","item":"cash_and_equivalents"})",
      R"(QSUM {"statement":"income","period_type":"annual","fiscal_date":"2011-12-31","version_no":1,"tie":"quarter_sum"})",
      R"(QSUM {"statement":"income",)" + quarter_key() +
          R"("fiscal_date":"2010-09-30","version_no":1,"tie":"quarter_sum"})",
      R"(RESTR {"statement":"cash_flow",)" + quarter_key() +
          R"("fiscal_date":"2017-12-31","version_no":1,"tie":"cash"})",
  };
  const std::vector<std::string> got = reports_of(r.out, "DQ904");
  CHECK(got == expected);
  // No two reports share a key: fafnir's open-condition index would refuse the second.
  CHECK(std::set<std::string>(got.begin(), got.end()).size() == got.size());

  // A lone break with nothing to say a value is wrong, in a history too short to
  // call the series clean, is a filing fact at info (DE-11).
  const std::string lone = report(r.out, "DQ904", "CASH", "2010-06-30");
  CHECK(contains(lone,
                 "the change in cash_and_equivalents since 2010-03-31 is not net_change_in_cash: "
                 "off by -200000000 (tolerance 24000000); it breaks in 0 of 3 other quarters"));
  CHECK(contains(lone, R"("severity":"info")"));
  CHECK(contains(lone, R"("classification":"market_fact")"));
  // Two that cancel are one balance sheet's cash wrong: an error.
  const std::string pair = report(r.out, "DQ904", "PAIR", "2010-06-30");
  CHECK(contains(pair,
                 "cash_and_equivalents is out of line with the cash flows either side: off "
                 "by 300000000, then by -300000000"));
  CHECK(contains(pair, R"("severity":"error")"));
  // Restricted cash: within 10% of cash from 2018, so only 2017's gap is a break.
  CHECK(contains(report(r.out, "DQ904", "RESTR", "2017-12-31"), "(tolerance 20000000)"));
  CHECK_FALSE(contains(r.out, "2018-0"));
  CHECK_FALSE(contains(r.out, "2011-09-30"));  // beyond the spacing

  // The quarter sum names the wrong quarter, or the year.
  const std::string quarter = report(r.out, "DQ904", "QSUM", "2010-09-30");
  CHECK(contains(quarter,
                 "the quarters of FY2010 do not sum to the year: revenue by 1200000000; "
                 "this quarter is out of line"));
  CHECK(contains(quarter, R"("quarter_error":)"));
  CHECK(contains(quarter, R"("classification":"data_error")"));
  CHECK(contains(quarter, R"("clear":true)"));
  CHECK(contains(quarter, R"("year_fiscal_date":"2010-12-31")"));
  CHECK(contains(report(r.out, "DQ904", "QSUM", "2011-12-31"),
                 "the year is out of line with its quarters"));
  CHECK_FALSE(contains(r.out, "FY2012"));
  CHECK_FALSE(contains(r.out, "FY2013"));

  // Without --items no item is known to be a flow: the cash tie alone.
  const Result cash_only =
      run_in(dir.path(), {"--config", config.c_str(), "--select", "DQ904", "--show-info",
                          "--format", "jsonl", "--exit-zero", file.c_str()});
  CHECK(reports_of(cash_only.out, "DQ904").size() == 3);
  CHECK_FALSE(contains(cash_only.out, "quarter_sum"));
  // And without cash_tie, nothing.
  const Result none =
      run_in(dir.path(), {"--isolated", "--select", "DQ904", "--exit-zero", file.c_str()});
  CHECK(count_matching(none.out, "DQ904") == 0);
}

TEST_CASE("DE-31: DQ904 reports no tie that one vintage of its rows kept") {
  const TempDir dir;
  // A row of one version, known over [from, to).
  const auto version = [](const std::string& id, const std::string& key, const std::string& dates,
                          const std::string& items) {
    return id + "," + key + "," + dates + ",,," + items + "\n";
  };
  const auto year = [&](const std::string& id, const std::string& first_year,
                        const std::string& second_year, const std::string& quarters_to) {
    std::string text;
    for (const char* q : {"2010-03-31", "2010-06-30", "2010-09-30", "2010-12-31"}) {
      const std::string key = std::string{"income,quarter,"} + q + ",2010,,";
      text += version(id, key + "1", "2011-02-20," + quarters_to, ",,1000000000,500000000");
      if (!quarters_to.empty()) {
        text += version(id, key + "2", quarters_to + ",", ",,800000000,500000000");
      }
    }
    text += version(id, "income,annual,2010-12-31,2010,,1", "2011-02-20,2012-02-20",
                    ",," + first_year + ",2000000000");
    text += version(id, "income,annual,2010-12-31,2010,,2", "2012-02-20,",
                    ",," + second_year + ",2000000000");
    return text;
  };
  std::string text = kTieHeader;
  // The year restated a year later without a business sold, and not its quarters.
  text += year("ALONE", "4000000000", "3200000000", "");
  // The same year, never the sum of its quarters: 4.0bn against 5.5bn, then 5.2bn.
  text += year("NEVER", "5500000000", "5200000000", "");
  // The quarters and the year restated together, and the year now wrong.
  text += year("BOTH", "4000000000", "4600000000", "2012-02-20");
  // A cash flow restated to count restricted cash, and not the balance sheets.
  for (const std::string id : {"CASHV", "CASHB"}) {
    text += version(id, "balance_sheet,quarter,2010-03-31,2010,,1", "2010-05-10,", "500000000,,,");
    text += version(id, "balance_sheet,quarter,2010-06-30,2010,,1", "2010-08-10,", "600000000,,,");
    text += version(id, "cash_flow,quarter,2010-06-30,2010,,1", "2010-08-10,2011-08-10",
                    id == "CASHV" ? ",100000000,," : ",300000000,,");
    text += version(id, "cash_flow,quarter,2010-06-30,2010,,2", "2011-08-10,", ",350000000,,");
  }
  write_file(dir.path() / "s.csv", text);
  write_file(dir.path() / "items.csv", kTieItems);
  write_file(dir.path() / "st.toml", kTieConfig);
  const std::string file = (dir.path() / "s.csv").string();
  const std::string items = (dir.path() / "items.csv").string();
  const std::string config = (dir.path() / "st.toml").string();
  const Result r =
      run_in(dir.path(), {"--config", config.c_str(), "--items", items.c_str(), "--select", "DQ904",
                          "--show-info", "--format", "jsonl", "--exit-zero", file.c_str()});
  INFO(r.err);
  REQUIRE(r.status == 0);
  const std::vector<std::string> expected{
      R"(BOTH {"statement":"income","period_type":"annual","fiscal_date":"2010-12-31","version_no":2,"tie":"quarter_sum"})",
      R"(CASHB {"statement":"cash_flow",)" + quarter_key() +
          R"("fiscal_date":"2010-06-30","version_no":2,"tie":"cash"})",
      R"(NEVER {"statement":"income","period_type":"annual","fiscal_date":"2010-12-31","version_no":2,"tie":"quarter_sum"})",
  };
  CHECK(reports_of(r.out, "DQ904") == expected);
}

TEST_CASE("statements: explained_by, cash_tie and restricted cash parse and round-trip") {
  const dorq::Config config = dorq::parse_config(R"(
[statements]
cash_tie = ["cash_and_equivalents", "net_change_in_cash"]
restricted_cash_from = "2019-01-01"
restricted_cash_share = 0.2
null_is_zero = ["fx_effect_on_cash"]
[statements.identities]
balance_sheet = "total_assets = total_liabilities + total_equity_parent"
net_income = "net_income = consolidated_income - net_income_noncontrolling"
[statements.explained_by]
net_income = ["preferred_dividends"]
balance_sheet = ["net_income_noncontrolling", "temporary_equity"]
)",
                                                 "s.toml", false);
  const dorq::StatementSettings& st = config.statements;
  CHECK(st.cash_tie == std::vector<std::string>{"cash_and_equivalents", "net_change_in_cash"});
  CHECK(st.restricted_cash_from == dorq::Date::from_ymd(2019, 1, 1));
  CHECK(st.restricted_cash_share == doctest::Approx(0.2));
  CHECK(st.null_is_zero == std::vector<std::string>{"fx_effect_on_cash"});
  REQUIRE(st.explained_by.size() == 2);
  CHECK(st.explained_by[0].first == "balance_sheet");  // sorted
  CHECK(st.explained_by[0].second ==
        std::vector<std::string>{"net_income_noncontrolling", "temporary_equity"});

  const dorq::Config again = dorq::parse_config(dorq::to_toml(config), "again.toml", false);
  CHECK(dorq::to_toml(again) == dorq::to_toml(config));
  CHECK(dorq::config_hash(again) == dorq::config_hash(config));
  CHECK(again.statements == config.statements);
  CHECK(contains(dorq::to_toml(config), "[statements.explained_by]"));
  // The defaults leave the hash as it was.
  CHECK(dorq::config_hash(dorq::Config{}) == "803c581d98ba409a");
  dorq::Config other;
  other.statements.restricted_cash_share = 0.05;
  CHECK(dorq::config_hash(other) != dorq::config_hash(dorq::Config{}));

  for (const char* bad :
       {"[statements]\ncash_tie = [\"cash_and_equivalents\"]\n",
        "[statements]\nrestricted_cash_share = 1.5\n",
        "[statements]\nrestricted_cash_from = \"2018\"\n",
        "[statements.explained_by]\nbalance_sheet = [1]\n", "[statements]\nexplained_by = 3\n"}) {
    CAPTURE(bad);
    CHECK_THROWS_AS((void)dorq::parse_config(bad, "bad.toml", false), dorq::ConfigError);
  }
}

// ---------------------------------------------------------------------------
// DE-11: the series' own process

namespace {

// The first `count` quarter ends from 2010.
std::vector<std::string> quarter_ends(int count) {
  std::vector<std::string> ends;
  for (int q = 0; q < count; ++q) {
    const int year = 2010 + q / 4;
    const std::array<const char*, 4> month_day{"-03-31", "-06-30", "-09-30", "-12-31"};
    ends.push_back(std::to_string(year) + month_day.at(static_cast<std::size_t>(q % 4)));
  }
  return ends;
}

std::string history_rows() {
  std::string text = kIdentityHeader;
  const std::vector<std::string> ends = quarter_ends(40);
  for (std::size_t q = 0; q < ends.size(); ++q) {
    // CLEAN holds in 39 quarters; in one, a gap no term gives.
    text +=
        sheet("CLEAN", ends[q], "10000000000", "6000000000", q == 20 ? "3700000000" : "4000000000");
    // IRREG breaks in every other quarter, by a gap that varies: a vendor's
    // mapping that leaves an item out now and then.
    const std::array<const char*, 4> equity{"3800000000", "3650000000", "3750000000", "3550000000"};
    text += sheet("IRREG", ends[q], "10000000000", "6000000000",
                  q % 2 == 0 ? equity.at((q / 2) % 4) : "4000000000");
    // MAPPED: total_liabilities stored as its current part in every quarter.
    text += sheet("MAPPED", ends[q], "10000000000", "400000000", "4000000000");
  }
  return text;
}

}  // namespace

TEST_CASE("DQ903 (DE-11): a break is weighed against the series' own history") {
  const TempDir dir;
  write_file(dir.path() / "s.csv", history_rows());
  write_file(dir.path() / "st.toml", kIdentityConfig);
  const std::string file = (dir.path() / "s.csv").string();
  const std::string config = (dir.path() / "st.toml").string();
  const Result r =
      run_in(dir.path(), {"--config", config.c_str(), "--select", "DQ903", "--show-info",
                          "--format", "jsonl", "--exit-zero", file.c_str()});
  INFO(r.err);
  REQUIRE(r.status == 0);

  // A gap no term gives, where the series holds in every other quarter: a break
  // where it has been clean is evidence of a stored value wrong.
  const std::string clean = report(r.out, "DQ903", "CLEAN", "2015-03-31");
  CHECK(contains(clean,
                 "no term explains it, where the series holds: it breaks in 0 of 39 other "
                 "quarters"));
  CHECK(contains(clean, R"("classification":"data_error")"));
  CHECK(contains(clean, R"("severity":"warn")"));

  // The same kind of gap where the series breaks in every other quarter: its own
  // process, a filing fact at info. No one quarter is persistent, but its gaps
  // are the series'.
  for (const std::string& line : lines_with(r.out, R"("series":"IRREG")")) {
    CHECK(contains(line, R"("severity":"info")"));
    CHECK(contains(line, R"("classification":"market_fact")"));
  }
  CHECK(contains(report(r.out, "DQ903", "IRREG", "2015-03-31"), "the series' own gap"));
  // Half its quarters break: not chronic, so no report for the series.
  CHECK_FALSE(contains(r.out, R"("series":"IRREG","label":null,"source")"
                              R"(.*"chronic":true)"));

  // A mapping wrong in every quarter: each quarter's gap is the series' own (info),
  // and one report for the series keeps it in view, at warn as the gap is over
  // half the scale. Its key has no fiscal period or version.
  std::size_t chronic = 0;
  for (const std::string& line : lines_with(r.out, R"("series":"MAPPED")")) {
    if (contains(line, R"("chronic":true)")) {
      ++chronic;
      CHECK(contains(line, R"("severity":"warn")"));
      CHECK(contains(line,
                     "balance_sheet fails in 40 of 40 quarters in force, by a median 56% of the "
                     "scale"));
      CHECK(contains(line, R"("record_key":{"statement":"balance_sheet","period_type":"quarter",)"
                           R"("fiscal_date":"2010-03-31","identity":"balance_sheet"})"));
    } else {
      CHECK(contains(line, R"("severity":"info")"));
    }
  }
  CHECK(chronic == 1);
  for (const std::string& line : lines_with(r.out, R"("series":"IRREG")")) {
    CHECK_FALSE(contains(line, R"("chronic":true)"));
  }

  // The cross-section's rate for an identity ([statements.break_rates]): where
  // balance sheets often break across the input, CLEAN's one break is weaker
  // evidence, but its own clean history still says it is no habit of its own.
  write_file(dir.path() / "rates.toml",
             std::string{kIdentityConfig} + "[statements.break_rates]\nbalance_sheet = 0.5\n");
  const std::string rates = (dir.path() / "rates.toml").string();
  const Result shrunk =
      run_in(dir.path(), {"--config", rates.c_str(), "--select", "DQ903", "--show-info", "--format",
                          "jsonl", "--exit-zero", file.c_str()});
  REQUIRE(shrunk.status == 0);
  // (0 + 8 x 0.5) / (39 + 8): the cross-section's rate, shrunk by the series' 39.
  CHECK(contains(report(shrunk.out, "DQ903", "CLEAN", "2015-03-31"), R"("break_rate":0.085)"));
}

TEST_CASE("DQ904 (DE-11): a lone cash break where the series' cash has always tied") {
  const TempDir dir;
  std::string text = kTieHeader;
  const std::vector<std::string> ends = quarter_ends(40);
  text += cash("LONG", "2009-12-31", "1000000000");
  for (std::size_t q = 0; q < ends.size(); ++q) {
    text += cash("LONG", ends[q], std::to_string(1000000000 + 100000000 * (q + 1)));
    text += flow("LONG", ends[q], q == 20 ? "300000000" : "100000000");
  }
  write_file(dir.path() / "s.csv", text);
  write_file(dir.path() / "st.toml", kTieConfig);
  const std::string file = (dir.path() / "s.csv").string();
  const std::string config = (dir.path() / "st.toml").string();
  const Result r = run_in(dir.path(), {"--config", config.c_str(), "--select", "DQ904", "--format",
                                       "jsonl", "--exit-zero", file.c_str()});
  REQUIRE(r.status == 0);
  // The flow is off by 200M in the one quarter: reported, as the series has never
  // broken (0 of 39 other quarters).
  const std::vector<std::string> got = reports_of(r.out, "DQ904");
  REQUIRE(got.size() == 1);
  CHECK(contains(r.out, R"("severity":"warn")"));
  CHECK(contains(r.out, R"("breaks":0,"periods":39)"));
}

TEST_CASE("statements: DE-11's settings parse and round-trip, and keep the hash at defaults") {
  const dorq::Config config = dorq::parse_config(R"(
[statements]
break_rate = 0.1
break_rate_strength = 4
unexplained_is_error = true
chronic_share = 0.8
chronic_min_periods = 12
chronic_warn_share = 0.3

[statements.break_rates]
balance_sheet = 0.16
cash = 0.02

[statements.priors]
identity_reclassification = 0.2
)",
                                                 "s.toml", false);
  const dorq::StatementSettings& s = config.statements;
  CHECK(s.break_rate == doctest::Approx(0.1));
  CHECK(s.break_rate_strength == doctest::Approx(4.0));
  CHECK(s.unexplained_is_error);
  CHECK(s.chronic_share == doctest::Approx(0.8));
  CHECK(s.chronic_min_periods == 12);
  CHECK(s.chronic_warn_share == doctest::Approx(0.3));
  CHECK(s.break_rate_for("balance_sheet") == doctest::Approx(0.16));
  CHECK(s.break_rate_for("cash") == doctest::Approx(0.02));
  CHECK(s.break_rate_for("cash_flow") == doctest::Approx(0.1));  // break_rate
  // The name before 0.17.0 still reads.
  CHECK(s.priors.identity_version_error == doctest::Approx(0.2));
  const std::string canonical = dorq::to_toml(config);
  CHECK(contains(canonical, "unexplained_is_error = true"));
  CHECK(contains(canonical, "[statements.break_rates]\nbalance_sheet = 0.16\ncash = 0.02"));
  const dorq::Config again = dorq::parse_config(canonical, "again.toml", false);
  CHECK(again.statements == config.statements);
  // At their defaults the new keys leave config_hash as it was.
  CHECK(dorq::config_hash(dorq::Config{}) == "803c581d98ba409a");
  for (const char* bad :
       {"[statements]\nbreak_rate = 0\n", "[statements]\nbreak_rate = 1\n",
        "[statements.break_rates]\ncash = 1.5\n", "[statements]\nchronic_min_periods = 1\n"}) {
    CAPTURE(bad);
    CHECK_THROWS_AS((void)dorq::parse_config(bad, "bad.toml", false), dorq::ConfigError);
  }
}

// ---------------------------------------------------------------------------
// DE-12: one condition, one report

namespace {

constexpr const char* kSplitHeader =
    "security_id,statement,period_type,fiscal_date,fiscal_year,fiscal_period,version_no,"
    "known_from,known_to,knowledge_source,filing_date,total_assets,total_liabilities,"
    "total_equity_parent,total_current_assets,total_noncurrent_assets\n";

constexpr const char* kSplitConfig =
    "[statements.identities]\n"
    "balance_sheet = \"total_assets = total_liabilities + total_equity_parent\"\n"
    "assets_split = \"total_assets = total_current_assets + total_noncurrent_assets\"\n";

// A quarter's balance sheet, which holds both identities (10bn = 6bn + 4bn = 3bn +
// 7bn) unless `assets` or `liabilities` say otherwise; version 1, known 40 days on,
// unless `version` says otherwise ("2,2013-01-01,").
std::string split_sheet(const std::string& id, const std::string& date,
                        const std::string& assets = "10000000000",
                        const std::string& liabilities = "6000000000",
                        const std::string& version = "1,2011-06-01,") {
  return id + ",balance_sheet,quarter," + date + "," + date.substr(0, 4) + "," + quarter_of(date) +
         "," + version + ",,," + assets + "," + liabilities + ",4000000000,3000000000,7000000000\n";
}

}  // namespace

TEST_CASE("DE-12: DQ903 folds one field's breaks, a period's versions, and chronic breaks") {
  const TempDir dir;
  std::string text = kSplitHeader;
  const std::vector<std::string> ends = quarter_ends(10);
  for (std::size_t q = 0; q < 5; ++q) {
    // SHARED: total_assets counts the noncurrent assets twice in Q3 2010. It breaks
    // both identities by 7bn, and 10bn repairs both: one report, on total_assets.
    text += split_sheet("SHARED", ends[q], q == 2 ? "17000000000" : "10000000000");
    // REPEAT: total_liabilities in thousands in Q3 2010, in v1 and in v2, its
    // restatement: one report, on v1.
    if (q == 2) {
      text += split_sheet("REPEAT", ends[q], "10000000000", "6000000", "1,2010-11-09,");
      text += split_sheet("REPEAT", ends[q], "10000000000", "6000000", "2,2012-03-01,");
    } else {
      text += split_sheet("REPEAT", ends[q]);
    }
    // BOTH: SHARED's fault in v1 and in v2, its restatement: one report (doc/output.md).
    if (q == 2) {
      text += split_sheet("BOTH", ends[q], "17000000000", "6000000000", "1,2010-11-09,");
      text += split_sheet("BOTH", ends[q], "17000000000", "6000000000", "2,2012-03-01,");
    } else {
      text += split_sheet("BOTH", ends[q]);
    }
    // DIFFER: v2 restates the same period with another wrong value: two conditions.
    if (q == 2) {
      text += split_sheet("DIFFER", ends[q], "10000000000", "6000000", "1,2010-11-09,");
      text += split_sheet("DIFFER", ends[q], "10000000000", "60000000000", "2,2012-03-01,");
    } else {
      text += split_sheet("DIFFER", ends[q]);
    }
  }
  // MAPPED: total_assets stored as the current assets in every quarter: one chronic
  // break for the series, on total_assets, and one report a quarter.
  for (const std::string& end : ends) {
    text += split_sheet("MAPPED", end, "3000000000");
  }
  write_file(dir.path() / "s.csv", text);
  write_file(dir.path() / "st.toml", kSplitConfig);
  const std::string file = (dir.path() / "s.csv").string();
  const std::string config = (dir.path() / "st.toml").string();
  const Result r =
      run_in(dir.path(), {"--config", config.c_str(), "--select", "DQ903", "--show-info",
                          "--format", "jsonl", "--exit-zero", file.c_str()});
  INFO(r.err);
  REQUIRE(r.status == 0);

  const std::string sheet_key = R"({"statement":"balance_sheet",)" + quarter_key();
  const std::string q3 = R"("fiscal_date":"2010-09-30",)";
  std::vector<std::string> expected{
      "SHARED " + sheet_key + q3 + R"("version_no":1,"item":"total_assets"})",
      "BOTH " + sheet_key + q3 + R"("version_no":1,"item":"total_assets"})",
      "REPEAT " + sheet_key + q3 +
          R"("version_no":1,"identity":"balance_sheet","item":"total_liabilities"})",
      "DIFFER " + sheet_key + q3 +
          R"("version_no":1,"identity":"balance_sheet","item":"total_liabilities"})",
      "DIFFER " + sheet_key + q3 + R"("version_no":2,"identity":"balance_sheet"})",
      // The chronic break, keyed on the field, with the first quarter's date.
      "MAPPED " + sheet_key + R"("fiscal_date":"2010-03-31","item":"total_assets"})",
  };
  for (const std::string& end : ends) {
    std::string key = "MAPPED " + sheet_key;
    key += R"("fiscal_date":")" + end + R"(","version_no":1,"item":"total_assets"})";
    expected.push_back(std::move(key));
  }
  std::sort(expected.begin(), expected.end());
  CHECK(reports_of(r.out, "DQ903") == expected);

  // The shared field: what it is, what repairs it, and the identities it breaks.
  const std::string shared = report(r.out, "DQ903", "SHARED", "2010-09-30");
  CHECK(contains(shared,
                 "total_assets (17000000000) is off by 7000000000: assets_split and "
                 "balance_sheet fail by it, and hold at 10000000000; in assets_split, "
                 "the gap equals total_noncurrent_assets"));
  CHECK(contains(shared, R"("identities":"assets_split,balance_sheet","field":"total_assets",)"
                         R"("value":1.7e+10,"should_be":1e+10,"identity":"assets_split")"));
  // The term the strongest identity's gap equals stays in the detail.
  CHECK(contains(shared, R"("term":"total_noncurrent_assets")"));
  CHECK(contains(shared, R"("severity":"error")"));
  CHECK(contains(shared, R"("suggested_action":{"kind":"check_item","item":"total_assets")"));
  CHECK(contains(shared, R"({"feature":"shared_field","value":"total_assets")"));
  // The versions that carry one gap: on the first, both listed.
  const std::string repeat = report(r.out, "DQ903", "REPEAT", "2010-09-30");
  CHECK(contains(repeat,
                 "the gap is total_liabilities stored at x0.001; v1 and v2 carry the "
                 "same gap"));
  CHECK(contains(repeat, R"("version_nos":"1,2")"));
  CHECK_FALSE(contains(report(r.out, "DQ903", "DIFFER", R"("version_no":2)"), "version_nos"));
  const std::string both = report(r.out, "DQ903", "BOTH", "2010-09-30");
  CHECK(contains(both, R"("identities":"assets_split,balance_sheet","field":"total_assets")"));
  CHECK(contains(both, R"("version_nos":"1,2")"));
  // The chronic break: one, at warn, on the field.
  const std::string chronic = report(r.out, "DQ903", "MAPPED", R"(2010-03-31","item)");
  CHECK(contains(chronic,
                 "total_assets, in assets_split and balance_sheet, fails in 10 of 10 "
                 "quarters in force"));
  CHECK(contains(chronic, R"("severity":"warn")"));
  CHECK(contains(chronic, R"("identities":"assets_split,balance_sheet","field":"total_assets")"));
  CHECK(count_matching(r.out, R"("chronic":true)") == 1);
}

TEST_CASE("DE-35: a profile's identities are judged on its own series only") {
  const TempDir dir;
  write_file(dir.path() / "s.csv", identity_rows());
  const auto run = [&dir](const std::string& settings) {
    write_file(dir.path() / "st.toml", settings);
    const std::string file = (dir.path() / "s.csv").string();
    const std::string config = (dir.path() / "st.toml").string();
    return run_in(dir.path(), {"--config", config.c_str(), "--select", "DQ903", "--exit-zero",
                               "--format", "jsonl", file.c_str()});
  };
  const std::string identities =
      ".identities]\n"
      "balance_sheet = \"total_assets = total_liabilities + total_equity_parent\"\n";
  const Result global = run("[statements" + identities);
  REQUIRE(global.status == 0);
  CHECK_FALSE(report(global.out, "DQ903", "FIELD", "").empty());
  CHECK_FALSE(report(global.out, "DQ903", "SIGN", "").empty());

  const Result one =
      run("[profiles.one]\nmatch = { series = [\"FIELD\"] }\n"
          "[profiles.one.statements" +
          identities);
  INFO(one.err);
  REQUIRE(one.status == 0);
  CHECK_FALSE(report(one.out, "DQ903", "FIELD", "").empty());
  CHECK(reports_of(one.out, "DQ903") ==
        std::vector<std::string>(1, reports_of(global.out, "DQ903").front()));

  // An explained_by that names no identity of the profile's is an error that says where.
  const Result bad =
      run("[profiles.one.statements.explained_by]\nbalance = [\"net_income_noncontrolling\"]\n");
  CHECK(bad.status == 2);
  CHECK(contains(bad.err, "profiles.one.statements.explained_by names the identity \"balance\""));
}
