# Long-history predictor study (1963-2022)

Question: which of the 20 simple predictors in `hypotheses.tsv` (fixed list and signs) worked on the US
market, the NASDAQ indexes and the 49 Fama-French industry portfolios, using data through **2022-12-30 only**?
A second question: do the same long histories help forecast the 18 ETFs in 2019-2022?

Short answer: **nothing survives.** No predictor has a Benjamini-Hochberg q below 0.05 with the prespecified
sign in both 2005-2018 and 2019-2022. The XGBoost models are at chance on the ETF test rows, and the one
pooled horizon-1 result above chance is driven by 1990-2004.

## Files

| File | Role |
|---|---|
| `history.hpp`, `history.cpp` | Shared library: parsers, windows, features, labels, standardisation, date-clustered Newey-West regression, BH, purge |
| `study.cpp` | Predictor study. Writes `results.tsv`, `model_input.tsv`, `transfer_input.tsv` |
| `model.cpp` | Pooled XGBoost direction model with expanding yearly folds and year-block bootstrap |
| `transfer.cpp` | Long-history vs ETF-only vs both, on identical 2019-2022 ETF rows |
| `test.cpp` | Hand-computed unit tests, including a 200-noise-predictor size control |
| `download.sh` | Fetches the raw files and writes `manifest.json` (already run) |
| `industry_sector.tsv` | Fixed 49-to-11 industry-to-sector mapping (used for sector series and ETF features only) |

Outputs are in `backend/data/factors/long_history/` (git-ignored). Raw files and derived data are not committed.

## Commands

Run from the repository root. `BUILD` is any empty build directory outside the repository.

```sh
SRC=experiments/factor-research/long_history
BUILD=/tmp/long-history-release          # example path

cmake -S $SRC -B $BUILD -DCMAKE_BUILD_TYPE=Release
cmake --build $BUILD --parallel 3
ctest --test-dir $BUILD --output-on-failure

$BUILD/long_history_study . backend/data/factors/long_history
$BUILD/long_history_model backend/data/factors/long_history/model_input.tsv backend/data/factors/long_history/model_results.tsv
$BUILD/long_history_transfer backend/data/factors/long_history/transfer_input.tsv backend/data/factors/long_history/transfer_results.tsv
```

Sanitizers: add `-DLONG_HISTORY_SANITIZERS=ON` and a Debug build type to the configure step.
Measured here: the study takes about 9 s in Release (single thread), the model about 90 s (3 threads), and the
transfer about 9 s. The sanitizer build of the study reproduces the Release `results.tsv` and `model_input.tsv`
byte for byte.

## Predictor results

Industry group = the 49 portfolios pooled, with standard errors clustered by session and Newey-West (Bartlett)
over sessions, lag = horizon. Effects are the regression slope in basis points per **trailing** standard
deviation of the predictor (continuous predictors), or flag on minus flag off (0/1 predictors). Delay 0,
close-to-close, prespecified horizon from `hypotheses.tsv`. "Sign" = the effect has the prespecified sign.

| Predictor | Horizon | Full-sample bp | q (360 tests) | Sign | 1963-89 | 1990-2004 | 2005-18 | 2019-22 |
|---|---:|---:|---:|---|---:|---:|---:|---:|
| short_term_reversal | 1 | -6.94 | 0.002 | yes | -24.7 | -5.9 | +3.3 (no) | +10.3 (no) |
| friday_effect | 1 | -12.10 | <0.001 | no | -21.4 | +0.5 | -8.9 (no) | -9.0 (no) |
| industry_breadth | 5 | +11.48 | 0.38 | yes | +21.3 | +6.2 | -2.9 (no) | +4.9 (yes) |
| turn_of_month | 1 | +9.56 | 0.42 | yes | +3.6 | +18.3 | +7.7 (yes) | +22.3 (yes) |
| one_month_momentum | 5 | +7.38 | 0.99 | yes | +22.8 | -0.9 | -4.6 (no) | -5.7 (no) |
| time_series_20d_trend | 5 | +7.95 | 0.92 | yes | +23.0 | -0.6 | -4.0 (no) | -3.2 (no) |
| cross_industry_lead_lag_1d | 1 | +6.63 | 0.10 | yes | +27.3 | +8.6 | -4.0 (no) | -14.1 (no) |
| market_1m_reversal | 5 | -6.83 | 0.998 | yes | -21.5 | -1.7 | +8.2 (no) | +2.9 (no) |
| volatility_state_high | 1 | -1.18 | 0.998 | yes | -0.3 | +2.3 | -4.9 (yes) | -6.5 (yes) |
| industry_return_dispersion | 1 | +1.24 | 0.998 | no | +8.8 | -1.8 | -3.8 (yes) | +10.5 (no) |
| trailing_20d_volatility | 1 | +0.19 | 0.998 | no | +0.3 | +0.9 | -1.5 (yes) | +3.4 (no) |
| monday_effect | 1 | +0.97 | 0.998 | no | -2.3 | -2.1 | +5.9 (no) | +17.7 (no) |
| pre_holiday | 1 | -2.02 | 0.998 | no | +0.6 | -5.8 | +5.0 (yes) | -31.8 (no) |
| vix_level | 1 | +1.09 | 0.998 | no | n/a | +0.3 | +1.3 (no) | +2.8 (no) |
| vix_5d_change | 5 | +7.31 | 0.998 | no | n/a | +9.2 | +25.3 (no) | -38.3 (yes) |
| market_12m_momentum | 20 | -10.14 | 0.998 | no | -19.0 | +8.6 | -2.6 (no) | -59.5 (no) |
| twelve_minus_one_momentum | 20 | -2.39 | 0.998 | no | -6.1 | +7.4 | -3.6 (no) | -11.3 (no) |
| yield_curve_10y_3m | 20 | -7.29 | 0.998 | no | -5.6 | +1.8 | -24.9 (no) | +23.5 (yes) |
| yield_curve_5d_change | 5 | -16.55 | 0.52 | no | -38.3 | +7.5 | -17.0 (no) | -65.3 (no) |

