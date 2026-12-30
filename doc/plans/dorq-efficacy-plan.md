# Plan: dorq efficacy (DE)

- Status (2026-12-30): **in progress**. Accepted 2026-11-23. The dorq items of Phases 0,
  1 and 2 are built and released, in 0.16.0 to 0.23.0 (0.15.0 was never published,
  §4.1). The caller's Phase 1 audit closed on 2026-12-16 (fafnir#267), and its Phase 2
  audit is under way: the first cycle led to DQ403's rework for thin names (0.24.0,
  [#78](https://github.com/rtrimble13/dorq/pull/78)). DE-17
  ([#66](https://github.com/rtrimble13/dorq/issues/66)) stays open until the audit
  measures it. Phase 3 is under way (DE-34 and DE-33 merged; DE-31, DE-35 and
  DE-32 built). Tracked in
  [#40](https://github.com/rtrimble13/dorq/issues/40). The caller's side, in `rtrimble13/fafnir`, is
  `doc/plans/dorq-efficacy.md` there, tracked in fafnir#267.
- Builds on: the [development plan](dorq-development-plan.md) and the
  [fundamentals plan](dorq-fundamentals-plan.md). Their principles (§1.3), engine (§5),
  calibration (§6) and cutover criteria (§8) hold unchanged, except where §2 below states
  the bar more strictly.
- Scope: this repository. The integration and measurement items are fafnir's, keyed
  DE-03..DE-05, DE-15, DE-16, DE-24..DE-26 and DE-40.
- Source: a review of v0.14.0 (commit e013694) against fafnir v3.2.0's SQL checks and 15
  shadow nights, 2026-11-06 to 11-20. File:line references are to v0.14.0. **[I]** marks
  an inference not yet verified on data.
- Status legend: ⬜ planned · 🔄 in progress · ✅ done (PR #) · ⏭ carried over · ✖ dropped
  (reason)

---

## 1. Why

**dorq earns its place only by beating the threshold checks it replaces, on both
precision and recall**, by a margin a test can see. Its first user, fafnir, runs it in
shadow beside its SQL checks. The review found it not yet better there, for reasons that
are general to the design rather than particular to fafnir's data.

**This plan must keep dorq general purpose.** Every change below either:
- is a better model of something every financial dataset has: newest observations with
  no future yet, many series from one feed, a vendor's standardization, a history
  stitched from several sources;
- or adds an **optional, vendor-neutral input**.

Nothing reads a fafnir table, names a fafnir vendor, or hard-codes a fafnir default. What
fafnir needs beyond that is fafnir configuration (`/etc/fafnir`, profiles, priors files)
or fafnir code.

### 1.1 Measured, 2026-11-23 (fafnir's shadow, dorq 0.14.0)

| | dorq | fafnir SQL |
|---|---|---|
| Bars, precision on verified labels (5 nights; 106 of 225 reports judged) | warn+ 0.67, error 0.98. DQ301 1.00, DQ304 0.98. Every judged DQ201, DQ203, DQ107 and DQ705 was false | n/a |
| Bars, recall on confirmed errors | 8/37 (11-13); 0/9 (11-19, 11-20) | 37/37; 6-7/9 |
| Bars, warn+ reports over 15 nights | 924. Stale 293, DQ403 167, DQ301 134, DQ201 96 (62 provisional), DQ705 89, DQ107 64, DQ203 30 (9 provisional) | |
| Statements, standing conditions at warn+ | 225,995 (104,365 after the caller withholds conditions it accepted) | 213 |
| Statements, precision on ~200 EDGAR-verified conditions | ~0.40 at warn+ (DQ941 0.00, DQ904 0.21) | n/a |
| Statements, recall on confirmed errors | 83/95, partly sampled from dorq's own reports; DQ916 17/821 on quarters stored year to date | 31/95; 821/821 by construction |

The judged sets are small and selected by one engine or the other, so neither engine's
superiority can yet be shown (§3, E).

## 2. The bar

Per domain (bars, statements), on an audit sample that neither engine selected, weighted
by its inclusion probabilities (DE-01, fafnir DE-03):

- precision at warn and above ≥ 0.85, and at error ≥ 0.95;
- recall on confirmed errors ≥ the incumbent's, at one-sided 95% (a paired test), on at
  least about 100 confirmed errors;
- queue volume ≤ 30% of the incumbent's;
- expected calibration error ≤ 0.05.

## 3. What the review found

### 3.1 Four mechanisms

**M1. Hypotheses the data cannot yet decide are reported at warn.**
- **Newest bars.** A bad-print block of k bars is not penalised until bar k exists:
  `next_bars` scores an unreverted block as "nothing to score"
  (`src/price/model.cpp` ~761). With `kBlockDecay = 0.5` (model.cpp:47) and
  `revert_max_bars` 5, one bar that holds the new level costs a bad print only about 2×.
- **Why size alone wins.** The return term pits a Student-t market move (`jump_prob`
  0.01, `jump_scale` 6) against a broad Cauchy error (model.cpp:699-702; `error_scale`
  `src/price/features.cpp:204`). On a low-volatility series a ×2 move favours an error
  by size alone, until the bars after it say otherwise.
- **Example.** On 2026-11-19, 13 leveraged ETFs of one sponsor split with no split row
  on file. dorq reported 12 as DQ201 bad prints (p 0.85-0.92), still so with a
  non-reverting bar after; one showed as DQ203. The right report was one family split
  and DQ203s. DQ201's suggested repair deletes a correct bar.
- **Statements, DQ903.** A break that is neither persistent within ±2 periods nor matched
  to a term is "unexplained", and "unexplained" counts as error.
  - From the default log priors (structural −1.4, field −1.05, unexplained −1.05;
    `src/checks/identities.cpp:349-383`), that gives p 0.912, which is error, with no
    positive evidence that a stored value differs from its source.
  - DQ903 is 18% of statements warn+.
- **Statements, DQ904.** The tie checks have no model. A broken cash tie is p 0.85 and a
  cancelling pair 0.95 (identities.cpp:586, 603, `tie_finding` 551-558). That is 43% of
  statements warn+.
- **Statements, DQ941 and DQ902.** DQ941 is a fixed rule: a gap over 126 days is warn at
  0.85 (`src/checks/sequence.cpp:155-175, 254-322`). DQ902 is deterministic at p 1.

**M2. Cross-sectional evidence flows one way.**
- **DQ303's "expected" series.** It counts a series only above `confident_density` 0.95
  (`src/engine/cross_section.cpp:510`).
- **Members can only go down.** A cohort downgrades its members' DQ301 to info and
  never raises them.
- **So a vendor's delivery gap across thin series is invisible.** These are series with
  a bar on 84-100% of sessions and about 100 shares a day. Each member's own density
  explains a day off. This is most of the bar recall gap.
- **DQ601 skips provisional moves.** The engine leaves them out ("nor a newest bar whose
  fate is open", `src/engine/engine.cpp` ~304-310). A family's split is clearest on its
  first night.
- **The sibling evidence comes after the fact.** It is applied once the series has been
  judged (`cross_section.cpp` `sibling_evidence`), and only with a `peer_group`.

**M3. Persistence is judged too locally.**
- **DQ903** learns structure from at most 4 in-force neighbours and a 25% band
  (identities.cpp:287-325). Its structural prior is one global constant.
- **No per-series break rate.** No identity, tie or period-type in the statements has a
  break rate or gap distribution of its own.
- **One prior set for every price series.** Calibration fits one global set
  (doc/calibration.md, "What it fits"), not the class volatility table (development
  plan §4.1) or priors per profile. That one set must cover leveraged ETFs, micro caps,
  closed-end funds and large caps.
- **The one fit on record got worse held out:** log-likelihood −0.652 → −0.683.

**M4. Fixed heuristics that calibration cannot reach.**
- **DQ403** (`src/checks/volume.cpp:388-466`) uses `kErrorPrior = 0.01` against the
  series' own rate with a 0.5 pseudo-count.
  - So a series' first zero-volume move is p ≈ 0.78, which is warn, whatever its size.
  - Seen: shell companies at $10 moving half a cent on zero volume, which reads as an
    indicative quote.
- **DQ107 and DQ705** are heuristics of the same kind. With DQ403 they are 35% of the
  bars' warn+, and none has been judged.
- **On statements**, the fixed-p rules above cannot be mapped, and DQ903 and DQ904 share
  one map.
- **`verified` is parsed but unused** (`src/calibrate/labels.cpp:245-250`; absent from
  `src/calibrate/statements.cpp`). Labels a caller closed by rule weigh as much as labels
  checked against a source.

### 3.2 Other findings

- **No notion of a source or a vintage on bars.**
  - A level shift where a history changes vendor is judged like any other.
  - A batch of rows loaded on one day in one pattern is invisible: for example, late
    fills written as zero-volume copies of the prior close on sessions that traded.
  - DQ951 does this for statements, from `known_from` and `loaded_on`.
- **DQ932 tests a restatement against neighbours that were never restated.** A vendor
  that keeps only the latest restatement leaves a v2 beside unrestated neighbours. It
  fails at the 0.02 spread floor (`src/checks/timeline.cpp:497-597`).
- **DQ921 and DQ922 have thin real-change tails.** The mixture is 0.95·N(0,sd) +
  0.05·N(0,0.35) (`src/statements/shares.cpp:433-434`). A real 3× or 10× share change
  (merger, de-SPAC) reads as a split. The clean-ratio windows (±0.16) barely
  discriminate. DQ922 pairs basic and diluted counts separately.
- **One report per version, per identity, per share type**, rather than one per
  condition.
- **DQ916's year-to-date test is strict.** It needs exactly 4 quarters and 1 year in
  force, and at least 3 flows fitting a clean year-to-date pattern. [I] Partial or mixed
  storage escapes it (17 of 821 found).

## 4. Work items

Keys follow the caller's plan, so one key means one item in both repositories.

| Phase | Key | Item | Size | Status |
|---|---|---|---|---|
| 0 Measurement | [DE-01](https://github.com/rtrimble13/dorq/issues/41) | Survey-weighted evaluation: labels carry an optional `weight` (1/inclusion probability) and `sample` id; dorq-eval and `calibrate` use them; dorq-eval compares two engines on one label set with a paired test and intervals | M | merged: [#56](https://github.com/rtrimble13/dorq/pull/56) |
| | [DE-02](https://github.com/rtrimble13/dorq/issues/42) | Calibration honours `verified` (weight or exclude, configurable); one p_error map per code; the fixed-p rules emit a raw score the map can take | M | merged: [#57](https://github.com/rtrimble13/dorq/pull/57) |
| 1 Precision | [DE-11](https://github.com/rtrimble13/dorq/issues/43) | A series-level structural model for identities and ties (DQ903, DQ904): per (series, identity or tie, period type) a break rate shrunk to the cross-section, and a gap distribution; "unexplained" no longer counts as error by default (`[statements] unexplained_is_error`); DQ904 gets a posterior; chronic breaks become one series-level report | L | merged: [#64](https://github.com/rtrimble13/dorq/pull/64), released in 0.17.0 (§4.1) |
| | [DE-12](https://github.com/rtrimble13/dorq/issues/44) | One condition, one report: fold versions with the same gap or value, identities broken by one field, and basic and diluted counts. Record keys change; a minor version | M | merged: [#65](https://github.com/rtrimble13/dorq/pull/65), released in 0.18.0 (§4.1) |
| | [DE-13](https://github.com/rtrimble13/dorq/issues/45) | Provisional means pending: with the evidence after a bar missing, report at info unless the posterior without those terms reaches the error band and an independent term agrees (OHLC inconsistency, zero volume on a liquid series, an implausible level, peers). `kBlockDecay` and `revert_max_bars` become calibratable | M | merged: [#59](https://github.com/rtrimble13/dorq/pull/59), released in 0.16.0 (§4.1) |
| | [DE-14](https://github.com/rtrimble13/dorq/issues/46) | DQ403, DQ107 and DQ705 become models (pooled rates across class, move size against the grid, an indicative-quote hypothesis) or default to info; their priors move to config | M | merged: [#61](https://github.com/rtrimble13/dorq/pull/61), released in 0.16.0 (§4.1) |
| | [DE-17](https://github.com/rtrimble13/dorq/issues/66) | Bars calibrated p_error, from the Phase 1 audit: a structural verdict (DQ107, DQ701-DQ704) holds below certainty until its code has a map (`[calibration.ceiling]`); a bars code's own map (`[calibration.codes]`, fitted by `calibrate`); DQ501 on the volume clock; DQ401 weighs whether the moves follow the volume; DQ205 weighs how often the series trades; DQ703 and DQ705 read a distribution on the split's ex-date | M | merged: [#76](https://github.com/rtrimble13/dorq/pull/76), released in 0.23.0 (§4.1) |
| 2 Recall | [DE-21](https://github.com/rtrimble13/dorq/issues/47) | Cross-sectional evidence in both directions: (a) a latent "load failed on date d for group g" from every series' own miss probability, thin ones included, with group keys configurable from `--meta` (`[coverage] cohort_by`), feeding each member's DQ301 posterior both ways; (b) DQ601 takes provisional moves; (c) the sibling term enters the posterior before severity | L | merged: [#69](https://github.com/rtrimble13/dorq/pull/69), released in 0.22.0 (§4.1) |
| | [DE-22](https://github.com/rtrimble13/dorq/issues/48) | Optional per-bar `source` and `known_from`/`loaded_on` columns: a source-seam evidence term on the scale, segment and bad-print hypotheses (as `precision_term`, model.cpp:1017); a load cohort for bars, as DQ951's | L | merged: [#68](https://github.com/rtrimble13/dorq/pull/68), released in 0.19.0 (§4.1) |
| | [DE-23](https://github.com/rtrimble13/dorq/issues/49) | DQ916's recall on quarters stored year to date: partial storage, one quarter at a time, mixed vintages | M | merged: [#70](https://github.com/rtrimble13/dorq/pull/70), released in 0.21.0 (§4.1) |
| 3 Depth | [DE-31](https://github.com/rtrimble13/dorq/issues/50) | Compare like vintages: judge a version against the view as known at its `known_from` (DQ932); a tie or a quarter sum whose rows mix vintages is reported only if it fails in a single-vintage view (DQ904, DQ903 neighbours) | M | 🔄 PR #84 |
| | [DE-32](https://github.com/rtrimble13/dorq/issues/51) | A class-conditional price model: calibrate fits the class volatility table, the jump parameters and the priors per profile, with partial pooling; an optional `leverage` field in `--meta` | L | 🔄 PR #86 |
| | [DE-33](https://github.com/rtrimble13/dorq/issues/52) | Share counts: a heavier real-change tail (t, or log-uniform to log 100); the clean-ratio test within measurement noise (~0.02); DQ922 once per period; a DQ931 lag floor of 7-10 days with a t tail | M | ✅ PR #83 |
| | [DE-34](https://github.com/rtrimble13/dorq/issues/53) | DQ941 learns the issuer's cadence; a quarterly hole inside annual coverage is info; a vendor-hole cohort across series; calibratable | M | ✅ PR #82 |
| | [DE-35](https://github.com/rtrimble13/dorq/issues/54) | Every check's priors and constants in config and calibratable (one `calibrate` across families); `[statements]` settings by profile | M | 🔄 PR #85 |

Order: Phase 0 first. After each phase, the caller runs an audit cycle and the bar (§2)
is re-measured. The next phase starts from that evidence, not from this table.

### 4.1 Progress

- **2026-11-23.** DE-01 ([#56](https://github.com/rtrimble13/dorq/pull/56)) and DE-02
  ([#57](https://github.com/rtrimble13/dorq/pull/57)) merged, under 0.15.0, which is not
  yet tagged. fafnir's DE-03 and DE-04 merged (fafnir#278). Phase 0's last item, the
  baseline audit (fafnir DE-05, fafnir#270), runs on the warehouse host and is open.
- **2026-11-24.** DE-13 merged ([#59](https://github.com/rtrimble13/dorq/pull/59)),
  and 0.15.0 is released: DE-01, DE-02 and DE-13. It does not disturb the baseline:
  the baseline is dorq 0.14.0 as deployed, so the host stays on 0.14.0 until fafnir's
  DE-05 has run there, and installs 0.15.0 for the Phase 1 re-measure. A build of
  main reports `0.15.0-dev` until the tag ([ADR 0006](../adr/0006-versions-and-releases.md)),
  so a run on one cannot be mistaken for 0.14.0 or 0.15.0.
  - The rule: a provisional DQ2xx finding is pending, at `[price]
    provisional_severity` (info), unless its block has reverted within the data, or
    its p_error is in the error band and the bar's own evidence (its fields'
    consistency, a zero volume with a volume base, an implausible price) favours an
    error by a Bayes factor of 10. `block_decay` and `revert_max_bars` are fitted
    by `calibrate` from the labels' blocks.
  - Synthetic effect (`dorq-synth newest`, seeds 1-3): as of the night the events
    are on the last bars, warn+ precision 1.00 for DQ201-DQ204 on 27-30 reports,
    against 0.86-0.91 (DQ201) on 80 at 0.14's warn; ten sessions on, every event is
    found under its own code. Real jumps: none at warn either way.
  - **Effect on the audit: not yet measured.** It needs DE-05's baseline first, then
    a cycle on a release carrying DE-13. On fafnir's 15 nights, 62 of 96 DQ201 warn+
    reports were provisional; those that the bar itself does not settle move to info.
  - Not in DE-13: DQ701-DQ704's provisional findings stay at most warn, and DQ601
    still leaves provisional moves out (DE-21; taken in since).
- **2026-11-24.** DE-14 is implemented on `claude/wizardly-einstein-pgcegr`, for
  0.16.0. DQ403, DQ107 and DQ705 become models; their priors move to `[priors]`
  (`lost_volume`, `indicative_quote`, `copied_bar`, `dividend_slip`) and DQ403's
  constants to `[price]` (`quote_steps`, `quote_strength`), each left out of
  `config_hash` at its default.
  - DQ403 weighs a lost volume against an indicative quote (a mark within about a
    grid step, whose rate is a class rate from how often the series trades,
    e^-(trades a day) above a floor, shrunk with the series' own) and the feed's
    habit (its other zero-volume moves).
  - DQ107, among ranged bars, weighs a copied close against a real day at one
    price: the bars nearby's range, Rayleigh, to the power of the day's volume in
    typical days. With no ranged bar nearby it is deterministic, as before.
  - DQ705's ten-times branch weighs a slip (a power of ten, give or take the
    series' own spread of amounts) against a real special or cut, by the ratio
    and the ex-date close.
  - Synthetic effect (seeds 1-8, against 0.15.0's rules): indicative quotes at
    warn+ from 69-77 a universe to none, real flat days from up to 6 to none,
    special dividends from up to 3 to at most 1; DQ403's precision 0.06-0.07 to
    1.00 and DQ107's 0.42-0.67 to 0.73-1.00, recall held at 1.00; DQ705's
    0.70-1.00 to 0.83-1.00, one slip missed on one seed (a day that fell by about
    the slipped amount).
  - **Effect on the audit: not yet measured**, as for DE-13. On fafnir's 15
    nights DQ403, DQ107 and DQ705 were 35% of the bars' warn+, none judged.

- **2026-11-24 (correction).** 0.15.0 was never published. Its tag could not be
  pushed from the session that prepared it, and by the time releases published
  themselves on merge (rtrimble13/dorq#63, [ADR 0008](../adr/0008-every-version-on-main-is-a-release.md))
  main carried 0.16.0. **0.16.0 is the first release with Phase 0 and 1's dorq
  items: DE-01, DE-02, DE-13 and DE-14.** The baseline stays dorq 0.14.0 as
  deployed, and the Phase 1 re-measure installs 0.16.0, or 0.17.0 with DE-11.
- **2026-11-25.** DE-11 is implemented on `claude/wizardly-einstein-pgcegr`, for
  0.17.0. DQ903 and DQ904 weigh a break against the series' own process: its
  rate of breaks for the identity or tie and period type, shrunk toward the
  cross-section's (`[statements] break_rate`, 5%, or `[statements.break_rates]`,
  which `dorq calibrate` now writes from the input's series), and the gaps of its
  other breaks.
  - A data error is a stored value that differs from its source. "Unexplained" is
    a filing fact unless `[statements] unexplained_is_error`.
  - Evidence of an error: a term match, a cancelling pair (each counted against
    how often the series' other breaks show one by chance), a break where the
    series has been clean, and another version of the period holding with its gap
    gone. The last was a reclassification, a filing fact, before; the prior is
    `identity_version_error` (`identity_reclassification` still reads).
  - DQ904 gets the same posterior, its cash tie's tolerance scales with the
    period's largest flow, and a chronic identity or tie is reported once for the
    series (at warn where its median gap is half the scale or more).
  - dorq-synth adds a vendor's irregular processes as hard negatives (a cash
    flow left unmapped in some quarters, a cash line that leaves out a component
    in some) and a mapping wrong in every period.
  - Synthetic effect (seeds 1-8, against 0.16.0 on the same universes): DQ903
    and DQ904 at warn+ from 2,119 to 595 (DQ903 `cash_flow` 572 to 17, DQ904's
    lone cash ties 676 to 30, pairs 287 to 49, quarter sums 368 to 282); DQ903's
    precision 0.29 to 0.99, its recall 64 to 66 of 66; DQ904's precision 0.46 to
    1.00; reports on hard negatives 1,267 to 3. Gates hold on 7 of 8 seeds (the
    eighth, a DQ911 on a bank, fails under 0.16.0 too). DQ904 reports fewer of
    the ties other faults break (61 of 1,818 against 179), which their own codes
    find; its recall was never held.
  - **Effect on the audit: not yet measured.** On fafnir's data DQ903 and DQ904
    are 61% of statements at warn+, and DQ904's precision on EDGAR-verified
    conditions was 0.21. With `dorq calibrate`'s `[statements.break_rates]` from
    the host, the cross-section's rates are fafnir's own.
- **2026-11-25.** DE-11 merged ([#64](https://github.com/rtrimble13/dorq/pull/64)) and
  published itself as 0.17.0. DE-12 is implemented on `claude/wizardly-einstein-pgcegr`,
  for 0.18.0: one condition, one report.
  - DQ902, DQ903 and DQ922 fold a period's versions that carry the same value, gap
    or counts into one report, placed on the first version that carries it. Its
    key is that version's own, so a restatement repeating a condition no longer
    changes or adds a key. The issue asked for one keyed "on the period"; keying it
    on its first version keeps the key a single version's report already has, and
    keeps two conditions of one period apart without another field.
  - DQ903 reports the identities one change of one field repairs as one report on
    the field (`item`, `detail.identities`, the value that repairs them), and the
    chronic breaks one field makes as one. DQ922 reports a period's basic and
    diluted counts once, keyed with no `item`. DQ932 is one report a series, day
    the new version became known and side found wrong, keyed with `known_from`;
    its knowledge date is the newer version's, so `--since` keeps an old version
    found wrong on the night its correction arrives.
  - A report records what it folds (`covers`), and DQ951 counts a day's findings
    by it, as before. doc/output.md maps every old key to its report (fafnir DE-16,
    fafnir#272).
  - dorq-synth: where a dropped or doubled term's total breaks a second identity
    that holds, DQ903's label is on the total, the value DQ903 now names.
  - Synthetic effect (seeds 1-8, against 0.17.0 on the same universes): DQ903 at
    warn+ from 234 to 192 reports, its 66 labels all found; DQ932 from 47 to 45;
    every other code as before; no fault 0.17.0 found is lost, and DQ911 finds 104
    of its 128 labels against 100. Gates hold on 7 of 8 seeds (the eighth as under
    0.17.0). The synthetic universe keeps faults clear of restatements, so the
    version folds and DQ922's are held by golden tests.
  - **Effect on the audit: not yet measured.** The review found one report per
    version, per identity and per share type (§3.2); the re-measure counts how many
    of fafnir's conditions fold on 0.18.0, once fafnir maps the keys (DE-16).
- **2026-12-16.** The caller's Phase 1 audit on bars closed (fafnir#267, owner's
  decision). Nine audit cycles, 2026-11-30 to 2026-12-15, all on dorq 0.18.0, each
  judged on outside sources with a blind second verification (agreement 1.000 on every
  cycle). On the flagged bars, pooled: 86 confirmed errors (n_eff 60.5), weighted
  recall 0.662 for dorq against 0.492 for the SQL checks, difference +0.169, one-sided
  95% lower bound +0.013: met. Errors neither engine reports are a rate (0.006), out of
  the line, and a Phase 2 target. Precision and calibration are not met on any cycle:
  on the last, precision 0.444 at warn and above against the bar of 0.85, ECE 0.418
  against 0.05. DE-17 ([#66](https://github.com/rtrimble13/dorq/issues/66)) is next,
  deployed on its own so one audit cycle measures it; then Phase 2.
- **2026-12-16.** DE-22 is implemented on `claude/de-22-source-load`, for 0.19.0:
  bars may carry a `source` (`vendor`, `provider`) and a load date (`loaded_on`,
  `loaded_at`, `known_from`; the newer of two). Without the columns every output
  is as before, byte for byte (the bars golden test).
  - DQ205 at a change of source: the move is a candidate at a two-sided tail of
    0.05 (`[price] seam_tail_prob`), and the seam is a Bayes factor of 30 for a
    joined history or a scale against a real move (`source_seam_bf`), and for a
    bad print only when the source comes back within a block. A later seam back to
    the first source that undoes the move adds 10 (`source_era_bf`): an era. The
    report names both sources, with a `check_source` action. Each key is left out
    of `config_hash` at its default.
  - DQ306 load-cohort, the bars' DQ951: many series with one pattern (a
    zero-volume carry of the close before on a series that trades, or a report at
    warn+ by code) in bars loaded on one day, beyond the other days' rate. Each
    series' first load is its backfill and takes no part.
  - dorq-synth `provenance`: stitched histories at ×1.1-1.5, eras of another
    vendor, a late fill of carries on one night; hard negatives a vendor change at
    the same level, the first load, and a reload of old bars as they were.
    `ctest -R synth.provenance` gates it (tools/synth/gates-provenance.txt).
  - Synthetic effect (seeds 1-5): with the columns DQ205 precision 1.00, recall
    0.82-1.00 on 22 seams and era ends a seed, every era end but one found; DQ306
    finds the late fill each time and nothing else. Without them DQ205 finds none,
    and DQ203 1-3 split-like seams.
  - **Effect on the audit: not yet measured.** It needs fafnir's DE-26 to export
    `core.daily_price.source` and `loaded_at`.
- **2026-12-16.** DE-23 is implemented on `claude/de-23-dq916-partial`, for 0.21.0.
  - Why DQ916 missed: its whole-year reading required every implied quarter to be
    a quarter of the year's sign, so a flow with a one-off (equity raised in Q1:
    its quarters to date equal) or a sign that changes in the year (operating cash
    negative in Q1) failed, and with few judged flows the year fell under three;
    and partial storage (one quarter to date, Q2 and Q3 only, no Q4 in force) was
    not judged. Characterised on dorq-synth (seed 2's pre-revenue cash flow year);
    the caller's 804 missed years are not available here to sample.
  - The latest quarter to date is read off an exact tie with the year (Q4 = year;
    Q3 + Q4; Q2 + Q3 + Q4), judged in its own terms' tolerance; a chain from Q2 or
    that quarter alone, by which implies quarters on more flows. A year with three
    quarters and no Q4 is judged on single-signed flows, at 0.9 at most.
  - dorq-synth: `ytd_one_quarter`, `ytd_partial_chain` and `ytd_no_q4`, two each, on
    their own random stream (the rest of each seed is as it was). `DQ916 recall 0.8`
    joins the gate.
  - Synthetic effect (seeds 1-6, 12 DQ916 labels each): reported as DQ916 69 of 72,
    against 33 on 0.19.0, at precision 1.00 both; every other code's score is
    unchanged. The 3 missed have no Q4 and mixed-sign key flows.
  - **Effect on the audit: not yet measured.** The next statements cycle on 0.21.0
    measures it against the 821 ytd labels.
- **2026-12-16.** DE-21 is implemented on `claude/de-21-cross-evidence`, for
  0.22.0, on top of DE-22 (and after DE-23, which took 0.21.0).
  - DQ303's latent load failure, per group and span of 1-5 sessions: groups from
    `[coverage] cohort_by` (`exchange`, `asset_type`, `peer_group` from `--meta`;
    the whole input by default). Every expected member counts, thin ones included,
    at its own chance of no bar; the posterior weighs a failure that hits a share of
    them against independent misses under a common trading intensity (a thin day,
    `cohort_thin_day_sd` 0.3, over √span), with prior `cohort_failure_prior` 0.01.
    The report names its members (`members`).
  - Both ways into DQ301: a member's run inside the failure is the failure's, at
    info with its raised and its own P(outage); a longer run is its own outage at
    the raised posterior. The dense test's cohorts are as before.
  - DQ601 takes the newest bar's moves: a family splitting on its first night is one
    DQ601 and a provisional DQ203 per member, at warn.
  - XNYS half days (`Calendar::is_half_day`): a healthy feed's chance of no bar is
    q^0.5 there, in DQ301's model, the latent failure and the dense test.
  - dorq-synth `feeds`: two partial outages over thin funds and a family split on
    the newest bar; half days and thin days as hard negatives. `ctest -R
    synth.feeds` gates it (tools/synth/gates-feeds.txt).
  - Synthetic effect (seeds 1-6): 11 of 12 outages found as DQ303, none false; every
    member of those found named; the family split found each time, with 3-4 of 4
    DQ203s at warn. No DQ303 on a half or thin day. Bars golden: only the last
    digits of a few long runs' densities move (the half days); the text output is
    unchanged.
  - **Effect on the audit: not yet measured.** fafnir's DE-25 passes the peer
    groups; fafnir sets `cohort_by = ["exchange"]` in its own config to use it.
- **2026-12-17.** DE-17 (#66) is implemented on
  `claude/de-17-bars-calibration`, for 0.23.0, on top of DE-21 to DE-23, from the bars cycles' judged reports
  (2026-11-25 to 12-15, dorq 0.18.0). The audit's labels are the measurement: no
  constant was fitted to a judged unit.
  - Ask 1: `[calibration.ceiling]`, by default 0.85 for DQ107 and DQ701 to DQ704,
    applied with `[calibration.codes]` once, in the engine, to every bars result;
    severity only falls. The rule checks (DQ101-DQ105, DQ108, DQ109) and a rule a
    finding breaks (DQ705's negative dividend, or one above the price) are exempt.
  - Ask 4's mechanism: `dorq calibrate` fits a map per bars code (DE-02's
    `min_code_observations`, two of each outcome), and priors/fafnir.toml caps the
    codes the audit found right on fewer than half their judged reports at 0.55,
    under warn: DQ202, DQ401, DQ501, DQ701, DQ703, DQ705. DQ205 (0 of 3, all gaps)
    is held at 0.85, at warn, since it now also reports DE-22's source seams. DQ201
    (5 of 15) and DQ204 (2 of 5) are left to their maps.
  - Ask 2: DQ501's repeat probability on the volume clock (a quiet day's variance
    in proportion to its volume). Ask 3: DQ401 weighs the moves' volatility ratio
    across the step; DQ205 the series' trading density before the gap, except where
    the bars change source (DE-22's seam is the evidence there); DQ202 has
    no model change and is capped for fafnir. DQ703 reads a same-day distribution
    (JBIO's and AVZO's bars, replayed, no longer report either); DQ705 judges a
    dividend against the post-split price.
  - Synthetic effect (seeds 1-8, against 0.22.0): every code's precision and
    recall at warn+ as before, gates as before (7 of 8; seed 8's DQ201 as under
    0.22.0); ECE 0.021-0.037 before, 0.024-0.039 after, from the 0.85 ceiling on
    split faults the synthetic universe makes certain.
  - **DQ205 lowered to 0.55 in 0.23.1.** Judged on the warehouse's verified labels
    (full histories, at warn and above), its reports where the bars change source
    were 1 right, 3 on another fault and 19 false; after a gap, 9 right and 3 false.
    The refit on the same labels was not installed: its price map tops out at 0.52
    (labels at their audit weights) or 0.61 (each label once), and severity only
    falls, so the price checks would lose most of their right reports at warn.
  - **Effect on the audit: not yet measured.** The next cycles on 0.23.1 start a
    new pool; an offline preview of the ceilings alone on the judged reports is in
    the pull request.
- **2026-12-19.** DQ403's moved marks, for 0.24.0, from the first Phase 2 cycle
  (fafnir#267, night 2026-12-17, dorq 0.23.1): DQ403 was right on 0 of 14 judged
  reports (fault precision 0.29) and the bulk of the precision shortfall.
  - Replayed over the full histories of 240 thin warehouse securities (every one
    with a zero-volume bar in December), 0.23.1 reported 19 at warn and above.
    16 were on $25-par income securities trading about once a day; 15 were
    one-price marks carried across a dividend's ex-date on file and marked down by
    it, most the session after; 3 were one-price marks 6-7 steps from the close.
  - DQ403 now measures a move from the close before, or from it less the dividends
    that went ex since that close was set, whichever is nearer (with `--actions`);
    lets an indicative quote follow the value, `[price] quote_follow` (0.5) of the
    time; and weighs the bar's range: a mark is one price, a traded day is one
    price as often as the series' traded bars are, and a bar with a range traded.
  - Effect on the replay: 19 to 2 at warn and above, both bars with a range on zero
    volume that 0.23.1 called quotes. On 75 more liquid names, one traded bar's
    volume set to zero on each, recall at warn and above 62-67 of 75 before and
    65-67 after, over four draws. Synthetic (seeds 1-8): two new hard negatives,
    `hn_quote_drift` and `hn_dividend_mark`; 0.23.1 reports one to three a
    universe on seven seeds, 0.24.0 none; DQ403's precision and recall 1.00.
  - **Effect on the audit: not yet measured.** The replay is not the night's
    sample: the 14 judged units were not available to this change. A new dorq
    version starts a new pool.
- **2026-12-30.** DE-34 merged ([#82](https://github.com/rtrimble13/dorq/pull/82)), in 0.25.0,
  the first of Phase 3. fafnir 3.93.0 reads DQ952.
  - DQ941 weighs a gap three ways, by `[statements.priors]`: a period missing from the
    input; an issuer that filed only the year, likelier where the annual rows have
    it; and the issuer's own cadence, likelier with each gap of one length in a row.
    A quarterly hole inside annual coverage is info; a run at one step is one info
    report; a period missed inside such a run is judged at that step.
  - `detail.score` is P(the period is missing), which a `dq941` map takes in place of
    how overdue the filing was.
  - DQ952, new: many series missing one calendar quarter, by a Poisson tail against
    the input's other quarters. The members' reports go to info.
  - dorq-synth: a 10-K never loaded and a year missing as faults, a vendor's hole
    across series, and annual-only eras, half years and covered quarters as hard
    negatives, on their own random stream.
  - Synthetic effect (the new universes, seeds 1-8): DQ941's precision at warn and
    above 1.00, against 0.33 to 0.39 on 0.24.0, every fault found by both; DQ952 finds
    each hole, with none false. Every other code's scores are unchanged.
  - **Effect on the audit: not yet measured.** The caller judged four DQ941 reports on
    0.18.0, one of them right; they are not available here to replay.
- **2026-12-30.** DE-33 merged ([#83](https://github.com/rtrimble13/dorq/pull/83)), in
  0.26.0.
  - A large real step in a count is, half the time, of any size up to a hundredfold
    either way (log-uniform), not N(0, 0.35). A step or a pair of counts is at a clean
    ratio within 0.06 on the log scale (0.1 before), or 2.5 spreads where the line is
    noisier, and the ratio itself is measured to 0.02 (0.04).
  - DQ922 weighs the outstanding count's own step from the period before: the average
    of a period with a merger in it lies anywhere between the counts at its ends. That,
    not the tail, is what most of its false reports needed.
  - DQ931's least lag spread is 7 days (3), with a Student t (4 degrees of freedom) below
    the median. Above it a long lag is still a late filing, at info.
  - DQ922 once per period was done in DE-12.
  - dorq-synth: mergers, reorganizations and early 10-Ks as hard negatives, and two more
    splits missing, on their own random stream.
  - Synthetic effect (the new universes, seeds 1-24, at warn and above): false reports
    1 against 0.25.0's 8 for DQ921, 1 against 60 for DQ922, and 0 against 32 for DQ931.
    Recall is held: 192 of 192, 96 of 96 and 144 of 144 faults, by both.
  - **Effect on the audit: not yet measured.** On 0.18.0 the caller judged DQ921 right
    0.41 of the time and DQ922 0.36.
- **2026-12-30.** DE-31 is implemented on `claude/de-31-vintages`, for 0.27.0, on top of
  DE-33.
  - `known_at` in `src/statements/views.cpp` is the view as known at a date.
  - DQ932 judges the new version beside the periods as known on its own day. The old
    one it judges beside those of its own day and of its last day in force, the nearer:
    on its own day a first version has no later periods, and the old version's side of
    the evidence would be lost.
  - The view alone does not mend an ordinary restatement beside periods never restated,
    since those periods stay as they were. What does is judging it by a restatement's
    own size. To keep the recall that costs, a row with no amount kept and most moved far
    is a pattern of its own (`replaced`).
  - DQ904 does not count a break between rows of different vintages that held in one of
    them. DQ903 judges a superseded version beside the periods of its own vintage.
  - dorq-synth: periods restated alone as hard negatives, and four kinds of wrong new
    version beside periods never restated, on their own random stream.
  - Synthetic effect (the new universes, seeds 1-24, at warn and above): DQ932's false
    reports 0 against 0.26.0's 4, and DQ904's 1 against 146. DQ932 finds 307 of 336
    faults, against 296.
  - Its cost: a single new version stored wrong broke ties with its neighbours, and
    DQ904 no longer says so. Of the 192 of the four new kinds, 165 have a report at warn
    on their row, against 181; of 96 members of a load fault, 91 against 96 (DQ951
    reports the fault itself). The issue asks for this trade: beside periods never
    restated, a broken tie is what an ordinary restatement leaves too.
  - **Effect on the audit: not yet measured.** On 0.18.0 the caller judged DQ932 right
    0.20 of the time and DQ904 0.24.

- **2026-12-30.** DE-35 is implemented on `claude/de-35-constants-in-config`, for 0.28.0,
  on top of DE-31.
  - 219 constants are settings now: `[price.model]`, `[coverage.model]`,
    `[coverage.cohort_model]` and `[statements.model]`. `src/config/model.hpp` declares
    each once, with its range, and the config file, `config show`, `config_hash` and
    calibrate all read that one list. The build fails if a member is left off it, and a
    test fails if doc/constants.md is out of step.
  - At the defaults the output is that of 0.27.0, byte for byte, `config_hash` included,
    on 20 dorq-synth universes of five kinds. Numerical guards, iteration limits and
    window sizes stay compiled in.
  - `dorq calibrate --constants` fits them by the log loss of the checks' reports, which
    is the same for every family, and keeps the result only if held-out series agree.
    Lists, the volume ratios' weights and the cohort table are not fitted.
  - Synthetic effect: on statements seeds 1-8 the fit moves none to three of 91
    constants and keeps four fits of eight. On bars seed 1 it moves four of 104, and
    held-out loss falls from 56.8 to 29.6. The defaults are not changed by it.
  - Found on the way: the statements' priors fit could be worse than the configured
    priors. They now stand where no fit does better held out. Fitted on seed i and
    applied to seed i+1, over 16 seeds, the mean calibration error is 0.049, against
    0.061 for 0.27.0's fit and 0.048 unfitted.
  - A profile may set `[statements]`, all but its calibration maps.
  - **Effect on the audit: none expected** until a caller fits or sets one.

- **2026-12-30.** DE-32 is implemented on `claude/de-32-price-classes`, for 0.29.0, on top
  of DE-35.
  - `--meta` takes an optional `leverage`. It multiplies the class prior on volatility,
    sets where a beta starts from, and enters the class.
  - `[price.classes]` holds a class's volatility and jumps: asset type, leverage, price
    level, dollar volume. `dorq calibrate` fits them, the volatility table and each
    profile's priors, all pooled toward the global fit, and drops what does worse held out.
  - Without a `leverage` column or a class set, the output is that of 0.28.0, byte for
    byte, `config_hash` included.
  - Synthetic effect (`dorq-synth classes`, 40 fits): held-out log P(label | evidence)
    −0.0712 for the global fit, −0.0697 by class and profile. On universes neither has
    seen, −0.0896 and −0.0890, better on 26 and worse on 10. Precision at 95% recall there
    0.720 and 0.741 (24 better, 11 worse); at 90% it is 0.960 for both.
  - So the acceptance holds on average, not for every fit. The width of the pooling is
    what decides: with one twice as wide (1.0 e-folds) some fits lost badly on unseen
    universes.
  - The global fit has the same guard now: the configured priors stand where it does worse
    on the held-out labels, as the caller's did (−0.652 to −0.683).
  - **Effect on the audit: not yet measured.** The caller has to supply `leverage` and
    refit first (fafnir#274).

## 5. Generality rules for this plan

1. **New inputs are optional and vendor-neutral.** Name them for what they are
   (`source`, `known_from`, `peer_group`, `leverage`), not for who supplies them. dorq
   runs on a bare CSV as before.
2. **New behaviour has a setting**, and the default is right for a general user. A caller
   that wants otherwise sets it in its own config.
3. **No default is tuned on one user's data without a stated reason.** The reason must
   hold for any financial dataset. A fit on one user's labels is that user's priors file.
4. **Statelessness and determinism hold** (ADR 0001). Nothing here adds state between
   runs; "pending" and "persistent" are judged from the input alone.
5. **Each item ships with dorq-synth cases** for the fault and its hard negatives, and
   the synthetic gate keeps passing.

## 6. For agents working an item

- **Read before starting:** this file, the item's issue, and the caller's plan for the
  measured context.
- **The definition of done** is the issue's acceptance criteria, plus the synthetic gate,
  plus the docs (CONTRIBUTING.md, "Docs move with the code").
- **If an item only makes sense for fafnir, stop.** It belongs in fafnir, or in a
  configuration example, not in dorq.
- **Report the effect on the audit,** not only on synthetic data. The caller's audit is
  the evidence the bar is judged on.
