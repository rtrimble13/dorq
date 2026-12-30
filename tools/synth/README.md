# dorq-synth

Synthetic market data with labelled faults, and a scorer that measures dorq's
precision and recall against the labels (plan item DR-0308). Synthetic financial
statements (DR-0903) [follow](#statements). The tool is built with the tests, and
`ctest -R synth` runs the gate in [gates.txt](gates.txt) on two seeds.

```bash
dorq-synth generate --seed 1 --out /tmp/synth   # bars, points, labels, actions, meta, market
dorq /tmp/synth/bars.csv /tmp/synth/points.csv --config tools/synth/dorq.toml \
     --actions /tmp/synth/actions.csv --meta /tmp/synth/meta.csv \
     --market /tmp/synth/market.csv --exit-zero --format csv --show-info > /tmp/synth/results.csv
dorq-synth score --labels /tmp/synth/labels.csv --results /tmp/synth/results.csv \
                 --gates tools/synth/gates.txt --verbose
dorq-eval --labels /tmp/synth/labels.jsonl --results /tmp/synth/results.csv --complete \
          --html /tmp/synth/report.html     # the same, plus calibration (tools/eval)
```

The generator draws from its own PRNG (xoshiro256**) and its own normal and t
samplers, so a seed gives the same data with any C++ library.

## The market

2,000 XNYS sessions from 2015, and 600-750 from 1998 for the 1/16-tick names.

| Class | Series | Price | Daily volatility | Volume a day |
|---|---|---|---|---|
| Liquid (`LIQ`) | 60 | $20-200 | 1.2-2.5% | 0.5-5M |
| Mid (`MID`) | 30 | $5-40 | 2.5-4% | 30-300k |
| Thin (`THN`) | 20 | $1-10 | 4-6% | 300-3,000, no bar on 30% of sessions, no trade on 15% |
| Penny (`PNY`) | 10 | $0.03-0.09 on a cent grid | 3-6% | 0.1-1M |
| Sixteenths (`SXT`) | 5 | $0.15-0.50 on a 1/16 grid, 1998-2000 | 3-5% | 10-100k |
| Rates (`RAT`, in `points.csv`) | 8 | a level of 0.2 (three of them) or 1-6, quoted to 0.01 | 0.03 a day, Student t | - |

Returns are GARCH(1,1) with Student t (4 degrees of freedom) innovations, plus a
market factor with one crash day (a fall of 10-15%, then a volatile aftermath).
Volume follows an AR(1) level, rises with the size of each day's move, and surges
3-10 times on earnings days. Liquid and mid names have two to four earnings
reactions of 8-35%. Bars open between the previous close and the close, with
highs and lows around them, rounded to the price grid. A traded day's prints land
on both sides of the spread, so the range spans at least a tick on most days; on
a coarse grid that is most of the range.

The rates are point series that revert slowly to their level. They take
quarter-point policy moves, at most one every 30 sessions, and the three near
0.2 cross zero. [dorq.toml](dorq.toml) is the config the gate runs with: the
defaults, plus a `rates` profile that puts point series on the difference scale
(`transform = "diff"`) with bounds of [−5, 25].

The context files (doc/context.md):

- `actions.csv` holds splits and dividends, under fafnir's column names
  (`core.corporate_action`);
- `meta.csv` holds every series' `asset_type`, `peer_group` and `exchange`;
- `market.csv` holds the market factor as an index level (series `market`).

## Labels

`labels.csv` has a row per injected fault and a row per hard negative. For a
fault, `expect` is the code dorq should report. For a hard negative, `expect` is
empty and `codes` is the code prefix a report would be wrong under.
`labels.jsonl` holds the same labels in the schema of
[doc/labels.md](../../doc/labels.md), for `dorq calibrate` and dorq-eval. A fault
becomes a `data_error`, except a split missing from the data (DQ203, DQ601),
which becomes a `context_gap`. A hard negative becomes a `market_fact`.

| Kind | Expect | What was done |
|---|---|---|
| `bad_print` | DQ201 | 30 blocks of 1-3 bars multiplied by a decimal slip (×10, ×0.1, ×100, ×0.01) or a plausible wrong factor (×1.35-2.5 either way), on ordinary or low volume |
| `bad_close` | DQ204 | 12 closes multiplied by such a factor, the rest of the bar left alone |
| `unreported_split` | DQ203 | 16 splits: forward (2:1, 3:1, 3:2, 4:1) above $25, reverse (1:5, 1:10, 1:20) below $8; prices divided and volume multiplied from the ex-date |
| `scale_era`, `scale_to_end` | DQ202 | 12 eras of 20-250 bars, or to the end, at ×100, ×0.01, ×1000 or ×0.001 |
| `history_segment` | DQ205 | 6 histories that stop for 100-300 sessions and resume as another security at $10, $20 or $25 |
| `history_gap` | DQ301 | the gap before each of those |
| `outage` | DQ301 | 8 runs of 1-8 sessions missing from liquid names |
| `failed_load` | DQ303 | one session missing from 70% of the liquid names |
| `flat_bar` | DQ107 | 8 liquid bars with the close copied into open, high and low, on 1.2-3 times the median volume |
| `series_ended` | DQ304 | the 1/16 names, which stop in 2000 |
| `volume_units` | DQ401 | 6 eras of 60-200 bars on liquid names, every third to the end, with volume ×100, ×0.01 or ×1000 |
| `zero_volume_move` | DQ403 | 6 liquid bars whose close moved, with their volume set to zero |
| `stale_feed` | DQ501 | 8 runs of 2-5 bars repeating the close before them (half of them the whole bar), volume still arriving |
| `rate_bad_print` | DQ201 | a rate value ×100 (two series), and a value of 999 (one) |
| `rate_out_of_bounds` | DQ108 | those values, where they fall outside [−5, 25] |
| `rate_decimal_era` | DQ202 | 30-150 values stored ×0.01 (two series) |
| `family_split` | DQ203, and DQ601 (`*`) | four liquid names in peer group `FAM1` split 2:1 on the same day, none of it on file |
| `split_misdated` | DQ701 | 4 splits in the bars, on file 1-3 sessions away |
| `split_without_jump` | DQ702 | 4 splits on file that the bars never show |
| `split_ratio_mismatch` | DQ703 | 4 splits on file at the wrong ratio: inverted, or another split's |
| `split_double_applied` | DQ704 | 3 splits the bars apply at the ex-date and again 2-12 sessions later |
| `dividend_slip`, `dividend_above_price` | DQ705 | 3 dividends ×100, and 2 at four times the price (quarterly dividends on every liquid name); and (DE-14) 2 slips of ×10 from an amount whose ten times is at least eleven times the series' median amount and yield |
| `hn_split_on_file` | - | 8 splits on file, in the bars at their ex-date (DQ2 and DQ70) |
| `hn_split_between_bars` | - | 3 reverse splits on thin names whose ex-date is a session with no bar (DQ2 and DQ70) |
| `hn_earnings` | - | each earnings reaction |
| `hn_crash` | - | the crash day, every series |
| `hn_tick` | - | every penny and 1/16 series, all its bars |
| `hn_thin` | - | every thin series, all its bars (DQ20x only) |
| `hn_indicative_quote` | - | (DE-14) 4 untraded days on each thin name marked a step of its price grid from the last close (DQ403) |
| `hn_quote_drift` | - | (0.24.0) 2 untraded days on each thin name marked, at one price, 3-8 steps of the grid from the last close: a quote that followed the value (DQ403) |
| `hn_dividend_mark` | - | (0.24.0) 1 mark on each thin name carried through a dividend's ex-date on file, then marked down by the amount, at one price, the session after (DQ403) |
| `hn_real_flat` | - | (DE-14) 6 days at one price on mid names under $8 whose bars nearby span six steps of their grid or fewer, on 1-1.2 times their volume (DQ107) |
| `hn_special_dividend` | - | (DE-14) 6 dividends 12-40 times the usual that the price falls by, on a day that also moves 2-4% half the time (DQ705) |
| `hn_rate` | - | every rate series, all its values (DQ2xx only) |

Faults keep 60 sessions clear of each other and of earnings days, so each label
is unambiguous.

## Scoring

Only violations at warn and above count. A violation matches a label when its
date range overlaps the label's, give or take 3 calendar days (a cross-sectional
label matches only a cross-sectional row). Per code:

- **precision**: the share of its violations that match a fault expecting that
  code;
- **fault precision**: the share that match any fault;
- **recall**: the share of faults expecting that code that it reports.

A violation that matches no fault but overlaps a hard negative counts as a hit
for that kind. `--verbose` lists the false positives, hard-negative hits and
misses for the codes the gates judge.

## The gate

[gates.txt](gates.txt) holds the minimum precision and recall per check and the
most hard-negative hits per kind. At M3 the bar is the plan's: DQ201 and DQ203 at
precision 0.9 or better, and no earnings gap, crash day or tick move reported at
warn. Across seeds 1-14 the gates hold on 12. Seeds 8 and 9 report three thin
names' spike-and-revert trades (two are allowed), and seed 9 brings DQ201's
precision to 0.88. Thin names' spike-and-revert trades are genuinely ambiguous.

At M5 the gate runs dorq with all three context files, and adds DQ601 and
DQ701–DQ705. No split on file is reported, at its ex-date or between two bars.
DQ703 and DQ704 miss one fault now and then: a wrong ratio a few percent from
the one on file, or a doubled split in a volatile spell. DQ203's precision gate
is 0.85: when DQ704 misses a doubled split, the second move is reported as DQ203,
at the right bar. With the market taken out, a thin name's ambiguous move
sometimes crosses the warn line, and the gate allows three such moves.

At M4 the gate adds DQ108 and DQ403 at 1.0 and 0.9, DQ401 at precision 0.9 and
recall 0.8, and DQ501 at 0.8 and 0.6. On seeds 1-6, DQ501 misses one to three
runs a universe, all of them two to four bars long. A quiet stock repeats its
close twice now and then, so such runs are reported at info if at all. A
rate's quarter-point move that half-reverts the next day is ambiguous; one
such report is allowed.

