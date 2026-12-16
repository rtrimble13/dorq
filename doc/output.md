# Output formats

`--format` picks one of five formats. All five report the same violations, in
the same order:

1. Series in the order they first appear in the input.
2. Within a series, by date. A row with no usable date has no date to sort by, so
   it comes first, in line order.
3. For statements ([statements.md](statements.md)), within a date: a finding on no
   one period first, then by statement, period type and version, a finding on a
   whole period before its versions'.
4. Then by check code.

That order doesn't depend on `--threads` ([ADR 0001](adr/0001-stateless-deterministic-linter.md)).

The cross-sectional checks, DQ303 (cohort gaps) and DQ304 (stale feeds), can only
be judged once every series has been read. While either is enabled (the default),
dorq holds every series' violations until the input ends and then writes them all,
in the same order. The DQ109 reports of the context files' unusable rows come
after the series, in the order of the files. The DQ303 violations belong to no
single series, so they come last. To get output as each series finishes, ignore
both checks.

`--min-severity` (default `warn`) and `--since` decide which violations are
reported. `--since D` keeps a violation that is active on or after `D`: one dated
then, or one spanning dates whose `end_date` is on or after `D`. A stale feed
(DQ304, which ends at the as-of date), a gap (DQ301), a scale era (DQ202) or a
repeated-price run (DQ501) that began before `D` and is still open stays
reported, under its first date, so a caller deduplicating by `record_key` sees
one condition across runs. Before 0.10.0 only the first date counted.
`--fail-on` (default `warn`) decides the exit status: 1 if any
**reported** violation is at or above it, otherwise 0. `--exit-zero` always
exits 0.

## text (default)

One line per violation. This format is for people.

```
AAPL  2024-01-03  DQ101 error  ohlc-bounds  high 9.5 < open 10; high 9.5 < close 10  (line 3)
BBB  line 7  DQ104 error  missing-field  date "2024-13-01" is not a date; the row is skipped
AAA  2024-06-30 Q2 FY2024 income v1  DQ104 error  missing-field  net_income "x" is not a number  (line 4)
```

The fields are:

- **name**: the series label (e.g. a ticker) if there is one, otherwise the series
  id; `(all series)` for a DQ303 cohort.
- **date**: the date, or `line N` when the row had no usable date. A statement
  finding adds its period, statement and version: `2024-06-30 Q2 FY2024 income v1`.
  The period reads `FY2024` for a year, and the period type (`quarter`) where the
  input has no fiscal labels; the version is left out of a finding on the whole
  period.
- **code and severity**.
- **check name**.
- **message**.
- **`(line N)`**: the source line, when one row is at fault. For DQ109 it is a line
  of the context file the message names.

`--show-evidence` adds indented lines under each violation that compares
explanations (the DQ2xx price checks): the suggested action, every hypothesis
with its posterior probability, and the evidence, as each term's log Bayes factor
for the reported explanation against a real market move:

```
LIQ03  2022-01-07  DQ203 error  unreported-split  close 199.99→67 (×0.335 ≈ a 3:1 split), volume ×3.087 after; P(error) = >0.99  (line 5768)
      → add split 3:1 ex 2022-01-07
      hypotheses: unreported_split >0.999 market_move <0.001 scale_error <0.001 bad_print <0.001 bad_close <0.001
      evidence (log Bayes factor against market_move):
        prior 0.02  -3.8
        return 0.335 (nearest split 3:1)  +12.6
        next_bars 1.018 (the largest of the next 5 moves)  +0.7
        open_high_low 0.3337  +0.7
        volume_on_day 4.465 (against the median before)  +0.1
        volume_shift 3.087 (median after / before)  +1.1
```

A violation judged with too few bars after it ends its message with
`provisional` (see doc/checks/DQ201.md).

`--color auto|always|never` colours the severity. `auto` colours only when
stdout is a terminal and `NO_COLOR` is unset.

## jsonl

One JSON object per line. This is the record every machine format is built from:

```json
{"series":"AAPL","label":null,"source":"prices.csv","date":"2024-01-03","line":3,
 "code":"DQ101","check":"ohlc-bounds","severity":"error","p_error":1,
 "classification":"data_error","message":"high 9.5 < open 10; high 9.5 < close 10",
 "detail":{"open":10,"high":9.5,"low":9,"close":10},
 "hypotheses":{},"evidence":[],"suggested_action":null,"provisional":false,
 "record_key":{"trade_date":"2024-01-03"},
 "dorq":{"version":"0.10.0","config_hash":"803c581d98ba409a"}}
```

A price check's record carries its model (wrapped the same way):

```json
{"series":"LIQ03","label":null,"source":"bars.csv","date":"2022-01-07","line":5768,
 "code":"DQ203","check":"unreported-split","severity":"error","p_error":0.99999999,
 "classification":"context_gap","message":"close 199.99→67 (×0.335 ≈ a 3:1 split), ...",
 "detail":{"close":67,"previous_close":199.99,"factor":0.335,"tail_probability":1.2e-09,
           "volume_ratio":3.087,"split_ratio":"3:1"},
 "hypotheses":{"market_move":1.1e-06,"tick_move":0,"bad_print":2.3e-09,...},
 "evidence":[{"feature":"prior","value":0.02,"log_bf":-3.807},
             {"feature":"return","value":0.335,"log_bf":12.6,"note":"nearest split 3:1"},
             {"feature":"volume_shift","value":3.087,"log_bf":1.1,"note":"median after / before"}],
 "suggested_action":{"kind":"add_split","ratio":"3:1","ex_date":"2022-01-07"},
 "provisional":false,"record_key":{"trade_date":"2022-01-07"},"dorq":{...}}
```

(This example is wrapped here; each record is one line in the output.)

