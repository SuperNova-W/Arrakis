# Factor research protocol

Written 2026-12-26, before any factor in this study was scored. Goal: find inputs that improve
out-of-sample predictions for all 18 ETFs in `backend/config/etf_universe.json`, including SPY (S&P 500)
and QQQ (Nasdaq-100). Earlier work found no edge ([docs/research.md](../../docs/research.md)), so a new
family must show that it adds something to a market-only baseline. Negative results are results.

## Dates

| Period | Use |
|---|---|
| Through 2022-12-30 | Development. The only period used for scoring, selection and tuning. Labels must also resolve by this date. |
| 2023-01-03 to 2026-07-27 | Already inspected by earlier work. Do not score against it without a new row in `experiments/HOLDOUT_LEDGER.md`, added by the coordinator. |
| After 2026-07-27 | Sealed. Never join a feature to a return, or look at ETF returns, in this period. |

Raw source files may cover any date. Feature builders write development rows to `panel_dev.csv` and
everything later to `panel_later.csv`. Only coverage and format checks may be run on `panel_later.csv`.

## Decision time

A row for session *t* may use only what was public by **17:00 America/New_York on session t**. The daily job
publishes at 22:30 UTC, later than this all year.

- If the publication time is unknown, the value is first usable on the session after its publication date.
- If the publication date is unknown, use a documented conservative lag.
- Use first-release or vintage values for revised series. If none exist, mark the feature `revised` in the
  dictionary; it can be described but cannot be selected.
- Scheduled events (a known FOMC or CPI date) may be used ahead of time only if the schedule was public then.
- Every scaling, ranking, z-score or percentile is trailing or within-date. No full-sample statistics.

## Feature panel contract

Each family owns `experiments/factor-research/<family>/` (code, tests, README) and
`backend/data/factors/<family>/` (git-ignored raw and derived data). It delivers:

- `panel_dev.csv` and `panel_later.csv`: `session_date,symbol,<features>`, sorted, unique keys, one row per
  NYSE session present in `backend/data/history/SPY.csv`. Market-wide values use the symbol `*`; the scorer fills an
  empty ETF cell from the `*` row of the same session. Missing is an
  empty field, never zero.
- `dictionary.tsv`: `feature, family, definition, source, publication_rule, vintage_status, first_date,
  prior_direction, rationale`. `prior_direction` (`+`, `-`, or `none`) is fixed before scoring.
- `manifest.json`: source URLs, retrieval time, terms summary, row counts, SHA-256 of raw files and panels.
- A prefix test: rebuilding from inputs cut at date *d* gives identical rows through *d*.

Family builders do **not** score features against returns. Scoring happens once, in the shared harness.

## Scoring

- Model: XGBoost with fixed, conservative settings; no Logistic Regression. Pooled over ETFs, with per-ETF results.
- Folds: expanding monthly, test months 2019-01 to 2022-12, six-month validation, purge at least the label horizon.
- Comparison: market-only baseline vs baseline plus one family, on identical rows and seeds.

| Target | Definition | Role |
|---|---|---|
| `next_close_up` | close[t+1] > close[t] | Primary; what the product predicts |
| `fwd5_up` | close[t+5] > open[t+1] | Primary |
| `next_session_up` | close[t+1] > open[t+1] | Secondary; tradable after the decision |
| `fwd20_up` | close[t+20] > open[t+1] | Secondary; few independent periods |
| `excess5_up` | 5-session return above SPY's, 17 ETFs | Secondary |
| `next_var` | next-session variance (Garman-Klass plus overnight), QLIKE vs HAR and EWMA | Secondary; volatility, not direction |

**Pass rule.** On a primary target, the paired improvement in log loss over the baseline has a month-block
bootstrap interval above zero after Holm correction across all families and both primary targets, and AUC
improves too. A family must also beat its placebo (same features shifted in time by random blocks). Everything
else is reported as not supported. ETF rows on the same date are correlated, so resampling is by date block,
never by row.

Report AUC, balanced accuracy, log loss, Brier and calibration separately from strategy results. Strategy
trades start at the next open and pay 1 bp fee, 2 bp half-spread and 2 bp slippage per unit of turnover.
Compare with buy-and-hold, equal weight, 20-day momentum and the 20/50-day moving average.

## Working rules

- C++20 for code, shell for glue. No Python. Warnings are errors.
- Use only sources whose terms allow automated personal research use. No Yahoo, no Kalshi, no paid data, no
  new accounts. Record the terms. If unclear or prohibited, skip the source and say so.
- Send no personal details to any service: no name, email or project name in a User-Agent, URL or payload.
- Do not commit raw provider data. Do not commit, push, or change deployed code or models.

## When a family is finished

`experiments/factor-research/check_family.sh <family>` must print `PASS`. It checks the panel contract and runs
the tests; it cannot detect lookahead, which is reviewed separately. A source that turns out to be unavailable or
prohibited is dropped and documented; the family is still built from the sources that remain.