Full table for all horizons, delays, groups (market, nasdaq, industries) and eras: `results.tsv`.

**What survives.** Full-sample q < 0.05 (all 360 rows): `friday_effect` (all three groups, wrong sign),
`short_term_reversal` (industries, horizon 1, right sign, but +3.3 bp in 2005-18 and +10.3 bp in 2019-22,
so it reverses after 2004), and `industry_breadth` (industries, horizon 1, right sign, but -0.8 bp in
2005-18). **No row has q < 0.05 with the prespecified sign in both 2005-2018 and 2019-2022.**

**Friday effect.** The formula is literal: the flag is the decision session, so it describes the next
session's return. A Friday close is followed by a weaker Monday return. That is the reverse of the `+`
sign in `hypotheses.tsv`, so the predictor is recorded as wrong-signed.

**Turn of month** has the right sign in both post-2004 eras but q = 0.42 (industries), 0.38 (market).

## Model and transfer results

`model_results.tsv`: pooled XGBoost (depth 3, eta 0.05, early stopping on the validation year) on the
market, both NASDAQ indexes and the 49 industries. Expanding yearly folds, test years 1990-2022. For test
year Y, training labels end before Y-1 and validation uses Y-1 with labels ending before Y. The purge check
found 0 violations. Intervals are a year-block bootstrap with 500 draws (years resampled with replacement).
"Gain" = base-rate loss minus model loss, so positive means the model is better. The base rate is the
training-window rate for each fold.

| Horizon | Subset | Test rows | AUC [95% CI] | Balanced acc. | Log loss [CI] | Base log loss | Log-loss gain [CI] | Brier [CI] | Base Brier | Brier gain [CI] |
|---:|---|---:|---|---:|---|---:|---|---|---:|---|
| 1 | 1990-2022 | 432,326 | 0.517 [0.506, 0.527] | 0.510 | 0.6910 [0.6900, 0.6921] | 0.6921 | +0.0010 [+0.0002, +0.0018] | 0.2490 [0.2485, 0.2495] | 0.2495 | +0.0005 [+0.0001, +0.0009] |
| 1 | 2019-2022 | 52,364 | 0.494 [0.478, 0.500] | 0.499 | 0.6921 [0.6901, 0.6950] | 0.6916 | -0.0005 [-0.0008, -0.0000] | 0.2495 [0.2485, 0.2509] | 0.2492 | -0.0003 [-0.0004, -0.0000] |
| 5 | 1990-2022 | 432,114 | 0.510 [0.498, 0.524] | 0.500 | 0.6886 [0.6856, 0.6920] | 0.6875 | -0.0011 [-0.0027, +0.0004] | 0.2477 [0.2462, 0.2494] | 0.2472 | -0.0005 [-0.0013, +0.0002] |
| 5 | 2019-2022 | 52,156 | 0.488 [0.469, 0.512] | 0.499 | 0.6871 [0.6777, 0.6993] | 0.6855 | -0.0016 [-0.0039, +0.0010] | 0.2470 [0.2423, 0.2530] | 0.2462 | -0.0008 [-0.0019, +0.0005] |
| 20 | 1990-2022 | 431,319 | 0.488 [0.460, 0.516] | 0.501 | 0.6769 [0.6669, 0.6875] | 0.6754 | -0.0015 [-0.0040, +0.0007] | 0.2419 [0.2369, 0.2471] | 0.2412 | -0.0007 [-0.0018, +0.0004] |
| 20 | 2019-2022 | 51,376 | 0.457 [0.408, 0.524] | 0.500 | 0.6737 [0.6476, 0.7168] | 0.6728 | -0.0009 [-0.0047, +0.0016] | 0.2403 [0.2275, 0.2616] | 0.2399 | -0.0004 [-0.0023, +0.0007] |

