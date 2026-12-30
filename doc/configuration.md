# Configuration

dorq works with no configuration. When you do want settings, there are three
layers, each overriding the one before:

1. The defaults.
2. A config file.
3. Command-line options.

`dorq config show` prints the effective settings, where they came from, and their
`config_hash`. It takes the options `dorq check` takes, so a check command line
with `check` replaced by `config show` prints the settings that run uses and the
hash on every record it reports ([What config_hash covers](#what-config_hash-covers)).
`dorq config init` writes a starter `dorq.toml` that lists every key at its default
value.

## Where the file is found

1. `--config FILE`, if given. `--isolated` ignores every config file.
2. Otherwise dorq starts in the current directory and walks up through its
   parents, stopping at the first directory that contains `.git`. In each
   directory it looks for:
   - `dorq.toml`;
   - `pyproject.toml` with a `[tool.dorq]` table.
3. Otherwise `$XDG_CONFIG_HOME/dorq/dorq.toml`, or `~/.config/dorq/dorq.toml`.

In `dorq.toml`, keys go either at the top level or under `[tool.dorq]`. If you
use `[tool.dorq]`, every table must be under it as well: a `[columns]` header
after `[tool.dorq]` is an error, because TOML would read it as a separate
top-level table.

**An unknown key is an error** (exit status 2), and the message names the file
and line. A typo in a data-quality configuration should not be silently ignored.

## Keys

```toml
# Which checks run. Each entry is a code ("DQ101"), a code prefix ("DQ1") or a
# name ("ohlc-bounds"). As in flake8, the most specific entry wins: a check runs
# when its longest matching select entry is longer than its longest matching
# ignore entry. A name counts as the most specific match.
select = ["DQ"]
extend_select = []     # added to select (for a file that only wants to add)
ignore = []

min_severity = "warn"  # report at or above: info, warn, error
fail_on = "warn"       # exit 1 at or above: info, warn, error, never
format = "text"        # text, json, jsonl, csv, fafnir
threads = 0            # 0: one per core; output does not depend on it
kind = "auto"          # auto, ohlcv, point, statements
input_format = "auto"  # auto, csv, tsv, jsonl, json

[columns]              # column names, when the aliases do not find them
date = "trade_date"
series = "security_id"
label = "symbol"
value = "DGS10"        # a point series' value ("close" means the same)

[integrity]            # see doc/checks/DQ102.md, DQ106.md, DQ107.md, DQ108.md and DQ501.md
positive_point_series = false
precision_high_decimals = 5
precision_high_sig_figs = 5
precision_min_segment = 20
precision_min_contrast = 0.8
flat_bar_steps = 3    # DQ107: flat bars are ordinary where bars span this many grid steps
pinned_step_share = 0.002  # DQ107, DQ501: with no ranged bar nearby, a step under this share of
                           # the price, with closes moving flat_bar_steps or fewer, is pinned
flat_bar_min_median_volume = 5000   # DQ107, DQ501: a series trading a median below this many
flat_bar_min_median_dollar_volume = 0  # shares (or dollars; 0: no floor) a day is thin: info,
flat_bar_volume_multiple = 5        # but a flat bar on this many times the median stays warn
# bounds = [-5, 25]   # DQ108: the range values must lie in; none by default

[coverage]            # DQ3xx; see doc/checks/DQ301.md for the model
frequency = "auto"    # or daily, weekly, monthly, quarterly, annual, irregular
block_sessions = 60
outage_start = 0.0001
outage_end = 0.05
prior_density = 0.999
prior_strength = 2
trade_size = 1000     # DQ301; and DQ107: a median volume under it is one lot a day
sparse_density = 0.8  # DQ302
publication_lag = 1   # DQ304
report = "run"        # DQ301: or "session"           (global only)
cohort_min_series = 3 # DQ303                          (global only)
cohort_max_tail = 1e-06                              # (global only)
confident_density = 0.95                             # (global only)
cohort_by = []        # DQ303's groups: exchange, asset_type, peer_group (global only)
cohort_failure_prior = 0.01  # DQ303: P(a group's load fails), per span (global only)
cohort_thin_day_sd = 0.3     # DQ303: sd of a session's log trading intensity (global only)
cohort_move_max_tail = 0.0001  # DQ601: the Poisson tail a cohort must beat (global only)

[price]               # DQ2xx; see doc/checks/DQ201.md for the model
candidate_tail_prob = 0.001  # score a bar whose return is this improbable,
floor_move = 0.5      # and every move of 50% or more either way
revert_max_bars = 5   # the longest bad print
volume_window = 40    # bars either side for volume levels
violent_range = 5     # a bar's log range this many times the usual: a violent session
ratio_tolerance = 0.01
split_ratios = ["2:1", "3:1", "3:2", "4:1", "5:1", "5:4", "8:1", "10:1", "15:1", "20:1",
                "1:2", "1:3", "1:4", "1:5", "1:8", "1:10", "1:15", "1:20", "1:25", "1:30",
                "1:40", "1:50", "1:100"]
provisional_bars = 3  # fewer bars after one than this: provisional, at most warn
block_decay = 0.5     # a bad print of k bars has prior weight block_decay^k (calibrated)
provisional_severity = "info"  # the most a pending provisional finding reports at:
                      # "info", or "warn" as 0.14 did (doc/checks/DQ201.md#the-newest-bars)
segment_gap = 60      # DQ205
volatility_discount = 0.97
tail_dof = 4
jump_prob = 0.03
jump_scale = 6
min_price = 1e-05     # prices outside [min_price, max_price] are implausible
max_price = 1000000
transform = "auto"    # point series: "log", "diff" (rates, spreads) or "auto" (log if all > 0)
dividend_tolerance = 0.015  # DQ705: how far an ex-date close may sit from the close before
dividend_amount_tolerance = 0.25  # less the amount: this share of the close, or of the amount
quote_steps = 1       # DQ403: an indicative quote moves about this many grid steps (sd)
quote_strength = 50   # DQ403: the class quote rate's weight, in bars, against the series' own
quote_follow = 0.5    # DQ403: the share of quotes that follow the value, not the last close
seam_tail_prob = 0.05 # where the bars change source (a source column), a move's screen
source_seam_bf = 30   # a change of source: for a segment, scale or short bad print, against a real move
source_era_bf = 10    # and where a later seam undoes the move: for a segment or scale

[price.classes."etf/3x/20+/liquid"]  # one class of series (below); no class is set by default
volatility = 0.04     # a day's, before the series' own returns
jump_prob = 0.05
jump_scale = 4

[priors]              # each explanation's prior weight for a scored bar
market_move = 0.9
bad_print = 0.05
bad_close = 0.01
unreported_split = 0.02
scale_error = 0.02
tick_move = 0.01
history_segment = 0.05
explained_split = 0.9 # with --actions: a split on file between the bars explains the move
explained_dividend = 0.9  # with --actions: a cash dividend on file between the bars came off
pending_distribution = 0.05  # with --meta: a NAV fund's drop with no dividend on file (x2 Sep-Dec)
split_on_file_error = 0.06  # with --actions: a split on file being wrong (DQ701-DQ704)
stale_run = 3e-05     # DQ501: a run of repeated closes being a stale feed, per bar
lost_volume = 0.001   # DQ403: a traded bar's volume lost, per bar (DE-14)
indicative_quote = 0.0001  # DQ403: a moved zero-volume mark, per bar, on a series that
                      # always trades; plus e^-(trades a day) on one that does not
copied_bar = 0.001    # DQ107: a bar's open, high and low overwritten with its close
dividend_slip = 0.5   # DQ705: a dividend ten times off the others is a slip, not special

[severity]            # p_error -> severity, for the probabilistic checks
info = 0.2            # below this, nothing is reported
warn = 0.6
error = 0.9

[calendar]            # see doc/calendar.md
name = "XNYS"         # or weekdays, 24x7
file = "sessions.csv" # optional reference calendar, relative to this file
exchange = "NASDAQ"   # which exchange to take from a multi-exchange file

[fafnir]
table_name = "core.daily_price"

[fafnir.tables]          # a statement finding's table_name, by statement (doc/output.md)
income = "core.income_statement"
balance_sheet = "core.balance_sheet"
cash_flow = "core.cash_flow_statement"

[calibration]         # written by `dorq calibrate` (doc/calibration.md)
version = "2026-10"   # names the fit; shown by `dorq config show`
p_error_map = [[0.02, 0.01], [0.5, 0.3], [0.97, 0.99]]  # raw -> calibrated p_error
unverified = "exclude"   # what dorq calibrate makes of an unverified label: or "include", "weight:x"
min_code_observations = 50  # the points a code needs for a map of its own

[calibration.ceiling]  # DE-17: a judging bars check's p_error at most this until it has a map
DQ107 = 0.85          # dorq's own; DQ701, DQ702, DQ703 and DQ704 the same
[calibration.codes]   # DE-17: a bars code's own map, written by dorq calibrate
DQ501 = []

[statements]          # the statement checks' settings: see doc/statements.md
identity_share = 0.005
tie_floor = 1e6
cash_tie_share = 0.02
quarter_spacing = [56, 126]
year_spacing = [300, 430]
coverage_floor = "1998-01-01"
nonnegative = []      # items that cannot be negative
never_absent = []     # items a reporting company always carries
null_is_zero = []     # items an identity reads as 0 where NULL
bounds = []           # "item <= item"
copy_min_items = 5    # DQ914: a copied row repeats at least this many items
cash_tie = []         # DQ904: [cash item, its change on the cash flow], or none
restricted_cash_from = "2018-01-01"  # the cash flow includes restricted cash from here,
restricted_cash_share = 0.1          # up to this share of the balance
break_rate = 0.05     # DQ903, DQ904 (DE-11): the cross-section's rate of breaks that are no
                      # error, in (0, 0.99), and the rate the identity priors hold at
break_rate_strength = 8  # periods of it a series' own break rate is shrunk toward
unexplained_is_error = false  # a break nothing explains counts toward p_error
chronic_share = 0.75  # a break in this share of at least chronic_min_periods periods
chronic_min_periods = 8   # of a type (2 to 1000) is chronic: one report for the series,
chronic_warn_share = 0.5  # at warn when its median gap is this share of the scale

[statements.identities]  # name = "item = item + item - item"

[statements.explained_by]  # DQ903: identity name = [items that explain its gap]

[statements.break_rates]  # DE-11: identity name, "cash" or "quarter_sum" = its
                          # cross-section rate, in (0, 0.99); dorq calibrate writes them

[statements.priors]   # the statement models: see doc/statements.md
bad_value = 0.001     # the value model (DQ911 to DQ919): the prior that any one
unit_error = 0.0002   # value is wrong in each way
sign_error = 0.0002
flow_scale = 0.08     # the class prior on a period's move (asinh scale)
stock_scale = 0.05
prior_weight = 6
identity_structural = 0.2465969639416065  # DQ903: relative weights, each in [1e-6, 1]
identity_version_error = 0.049787068367863944  # identity_reclassification before 0.17.0
identity_field_error = 0.3499377491111553
identity_unexplained = 0.3499377491111553
filing_late = 0.01    # DQ931: each in [1e-6, 0.5], the three below 0.95 together
filing_early = 0.002
filing_amendment = 0.002
period_missing = 0.01  # DQ941: relative weights, each in [1e-6, 0.5] (DE-34)
period_annual_only = 0.03
period_cadence = 0.0002

[statements.calibration]  # from dorq calibrate on statements: see doc/calibration.md
version = ""
dq90 = []             # a p_error map per sub-family: dq90 (DQ90x) to dq94 (DQ94x)
dq903 = []            # a code's own map, used before its sub-family's (DE-02)
```

The models' constants have tables of their own, all at the values dorq was built with
until one is set: `[price.model]`, `[coverage.model]`, `[coverage.cohort_model]` and
`[statements.model]`, with the tables under them. [constants.md](constants.md) lists
every key (since 0.28.0, DE-35), and `dorq config show` prints them.

Lists can also be written as one comma-separated string (`ignore = "DQ106, DQ107"`).

`p_error_map` is a list of `[raw, calibrated]` knots, with raw values strictly
rising and calibrated ones never falling, all in [0, 1]. A Bayesian check's
`p_error` is interpolated linearly between the knots, held at the end values
beyond them, and then mapped to a severity. An empty map, the default, leaves
`p_error` as the model computes it. `[statements.calibration]`'s `dq90` to `dq94`
are maps of the same form, one for each statement sub-family. They apply to the
checks whose `p_error` is a model's or a scored rule's: DQ903, DQ904, DQ911 to
DQ916, DQ919, DQ921, DQ922, DQ931, DQ932 and DQ942. A key named for a code (`dq903`,
`dq912`) is that code's own map, which its findings use before the sub-family's.
DQ902, DQ904 and DQ941 may have one too: theirs maps the raw score they report
(`detail.score`) to p_error, in place of the rule's fixed one
([calibration.md](calibration.md#verified-labels-a-codes-own-map-and-scored-rules)).
`[calibration.codes]` holds a bars or point-series code's own map, of the same
form; `[calibration.ceiling]` the most its p_error may be until it has one, in
[0, 1]. Each key sets its own code and leaves the others as they are. Either
takes the codes of the checks that judge, DQ106 to DQ899 less the rule checks
(DQ101 to DQ105, DQ108, DQ109); a statement code is an error there (it takes
`[statements.calibration]`). The default ceilings are 0.85 for DQ107 and DQ701 to
DQ704. A code's map replaces its ceiling; severity only ever falls
([calibration.md](calibration.md#a-bars-codes-own-map-and-its-ceiling-de-17)).
`unverified` and `min_code_observations` are read only by `dorq calibrate`.

## Include

```toml
include = "priors.toml"                       # or a list, read in order
include = ["team.toml", "fits/2026-10.toml"]
```

The included files are read first, and the including file's own keys are
applied over them. Paths are relative to the including file, and an included
file may itself include others, up to eight levels deep. A missing file, or a
file that includes itself, is an error. This is how a calibration from
`dorq calibrate` is used, and how a team shares a base configuration.

## Profiles

A profile applies settings to the series it matches. It can match on
`kind = "ohlcv" | "point" | "statements"`, on a list of series ids, and on the
fields of a `--meta` file: `asset_type`, `nav_priced`, `exchange`, `peer_group`,
`sector` and `leverage` (each a value or a list, but `nav_priced`, which is true or false;
`leverage` is a number, sign and all, and an empty one matches nothing;
`asset_type` and `sector` are matched ignoring case and spaces). Every key given must
hold, and a key on a metadata field never holds for a series the file does not
list. A profile with no `match` table applies to every series.

```toml
[profiles.rates]
match = { kind = "point" }
ignore = ["DQ106"]
price = { transform = "diff" }           # moves are changes: rates cross zero
integrity = { bounds = [-5, 25] }        # a yield in percent (DQ108)

[profiles.nav_funds]
match = { nav_priced = true }            # from --meta
ignore = ["DQ107", "DQ4"]                # a NAV strike is a flat bar, on no volume
integrity = { positive_point_series = true }

[profiles.etfs]
match = { asset_type = ["etf"], exchange = "ARCX" }
priors = { unreported_split = 0.05 }     # fund families split more often

[profiles.banks]
match = { kind = "statements", sector = "Financial Services" }
ignore = ["DQ904"]                       # its cash ties to no single line

[profiles.banks.statements]              # over [statements] (since 0.28.0)
break_rate = 0.1
identities = { income = "interest_income - interest_expense = net_interest_income" }

[profiles.banks.statements.model.values]
holds = 5
```

A profile's `select` and `ignore` entries are **added** to the global lists. Its
`integrity`, `coverage`, `price`, `priors` and `statements` settings replace the global
ones for the series it matches. That covers the [models' constants](constants.md) in
those tables. A profile's `[statements]` may set every key but `[statements.calibration]`:
its lists replace the global lists, and its `identities`, `explained_by` and
`break_rates` add to the global ones, or replace one of the same name. Its error priors
must sum to less than 0.95 with the ones it leaves alone. The run-wide coverage keys
(`report`, the cohort settings and `[coverage.cohort_model]`) can't be
set per profile. When two
profiles match the same series, they are applied in name order, so where they
disagree the later name wins.

A profile in an included file and one of the same name in the including file are one
profile (since 0.29.0): the including file's keys replace the included ones, and its
`match` table, if it has one, replaces the included one whole. This is how the priors
`dorq calibrate` fits for a profile join the profile you wrote.

## Classes of series

`[price.classes]` holds what the price model knows of one class of series (since 0.29.0,
DE-32). `dorq calibrate` writes it ([calibration.md](calibration.md#classes-and-profiles)).
A class's name has four parts:

| Part | Values | From |
|---|---|---|
| asset type | as in `--meta`, in lower case; `unknown` without one | `--meta` |
| leverage | `1x`, `2x` (over 1, to 2), `3x` (over 2), by size: −2 is `2x` | `--meta`; none is `1x` |
| price | `<1`, `<5`, `<20`, `20+` | the series' median price |
| dollar volume | `thin` (under 100,000 a day), `liquid` | the series' medians; `liquid` without volume |

A key left out is the global setting: `volatility` is then `[price.model]`'s table times
the size of the leverage. A `jump_prob`, `jump_scale`, `class_volatility` or
`thin_volatility` set later (by the including file, or by a profile) replaces the classes'
own too. A profile's `[profiles.NAME.price.classes]` goes over both. Classes apply to
prices, not to series judged by differences (rates that cross zero).


## Command-line options

The options with the same meaning as a key above are `--select`, `--extend-select`,
`--ignore`, `--min-severity`, `--fail-on`, `--format`, `--threads`, `--kind`,
`--input-format`, `--calendar`, `--calendar-file`, `--calendar-exchange` and
`--columns date=trade_date,series=security_id`. Each one overrides the file:

- `--select` replaces the list.
- `--extend-select` and `--ignore` add to their lists.
- A `--columns` field replaces that field's column.

`--actions F`, `--meta F` and `--market F` name the context inputs, which have no
config keys; doc/context.md describes them. `--restore F` checks the series as
they stood before repairs, `--restore-actions F` the actions as they stood, and
`--labels F` supplies the labels whose `remove` dates go with them
(doc/labels.md). `--show-info` is `--min-severity info`. `--show-evidence` adds each violation's
suggested action, hypotheses and evidence to text output (doc/output.md). `--exit-zero` always exits 0. `--as-of
DATE` sets the date DQ304 judges staleness against; by default it is the latest
session with a bar anywhere in the input.

## What config_hash covers

Every record carries `dorq.config_hash`, a hash of the settings that can change
what is reported, so a flag can be traced to the settings that produced it. It
covers:

- the effective settings from the config file, with what it includes and its
  profiles;
- the options that override a key: `--select`, `--extend-select`, `--ignore`,
  `--min-severity` (and `--show-info`), `--kind`, `--columns`, `--calendar`,
  `--calendar-file` and `--calendar-exchange`;
- a reference calendar by its content, not its path, so the same sessions read
  from another directory hash the same;
- the `--items` file by its content, in the same way;
- `[statements]` and `[fafnir.tables]`, but only where they differ from their
  defaults: the releases that added them (DR-0901, DR-0902) left every existing
  hash as it was. So did DR-0911's identity and filing priors and
  `[statements.calibration]`, DE-13's `[price] block_decay` and
  `provisional_severity`, and DE-14's `[price] quote_steps` and `quote_strength`
  (and 0.24.0's `quote_follow`), and DE-22's `seam_tail_prob`, `source_seam_bf` and `source_era_bf`,
  and `[priors] lost_volume`, `indicative_quote`, `copied_bar` and
  `dividend_slip`, and DE-11's `[statements]` `break_rate`,
  `break_rate_strength`, `unexplained_is_error` and the `chronic_*` keys, and
  `[statements.break_rates]`, and DE-35's constants ([constants.md](constants.md)).

It does not cover:

- the keys that change only presentation, speed or the exit status: `format`,
  `threads`, `fail_on` and `input_format`, from the file or the command line;
- the inputs of a run: the data, `--actions`, `--meta`, `--market`, `--restore`,
  `--restore-actions`, `--labels`, `--as-of` and `--since`. Other inputs give other reports under the
  same hash. fafnir passes a new `--as-of` every night, and its hash stays the same
  for as long as its settings do;
- the dorq version, which every record carries beside the hash.

To reproduce the hash a run reported, run its command line with `check` replaced
by `config show`:

```bash
dorq check --config dorq.toml - --format fafnir --calendar-file sessions.csv --calendar-exchange NASDAQ --as-of 2026-10-09
dorq config show --config dorq.toml - --format fafnir --calendar-file sessions.csv --calendar-exchange NASDAQ --as-of 2026-10-09
```

`config show` takes every option `check` takes, so the line can be passed as it
is. It reads the config file and the reference calendar, and none of the inputs;
the options that change no setting are listed apart in `dorq config show --help`.
When options change the settings, its `# source:` line ends `with command-line
options`.

## Reading input

- **Formats.** CSV, TSV, JSON Lines and JSON arrays. The format is detected from
  the file's extension or by sniffing its content. JSON records must be flat; a
  number's precision is read from its text.
- **Columns.** Columns are matched by alias, ignoring case, spaces, underscores
  and hyphens: `Date`, `trade_date`, `Adj Close`, `Vol` and so on. When an input
  has `close` as well as `adj_close`, the raw `close` wins. A lone `symbol` column
  names the series; beside a `security_id` column it becomes the label. A FRED
  download (`observation_date,DGS10`) works as it is: the one column left over is
  the value. Bars may also carry a `source` and a load date (`loaded_on` or
  `known_from`): doc/context.md, "Bars: source and load date".
- **Grouping.** Up to 256 MiB of input in total is read whole before checking, so
  rows may come in any order. Larger input, and stdin, is checked as it is read.
  That keeps memory to roughly one series per thread, but it needs every row of a
  series together, as `ORDER BY series, date` gives. A series that reappears
  later in the input is an error (exit 3). `--buffer` reads everything first
  whatever the size.
- **Empty input.** An empty input is an error (exit 3). A pipeline whose export
  step failed looks exactly like an empty input, so an empty input is not treated
  as a clean run. A header with no rows is fine.