`experiments/factor-research/check_prefix.sh <family>` must also print `PASS`. It removes real data after four dates,
rebuilds, and requires identical earlier rows. Each family therefore provides
`build.sh <repo_root> <data_dir>`, which compiles if needed, reads history and config only under `<repo_root>`
and raw files only under `<data_dir>/raw`, and writes both panels to `<data_dir>`. Join every series by date,
never by row position: XLC has fewer rows than the other ETFs.

A development column that never changes fails the check. Do not fill a feature that was not built with zeros:
leave the column out and say so.

# Round 2 (written 2026-12-27, before any round 2 score)

Round 1 found no supported group. Its review found faults in the procedure, which round 2 removes:

| Fault in round 1 | Round 2 |
|---|---|
| Baseline panel written with six decimals: `amihud21` was always 0 and `ewma_var21` lost most digits | Features stay in memory at full precision; no text round trip |
| AUC pooled over months mixes months with different up-rates, so even the constant base rate scored 0.493 | AUC is computed inside each asset and test year, then averaged. A constant forecast scores exactly 0.5 |
| Compared with a price-only model that was worse than the base rate | Compared with the base rate itself (per asset, shrunk to the pooled rate) |
| Only 2.5 years of training before the first test, six-month early stopping, newest six months never trained on | History from 1990; tree count chosen by five yearly forward folds; refit on all past rows; zero trees allowed |
| Known dividend drops counted as signal-free "down" days (HYG closed up on 17% of first sessions of a month, 53% otherwise) | Ex-dividend dates are an input, and results are also reported without those rows |
| The same 2019–2022 months were used for every idea | Ideas are tested on 2004–2016 first; the ETF years only confirm |

**Assets.** Each ETF is one return series: a proxy until 2016-12-30, the ETF's own closes after that. Proxies: 11 sectors =
equal average of the mapped Fama-French value-weighted industries; SPY = market; QQQ = Nasdaq-100; IWM = market + 0.8 SMB;
TLT = 20-year par bond repriced from DGS20; USO = WTI spot. HYG and GLD have no proxy and start in 2016.
Proxies are for research only. French data are revised, and proxy returns include dividends.

**Timing.** Same-day closes, VIX and bond returns are allowed at 17:00 because the live equivalents (ETF closes, VIX) are
public by then. FRED yields and credit spreads used as levels or changes are lagged one session. After 2016 the 10-year bond
return in the rebalancing signals is 0.45 x the TLT return. Calendar facts come from the rule-based NYSE calendar, never from
observed session lists.

**Target.** Only `next_close_up`. The model predicts the next return divided by trailing 21-session volatility, clipped to +/-4;
the probability is the share of that model's training residuals that would leave the return above zero.

**Groups**, each with the common inputs (asset class, market beta, stock-minus-bond beta, volatility):
`rebalance` (Harvey, Mazzoleni and Melone threshold, calendar and momentum signals, exactly as in their Appendix B),
`calendar` (month position, expiry, holidays, weekday), `rates_credit`, `volatility`, `own_price`, `oil`, `lead_lag`, and `all`.
Signs that the literature fixes in advance are enforced as monotone constraints.

**Model.** XGBoost squared error: depth 3, eta 0.03, row and column sampling 0.5, lambda 10, min_child_weight 500, 0 to 400
trees in steps of 25, five seeds. Yearly expanding refits. No setting is changed after scoring starts.

**Stage 1: 2004–2016 proxies.** Eight tests. A group passes if its month-block bootstrap p for lower log loss than the base rate
is below 0.05 after Holm correction and its within-year AUC is above 0.5.

**Stage 2: ETFs, 2018–2022.** One model: every group that passed stage 1, plus ex-dividend dates. It must beat the base rate with
one-sided p < 0.05 both on all rows and on rows whose next session is not an ex-dividend date.

**Stage 3: 2023-01-03 to 2026-07-27.** Only if stage 2 passes. One look, registered in the holdout ledger first.
Data after 2026-07-27 stays sealed.

**Amendment, 2026-12-27, after stage 1 and before any stage 2 score.** No group passed stage 1, so none enters stage 2 and
stage 3 stays closed. The tree model cannot learn ex-dividend dates either: a leaf needs 500 rows and there are too few such
rows. The drop is arithmetic, not a forecast of the market, so it is scored as a correction with nothing fitted: on a known
ex-dividend date the base rate becomes the share of past moves larger than the expected dividend. Expected dividend: SPDR
funds, mean of the last four amounts over the current price (halved for XLB, XLE, XLK, XLU and XLY, whose dividends and
adjusted prices show a 2-for-1 split in December 2025); TLT, 10-year yield / 12; HYG, Baa yield / 12. QQQ and IWM are left
alone (no permitted source). It is judged on ex-dividend rows of 2018–2022 and is **not** evidence of predicting the market.
The original stage 2 run (trees with only the ex-dividend input) is still reported.