DQ107 is held to fault precision 0.5 and recall 0.9. It reports 8-13 bars a
universe since DE-14: every injected flat bar, other faults that leave a bar flat,
and a few flat days the generator makes on low-priced liquid names, on one and a
half to three times the volume of bars five or more steps wide, which no real day
at one price would show. DE-13 moved the newest-bar faults, flat newest bars it
counted among faults, to [their own universe](#the-newest-bars).

DE-14's cases are drawn last, after every other, so the rest of a seed's universe
is as it was. Against 0.15.0's rules on seeds 1-8, warn-and-above reports on them
fall from 69-77 indicative quotes a universe to none, real flat days from up to 6
to none, and special dividends from up to 3 to at most 1 (a special on a day that
moves about as much again, or one whose series pays 0.03 to 0.16 a quarter, can
read as a slip). DQ705's gates allow that one, at precision 0.8 and recall 0.85.
All gates hold on seeds 1-7; seed 8 misses DQ201's precision by one thin name's
spike, as it did before. On the penny and 1/16 series it reports 0-4
bars, where it reported over a thousand before it learned the price grid.

DQ403's moved marks (0.24.0) are drawn after DE-14's, so again the rest of a
seed's universe is as it was. On seeds 1-8, 0.23.1 reported one to three of them
at warn and above a universe on all but seed 7, which put DQ403's precision at
0.67-0.86; 0.24.0 reports none, and DQ403's precision and recall are 1.00. The
gates hold on seeds 1-7, and seed 8 misses DQ201's precision as before.

## The newest bars

`dorq-synth newest` writes a universe whose every series ends with an event on one
of its last three bars, fewer than `provisional_bars` from the end, and the same
series ten sessions on (plan item DE-13). It draws from its own random stream.

```bash
dorq-synth newest --seed 1 --out /tmp/nb       # end.csv, later.csv, labels.csv
dorq /tmp/nb/end.csv --config tools/synth/dorq.toml --exit-zero --format csv \
     --show-info > /tmp/nb/end-results.csv
dorq-synth score --labels /tmp/nb/labels.csv --results /tmp/nb/end-results.csv \
                 --gates tools/synth/gates-newest-end.txt --verbose
```

- `end.csv`: 320 sessions from 2024-01-02 of 40 liquid names (`NLQ`), 40 quiet
  funds (`NFD`: $4-120, 0.4-0.9% a day, no earnings) and 20 mid names (`NMD`),
  each with one event on one of its last three bars.
- `later.csv`: the same series ten sessions on.
- `labels.csv`: one label per event, and the history's earnings (`hn_earnings`).

| Kind | Expect | What was done |
|---|---|---|
| `newest_jump` | - | a real move of ×1.25-2 either way, off any clean split ratio, which trades from the old level to the new on 1.5 to 12 times the usual volume, decaying after; the level holds (DQ2) |
| `newest_split` | DQ203 | a split the data does not record: forward (2:1, 3:1, 3:2, 4:1, 5:1) from $12, reverse (1:4, 1:5, 1:8, 1:10, 1:20) below, volume inverse; no two series split by one ratio on one night (DQ601's cohort) |
| `newest_bad_print` | DQ201 | one bar (60%) or two at a decimal slip (×10, ×0.1) or a wrong factor of ×1.35-2.5 off any split ratio, on 0.2-1 times the volume; the later view reverts |
| `newest_evident` | DQ201, DQ202 or DQ204 | a bad bar with evidence in itself, in turn: it moved on no volume; only its close is off, outside its own range; or it is ×10^6, at a price no security trades at |
| `newest_scale` | DQ202 | the level ×100, ×0.01, ×1000 or ×0.001 from the event to the end |

[gates-newest-end.txt](gates-newest-end.txt) scores `end.csv`: what is reported
at warn and above must be right (precision 0.95 for DQ201 to DQ204), no real jump
is an error at warn, and the bad bars with evidence in themselves are found (0.9).
[gates-newest-later.txt](gates-newest-later.txt) scores `later.csv`: each event
under the code it expects (recall 0.9 per kind). Besides the per-code metrics,
these use `<kind> recall`: the share of a fault kind's labels found at warn and
above under a code they expect. `ctest -R synth.newest` runs both on seeds 1
and 2.

On seeds 1-3, as of the end, DE-13's pending findings make warn-and-above
precision 1.00 for every DQ20x code, on 27-30 reports. With `[price]
provisional_severity = "warn"` (0.14's behaviour) it is 0.86-0.91 for DQ201 and
0.88-0.96 for DQ202, on 80 reports: unreported splits and changes of scale
reported as bad prints, with a repair that deletes correct bars. Ten sessions on,
every event of every kind is found.

## Sources and load dates

`dorq-synth provenance` writes bars with a `source` and a `loaded_on` column, and
the same bars without them (plan item DE-22). It draws from its own random stream.

```bash
dorq-synth provenance --seed 1 --out /tmp/pv   # bars.csv, plain.csv, labels.csv
dorq /tmp/pv/bars.csv --config tools/synth/dorq.toml --exit-zero --format csv \
     --show-info > /tmp/pv/results.csv
dorq-synth score --labels /tmp/pv/labels.csv --results /tmp/pv/results.csv \
                 --gates tools/synth/gates-provenance.txt --verbose
```

- `bars.csv`: 600 sessions from 2020 of 40 liquid names (`PLQ`) and 20 mid names
  (`PMD`), with earnings. Every bar is `vendorA`'s, loaded the night after its
  session; the first 400 sessions in one first load.
- `plain.csv`: the same bars without the two columns.
- `labels.csv`: one label per fault, and the hard negatives.

| Kind | Expect | What was done |
|---|---|---|
| `source_seam` | DQ205 (or DQ203 within 3% of a split ratio) | the bars before a seam are `vendorB`'s, at ×1.1-1.5 either way |
| `source_era` | DQ205, at each end | 20-120 sessions of `vendorB`'s bars at another level inside `vendorA`'s |
| `late_fill` | DQ306 | on six series, 3-5 sessions filled late, on one night, as copies of the close before with no volume |
| `hn_source_switch` | - | a change to `vendorC` at the same level (DQ2) |
| `hn_first_load` | - | the first load, which holds every seam and era (DQ306) |
| `hn_vendor_batch` | - | 20 old sessions of the other series loaded again on one night, as they were (DQ306) |

[gates-provenance.txt](gates-provenance.txt) holds DQ205 at precision 0.95 and
recall 0.75, the eras at 0.9 and DQ306 at 1.0, with no report on a hard negative.
`ctest -R synth.provenance` runs it on seeds 1 and 2, generating each twice to
hold the files byte for byte, and checks that without the columns no report names
a source or a load. On seeds 1-5, with the columns, DQ205 has precision 1.00 and
recall 0.82-1.00 (the seams it misses are under ×1.15, or on a volatile day), and
DQ306 finds the late fill and nothing else. Without them DQ205 reports nothing:
1-3 of the 22 seams and era ends are found, all as DQ203 splits.

## Feeds: a venue's partial outage and a family's split

`dorq-synth feeds` writes thin funds whose vendor drops a few days for some of
them, and a fund family that splits on the newest bar (plan item DE-21). It draws
from its own random stream.

```bash
dorq-synth feeds --seed 1 --out /tmp/fd   # bars.csv, meta.csv, labels.csv
dorq /tmp/fd/bars.csv --meta /tmp/fd/meta.csv --config tools/synth/feeds.toml \
     --exit-zero --format csv --show-info > /tmp/fd/results.csv
dorq-synth score --labels /tmp/fd/labels.csv --results /tmp/fd/results.csv \
                 --gates tools/synth/gates-feeds.txt --verbose
```

- `bars.csv`: 500 sessions from 2023 of 40 thin funds (`FND01`-`FND40`, on
  `XARC`, in ten families of four) and 30 liquid names (`LQS`, on `XNAS`, with
  earnings). A fund's chance of no trade on a session, *q*, is log-uniform from
  0.01 to 0.2; on a session at trading intensity *s* it trades with probability
  1 − *q*^*s*.
- `meta.csv`: `asset_type`, `peer_group` (the family) and `exchange`.
  [feeds.toml](feeds.toml) groups loads by exchange (`cohort_by`).
- `labels.csv`: one label per fault, and the hard negatives.

| Kind | Expect | What was done |
|---|---|---|
| `group_load_failure` | DQ303 | two outages on `XARC`: 8 funds for 3 sessions and 5 for 2, drawn at random from the funds outside the last family |
| `feed_gap`, `feed_gap_dense` | DQ303's `members` (DQ301 at info) | each fund an outage hit; dense when it trades on 95% of sessions or more |
| `family_split` | DQ601, and DQ203 per member | the last family's four funds move ×0.5 on the newest bar, with no split on file |
| `hn_half_day` | - | XNYS half days, at intensity 0.5 (DQ30) |
| `hn_thin_day` | - | three sessions at intensity 0.6 (DQ30) |
| `hn_earnings` | - | the liquid names' earnings days (DQ2) |

[gates-feeds.txt](gates-feeds.txt) holds DQ303 at precision 1.0 and recall 0.5,
DQ601 at 1.0, DQ203 at precision 1.0 and recall 0.75, at most 5 DQ301s at warn,
and no report on a thin day. `ctest -R synth.feeds` runs it on seeds 1 and 2,
generating each twice to hold the files byte for byte, and checks that a DQ303
names at least 90% of the outages' members, 85% of the series it names being
ones they hit. On seeds 1-6 DQ303 finds 11 of the 12 outages, with no false one;
the one missed is a 2-session outage over 5 funds (P = 0.02), at the edge of what
a thin day explains. Every member of the outages found is named (one fund that
also had no bar by chance is named with them on seed 2). DQ601 finds the family
split on every seed, with 3 or 4 of its 4 DQ203s at warn. No half day or thin day
is reported as a DQ303. A fund's own rare gap is reported as DQ301 at warn on
some seeds (seed 1's two sessions across 2024-12-24 among them), hence
`hn_half_day max 1`.

## Classes of series

`dorq-synth classes` writes series of seven classes that move, and go wrong, unlike each
other (plan item DE-32). It draws from its own random stream.

```bash
dorq-synth classes --seed 1 --out /tmp/cl   # bars.csv, meta.csv, labels.csv, labels.jsonl
dorq calibrate /tmp/cl/bars.csv --meta /tmp/cl/meta.csv --labels /tmp/cl/labels.jsonl \
     --config tools/synth/classes.toml --clean-unlabelled --holdout 0.4 --out /tmp/cl/fit.toml
dorq-synth precision --labels labels.csv --results results.csv --recall 0.95
```

- The classes: large caps (`LRG`), small caps whose jumps are rare (`SML`), micro caps that
  jump often and fade (`MIC`), index funds (`IDX`), 3x funds (`LEV`), -2x funds (`INV`) and
  closed-end funds (`CEF`): 555 series, in `meta.csv` with their `asset_type` and `leverage`.
- Half are listed in the last 15 to 80 sessions, where the class prior matters, and events
  are likelier on the last bar.

| Kind | Expect | What was done |
|---|---|---|
| `bad_print` | DQ201 | a bar at ×1.35-2.5 either way |
| `unreported_split` | DQ203 or DQ601 | a split the file does not have |
| `hn_jump` | - | a real jump, as large and as often as its class has them |

`dorq-synth precision` ranks the results by `p_error`, info included, and prints the
precision where the given share of the labelled faults has been found. It compares two fits
whatever each reports at warn.

`ctest -R synth.classes` runs the gate on seeds 1 and 2: the class fit explains the held-out
labels better than one fit for all, its volatilities are nearer the held-out series' own,
any `--threads` writes the same file, and over three universes neither fit has seen its
precision at 95% recall is at most 0.01 below. One fit is a noisy measure of that; the
mean over 40 is in [calibration.md](../../doc/calibration.md#classes-and-profiles).

## Statements

`dorq-synth statements` writes a universe of financial statements, for the DQ9xx
checks (plan item DR-0903). It draws from its own random stream, so it changes
nothing in the bars universe of the same seed.

```bash
dorq-synth statements --seed 1 --out /tmp/st   # statements, items, actions, meta, labels
dorq-synth verify-statements --dir /tmp/st --config tools/synth/statements.toml
dorq /tmp/st/statements.csv --items /tmp/st/items.csv --actions /tmp/st/actions.csv \
     --meta /tmp/st/meta.csv --config tools/synth/statements.toml --exit-zero \
     --format csv --show-info > /tmp/st/results.csv
dorq-synth score --labels /tmp/st/labels.csv --results /tmp/st/results.csv \
                 --gates tools/synth/gates.txt --verbose
```

The files are in fafnir's shapes:

- `statements.csv`: every version current on fafnir's load timeline, as its export
  sends them ([doc/statements.md](../../doc/statements.md)). It has the three
  statements' quarterly and annual rows, and fafnir's 58 line items as columns.
  Values are whole multiples of $1,000, or of $1M for a company with $1B or more of
  revenue a quarter. An item off a row's statement is NULL.
- `items.csv`: fafnir's `ref.statement_line_item`, as exported.
- `actions.csv`: the splits on file.
- `meta.csv`: the fields DR-0910 reads: `currency`, `first_trade_date`,
  `last_trade_date`, `active`, `delisted_date`, `sector`, `industry` and
  `statements_expected`. It adds two series with no rows: `ETF01` expects no
  statements, and `MIS01` expects them.
- `labels.csv` and `labels.jsonl`.

[statements.toml](statements.toml) is the config the gate runs with: SF1's
candidate identities (plan §4.2), with the bounds and lists that hold on the
generated data.

### The companies

| Class | Companies | Quarterly revenue | What sets them apart |
|---|---|---|---|
| Industrials (`IND`) | 40 | $20M–$5B | fiscal years ending in December (65%), September, June or March. 12% have 52/53-week years, whose periods end on the month's last Saturday. 45% carry R&D, and the rest report 0. Two report in euros. 15% have noncontrolling interests, 8% temporary equity and 15% restricted cash |
| Banks (`BNK`) | 8 | $50M–$2B | deposits, and no current and noncurrent split and no inventory: NULL, not 0 |
| Biotechs (`PRE`) | 6 | none | 0 revenue, cost of revenue and inventory. They fund their losses by selling shares, and 40% start selling product some years in |

- **History.** Industrials start in 2001–2004 (60%) or 2005–2014. Banks start in
  2001–2006 and biotechs in 2008–2016. Every company files every quarter ending by
  2026-06-30, whatever its fiscal year (a year ending in March has the June quarter
  of the next), except four industrials and a biotech, which delist in their seventh
  to twelfth year.
  Three industrials change their fiscal year from December to June or September,
  in 2009–2018: a short transition year, then the labels start again on the new year.
- **Flows.** Revenue grows (−3% to 15% a year) and is seasonal. Costs are shares
  of revenue.
- **Stocks.** These roll forward. Working capital follows revenue and costs, and
  property and equipment move by capex and depreciation. The cash flow moves cash,
  and equity is what is left after liabilities and the noncontrolling and temporary
  equity.
- **The identities hold by construction.** Each subtotal is computed from its
  rounded components. A year's flows are its quarters' sum, and the change in cash
  is the cash flow's net change. The structural gaps are the exceptions, on
  purpose:
  - noncontrolling interests and temporary equity sit outside total liabilities
    and parent equity;
  - from 2018 the cash flow's cash includes restricted cash, and the balance
    sheet's does not.
- **Shares.** Counts grow by stock compensation and by shares sold, and fall with
  buybacks. A quarter's weighted average is the mean of its start and end.
  - An industrial returns cash beyond three quarters of revenue as buybacks, a tenth
    of its market cap a quarter at most.
  - The market cap is the company's scale at a multiple that wanders and reverts,
    plus the cash its share sales raised: shares sell at the market price, which
    holds.
    The `close` column is the market cap over the shares, in that day's terms.
  - A company splits when its raw price passes $200, half the time: 2:1, 3:1, 3:2
    or 4:1, at most three times. A biotech below $1 may reverse split.
  - Each version stores its counts in the terms of its own `known_from`, as fafnir
    does (its ADR 0018).
- **Filing.**
  - Deadlines go by size: 40 or 45 days for a 10-Q, and 60, 75 or 90 for a 10-K.
    Each issuer files a few days to three weeks inside them.
  - A year's last quarter and the year itself are known from the 10-K.
  - Before 2004 there is no filing date: the knowledge date is estimated, 45 or 90
    days after the period end.
- **Restatements.**
  - An industrial has up to three, and the others up to one. Each restates one
    statement of one fiscal year: its four quarters and the year, as version 2.
  - A reclassification moves 3–15% between two components and holds the totals:
    SG&A and R&D, cost of revenue and SG&A, payables and deferred revenue, current
    and noncurrent debt, a bank's receivables and investments, or operating and
    investing cash.
  - Half of an industrial's restatements are of its income statement, and half of
    those move its revenue, cost and SG&A by up to 4%, and its totals with them.
  - A restatement is known from the next 10-K (35%), from the backfill day
    2026-10-20 (50%, so that one load day holds many), or from a night after it.
    Its version is `observed`, as fafnir's constraints require of every version
    after the first.
  - `loaded_at` is the backfill day for every row known by then.

### Faults and hard negatives

Faults keep their fiscal year and a quarter either side clear of each other, and
of restatements, splits and the hard negatives that change the data. Each label
names the statement, period type, version and item it covers, wherever the fault
has one.

| Kind | Expect | What was done |
|---|---|---|
| `unit_value` | DQ912 | 8 values of one row at ×1,000, ×0.001 or ×10⁶ |
| `unit_row` | DQ912 | 5 quarterly rows with every money item at ×1,000 or ×0.001 |
| `unit_era` | DQ912 | 4 runs of 4–8 quarters of one statement at ×1,000 or ×0.001 |
| `sign_flip` | DQ913 | 6 values with a definite sign negated: revenue, a cost, capex, dividends paid, or depreciation |
| `bad_value` | DQ911 | 8 values multiplied or divided by 1.5–3.5 |
| `copied_period` | DQ914 | 5 quarters of an income or cash flow statement that repeat the quarter before |
| `absent_as_zero` | DQ915 | 6 items, reported in the quarters either side, set to 0 |
| `cumulative_quarters` | DQ916 | 3 fiscal years whose Q2 to Q4 hold the year to date (flows) |
| `annual_in_quarter` | DQ916 | 3 quarters holding their fiscal year's flows |
| `ytd_one_quarter` | DQ916 | 2 fiscal years whose Q2 holds the half year or Q3 the nine months, on one statement (DE-23, its own random stream) |
| `ytd_partial_chain` | DQ916 | 2 fiscal years whose Q2 and Q3 hold the year to date, Q4 its own quarter |
| `ytd_no_q4` | DQ916 | 2 fiscal years with no Q4 in force (on every statement; an `hn_covered_quarter` label too) whose Q2 and Q3 hold the year to date |
| `identity_dropped_field`, `identity_doubled_field` | DQ903, DQ911 | 4 totals missing one of their terms, and 4 counting one twice. A label expects DQ903, which names the term; or, where the total breaks another identity that holds on the row, the total (DE-12: one change of it repairs both, so the two breaks are one report on it). A second, on the total, expects DQ911, which sees the total off its series where the term is a large part of it (and DQ915, where the total is left at 0) |
| `split_missing` | DQ921 | 3 splits that are not on file (a context gap). A split whose quarters an event already holds is always on file and its counts right |
| `split_missing` (two more) | DQ921 | (DE-33, its own random stream) 2 splits missing from the actions, forward above $40 and reverse below $5 |
| `counts_wrong_terms` | DQ921 | 3 quarters, the first known after a split on file, whose share counts are left in the old terms |
| `share_count_unit` | DQ922, DQ921 | 4 runs of 1–3 quarters whose weighted-average shares are at ×1,000 or ×0.001, against the outstanding count of the same filings |
| `filing_at_period_end` | DQ931 | 3 periods whose filing date, and `known_from`, is the period end |
| `amendment_date` | DQ931 | 3 10-Qs dated 20–60 days after the next quarter's filing |
| `corrected_bad_version` | DQ932, DQ912 | 3 quarterly rows filed at ×1,000 or ×0.001 and restated right: the old version wrong, which DQ932 reports on version 1 |
| `load_fault`, `load_fault_member` | DQ951; DQ912, DQ932 | a night's load, 4–9 days after the backfill, that stored 4 series' new versions at ×1,000: one DQ951 on that night (`*`), and each member's new version (DQ932 at info, linked) |
| `missing_year_end`, `missing_year` | DQ941 | (DE-34, its own random stream) 4 10-Ks never loaded, the year's last quarter and the year both missing, and 2 whole years missing |
| `vendor_hole` | DQ952 | (DE-34) one calendar quarter missing from 4–8 series (`*`), each member an `hn_vendor_hole_member`: DQ941 at info, linked. On the seeds where four fit (23 of 1–24) |
| `restatement_x1000` | DQ932, DQ912 | 3 restatements whose new version is the old one at ×1,000: a row at ×1,000 in the in-force view too |
| `statements_missing` | DQ943 | `MIS01`, which expects statements and has none |
| `duplicate_row` | DQ901 | 3 rows written twice |
| `chain_gap`, `chain_overlap`, `chain_two_open`, `chain_closed_last` | DQ901 | 7 restated periods whose versions do not chain: the first closed before the next is known (2) or after (2), the first left open (2), and the last closed (1) |
| `known_before_period` | DQ901 | 3 periods known, and filed, 1–20 days before they end |
| `filing_date_mismatch` | DQ901 | 3 periods known 3–20 days after their filing date |
| `negative_impossible` | DQ902, DQ911 | 4 values that cannot be negative (revenue, a share count, total assets) at a small negative, which is not a clean sign flip: one bad value |
| `component_above_total` | DQ902, DQ911 | 4 components (cash, current assets, goodwill, current liabilities) above their total: one bad value |
| `hn_acquisition` | - | about a tenth of the industrials buy a company with debt: goodwill and assets step, and revenue steps 15–50% for good (DQ9) |
| `hn_stock_acquisition` | - | as many again pay with new shares, issued at the market price: the counts and the market cap step together, the weighted average by part of the step that quarter (DQ9) |
| `hn_writedown` | - | goodwill written down by 50–90% in a quarter, through operating expenses (DQ9) |
| `hn_fiscal_year_change` | - | the three changes of fiscal year (DQ9) |
| `hn_late_filer` | - | 4 10-Qs filed 15–40 days after their deadline (DQ9) |
| `hn_real_zero` | - | every biotech, all its rows (DQ91) |
| `hn_bank_nulls` | - | every bank, all its rows (DQ9) |
| `hn_structural_gap` | - | the noncontrolling and temporary equity outside the balance sheet's identity (`identity` `balance_sheet`), and restricted cash from 2018 (`cash_tie`) (DQ90) |
| `hn_unmapped_flow` | - | (DE-11) 2 industrials whose cash flow has a flow the vendor maps to no section, in 55% of quarters, 0.3–1.5% of their scale either way: the `cash_flow` identity breaks now and then by gaps that vary, the series' own process (`identity` `cash_flow`; DQ90) |
| `hn_cash_definition` | - | (DE-11) 2 industrials whose cash line leaves out 5–25% of the cash in half their quarters (cash held for sale, say), which the totals keep: the cash tie breaks now and then, no identity does (`identity` `cash_tie`; DQ90) |
| `mapping_every_period` | DQ903 | (DE-11) one industrial's total assets stored as its current assets in every version, its balance-sheet gap a median 55% or more of its largest term: DQ903 reports it once for the series, at warn. Placed last, on a company with no other fault and no hard negative a series-level report would overlap, so on the seeds where one fits (7 and 8 of 1–8) |
| `restatement_negated`, `restatement_swapped`, `restatement_total`, `restatement_other_row` | DQ932 (and DQ911, DQ915) | (DE-31) 2 of each: a quarter's new version stored wrong beside quarters never restated, with every amount negated, two amounts in each other's place, a total alone 1.3 to 2.5 times itself, or another company's row |
| `hn_sparse_restatement` | - | (DE-31) 6 quarters or years restated alone, none beside them: 4 income statements without a business sold, 8–60% of revenue and costs, and 2 cash flows that count restricted cash, 15–60% of cash (DQ9). A tie across vintages holds in each vintage, and labels no fault DQ904's |
| `hn_reclassification`, `hn_restatement` | - | each restatement's year and statement (DQ9) |
| `hn_split_on_file` | - | every other split, from the last period known before it to the first after (DQ92) |
| `hn_covered_quarter` | - | 4 quarters missing from all three statements, and `ytd_no_q4`'s, in years the annual rows have: what an issuer that filed only the year leaves too (`missing_quarter`, DQ941's fault, before 0.25.0) |
| `hn_annual_only_era` | - | (DE-34) 3 runs of 1–3 years filed as years only (DQ941) |
| `hn_semiannual` | - | (DE-34) 2 runs of 2–4 years with only Q2 and Q4 (DQ941) |
| `hn_share_merger` | - | (DE-33) 3 companies whose count grows 2.2 to 12 times in a quarter, paid at the market price, its average part of the way (DQ92) |
| `hn_share_reorganization` | - | (DE-33) 2 companies whose count is replaced, at 0.05 to 0.4 or 2.2 to 12 times the old, with a market cap 4 to 25 times the old equity's (DQ92) |
| `hn_early_filing` | - | (DE-33) 3 10-Ks filed 22 to 34 days before the issuer's usual lag (DQ93) |
| `hn_delisted` | - | each delisted company, from its last period (DQ94) |
| `delinquent_filer` | DQ942 | one industrial, still trading, whose last three quarters never arrived: stale at the universe's last session |
| `mislabelled_quarter` | DQ941 | 2 quarters labelled as the next (Q2 as Q3), one quarter after the one before: a mislabel, told apart from a missing quarter |
| `hn_backfill` | - | the backfill day, which dates every restatement it found to one day: a cohort of revisions at info (DQ951) |
| `hn_no_statements_expected` | - | `ETF01` (DQ94) |

A fault that leaves a row breaking one of [statements.toml](statements.toml)'s
non-negative items or bounds is DQ902's too:

- when DQ902 reports the fault's own item, or the fault has none, its label's
  `expect` adds DQ902 (`DQ913|DQ902` for a revenue flipped negative);
- when DQ902 reports another item, that item gets a label of its own, of the same
  kind. A total at ×0.001 puts each component above it.

DQ903 and DQ904 are marked the same way:

- **DQ903.** A fault that moves a row's identity gap beyond its tolerance (the
  larger of 0.5% of its largest term and 1M) adds DQ903 to `expect`. A primary
  identity fault's `item` is the term it drops or doubles, which DQ903 names: an
  identity's name is never an item.
- **DQ904.** A fault that breaks the cash tie or a year's quarter sum in force
  (with DQ904's tolerances, restricted cash's from 2018 included) adds DQ904 where
  its label covers the row DQ904 reports. Where DQ904 reports another row (the
  cash flow after a balance sheet's cash, the year of a quarter), that row gets a
  consequence label expecting DQ904.

Restricted cash is 1–4% of the cash balance and moves a little each quarter, so
that its change stays within the 10% that DQ904 allows from 2018.

DE-11's cases draw from a random stream of their own, so that the rest of each
seed's universe is the same as before them. On seeds 1–8, against 0.16.0's rules
on the same universes, DQ903 and DQ904 report 595 times at warn or above where
0.16.0 reports 2,119; DQ903's precision is 0.99 (0.29 before), with every
identity fault found (66 of 66, against 64), and DQ904's 1.00 (0.46). The hard
negatives drew 1,267 reports from 0.16.0 and 3 from 0.17.0: one each where a
chance term match and a chance cancelling pair coincide.

A label's `first` and `last` are fiscal dates. `labels.csv` adds the columns
`statement`, `period_type`, `version_no`, `item` and `identity`; an empty one covers
every value. `labels.jsonl` has the same fields ([doc/labels.md](../../doc/labels.md)).
`identity` names the identity or tie a structural gap breaks, for people and for
`verify-statements`.

### `verify-statements`

`dorq-synth verify-statements --dir DIR --config F` reads `DIR/statements.csv`
through dorq's own reader, with `DIR/items.csv`. On every row that no fault label
covers, it holds:

- each identity, bound and non-negative item of `F`'s `[statements]`, exactly;
- a fiscal year's quarters against the year, for every flow;
- the change in cash against the cash flow's net change, quarter to quarter.

It checks the ties in the in-force view and in the as-first-reported view. A
structural gap excuses the identity or tie it names. It prints how often each rule
was judged, held, excused and broken. It exits 1 when a rule breaks, when a rule
holds on no row, or when the input has a row dorq cannot use (DQ104, DQ109).

### The statements gate

`ctest -R synth` runs `synth.statements-seed-1` and `-2`
([tests/synth_statements_gate.cmake](../../tests/synth_statements_gate.cmake)):

1. it generates the universe twice, and holds every file byte for byte;
2. it runs `verify-statements`;
3. it runs dorq on the universe, with all three context files;
4. it scores dorq's output with `dorq-synth score` and dorq-eval against
   [gates.txt](gates.txt).

The gate holds the following, and each DQ9xx check's plan item adds its own
bounds:

- no row dorq cannot use: `DQ104 max 0`;
- no context row it cannot use: `DQ109 max 0`;
- DQ901 and DQ902 (DR-0904), which are deterministic, at precision and recall 1.0;
- DQ903 (DR-0905) at precision and recall 0.9, and DQ904 at precision 0.9. DQ904's
  recall is not gated: its consequence labels cover rows other faults break
  without its reporting each one;
- (DE-31) no report at warn on a restatement stored for one period alone;
- the quarterly structure (DR-0907) at warn: DQ914, DQ915 and DQ916 at precision 0.9;
- the share counts (DR-0908) at warn: DQ921 and DQ922 at precision and recall 0.9;
- the knowledge timeline (DR-0909) at warn: DQ931 and DQ932 at precision and recall
  0.9, DQ951 at 1.0. The gate also holds the backfill day to one DQ951, at info;
- coverage and freshness (DR-0910) at warn, with `--as-of 2026-10-30`, the
  universe's last session: DQ941 at precision and recall 0.9, DQ942 and DQ943 at
  1.0, and no DQ944 at warn (a foreign filer's currency is info);
- DQ952 (DE-34) at 1.0, and no DQ941 at warn on what an issuer's own reporting leaves;
- the value model (DR-0906) at warn: DQ912 at precision 0.95 and recall 0.9, DQ911
  at precision 0.75 and DQ913 at precision 0.9. Their recall otherwise is left to
  the evidence a single value leaves: a value in no identity and no quarter sum
  has only its series;
- no report at warn on any hard negative.

It also runs dorq with `priors/fafnir-statements.toml`, so that file names only
items fafnir's taxonomy lists.

`max` on a code bounds that code's reports at warn and above. On a hard-negative
kind, it bounds that kind's hits.

Scoring matches a statement label as it matches a bars label, and also by
statement, period type, version and item. A field left empty on either the label or
the finding covers every value. A whole-period finding, which has no version,
matches each version's label, and an identity's finding, which has no item, matches
each item's label.

## A large input: `bench`

`dorq-synth bench --copies K [--seed N] --out FILE` writes K universes' bars to
one file. Copy *i* uses seed N + i, and its series are named `<i>_<id>`. It
writes no labels or context files. At 650 copies the file holds 150M bars
(7.7 GB), the size of the runtime target in
[doc/performance.md](../../doc/performance.md).