Per era (AUC, no intervals): horizon 1 gives 0.538 in 1990-2004, 0.495 in 2005-18 and 0.494 in 2019-22.
That is why the pooled 1-session gain does not hold after 2004. AUCs stay below 0.56 everywhere, so the
leak alarm does not apply. The 2019-22 horizon-20 AUC of 0.457 is below chance with a very wide interval.

`transfer_results.tsv`: all three sets are scored on the same 2019-2022 ETF rows (18,126 rows at horizon 1,
18,054 at 5, 17,784 at 20). Training rows end before 2018, validation is 2018 with labels ending before 2019.
The leak check found 0 violations. Intervals are a year-block bootstrap over only 4 test years, so they are
wide and weak.

| Horizon | Training set | Train rows | Accuracy [CI] | Balanced acc. | AUC [CI] | Log loss [CI] | Base log loss | Brier | Base Brier |
|---:|---|---:|---|---:|---|---|---:|---:|---:|
| 1 | long history (11 sectors) | 150,909 | 0.534 [0.510, 0.556] | 0.510 | 0.515 [0.489, 0.545] | 0.6925 [0.6865, 0.6986] | 0.6910 | 0.2496 | 0.2489 |
| 1 | ETFs only | 6,103 | 0.533 [0.495, 0.561] | 0.500 | 0.504 [0.481, 0.530] | 0.6914 [0.6869, 0.6982] | 0.6911 | 0.2491 | 0.2490 |
| 1 | both | 157,012 | 0.533 [0.498, 0.560] | 0.501 | 0.511 [0.487, 0.528] | 0.6912 [0.6875, 0.6950] | 0.6910 | 0.2490 | 0.2489 |
| 5 | long history (11 sectors) | 150,865 | 0.564 [0.503, 0.610] | 0.499 | 0.494 [0.478, 0.508] | 0.6862 [0.6753, 0.7006] | 0.6848 | 0.2465 | 0.2458 |
| 5 | ETFs only | 6,035 | 0.565 [0.504, 0.610] | 0.500 | 0.505 [0.491, 0.524] | 0.6845 [0.6728, 0.7003] | 0.6846 | 0.2457 | 0.2458 |
| 5 | both | 156,900 | 0.565 [0.503, 0.610] | 0.500 | 0.498 [0.481, 0.515] | 0.6862 [0.6751, 0.7003] | 0.6848 | 0.2465 | 0.2458 |
| 20 | long history (11 sectors) | 150,700 | 0.597 [0.483, 0.669] | 0.500 | 0.491 [0.453, 0.513] | 0.6745 [0.6441, 0.7224] | 0.6743 | 0.2407 | 0.2406 |
| 20 | ETFs only | 5,780 | 0.597 [0.483, 0.669] | 0.500 | 0.460 [0.402, 0.549] | 0.6781 [0.6436, 0.7350] | 0.6750 | 0.2424 | 0.2410 |
| 20 | both | 156,480 | 0.597 [0.483, 0.669] | 0.500 | 0.490 [0.470, 0.507] | 0.6745 [0.6441, 0.7222] | 0.6743 | 0.2407 | 0.2406 |

The long-history training set does not improve on ETFs alone. The 20-session accuracy of 0.597 is the
positive base rate: balanced accuracy is 0.500 and the AUC is below 0.5.

## Method

- **Calendar.** Every session is the French market file's date list through 2022-12-30 (25,399 sessions
  from 1926; the study sample starts 1963-07-01 and earlier data is used only for warm-up). Every other
  series is aligned to this calendar. A missing value is NaN, and any window or label containing one is
  NaN. Missing is never filled with zero.
- **Missing codes.** French `-99.99` and `-999` are dropped by exact match. Any value at or below -100 is
  dropped. FRED `.` is dropped. ETF closes are read from `backend/data/history`.
- **Percent.** French percent returns are converted once: `log(1 + r/100)`. The market is `Mkt-RF + RF`.
  NASDAQ and ETF returns are log differences of levels.
- **Industries.** Only the value-weighted daily section is read. The parser stops at the equal-weighted header.
- **Labels.** `forward_return(ret, h, delay)` is the log return from close(t+delay) to close(t+delay+h).
  Delay 0 is the next close-to-close return for h = 1. Delay 1 starts one session later.
