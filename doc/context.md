# Context inputs

dorq judges a series by its own bars. These optional files add context:

| Option | What it holds | What it does |
|---|---|---|
| `--actions F` | splits and dividends on file | explains moves at a split's or a dividend's ex-date; enables DQ701–DQ705 |
| `--meta F` | per-series metadata | profiles match on it; `tick_size` replaces the inferred tick; `peer_group` feeds DQ601 |
| `--market F` | a market reference series (an index, SPY) | moves are judged net of the market; enables DQ602 |
| `--items F` | statements' line items: their statement, class and sign | decides which columns of a statements input are items ([statements.md](statements.md#--items)) |

fafnir passes exports of `core.corporate_action` and `core.security`, and dorq
accepts their column names as they are. Each file is CSV or TSV: the delimiter is
whichever of tab and comma the header line has more of. Column names are matched
ignoring case, spaces, `_` and `-`.

A file that cannot be read as a whole stops the run with exit status 3, naming
the file: one that cannot be opened, is empty, lacks a required column, or has an
unterminated quote. A row that makes no sense (a split with no ratio, a dividend
with no amount, an unknown action type, a date that is not one) is skipped and
reported as DQ109, and the run goes on: one bad row must not cost every other
check ([ADR 0004](adr/0004-bad-rows-are-findings.md)). In a metadata file, a field
that cannot be read is left unset, and a series listed twice keeps its first row.

Series are matched by id: the series column of the bars. When a series has no row
under its id, its label (a ticker, from `--columns label=...`) is tried.

## Bars: source and load date

Two optional columns of the bars themselves, not a separate file (plan item
DE-22). dorq runs without them as before, and its output is then the same byte
for byte.

| Column | Also accepted | Meaning |
|---|---|---|
| `source` | `vendor`, `datasource`, `provider` | who supplied the bar: any text, compared as it is |
| `loaded_on` | `loaded_at`, `load_date` | the day the bar was written; a timestamp's date is taken |
| `known_from` | | the day the bar became known; with `loaded_on`, the newer of the two |

- **A change of source** between two bars is a seam. A move at a seam is judged at
  a lower bar, and the seam is evidence for another vendor's history at another
  level, or an era of it (DQ205, doc/checks/DQ205.md). A change of source at the
  same level reports nothing.
- **A load date** groups bars by the day they were loaded, across series: many
  series with one pattern in one day's bars are one load fault (DQ306,
  doc/checks/DQ306.md). Each series' first load is its backfill and takes no part.
- A blank cell names no source or no load date. A load date that is not one is
  left unset and reported as DQ104, as any unreadable field.

## Corporate actions: `--actions`

| Column | Also accepted | Meaning |
|---|---|---|
| `series` | `security_id`, `id`, `symbol`, `ticker` | the series |
| `ex_date` | `date`, `effective_date`, `trade_date` | the ex-date |
| `type` | `action_type`, `kind` | `split` or `dividend` |
| `numerator` | `split_numerator` | new shares (a 2-for-1 split is 2:1) |
| `denominator` | `split_denominator` | old shares |
| `amount` | `dividend_amount`, `dividend` | the cash dividend per share |

```csv
security_id,ex_date,action_type,split_numerator,split_denominator,dividend_amount
LIQ02,2022-01-24,split,2,1,
LIQ48,2015-05-27,dividend,,,0.26
```

A split multiplies the price by `denominator / numerator` from its ex-date on. dorq
expects **raw** bars, not adjusted ones (plan Q3): only raw bars with the actions
beside them can show a split that is misdated, not real, at the wrong ratio, or
applied twice.

With `--actions`:

- **A split on file explains the move it spans.** When a split's ex-date falls
  after one bar and on or before the next, the price model weighs a further
  explanation, `explained_split`: the move is the split's ratio plus an ordinary
  move (doc/checks/DQ201.md). The move is then reported as DQ209 (info), "the 2:1
  split on file". This holds when the ex-date is a session with no bar, as on a
  thin name: the split is between two stored bars. A zero-volume bar that moves by
  a split's ratio across its ex-date is not a DQ403 move.
- **A split on file needs no volume to confirm it.** A feed's unadjusted volume is
  sometimes adjusted for the split already, and a reverse split draws a burst of
  trading, so the volume after may be anywhere from unchanged to the ratio. The
  move must still match the ratio within an ordinary move.
- **Every split on file is judged against the bars** (DQ701–DQ704). Two rows at
  the same ratio a few sessions apart, the bars moving once, are a duplicate
  (DQ702, `delete_split`), and a misdated split is never re-dated onto a date that
  holds its twin.
- **A cash dividend on file explains the drop at its ex-date.** When dividends
  on file have ex-dates after one bar and on or before the next, the price model
  weighs `explained_dividend`: the move net of them, `close / (previous close −
  dividends)`, is an ordinary move. A fund's year-end distribution, a third of
  its price, is then DQ209, "the 8.87 dividend on file", not an unreported 3:2
  split. A dividend smaller than an ordinary move is not weighed, and one DQ705
  reports at error is not credited. A wrong dividend on file invents no move:
  where the price did not drop, nothing is reported. A cohort of fund
  distributions on file is not DQ601.
- **Dividends are checked** against the price and the series' other dividends
  (DQ705). A zero or negative amount is read and reported there, not refused:
  fafnir's `core.corporate_action` allows a zero. A dividend ten times the others
  that the ex-date close fell by is corroborated (info), and a switch to daily
  accruals is reported once.
