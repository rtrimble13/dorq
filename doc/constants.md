# The models' constants

The weights, spreads and small priors inside dorq's models, as settings (DE-35).
Each is a number a person judged, not a fact: how much an identity's repair counts
for, how far a volume level drifts in a few months. Before 0.28.0 they were compiled
in. **The defaults below are those values, and nothing needs to be set**; a file with
none of these tables reports what it did before, under the same `config_hash`.

There are two reasons to set one:

- `dorq calibrate --constants` fitted it to labels, and found it better on series it
  did not see ([calibration.md](calibration.md#the-models-constants)). That is the
  usual way.
- A class of series differs in its volatility or its jumps: `dorq calibrate` fits those by
  class ([configuration.md](configuration.md#classes-of-series)).
- It differs in another way you can name. A
  [profile](configuration.md#profiles) can set any table here but
  `[coverage.cohort_model]`, which is about the whole input.

How to read them:

- A probability is in (0, 1). A spread, a tolerance or a count is above 0. Evidence is
  a log Bayes factor, which may be negative: 3 is odds of 20 to 1, and 0 says nothing.
  "In logs" is the natural logarithm: 0.05 is about 5%.
- A list keeps its length. An unknown key, a list of another length or a value out of
  range is a configuration error (exit status 2).
- The settings people do set, such as `[price] jump_prob`, `[priors]` and
  `[statements.priors]`, are in [configuration.md](configuration.md).

Numerical guards, iteration limits and the sizes of the windows the models look
through are not judgements about data, and stay compiled in.

## Bars and point series

`[price.model]` is the price action model ([DQ201](checks/DQ201.md)), DQ501's runs
and the splits on file. "..." continues the line above.

```toml
[price.model]
clip = 4                       # a return updates the volatility as if at most this many sd
class_weight = 10              # the class prior counts as this many returns
start_weight = 10              # the filters start from this many returns' worth of it
class_volatility = [0.08, 0.045, 0.03, 0.02] # a day's volatility at a median price under 1, 5, 20, and above
thin_volatility = 1.5          # ... times this under $100,000 a day
beta_weight = 20               # --market: a beta is shrunk toward 1 by this many returns
beta_discount = 0.99           # ... and forgets at this rate either side of a bar
beta_outlier = 5               # ... leaving out returns this many robust sd away
beta_error = 0.5               # ... with this much error left in it (DQ602)
market_discount = 0.97         # DQ602: the forgetting factor of the market's volatility
market_day = 5                 # ... and a day it moves this many sd
bounce = 0.7                   # the bid-ask bounce, in grid steps
segment_spread = 1.2           # a new segment: the log ratio of two unrelated prices
scale_broad = 0.001            # a scale error by no power of ten
scale_powers = [0.5, 0.3, 0.1, 0.05, 0.03, 0.02] # ... by 10, 100, ... either way (they sum to 1)
split_reverse_price = 5        # a split at this price is a reverse one
split_forward_price = 40       # ... at this price a forward one, log-linear between
split_least = 0.05             # ... with at least this chance of either
distribution_least = 0.02      # a distribution not on file: a drop between these shares
distribution_most = 0.35
noise_spread = 0.7             # a point series: the moves' size after against before, in logs
aftershock = 0.25              # volatility after a real move, as a share of the move
range_genuine = 0.001          # P(the close outside its bar): a genuine bar
range_bad_print = 0.05         # ... a bad print
range_bad_close = 0.9          # ... a bad close
violent_ordinary = 0.02        # P(a violent session): an ordinary one
violent_surprise = 0.1         # ... a surprising real move
violent_scale = 0.01           # ... a value at the wrong scale
violent_bad_print = 0.05       # ... a bad print
violent_split = 0.1            # ... a split's first session
violent_segment = 0.05         # ... another security's first bar
no_trade_genuine = 0.002       # P(no volume on the day): a genuine bar
no_trade_error = 0.05          # ... a bad value
surge = 1                      # the day's log volume against the usual: a surprising real move
bad_print_volume = -0.3        # ... a bad print
volume_drift = 0.5             # a volume level's drift over a few months, in logs
split_volume_drift = 0.3       # ... about a split's ratio
segment_volume_drift = 2       # ... into another security's history
surge_share = 0.15             # the share of surprising real moves that draw many times the volume
surge_day = 4                  # ... the log ratio on the day
surge_day_spread = 2.5
surge_after = 2.5              # ... and after it
surge_after_spread = 2
surge_shift = 1.6094379124341003 # DQ601: the log level that counts as a surge
round_lot = 0.1                # a volume base under this share of trade_size is none
listing_prices = [10, 20, 25, 50, 100] # a new listing's round prices
listing_round = 0.3            # P(one of them): a new listing
listing_round_chance = 0.01    # ... any bar
precision_change = 0.1         # P(the decimals change) without a segment or a scale
volatility_shift = 0.35        # the volatility's move across an ordinary bar, in logs
segment_volatility_shift = 1   # ... into another security's history
density_reference = 0.95       # a gap weighs in full on a series that trades this often
density_floor = 0.01           # ... and at least this much on a sparse one
own_bar_support = 2.302585092994046 # a pending finding's own evidence, a log Bayes factor (DE-13)
coarse_steps = 20              # DQ501: a price of this many grid steps or fewer seldom moves
least_activity = 0.01          # ... a quiet day's least share of a day's variance
stale_weight = 10              # ... the bars the model's chance of a repeat counts as
ratio_alone = 0.25             # DQ701 to DQ704: the move is the split's ratio alone
each_basis = 0.375             # ... or with a dividend, on either basis
inverted = 0.3                 # ... a wrong ratio is the right one inverted
era_level_gap = 1              # ... volume levels this far apart mark an era left unadjusted
era_margin = 0.5               # ... by this margin
```

The split ratios' weights are relative to one another, over `[price] split_ratios`.
They are rough frequencies of US splits.

```toml
[price.model.split_weights]
"2:1" = 0.3
"3:1" = 0.05
"3:2" = 0.06
"4:1" = 0.03
"5:1" = 0.015
"5:4" = 0.01
"8:1" = 0.005
"10:1" = 0.01
"15:1" = 0.002
"20:1" = 0.005
"1:2" = 0.03
"1:3" = 0.02
"1:4" = 0.02
"1:5" = 0.06
"1:8" = 0.01
"1:10" = 0.12
"1:15" = 0.015
"1:20" = 0.05
"1:25" = 0.02
"1:30" = 0.01
"1:40" = 0.005
"1:50" = 0.02
"1:100" = 0.01
other = 0.005                  # a ratio in split_ratios that is not listed here
```

The volume checks, [DQ401](checks/DQ401.md) and [DQ402](checks/DQ402.md).
`volume_ratios` says how often a volume in the wrong units is off by each ratio,
either way. They sum to 1.

```toml
[price.model.volume]
step_prior = 0.05              # DQ401: a volume step being an error
step_scale = 0.5               # ... a natural step's scale, in logs
step_screen = 0.5878           # ... smaller steps are not judged
ratio_tolerance = 0.05         # ... an error's step about its clean ratio
volatility_elasticity = 0.5    # DE-17: the moves' sd goes as the volume to this power
volatility_follows = 0.25      # ... for this share of real changes
volatility_spread = 0.35       # ... give or take
spike_screen = 2.302585092994046 # DQ402: smaller spikes are not judged, in logs
spike_spreads = 4              # ... nor those under this many spreads
spike_quiet = 1.5              # ... a move under this many sd is none
spike_prior = 0.1              # ... a spike without a move being an error
spike_scale = 1                # ... a real spike's scale above the screen

[price.model.volume_ratios]
100 = 0.3
1000 = 0.2
10 = 0.12
4 = 0.1
1000000 = 0.05
9 = 0.05
2 = 0.05
16 = 0.03
25 = 0.03
3 = 0.03
5 = 0.04
```

A dividend at the wrong scale, [DQ705](checks/DQ705.md):

```toml
[price.model.dividends]
screen = 10                    # a dividend this many times off the usual is judged
slip_broad = 0.1               # a slip by no power of ten
slip_spread = 0.05             # the least spread of a slip's log ratio
slip_powers = [0.6, 0.3, 0.1]  # ... by 10, 100 and 1,000 (they sum to 1)
accrual_share = 5              # a daily accrual is at most the usual over this
```

Coverage ([DQ301](checks/DQ301.md), [DQ305](checks/DQ305.md)), and the
cross-sectional checks, for the whole input:

```toml
[coverage.model]
least_no_trade = 1e-06         # DQ301: P(no bar) from the volume is at least this
most_no_trade = 0.999          # ... and at most this
volume_from = 0.9              # ... and is used from this density
weekday_noise = 0.01           # DQ305: bars that fit no weekday pattern
weekday_shift = 0.01           # ... the prior of a shift, per direction

[coverage.cohort_model]
sibling_bf = 100               # DQ601: a peer moving by the same ratio, as a Bayes factor
least_rate = 0.001             # ... no day's rate of moves near a ratio is under this
load_max_tail = 1e-04          # DQ306, DQ951, DQ952: the Poisson tail that makes one load
member = 0.5                   # DQ303: P(hit) at which a series is a failed load's member
trading_share = 0.8            # DQ306: a series that trades on this share of its bars
most_tolerance = 0.1           # DQ601: two moves are one ratio within this, in logs
```

## Statements

[statements.md](statements.md) describes the models. The identities' weights are log
Bayes factors, for [DQ903](checks/DQ903.md) and [DQ904](checks/DQ904.md):

```toml
[statements.model.identities]
persistent = 4                 # the gap is the neighbouring periods' gap
not_persistent = -2            # ... it is not
neighbours_break = 3           # every neighbour fails too, by another amount
explained = 3                  # an explained_by item is reported in the period
match = 4                      # the gap is a term, twice one, or one at a power of ten: at most
match_power = 0.5              # ... how often a field error leaves that pattern
chance_match = 0.02            # ... and how often a break does by chance
no_match = -1                  # ... no such pattern
match_share = 0.05             # ... to this share of the identity's tolerance
cancel = 6                     # the next or last period's gap cancels this one: at most
cancel_power = 0.9
chance_cancel = 0.01
cancel_window = 0.02           # ... to within this share
chance_weight = 20             # the breaks the two chance rates count as
gap_fits = 2                   # the gap sits among the series' other gaps
gap_apart = -1                 # ... or apart from them
gap_spread = 2.5               # ... within this many robust spreads
other_holds = 6                # another version, with the same total, holds
no_other_holds = -4            # ... none does
```

The value model, [DQ911](checks/DQ911.md) to [DQ913](checks/DQ913.md):

```toml
[statements.model.values]
tail_dof = 5                   # the prediction's Student t
screen_tail = 0.001            # a value this improbable is a candidate
screen_ratio = 5               # ... and one this many times both neighbours
power_tolerance = 0.3          # a unit step is this near a power of ten (log10)
bad_scale = 1                  # a bad value's spread about the prediction
unusual = 4                    # another item moved too, from this |residual| / scale
outlier = 5                    # ... and is left out of the next pass's predictions
moves_with_others = 3          # other items of the row moved too
moves_alone = 1                # ... none did
row_moved = 8                  # the whole row moved: against one wrong value
subtotal_moves = 6             # a subtotal moved by the same amount
holds = 4                      # the level holds in the next period
reverts = 1                    # ... it goes back
identity_repair = 4            # an identity fails, and holds with the repair
identity_holds = 6             # an identity holds with the stored value
quarter_repair = 3             # the quarters sum to the year once repaired
quarter_holds = 2              # ... with the stored value
sign_history = 2               # the item has the other sign in nearly every period
paired_era = 0.98              # P(unit_error) of a run between two unit steps
open_era = 0.85                # ... of one with no step back
```

The quarterly structure, [DQ914](checks/DQ914.md) to [DQ916](checks/DQ916.md):

```toml
[statements.model.structure]
bound_slack = 0.001            # DQ902: a bound fails by more than this share
copy_prior = 0.001             # DQ914: a row copied from the one before
absent_prior = 0.002           # DQ916: a 0 written for a missing value
never_absent_prior = 0.05      # ... of an item in never_absent
at_level = 1                   # ... its neighbours at the item's usual level
subtotals_still = 2            # ... subtotals that would show the drop did not move
cumulative_most = 0.97         # DQ915: P(cumulative) where most flows sum to the year's
cumulative_some = 0.9          # ... where fewer do
year_most = 0.95               # ... P(the year in a quarter's row), likewise
year_some = 0.9
report = 0.2                   # below this, no finding
```

Share counts, [DQ921](checks/DQ921.md) and [DQ922](checks/DQ922.md):

```toml
[statements.model.shares]
step_sd = 0.02                 # a clean step as measured, in logs
cap_sd = 0.25                  # the market cap's move between two filings
cap_floor = 0.05               # ... at least, for a line of its own
cap_tail = 0.15                # ... the share from the fat tail
large_sd = 0.35                # an offering's step
large_wide = 0.5               # the share of large real steps of any size (DE-33)
large_share = 0.05             # the share of a count's steps that are large real ones
least_step = 0.22              # smaller steps are issuance
match = 0.06                   # a step is at a split's ratio, to within this
match_most = 0.25              # ... at most, widened by a line's own steps
same = 0.1                     # two steps have one cause, to within this
fold_most = 0.2                # ... at most
split_rate = 0.04              # splits missing from the actions, a year
terms_prior = 0.01             # DQ921: a count in other split terms
unit_prior = 0.002             # ... in other units
period_prior = 0.01            # DQ922: a period's count stored wrong
pair_sd = 0.05                 # ... the weighted average against the count outstanding
```

Filing dates, [DQ931](checks/DQ931.md), and the lag DQ941 and DQ943 expect:

```toml
[statements.model.filings]
least_lag = 7                  # days: no filing comes sooner after its period ends
early_penalty = 2              # ... a log Bayes factor for each day under it
least_spread = 7               # the least spread of an issuer's own lag (DE-33)
quarter_lag = 42               # the lag before an issuer's own is known: a 10-Q
annual_lag = 75                # ... a 10-K
lag_spread = 15
late_window = 180              # a late filing lags its usual by up to this
amendment_window = 400         # an amendment's date
early_elsewhere = 0.3          # a date too early by no pattern, rather than at the period's end
early_spread = 2               # ... which it is near by this
after_next = [0.001, 0.02, 1e-04, 0.9] # P(known after the next period): ordinary, late, early, amendment
```

Two versions of a period, [DQ932](checks/DQ932.md). The patterns are, in order: none,
a power of ten, a sign, two rows swapped, a total alone, offsetting items, and a row
replaced.

```toml
[statements.model.restatements]
version_error_prior = 0.01     # each of a new version and an old one stored wrong
pattern_restated = [0.485, 1e-04, 0.001, 0.001, 0.01, 0.5, 0.005] # how often a restatement leaves each pattern (below)
pattern_error = [0.15, 0.3, 0.15, 0.1, 0.14, 0.01, 0.15] # ... and a version stored wrong
replaced_move = 0.3            # a replaced row's items moved this far, in logs
least_spread = 0.02            # the least spread of an item about its neighbours
restated_sd = 0.25             # how far a restatement moves an item (DE-31)
tail_share = 0.1               # a right version far from its neighbours, this often
tail_sd = 5                    # ... by this many spreads
off_scale = 30                 # a wrong version, by about this many
magnitude_sd = 0.5             # an item's range about its usual magnitude (log10)
```

The periods, [DQ941](checks/DQ941.md) and [DQ943](checks/DQ943.md):

```toml
[statements.model.sequence]
uncovered = 0.1                # DQ941: period_annual_only's share without the annual rows
mislabel = 0.8                 # ... P(error) of a period out of its fiscal cycle
stale_prior = 0.02             # DQ943: a filing missing from the input
late_share = 0.1               # ... an issuer's filings that are late now and then
late_spread = 4                # ... by this many times its usual spread
least_spread = 4               # ... days: the least spread of its usual lag here
```