- **Predictors** follow the exact formulas in `hypotheses.tsv`, with these readings:
  - Momentum is trailing, and 12-1 is the sum over sessions t-251 to t-21 (231 sessions), so the last month is
    excluded.
  - The turn-of-month and weekday flags are calendar facts: today is the last session of the month, or
    today is Monday/Friday.
  - Pre-holiday is 1 when the next session is not the next weekday. The French calendar includes unscheduled
    closures, for example 2001-09-11 to 09-14.
  - Yields are the previous session's observation. Trailing volatility is the population standard deviation of
    the last 20 log returns.
  - "Prior session" means the most recent completed session, session t, as for the reversal predictor.
  - For an industry, the cross-industry lead-lag averages the other 48 industries. For a sector or an ETF it averages
    the industries outside its mapped members. For the market and NASDAQ it averages all 49.
  - Industry momentum is the own 21-session return for an industry, and the average of the mapped members for
    a sector or ETF. For the market, NASDAQ and unmapped ETFs it is the average over all 49.
  - Dispersion and breadth need at least 40 of the 49 industries that session. Two industries have many
    missing codes, so 49 is not always available.
- **Standardisation.** Continuous predictors are scaled by the **expanding** mean and standard deviation of
  prior values only, with a 252-value warm-up. The protocol forbids full-sample scaling, so none was used.
  Effects are in bp per trailing SD.
- **Inference.** Standard errors are clustered by session and Newey-West (Bartlett) over the session index,
  with lag = horizon and a G/(G-1) correction. Q-values use BH over the 360 full-sample rows only.
- **Expected sign.** The predictor's prespecified sign from `hypotheses.tsv` is checked directly.

## Bugs found in the earlier `study.cpp` (fixed, not run)

These are from reading the old code, not from comparing outputs. The old results are superseded.

1. The industry parser did not stop at the equal-weighted header. Equal-weighted returns were compounded onto the
   same level series and overwrote the value-weighted values on every shared date.
2. Missing industry codes were filtered with `z > -90`, not the exact codes. The missing day was dropped from each
   industry's level series, and sector levels were averaged over whichever members were present, so a change in
   membership appeared as a return.
3. Yields and the Baa spread were same-session, not lagged one day. The Baa series was loaded but no
   predictor uses it.
4. Breadth used a 20-session window ending one session earlier than the reversal's, and its denominator
   counted the wrong set. The cross-industry average also used the lagged session.
5. The BH sort used NaN t-statistics as keys, which is undefined behaviour, and NaN values propagated into q.
6. Continuous predictors were standardised with full-sample statistics, against the protocol.
7. Inputs were not truncated at 2022-12-30; later rows were dropped only at output.
8. Pre-holiday was always missing. The industry pool used 11 sector averages, not the 49 portfolios.
9. The pooled estimate rebuilt series per call with maps and was slow. The new version runs in about 9 s.

## Limits

- **Industry portfolios are not tradable ETFs.** They are value-weighted Fama-French industries with no
  implementation costs. A result here is not a strategy result.
- **Nonsynchronous trading.** Early-decade daily returns are affected by stale prices and bid-ask bounce, which
  can create spurious short-horizon reversal. Look at 1963-1989 with that in mind.
- **Close-to-close only.** There are no opens in the French or FRED histories, so the protocol's
  `close[t+h] > open[t+1]` labels are not built. ETF closes are close-to-close in the transfer.
- **Price vs total return.** The French series are total returns. The NASDAQ indexes are price indexes. ETF
  closes are as stored in `backend/data/history`, whose adjustment policy was not checked.
- **Revisions.** French histories are revised reconstructions with no point-in-time vintage. FRED series are
  not vintage-checked. The `manifest.json` in the data folder records source hashes.
- **Calendar.** Pre-holiday uses the French calendar, so unscheduled closures are flagged as holidays and were
  not known in advance.
- **Folds.** The model uses yearly expanding folds, not the monthly harness in `PROTOCOL.md`, and it reports
  2019-2022 alongside 1990-2022. Labels are close-to-close, so the 5- and 20-session rows do not use the
  protocol's open-based targets.
- **Pooled estimates.** Industry portfolios share market exposure, and the NASDAQ pair is nearly identical. Date
  clustering handles this within session, but the 49-industry rows are not 49 independent tests.
- **Multiple comparisons.** BH is applied over the 360 full-sample tests only. The horizons and delays outside
  `hypotheses.tsv` are exploratory.
- **Not done.** No ETF-level strategy returns, no transaction costs, no excess-return or variance targets, and no
  Holm family across protocol families. The 2023 onward data is not used.

## Tests

`test.cpp` checks, with hand-computed values: French parsing and missing codes, 12-1 momentum (including a
shock in the last month), the turn-of-month and pre-holiday flags, forward returns with missing values, expanding
standardisation, Newey-West at lags 0, 1 and 2, BH with a NaN, the purge boundary, a prefix test on the real
feature builder, a model-input parser, and a size control with 200 noise predictors. The control rejects 12 of
200 at the 5% level (the test accepts 2 to 20). Last run: `checks=59 failures=0`, both Release and under
ASan/UBSan.