- **`--restore-actions F`** puts the actions back as they stood before repairs,
  over `--actions`: for each series, ex-date and type the file names, its rows
  replace the `--actions` rows, and a row marked `added_by_repair` only takes them
  out (doc/labels.md).
- A split the bars show but the file does not have is still DQ203.
- **On statements, the splits put the share counts into one terms** (DQ921,
  DQ922): a count stored at its version's `known_from` is multiplied by the splits
  with later ex-dates. A count that still steps by a clean ratio is a split missing
  from the file (a context gap, with `add_split` and the window its ex-date is in),
  or a count stored in the wrong terms ([statements.md](statements.md#share-counts)).
  Without `--actions`, DQ921 judges nothing.

## Metadata: `--meta`

| Column | Also accepted | Meaning |
|---|---|---|
| `series` | `security_id`, `id`, `symbol`, `ticker` | the series |
| `asset_type` | `type` | `equity`, `etf`, `fund`, `rate`, ... (matched ignoring case) |
| `nav_priced` | `nav` | `true` or `false` |
| `tick_size` | `tick` | the exchange tick |
| `leverage` | `leverage_factor` | how many times its index a fund moves in a day: `3`, `-1`, `2x`. Empty: not leveraged |
| `peer_group` | `family` | series that move together (a fund family) |
| `exchange` | `exchange_code`, `mic` | the listing exchange |
| `currency` | `trading_currency`, `trade_currency` | the currency it trades in (DQ944) |
| `first_trade_date` | `first_price_date`, `first_trade`, `ipo_date` | its first trading day (DQ941, DQ943) |
| `last_trade_date` | `last_price_date`, `last_trade` | its last (DQ941, DQ942, DQ943) |
| `active` | `is_actively_trading`, `is_active`; `is_delisted`, read the other way | still trading (DQ942) |
| `delisted_date` | `delisted_on`, `delist_date` | the day it was delisted |
| `sector` | `sector_name` | its sector: profiles match on it |
| `industry` | `industry_name` | its industry |
| `statements_expected` | `has_statements`; `first_quarter`, set when not empty | the vendor files statements for it (DQ943) |

Every column but `series` is optional, and a series may appear only once. The other
names are fafnir's (`core.security`, `core.vendor_security`). A date may be a
timestamp, read as its day.

- **Profiles** can match `asset_type`, `nav_priced`, `exchange`, `peer_group`, `sector`
  and `leverage`
  (doc/configuration.md). A profile that matches on one of these never matches a
  series the file does not list.
- **`tick_size`** replaces the tick dorq infers from the date and price, in the
  price model's grid (DQ2xx), DQ107 and DQ403. The grid is still at least the
  decimals the prices are written to.
- **`leverage`** (since 0.29.0): the price model expects a fund to move that many times as
  far. Its size multiplies the class prior on volatility, and with `--market` its beta
  starts from the leverage, sign and all, instead of 1. With `asset_type` it names the
  series' class, which `dorq calibrate` fits
  ([calibration.md](calibration.md#classes-and-profiles)). A value that is not a multiple
  between -10 and 10, or is 0, is left unset (DQ109).
- **`peer_group`**: siblings in a group that move by the same split ratio on the
  same day are evidence that each split (DQ601).
- **Load groups** (`[coverage] cohort_by`): `exchange`, `asset_type` or
  `peer_group` split the input into groups whose loads DQ303 judges apart, thin
  series included (doc/checks/DQ303.md, "A group's failed load").
- **The trading life and statements** (DQ94x, statements only): a period is
  expected only while the security traded, and from the coverage floor; a security
  no longer trading is not stale. After a statements input, dorq visits each meta
  series the input did not have, in the file's order, as a series with no rows: one
  with `statements_expected` is DQ943's. A bars run reads these fields and makes
  nothing of them: its output is the same with them or without.
- **`nav_priced`**: a fund struck once a day at NAV. Its fall of 2% to 35% that
  holds, with no dividend on file to explain it, is likely a distribution the
  actions file does not have yet (DQ209, `pending_distribution`;
  doc/checks/DQ201.md). Its bars have no range or volume to judge by, so DQ203
  needs none from it.

## Market reference: `--market`

A file holding one series, bars or points, read like the main input (CSV, TSV,
JSON Lines or JSON; columns found by their usual names). Its close, or value, is
the market's level.

With `--market`, for each series on the log scale:

- **The market's move is taken out.** Each bar's return is reduced by beta times
  the market's return over the same span (from the market's level on or before
  each bar's date). Beta is a discounted regression of the series' returns on the
  market's either side of the bar (about 100 returns each way), shrunk toward the
  series' own beta, which is shrunk toward 1 by twenty market-sized returns.
  Returns spanning more than five sessions, or more than five robust standard
  deviations, do not count toward beta: a split or a bad print says nothing about
  it.
- **The volatility estimate and every hypothesis then see the residual move**: a
  crash day's fall is the market's, not the series'.
- **A beta error widens the ordinary move**: the residual of a market move m
  carries an error of about 0.5 × m. On a quiet day that is nothing; on a crash
  day it widens every series' ordinary move, so correlated moves stop producing
  reports.
- **DQ602** reports, at info, the days the market moved five or more standard
  deviations of its own recent moves.

Point series on the difference scale (rates) are not adjusted.

## Line items: `--items`

For a statements input ([statements.md](statements.md)): what each line item is,
in the shape of fafnir's `ref.statement_line_item` (`column`, `statement`,
`item_class`, `sign_convention`, `is_subtotal`). Only the columns it lists are
read as items. It names items, not series, so its DQ109 reports are filed under no
series. Its content is part of `config_hash`.
