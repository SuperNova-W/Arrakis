# Earnings straddle study: rules

Written 2026-12-27 before any model was fitted. Python is allowed here (user, 2026-12-27); live bots stay in C++.
Already seen: the buy-everything results in `docs/earnings-straddle-plan.md`.

**Timing.** L = last session before the entry day, D = entry day (last close before the report), X = next session.
All market inputs stop at the close of L, because the options file for D arrives only after D. News stops at 19:00 UTC on D.
At D the bot acts like a limit order: it sees the ask, not the later price.
**Contract.** At L: same-strike call and put nearest 0.50 delta for the expiry with the smallest relative spread, expiring
after X and within 45 days. At D: the at-the-money pair for that expiry. Trading set: spread at most 10% of mid on L and D.
Training may also use pairs up to 25%.
**Fill.** Buy at ask on D, sell at bid on X. If the exit strike is missing, value it with Black-Scholes from the nearest quoted
strike and charge the entry spread again. Flag and count these.
**Target.** Exit mid divided by entry mid (1 = fairly priced). Outcomes for reports from 2026-07-01 are never read.
**Stage 1.** A move model trained on every stock report since 2020 with prices only. Its out-of-sample forecast is an input to stage 2.
**Validation.** Each calendar quarter from 2025Q1 to 2026Q2 is predicted using only reports finished before it began.
News exists only from January 2026, so news models are compared on April-June 2026, monthly expanding, on identical rows.
**Buy rule.** Buy if predicted exit value, less half the entry spread, is above the ask by at least 2%.
**Measures.** Primary: rank correlation of predicted and actual target, averaged over quarters. Also squared-error gain over a
constant, AUC for "made money before costs", and net return of the buy rule. Intervals resample report dates.
**Pass.** The buy rule's net return has a 95% interval above zero, and rank correlation does too. For a sentiment model: better than
numbers alone on the same rows, interval above zero.
**Many comparisons.** All combinations are reported. The best one is a selected result, not proof; p-values get Holm correction.
The model used live is chosen by rank correlation, not by profit. The July-December check needs the user's approval.

## Amendments, 2026-12-28

- After results: the live model is the neural net, second by rank correlation (0.106). The first, the SVM (0.153), bought once in 618
  chances, so it would leave no live record. This choice was made after seeing results. Neither model passed.
- `followups.py` was designed after the main grid was seen and is exploratory.

## SVM follow-up, 2026-12-28 (written before running `svm.py`)

The user asked for a closer look at the SVM, few high-quality trades, and another sentiment test. The SVM was singled out because it scored
best on these same reports, so everything here is exploratory and cannot validate it. Only new reports can.

- **Why it did not buy.** SVR's loss tracks the median. Straddle payoffs are skewed, so the median (0.91) sits below the mean (0.99).
  Correction: add the mean cross-fitted training error (5 date blocks) to each forecast. No test data is used.
- **Selective rules.** Buy when the forecast is above the top 20%, 10%, 5% or 2.5% of cross-fitted training forecasts for tradeable pairs.
  Primary: 10%. All four are reported, with the largest win removed as well.
- **Settings.** C, gamma and kernel are varied to see whether the score is stable. The live setting stays C=0.1, epsilon=0.1 regardless.
- **Features.** Drop one group at a time, and use each group alone.
- **News.** (a) News added directly to the SVM, monthly expanding, April-June 2026, against the same SVM without news on the same rows.
  (b) Every January-June report: correlation of each news input with the SVM's out-of-sample error, Holm corrected.
  (c) Do the SVM's top picks improve when news is added? Story counts alone and shuffled news are the controls.
- **After results.** At the user's request the live model is now the level-corrected SVM with the unchanged buy rule. It is unproven.
  The last check in `svm_news.py` was added after seeing (a).

## Feature round, 2026-12-28 (written before any feature below was fitted)

The user asked for researched features, PCA, many combinations, and a rerun of every model.

- **Candidates** (`features2.sql`, `feature_sets.py`): the 38 old inputs plus about 100 new ones. Sources: Gao, Xing & Zhang 2018 (kurtosis, jumps,
  volatile surprises, size, coverage); Goyal & Saretto 2009 (realized minus implied volatility); Vasquez 2017 (term-structure slope);
  Heston et al. 2023 (past straddle results); Cao et al. 2023 (volatility of implied volatility); Dubinsky et al. 2019 (earnings move
  implied by two expiries); standard technical indicators (moving averages, MACD, RSI, Bollinger, 52-week range), requested by the user.
- **More history.** Before late 2024 options were recorded only on Mondays, Wednesdays and Fridays, so the first study had almost no training
  outcomes from 2020 to 2024. Added training rows use the last snapshot up to 5 days before entry, and value missing exits with Black-Scholes at
  the closing stock price and the next snapshot's volatility. They are for training only. The accuracy of that estimate is reported where the
  real exit is known. Test rows are exactly the earlier 618 tradeable (81 for the 25).
