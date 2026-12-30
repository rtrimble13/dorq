# Calibration

The price model's priors ship as reasonable guesses: how often a large move is a
bad print, a scale error or an unreported split rather than a real move. The
statement models' do too ([Statements](#statements)).
`dorq calibrate` replaces those guesses with what labelled history shows (plan
section 6, DR-0602). It writes a TOML file that a config file includes.

```bash
dorq calibrate prices.csv --labels labels.jsonl --restore before.csv \
     --actions actions.csv --restore-actions before-actions.csv \
     --meta meta.csv --market spy.csv --holdout 0.3 --out priors.toml
echo 'include = "priors.toml"' >> dorq.toml
```

The input options are the same as for `dorq check`, and every one that changes
what the model sees is taken: the files, `--config`, `--isolated`, `--columns`,
`--kind`, `--input-format`, `--threads`, `--calendar`, `--calendar-file`,
`--calendar-exchange`, `--actions`, `--meta` and `--market` (all since 0.6.0 or
0.7.0), and `--restore` and `--restore-actions`. Give calibrate the same
calendar, actions and metadata the checks run with: a split or dividend on file,
a NAV fund's metadata and the session calendar all change how a move is scored.
Profiles apply as they do for a check. A series' price settings and priors are
the global ones with its matching profiles' patches applied. The output is the
same for any `--threads`.

fafnir exports the labels with the bars and the actions as they stood before
its repairs, and runs the fit with the context its nightly check passes:

```bash
fafnir dq export-labels --out labels.jsonl --restore before.csv \
     --restore-actions before-actions.csv
dorq calibrate bars.csv --labels labels.jsonl --config priors/fafnir.toml \
     --calendar-file calendar.csv --calendar-exchange NASDAQ \
     --actions actions.csv --meta meta.csv \
     --restore before.csv --restore-actions before-actions.csv \
     --holdout 0.3 --out fafnir-calibration.toml
```