| Field | Meaning |
|---|---|
| `series` | The series id: the series column, or the file's stem when there is none. `null` for a cross-sectional violation (DQ303, DQ601, DQ602) |
| `label` | The label column (e.g. a ticker), or `null` |
| `source` | The input file, or `<stdin>`. For DQ109, the context file's name without its directory. For a cross-sectional violation, the calendar: `XNYS`, or `XNYS, with sessions.csv for 1990-01-02..2027-12-31`, naming a reference file without its directory |
| `date` | The date the violation is about; `null` for a row with no usable date |
| `end_date` | Present only on a violation that spans dates |
| `statement`, `period_type`, `fiscal_year`, `fiscal_period`, `version_no` | Present only on a statement finding about one period: its statement (`income`, `balance_sheet`, `cash_flow`), `quarter` or `annual`, the fiscal labels (`null` where the input has none) and the version (`null` for a finding on the whole period). `date` is the fiscal date |
| `line` | The source line (CSV) or record (JSON) when one row is at fault, else `null`. For DQ109, the line of the context file |
| `code`, `check` | The check's code and name ([ADR 0003](adr/0003-check-codes.md)) |
| `severity` | `info`, `warn` or `error` |
| `p_error` | The probability that this is a data error. Deterministic checks report 1 |
| `classification` | `data_error`, `market_fact` or `context_gap` |
| `message` | What the text format prints |
| `detail` | The check's own fields; see `doc/checks/` |
| `hypotheses` | For a check that compares explanations: each one considered, with its posterior probability. `{}` otherwise |
| `evidence` | The evidence terms: `feature`, `value`, `log_bf` (the log Bayes factor for the reported explanation against a real market move) and an optional `note`. `[]` otherwise |
| `suggested_action` | What would fix it: `kind` (`delete_bars`, `refetch_bar`, `add_split`, `rescale`, `rescale_volume`, `split_history`, `redate_split`, `check_split`, `delete_split`, `fix_split_ratio`, `fix_dividend`, `check_dividend_frequency`, `check_distribution`, `check_source`) and its fields, or `null`. dorq never changes data |
| `provisional` | `true` when the violation was judged with fewer bars after it than the model needs; a later run may change it. Its severity is at most `warn`. A price finding (DQ201 to DQ205) that is provisional also carries `detail.pending`: `true` when the bar alone does not settle it, and it is then at most `[price] provisional_severity`, info by default ([DQ201](checks/DQ201.md#the-newest-bars)) |
| `record_key` | `{"trade_date": "..."}`, or `{"line": N}` when there is no date. A check that can report two rows for one series and date adds what tells them apart: DQ601 adds `"ratio"` (`{"trade_date": "2026-10-06", "ratio": "2:1"}`), since one date can hold a 2:1 cohort and a 3:2 one. A statement finding is keyed by its period: `{"statement": "income", "period_type": "quarter", "fiscal_date": "2024-06-30", "version_no": 1}`, with no `version_no` for a finding on the whole period and an `"item"`, `"identity"` or `"tie"` for one on an item, identity or tie, or a
`"scope"` (`"row"`, `"era"`) for one on a whole row or a run of rows (DQ912). One whose statement could not be read is keyed `{"fiscal_date": ...}`, or by its line. One condition is one report, and so one key: versions that carry the same value or gap, the identities one field breaks, a period's basic and diluted counts, and a day's restatements fold ([below](#record-keys-in-0180)) |
| `dorq` | The version (`0.15.0`, or `0.15.0-dev` from a build that is not the tagged release: [CONTRIBUTING.md](../CONTRIBUTING.md#versioning-and-releasing)), and the hash of the settings that can change what is reported. `dorq config show`, given the run's options, prints it; [configuration.md](configuration.md#what-config_hash-covers) lists what it covers. A reference calendar counts by its content, not its path |

Numbers are written in their shortest exact form. A value that is not a finite
number is written as `null`.

### Record keys in 0.18.0

From 0.18.0 one condition is one report (DE-12), so four checks' keys change. A
caller that keys conditions on `record_key`, as fafnir's `condition_key` does,
maps a key from an earlier version to the report that now holds it. Every other
check's key is as it was, and a DQ902 or DQ903 condition on one version only
keeps its key.

| Check | Before 0.18.0 | From 0.18.0 | An old key maps to |
|---|---|---|---|
| DQ902 | a report a version and `item` (and `bound`) | a period's versions that carry the same value are one report, keyed on the first of them (in the order they became known); `detail.version_nos` lists them | the period's report with the same `item` (and `bound`) whose `version_no` is the old key's, or whose `detail.version_nos` holds it |
| DQ903 | a report a version and `identity`, with `item` for a field error | a row's identities that one change of one field repairs are one report, with `item` (the field) and no `identity`, and `detail.identities`; then a period's versions that carry the same gap are one, keyed on the first, with `detail.version_nos` | the period's report that names the old key's `identity`, in `record_key` or in `detail.identities`, on its version (`version_no`, or in `detail.version_nos`) |
| DQ903, chronic | a report an `identity` and period type | the chronic breaks one field folds are one, with `item` and no `identity` | the period type's chronic report that names the `identity`, in `record_key` or in `detail.identities` |
| DQ922 | a report an income row and `item` (each weighted average, basic and diluted) | a report an income row, with no `item`; `detail.items` lists the weighted averages. A version that repeats the same counts folds into the first | the old key without `item`, or the report whose `detail.version_nos` holds its version |
| DQ932 | a report a pair of versions, keyed on the version reported | a report a series, day the new version became known and side found wrong (new or old), keyed on the day's first period's version, with `known_from` (the day) | the report whose key is the old key with a `known_from`, or whose `detail.restated` lists the old key's period and version (`income quarter 2014-06-30 v2`) |

For example, before 0.18.0 a total assets that counts the noncurrent assets twice,
in v1 and in its restatement v2, was four DQ903 reports:

```
{"statement":"balance_sheet","period_type":"quarter","fiscal_date":"2010-09-30","version_no":1,"identity":"assets_split","item":"total_noncurrent_assets"}
{"statement":"balance_sheet","period_type":"quarter","fiscal_date":"2010-09-30","version_no":1,"identity":"balance_sheet"}
{"statement":"balance_sheet","period_type":"quarter","fiscal_date":"2010-09-30","version_no":2,"identity":"assets_split","item":"total_noncurrent_assets"}
{"statement":"balance_sheet","period_type":"quarter","fiscal_date":"2010-09-30","version_no":2,"identity":"balance_sheet"}
```

From 0.18.0 it is one, whose detail holds `"identities":"assets_split,balance_sheet"`
and `"version_nos":"1,2"`:

```
{"statement":"balance_sheet","period_type":"quarter","fiscal_date":"2010-09-30","version_no":1,"item":"total_assets"}
```

A report that folds several counts them for DQ951: the reports it folds that are
known on its knowledge date, at warn or above.

## json

One object: the same records in a `violations` array, followed by a `summary`.

```json
{"violations":[
{...},
{...}
],"summary":{"inputs":1,"series":2,"rows":6,"violations":6,
 "by_severity":{"error":5,"warn":1,"info":0},"by_code":{"DQ101":2,"DQ102":1,"DQ104":3},
 "dorq":{"version":"0.10.0","config_hash":"803c581d98ba409a"}}}
```

`rows` counts every data row read, including rows skipped for an unusable date.

## csv

A header row, then one row per violation:

```
series,label,source,date,end_date,line,code,check,severity,p_error,classification,message
```

When the input's first series is statements, six columns follow `message`:
`statement,period_type,fiscal_year,fiscal_period,version_no,item`, empty on a
finding about no one period. `item` is the line item a finding names (DQ902's
item, the field a DQ903 field error names, DQ904's cash, DQ911 to DQ919's item),
and empty otherwise: an
identity's or a tie's name is in `record_key`, not here. A bars or point input's columns are as above. The
columns are decided by the first series because the header comes before the rest
of the input is read; run statements and bars separately (as fafnir does) to get
each its own columns.

`detail` and the model's fields are not included; use `jsonl` when you need them.

## fafnir

One JSON object per line, shaped as a row of fafnir's `ops.data_quality_flag`:

```json
{"security_id":12345,"table_name":"core.daily_price","record_key":{"trade_date":"2024-01-03"},
 "check_name":"dorq_ohlc_bounds","severity":"error","detail":{ ...the jsonl record... }}
```

- `security_id` is the series id. It is written as a JSON number when it is an
  integer, as a string otherwise, and as `null` for a DQ303 cohort, which belongs
  to no one security (fafnir's column is nullable).
- `table_name` comes from `fafnir.table_name` in the config (default `core.daily_price`).
  A statement finding about one period takes its statement's table from
  `[fafnir.tables]` (defaults `core.income_statement`, `core.balance_sheet` and
  `core.cash_flow_statement`); one about no one statement takes `fafnir.table_name`,
  so a statements run's config sets that to `core.income_statement`, as fafnir's
  own statement flags without a statement use.
- `check_name` is `dorq_` followed by the check name, with `-` turned into `_`.
- `record_key` keeps fafnir's `{"trade_date": ...}` shape, so fafnir's
  once-per-condition deduplication works unchanged. A statement finding's names
  its statement, period and version, the shape fafnir's own statement checks use,
  so two items, statements or versions of one period are two conditions, unless
  they carry one: from 0.18.0 that is one report
  ([record keys in 0.18.0](#record-keys-in-0180)). Cross-sectional rows have a
  `null` `security_id`, so their key must tell one condition from another on its
  own: DQ601's adds the cohort's `ratio` (from 0.10.0; two cohorts on one date
  were merged before). DQ303 and DQ602 report at most one row a date, and DQ304
  one a series.
- `detail` is the whole `jsonl` record.

## --statistics

`--statistics` prints one line per code after the violations, as `flake8
--statistics` does:

```
2     DQ101 ohlc-bounds
1     DQ102 non-positive
3     DQ104 missing-field
```

The lines go to stdout with `--format text`, and to stderr with the machine
formats, so they never corrupt the machine-readable output.