- **Feature sets.** old; all; literature list; technical list; PCA of all inputs keeping 5, 10, 20 and 40 components; and four selectors, each
  keeping 10, 20 and 40 inputs: single-input rank correlation, the same without near-duplicates (rank correlation above 0.7), CatBoost importance,
  and stability (share of date resamples in which elastic net keeps the input).
- **No peeking.** PCA, selection and scaling are refitted inside every walk-forward quarter from earlier reports only.
- **Honest summary.** The best of a large grid is flattered by luck. So a *nested* result is reported: in each quarter use the model and
  feature set with the best rank correlation in the three quarters before it (validated inside training data). That is the primary number.
- **Decision.** Change the live model only if the nested pipeline beats the present SVM on the same rows, with a 95% interval for the
  difference in rank correlation above zero, or if its buy rule has a net interval above zero. Otherwise the live model stays.
- These quarters have been examined several times. A win here is a candidate for the new-report test, not proof.
- **Added before any step 2 result.** Exits are now valued from at-the-money pair prices, not vendor volatilities (0.96 against 0.69 correlation
  with known exits); test outcomes are unchanged. Secondary nested result: the average of the ten best earlier configurations. Luck check: shuffle
  outcomes within each quarter 500 times and record the best score of the whole grid. Level correction: add the mean error on
  tradeable reports of the three quarters before.
- **Scaling repair, added after the first grid.** The quantile scaling sends yes/no inputs to -5.2 and +5.2, so they swamp PCA, distances and
  penalties. `stage2c.py` caps scaled values at 3 and gives every input the same spread, then refits the selectors, PCA and the five models that
  depend on scale. Its rows enter the same grid, luck check and nested choice, marked `fair`.
- **Deviations.** TabPFN trained on the newest 2,500 reports only (memory). Its first runs crashed, and the first `stage2c.py` run did not apply
  the repair; both were rerun. Outcome: the live model stays.

## Corrected rerun, 2026-12-28 (written before any corrected number was computed)

The user asked for the mistakes in section 9 of the README to be fixed and everything rerun. The aim is correct numbers, not better ones. The
618 test reports have been studied many times, so no result here is proof.

- **Commission.** Every net figure pays $0.65 a contract each way: four contract sides, $2.60 a straddle, as a share of the price paid. This covers
  buying, selling and early entry. The buy rule keeps its 2% margin, because the C++ bots use that rule and already pay the commission.
- **Neural net.** The forecast is the average of 12 networks (seeds 0 to 11) in step 2 and of 5 (seeds 0 to 4) in step 1, everywhere a neural net is
  used, including `stage2c.py`, which had its own copy. The scores of the single networks are reported as well.
- **Nearest neighbours** now uses the training weights when it averages the 60 neighbours. Before, they were ignored.
- **Inputs.** Every table is rebuilt from the same downloaded files. Old tables, saved forecasts and caches are moved away first, so a step that
  needs one stops instead of reusing it. Ties are broken in a fixed order.
- **Level.** Every model and every nested choice is corrected the way the live bot is: the mean cross-fitted error (5 date blocks) on tradeable
  training reports. Inputs are chosen again inside each block. The earlier "last three quarters" correction is dropped. It never affected
  which model the nested rule picks, because that uses rank correlation only.
- **Days to expiry.** Beside each rank correlation stands the same score with days to expiry removed: within each quarter, ranks of forecast and
  outcome after a fit on the rank of days to expiry and its square, then averaged over quarters.
- **Estimated exits.** Results are given for all 618 reports and again without the exits that have no pair quote to check them (108 in the audit).
  Training is the same for both. If the two disagree, that is stated.
- **Not changed.** Step 1 choices (`xgboost`, then `xgboost|all`), model settings, input sets, selectors, buy rule, spread limits, quarters and the
  nested rule. No model or input set is added.
- **Decision.** The rule of the feature round stands, now after commission: the live model changes only if the nested pipeline beats the SVM with a 95%
  interval for the difference in rank correlation above zero, or its buy rule has a net interval above zero, on all 618 reports. Otherwise the
  SVM stays and is refitted with the same settings on the corrected inputs. The C++ forecasts must then match Python within 0.001 on every
  past report.
- Outcomes from 2026-07-01 on stay sealed.
- **Outcome.** Nested minus SVM: -0.052 (-0.136 to +0.040); its buys lost 8.3% (-18.5% to +4.0%). Neither condition was met, so the SVM stays, refitted as
  `straddle-svm-2026-12-28-r2`. C++ and Python agree within 0.0006 on 6,116 reports. `check_fixes.py` passes on the saved results.