| Option | Meaning |
|---|---|
| `--labels F` | Required. The labels ([labels.md](labels.md)) |
| `--restore F` | Bars as they stood before repair ([labels.md](labels.md#series-as-they-stood-before-repair---restore)) |
| `--restore-actions F` | Corporate actions as they stood before repair, over `--actions` ([labels.md](labels.md#actions-as-they-stood-before-repair---restore-actions)) |
| `--out F` | Where to write the fitted settings. Without it they go to stdout and the summary goes to stderr |
| `--name T` | The `[calibration] version`. The default is the labels file's stem |
| `--holdout X` | Hold out this share of series (0–0.9), chosen by a hash of the series id, and report on them |
| `--clean-unlabelled` | Count a scored move that matches no label as a market fact. Use this only when every fault is labelled, as with dorq-synth |
| `--constants T` | Fit the models' constants too: `all`, or tables by commas (`price.model.volume`). Slow; needs `--holdout` ([below](#the-models-constants)) |
| `--no-grid` | Keep `jump_prob`, `jump_scale` and `ratio_tolerance` as configured |
| `--no-classes` | Fit one set of priors, jumps and volatilities for every series ([below](#classes-and-profiles)) |
| `--no-isotonic` | Write no `p_error_map` |

## What it fits

1. **The bad print's block length** (since 0.15.0, DE-13). The model gives a
   block of k bars prior weight proportional to `block_decay`^k, up to
   `revert_max_bars` ([DQ201](checks/DQ201.md#the-newest-bars)). Each DQ201
   label records a block: its series' bars within its span (1 to 20; a longer
   span is a repair's range, not a block). With at least 20 such labels the fit
   takes `block_decay` as the maximum-likelihood parameter of that geometric
   distribution, with five pseudo-labels at the configured one, and
   `revert_max_bars` as the shortest block that leaves less than
   1 / (labels + 1) of the fitted distribution beyond it, and is no shorter than
   any labelled block. A longer block would have been expected among the labels.
   With fewer labels both stay as configured. Labels count by their weight. The
   steps below score the bars after each move with the fitted pair.
2. **Observations.** dorq scores every series under the effective settings,
   exactly as `dorq check` would. Each scored move within 3 calendar days of a
   usable label becomes an observation. An observation records the move's
   log-likelihood under each hypothesis and the hypotheses the label allows.
   Labels about checks other than the price model are left out
   ([labels.md](labels.md#what-the-price-model-learns-from-a-label)). Every
   label is used, whatever its `applies_until` or `verified`: the fit runs on
   the series as they stood (`--restore`), which is what the labels describe.
   An observation carries its label's `weight` ([Weights](#weights)).
3. **Priors.** The objective is the sum over observations of
   log P(the label's hypotheses | the evidence). It is the labels' marginal
   likelihood given the priors. A Gaussian penalty keeps each log prior within
   about 1.5 e-folds of its configured value, so a handful of labels cannot drive
   a prior to zero. The objective is maximised by gradient ascent with
   backtracking.
4. **Hyperparameters.** Step 3 is repeated for 36 settings: `jump_prob` in
   {0.01, 0.02, 0.03, 0.05}, `jump_scale` in {4, 6, 8} and `ratio_tolerance` in
   {0.005, 0.01, 0.02}. The configured setting is tried too. The setting with the
   best mean penalized log-likelihood per observation wins. Different settings
   score slightly different sets of moves, so the mean is used rather than the
   sum.
   With 30 or more held-out observations, the configured priors and settings stand if
   the fit explains those worse (since 0.29.0); the summary says so.
5. **Classes and profiles** (since 0.29.0, DE-32). What differs from one kind of series
   to another is fitted next, each part pooled toward the global fit
   ([Classes and profiles](#classes-and-profiles)).
6. **The p_error map.** The fitted model's `p_error` on the training observations
   is regressed onto whether each one was an error. The regression is isotonic:
   up to 20 equal-count bins, then pool adjacent violators. The result is a
   rising list of knots. dorq interpolates linearly between knots and holds the
   end values beyond them. `p_error` stays monotone in the evidence, so the
   ranking of findings does not change. What changes is the number reported and
   the severity it maps to.

Determinism holds throughout. The series are scored in input order, the fit
starts from the configured priors, and knots are rounded to six decimals. The
same input, labels and configuration therefore give the same file.

## Classes and profiles

A 6% day is ordinary for a triple-leveraged fund and news for a bond fund. One set of
settings for both misreads one of them. Since 0.29.0 (DE-32) the fit also learns what
differs by class of series and by profile. `--no-classes` turns this off.

**A class** is the series' asset type and leverage (from `--meta`), its price level and
its dollar volume, as in `etf/3x/20+/liquid`
([configuration.md](configuration.md#classes-of-series)). Without `--meta`, price level
and dollar volume still tell classes apart.

1. **Volatility.** Every series with 60 returns has a volatility of its own, and no label
   is needed to learn from it. The fit takes the table in `[price.model]`
   (`class_volatility`, `thin_volatility`) from them, then gives each class of 3 series or
   more its own. A class's distance from the table is shrunk by how few series it has,
   and by how little classes differ in this input. The leverage multiplies the table, so a class
   nobody has labelled or seen still starts from a sensible place.
2. **Jumps.** A class with 10 training observations gets its own `jump_prob` and
   `jump_scale`: how often a real move is a jump, and how large. They are a posterior mean
   under a prior centred on the global values. The prior's width, 0.25 or 0.5 e-folds, is
   the one the held-out labels prefer, and 0.25 where they are fewer than 30.
3. **Priors by profile.** A profile whose series have 10 training observations gets its
   own `[priors]`, fitted as the global ones are but under a prior centred on those (0.75
   e-folds wide). A series that several profiles match counts for the last of them, whose
   settings win. A prior the profile sets itself stands.

Each part has to earn its place. With `--holdout`, one that does worse on the held-out
series is not written, and the summary says `(not kept)`. That test is fair only with
enough of them (10 series, or 30 observations); with fewer, or without `--holdout`, a part
stands on its pooling alone. Use `--holdout`.

```
class volatilities: 214 series, 142 held out, their error in logs 0.915 as configured, 0.645 with the table fitted, 0.391 by class
class jumps: 11 classes, spread 0.5
mean log P(label | evidence), held out: -0.1187 with the global fit, -0.1166 by class, -0.1164 with the profiles' priors
```

What it gains, on dorq-synth's universe of unlike classes
([README](../tools/synth/README.md#classes-of-series)): 40 fits, each with 40% of the
series held out, then applied to a universe it had not seen.

| Mean over 40 | One fit for all | By class and profile | Better / worse |
|---|---|---|---|
| Log P(label \| evidence), held-out series | −0.0712 | −0.0697 | 36 / 2 |
| Log P(label \| evidence), unseen universe | −0.0896 | −0.0890 | 26 / 10 |
| Precision at 80% recall, unseen | 0.996 | 0.997 | 8 / 4 |
| Precision at 90% recall, unseen | 0.960 | 0.960 | 16 / 11 |
| Precision at 95% recall, unseen | 0.720 | 0.741 | 24 / 11 |

The first row flatters the class fit, since the same held-out series decide what is kept.
The unseen universes are the fair test. The gain there is small on average, and a given
fit can lose. It shows at high recall, where the faults that look like their class's
ordinary moves are. A series with a long history has mostly made up its own mind about its
volatility; the class matters most for new listings and thin names.

## Weights

A label drawn in a sample carries a `weight`, 1 / the probability that the sample
included it ([labels.md](labels.md#sampled-labels)), and since 0.15.0 the fit
honours it. A sample drawn unevenly, with a rare code or the moves near a
threshold oversampled, then fits the population it was drawn from rather than
its own mix.

- An observation's weight is its label's. When several labels cover a scored
  move, the label that decides it does: on bars the fault before the market
  fact, on statements the largest weight among the fault labels covering the
  candidate, else among the market facts.
- The objective sums each observation's log P(label | evidence) times its weight,
  and so does its gradient. The penalty on the priors is unchanged. The mean
  log-likelihood per observation, which picks the hyperparameters and is
  reported, is per unit of weight.
- The p_error maps fit weighted points. For the price model, a bin's mean
  `p_error` and error rate are its points' weighted means, and the bins pool by
  their weight. On statements, each point starts a block of its weight. The
  equal-count bins and the minimum observations a statements map needs are
  still counted in labels, not weight.
- The expected calibration error weighs each point by its weight.

A label without a weight weighs 1, so labels without weights fit exactly as
before.

## The output

```toml
# Written by `dorq calibrate` (dorq 0.10.0). Include it from a
# config file: include = "priors.toml". See doc/calibration.md.
#
# labels: 499, of which 413 about price moves and 240 matching a scored move
# observations: 574 (91 errors), 0 held out
# settings tried: 37
# mean log P(label | evidence), training: -0.1680 before, -0.1274 after
# expected calibration error of p_error: 0.0199 before, 0.0080 after

[price]
jump_prob = 0.05
jump_scale = 8
ratio_tolerance = 0.02
# bad-print blocks: 30 labels, longest 3 bars
block_decay = 0.3636
revert_max_bars = 4

[priors]
market_move = 0.8815
...

[price.model]           # by class, unless --no-classes
class_volatility = [0.04665, 0.04433, 0.01262, 0.009867]
thin_volatility = 1.386

[price.classes."etf/3x/20+/liquid"]
volatility = 0.04271
jump_prob = 0.05141
jump_scale = 4.152
...

[profiles.leveraged.match]    # as configured, so the file stands alone
leverage = [3, -2]

[profiles.leveraged.priors]
market_move = 0.9911
...

[calibration]
version = "labels"
p_error_map = [
  [0.000005, 0.000000],
  ...
]
```

The expected calibration error is the mean |mean p_error − observed error rate|
over ten equal-width bins of `p_error`, with each bin weighted by its share of the
observations. With `--holdout` it is measured on the held-out series, and without
it on the training ones. The "before" figure applies the configured
`p_error_map`, if there is one.

## Using it

`include` takes a path, or a list of paths, relative to the including file. The
included files are read first, so the including file's own keys still win
([configuration.md](configuration.md#include)). `dorq config show` prints the
effective settings and their hash, so a calibration change shows as a config change. In
fafnir, `detail.dorq.config_hash` then records which calibration produced each
flag.

A profile in the fit is the profile of that name in your file: your keys go over its keys.
A `jump_prob`, `jump_scale` or `[price.model]` volatility you set yourself replaces the
classes' own too, so leave those out where the fit should speak.

On dorq-synth, a fit on seed 1 applied to seeds 2–6 removes every report on the
thin-name and rate hard negatives. DQ201 keeps a precision of 1.0. Precision at
warn on seed 2 rises from 0.71 to 0.83. To measure a fit on your own labels, run
[dorq-eval](../tools/eval/README.md) before and after.

## Verified labels, a code's own map, and scored rules

Since 0.15.0 (DE-02) a fit reads three settings from `[calibration]`:

```toml
[calibration]
unverified = "exclude"       # or "include", or "weight:0.25"
min_code_observations = 50   # a statement code's own map needs this many points
```

- **`unverified`** says what both fits, price and statements, make of a label that
  is not verified (`verified` false or absent; [labels.md](labels.md)).
  `exclude`, the default, leaves it out: a label someone closed by rule weighs
  nothing against one checked against a filing. `weight:x`, with x in (0, 1],
  keeps it at x times its weight. `include` keeps it as it is, as before 0.15.0.
  The report and the TOML's comments give how many labels were not verified and
  how many were left out. dorq-synth's labels are the truth they were made from,
  so they are verified.
- **A code's own map.** Beside the sub-family's (`dq90` to `dq94`), a statement code
  with at least `min_code_observations` training points, and two of each outcome,
  gets a map of its own: `dq903 = [...]` in `[statements.calibration]`. A code's
  findings use it before their sub-family's, so DQ903 and DQ904 no longer share
  `dq90`. A code with too few points keeps the sub-family's.
- **Scored rules.** DQ902, DQ904 and DQ941 have fixed p_errors, which no map could
  correct: a map of a constant is a constant. Each now also reports a **raw
  score** in `detail.score`, a monotone function of its own evidence in [0, 1)
  ([checks/DQ902.md](checks/DQ902.md), [DQ904](checks/DQ904.md),
  [DQ941](checks/DQ941.md)). Their own map is fitted on the score, not the
  p_error. With it, the finding's p_error is the score through the map, and its
  severity follows the thresholds. DQ941's score is its model's P(missing) since
  0.25.0 (DE-34), so refit a map made before. Without one, p_error and severity are what
  they were.

The settings change no check's output, so a config that leaves them unset hashes
as before.

## A bars code's own map, and its ceiling (DE-17)

The price fit's `p_error_map` is one map for every DQ2xx finding. Since 0.23.0
each bars or point-series check that judges (DQ106, DQ107, DQ2xx to DQ7xx; not the
rule checks DQ101 to DQ105, DQ108 and DQ109) may also have a map of its own, and
until it has one a **ceiling**:

```toml
[calibration.codes]      # written by `dorq calibrate`
DQ501 = [[0.6, 0.08], [0.95, 0.31]]

[calibration.ceiling]    # p_error at most this, until the code has a map
DQ701 = 0.85             # dorq's own: DQ107 and DQ701 to DQ704 at 0.85
DQ401 = 0.55             # a caller's, from its audit: under warn, so info
```

- **The ceiling.** A structural heuristic is not certain: a split misdated by
  a few sessions (DQ701), a ratio that does not match (DQ703) or a flat bar on
  volume (DQ107) each have innocent explanations a model does not weigh. So their
  p_error is at most 0.85 by default, at warn, until a map fitted on labels says
  otherwise. A caller whose audit found a code mostly wrong sets a lower one
  (priors/fafnir.toml sets 0.55, under warn, for DQ202, DQ205, DQ401, DQ501,
  DQ701, DQ703 and DQ705). A finding certain by a rule the row breaks, such as
  DQ705's negative dividend, is never capped.
- **A code's own map** replaces the ceiling. `dorq calibrate` fits one for each
  bars code with at least `min_code_observations` training points and two of each
  outcome, on the reports as the fitted settings make them (DQ502 left out). A
  report is an error when a fault label within three days of it expects its code
  (or names none), clean when a market fact on its span covers its code, and not
  judged when a fault there expects other codes: it is no false positive of its
  own. With `--clean-unlabelled`, every other unjudged report is clean.
  The cross-sectional checks (DQ303, DQ306, DQ601) are not fitted.
  The TOML lists every code a label judged, with its count and its expected
  calibration error before and after its map; a code with too few keeps its
  ceiling.
- Both apply in one place, after every check and before the severity filter, to
  held, cross-sectional and streamed results alike. A finding's severity only ever
  falls: a cap below the info threshold leaves it at info, and a map that raises
  p_error leaves its severity as the check set it. The message says what was done
  ("calibrated P(error) = 0.31 (DQ501's map)", or "P(error) held at 0.85 until
  DQ701 has a calibration map"); `p_error` is the value after it.

dorq's own ceilings are left out of the config hash; a caller's ceilings and
every code map are in it.

## Statements

`dorq calibrate` on a statements input fits the statement checks to labels about
statements (DR-0911). It takes the same options as `dorq check` on statements:
`--items` and `--as-of` as well as `--actions` and `--meta`. `--restore` takes
a statements restore file. One input holds one kind, so bars and statements are
fitted in separate runs.

```bash
fafnir dq export-labels --out labels.jsonl --restore-statements before-statements.csv
dorq calibrate statements.csv --labels labels.jsonl --items items.csv \
     --actions actions.csv --meta meta.csv --as-of 2026-11-02 \
     --config /etc/fafnir/dorq-statements.toml --restore before-statements.csv \
     --holdout 0.3 --out fafnir-statements-calibration.toml
```

1. **Candidates.** The statement checks run as `dorq check` runs them, with every
   candidate reported, at any probability. The value model's real changes are
   reported too. A candidate is an observation when a statements label covers it
   ([labels.md](labels.md#labels-about-statements)), by series, statement,
   period type, version and item. A fault label must be within 3 days of the
   candidate, and a market fact on the candidate itself. With
   `--clean-unlabelled`, a candidate no label covers is innocent.
2. **Priors.** Three models' priors are fitted as the price model's are, to the
   labels' marginal likelihood with a Gaussian penalty about the configured
   values:

   | Model | Codes | Priors |
   |---|---|---|
   | values | DQ911, DQ912, DQ913, DQ919 | `bad_value`, `unit_error`, `sign_error` (a real change has the rest) |
   | identities | DQ903 | `identity_structural`, `identity_version_error`, `identity_field_error`, `identity_unexplained` (relative weights; `identity_version_error` was `identity_reclassification` before 0.17.0) |
   | filings | DQ931 | `filing_late`, `filing_early`, `filing_amendment` (an ordinary filing has the rest) |

   Each observation's evidence under each hypothesis is read from its
   posterior over its prior. A fault label names the error it allows by its
   code: a DQ912 label on a DQ911 candidate is the value model's `unit_error`.
   DQ903's errors are `field_error` and `version_error`, and `unexplained` too
   with `[statements] unexplained_is_error` (DE-11). The series' own break rate
   is part of the evidence, so the weights hold at `break_rate`.
   A row's or an era's DQ912 is left out, since its posterior is not the value
   model's. With 30 held-out observations or more, the penalty's width is
   chosen from {0.25, 0.5, 1, 1.5, 3} e-folds by their log-likelihood, and the
   configured priors stay where no width does better than they do (since 0.28.0,
   DE-35; the summary then gives a spread of 0). Otherwise it is 1.5.
   The fit is of the global priors: a profile's own `[statements.priors]` stand aside
   for it, and still replace the fitted ones in a check.
3. **The p_error maps.** Each sub-family (DQ90x, DQ91x, DQ92x, DQ93x, DQ94x)
   gets an isotonic map of its own, fitted on the codes that apply it: DQ903,
   DQ904, DQ911 to DQ916, DQ919, DQ921, DQ922, DQ931, DQ932 and DQ942. The
   rules with a fixed `p_error` (DQ901, DQ902, DQ941, DQ943, DQ944) and DQ95x
   are not mapped.
   - The regression is pool adjacent violators over the training observations
     themselves, not over bins. A statements fit sees thousands of innocent
     candidates near 0 and a few faults near 1, and an equal-count top bin
     would pool them.
   - Each block is a knot at its mean `p_error`, as for the price model, with
     at most 40 knots. Its rate is shrunk toward that mean by two
     pseudo-observations, so that a few labels cannot pin a range at 0 or 1.
   - A fitted model's candidates are mapped from their `p_error` under the
     fitted priors.
   - A candidate that only a fault label naming another code covers is left
     out. The fault is real, but whether it is the thing reported is not
     known; dorq-eval leaves such a report out of its reliability diagram too.
   - A sub-family is mapped only with 20 training observations, among them 2
     errors and 2 innocent ones.

4. **The cross-section's break rates (DE-11).** Each identity's, and DQ904's
   cash tie's and quarter sums', breaks on the periods in force, pooled across
   the input's series: `[statements.break_rates]`, for each with 40 periods or
   more. A series' own rate is shrunk toward its identity's rate. Labels play no
   part.

The output is `[statements.break_rates]`, a `[statements.priors]` table, with the
three models' keys, and `[statements.calibration]`, with the fit's summary in
comments:

```toml
# values: 1110 observations (25 errors, 281 held out), spread 0.5; mean log P(label | evidence) -0.0384 before, -0.0339 after; held out -0.0066 before, -0.0062 after
# DQ91x: 1141 observations (56 errors); expected calibration error 0.0027 before, 0.0024 after
# ...
# balance_sheet: breaks in 428 of 5411 periods in force
# ...

[statements.break_rates]
balance_sheet = 0.0791
...

[statements.priors]
bad_value = 0.0008877
unit_error = 0.0005827
...

[statements.calibration]
version = "labels"
dq90 = [
  [0.001024, 0.000004],
  [0.886028, 0.997495],
]
...
```

Include it from the statements config as the bars fit is included
([configuration.md](configuration.md#include)). On dorq-synth, a fit on
seed 1 (`--clean-unlabelled --holdout 0.3`) and applied to seeds 2 to 20:

- lowers dorq-eval's expected calibration error over the statement checks
  with a posterior on every seed (seed 2: 0.007 to 0.004; the largest, seed
  6: 0.011 to 0.007);
- raises precision at warn and above on seed 5 (0.989 to 0.996) and leaves it
  as it was on every other seed: 1 on fifteen, and 0.996, 0.992 and 0.996 on
  seeds 14, 16 and 18;
- lowers no seed's recall, and raises seed 9's (0.977 to 0.984);
- and brings the seeds that failed tools/synth/gates.txt from three to one.
  Seed 14's DQ915 precision is 0.8 against a gate of 0.9, before the fit and
  after it.

CTest's `synth.statements-calibrate` holds the seed 1 to seed 2 case. On a
warehouse, measure the fit with dorq-eval on held-out labels, before and after.

## The models' constants

`--constants` fits the numbers inside the models too (since 0.28.0, DE-35): the tables
[constants.md](constants.md) lists, for the kind of series given.

```bash
dorq calibrate prices.csv --labels labels.jsonl --holdout 0.3 --constants all --out fit.toml
dorq calibrate statements.csv --items items.csv --labels labels.jsonl --holdout 0.3 \
     --constants statements.model.identities,statements.model.values --out fit.toml
```

The constants feed models of different shapes, so the fit asks only what every check
gives: its reports.

1. **The loss.** The checks run on the labelled series. A fault label costs −log of the
   largest `p_error` among the reports that cover and name it, and a floor when there is
   none. A report the labels call innocent (or, with `--clean-unlabelled`, one no label
   covers) costs −log(1 − `p_error`). A constant that matters to several checks is fitted
   to all of them at once.
2. **The search.** One constant moves at a time, by half an e-fold (for evidence, by one
   unit of log Bayes factor), at most six steps, under a prior centred on the configured
   value with a standard deviation of two steps. A move must gain more than one unit of
   log likelihood net of it. So a constant the labels say little about stays where it is.
3. **The check.** The moved constants are kept only if the held-out series' loss is lower
   with them, on 30 held-out outcomes or more. If not, none is written, and the summary
   says so.
4. The priors and the maps are then fitted with the constants that were kept.

Lists (such as `scale_powers`), `[price.model.volume_ratios]` and
`[coverage.cohort_model]` are not fitted: set them by hand. Expect a few constants to
move, not many. On dorq-synth's statements, seeds 1 to 8 with 40% held out, none to
three of 91 moved, and four fits of the eight were kept. On its bars (seed 1), four of
104 moved, and the held-out loss fell from 56.8 to 29.6. A fit on synthetic faults says
nothing about real ones, so the defaults are as they were.

The checks run once or more for each constant: a minute or two for a few hundred series
on one core. Name the tables you have labels for to make it shorter.

## Re-calibrating

Re-run the fit when the labels have grown by about half, or when an evaluation
shows the reliability diagram drifting off the diagonal. Keep the labels file
and the written TOML under version control together. The `version` names the
pair.
