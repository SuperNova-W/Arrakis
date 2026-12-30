# Earnings straddle study

Can a model tell when options underprice an earnings move? **Not after costs, on this data.** Rules: [PROTOCOL.md](PROTOCOL.md).
Every number below is from the corrected rerun of 2026-12-28 (section 9). Development data only; reports from July 2026 are still sealed for outcomes.

## Results

"After costs" means after the bid-ask gap and commission ($0.65 a contract, each way).

**1. The size of a move is predictable.** 46,034 unseen reports, 2023Q1 to 2026Q2, trained on earlier reports back to 2020
([all rows](results_stage1.csv)).

| Model | Rank correlation | Error cut vs a constant |
|---|---:|---:|
| Blend of four | 0.337 | 15.7% |
| CatBoost / XGBoost | 0.334 / 0.333 | 15.5% / 15.4% |
| LightGBM | 0.332 | 15.0% |
| Random forest / extra trees | 0.324 / 0.323 | 14.9% / 14.0% |
| Neural net (5 networks) / elastic net / ridge | 0.322 / 0.312 / 0.305 | 14.7% / 13.3% / 13.1% |
| The stock's own past average | 0.246 | 1.8% |

Favouring recent reports made LightGBM slightly worse (half-life 2 years 0.331, 1 year 0.327, 6 months 0.325, none 0.332).

**2. One shared model beats a model per stock.** 245 reports of the 25 stocks ([rows](results_perstock.csv)). Each stock had about
18 past reports to learn from.

| | Rank correlation | Typical error (RMSE) |
|---|---:|---:|
| Shared | 0.318 | 2.48 |
| Shared, adjusted to each stock | 0.296 | 2.51 |
| Own average / own linear / own XGBoost | 0.143 / 0.172 / 0.156 | 2.68 / 2.80 / 3.04 |

**3. Options already include it.** 618 tradeable reports, 2025Q1 to 2026Q2 ([rows](results_stage2.csv)). Buying every one: -9.0% after costs,
-1.0% before, 23% winners. For the 25 (81 reports): -1.2% after, +3.6% before, 36% winners.

| Model | Rank correlation (95% interval) | Same, days to expiry removed | Buys | Net return on buys |
|---|---|---:|---:|---:|
| SVM (live) | 0.155 (0.054 to 0.234) | 0.101 | 84 | -4.0% |
| Neural net (12 networks) | 0.085 (-0.023 to 0.175) | 0.023 | 90 | -7.1% |
| Blend | 0.074 | 0.019 | 51 | -11.2% |
| Extra trees / random forest | 0.069 / 0.035 | 0.017 / -0.006 | 26 / 90 | -14.3% / -11.4% |
| Ridge / elastic net | 0.059 / 0.053 | -0.006 / -0.018 | 80 / 87 | -11.4% / -10.1% |
| TabPFN v2 | 0.056 | -0.015 | 35 | -12.6% |
| CatBoost / nearest neighbours | 0.052 / 0.047 | 0.011 / 0.035 | 56 / 54 | -10.4% / -4.7% |
| XGBoost / LightGBM | 0.026 / 0.007 | -0.014 / -0.029 | 88 / 73 | -5.9% / -11.1% |

Every model's forecast level is corrected the same way, from training data only. The SVM is the only one that ranks straddles better than chance. Part of that is
picking longer expiries, which lose less time value. Even with free trading, its best fifth made +1.4% (-3.4% to +6.3%). **None passed.**

**4. News.** Every numbers model was also tested with FinBERT, DeBERTa, a financial RoBERTa and a local LLM (Qwen3 4B). The scores come from Finnhub
news, whose terms forbid sharing derived results, so the findings are not published here.

**5. Selling loses too.** Selling every straddle: -7.3% of the price on average, and the worst trade lost 2.4 times the price. With a free
cap at 1 times the price it is still -6.1%. Costs are what both sides lose.

**6. One lead, exploratory.** Buying 1 to 5 sessions earlier and selling *before* the report gained 1.3% to 2.8% before costs, all intervals
above zero ([rows](results_early_entry.csv)). That agrees with published work. It lost 8.5% to 9.6% after costs, and 22% to 44% of
exit prices are missing, so the size is unreliable. It is worth pursuing only with quotes from during the day.

**7. SVM follow-up, exploratory** ([rules](PROTOCOL.md), `svm.py`, `svm_news.py`). The SVM hardly ever bought because it predicts the typical
result, not the average. After a correction learned from training data only ([rows](results_svm_rules.csv)):

| Rule | Trades | Winners | Before costs | After costs (95% interval) |
|---|---:|---:|---:|---|
| Buy everything | 618 | 23% | -1.0% | -9.0% (-11.3% to -6.3%) |
| Level-corrected SVM | 84 | 29% | +2.1% | -4.0% (-10.2% to +3.1%) |
| SVM's top 10% (primary) | 80 | 28% | +1.5% | -6.2% (-10.2% to -1.7%) |
| SVM's top 5% / 2.5% | 43 / 20 | 28% / 25% | +2.7% / +3.8% | -5.0% / -2.7% (both include zero) |

It loses less than buying everything but did not make money. Winners averaged +28% and losers -17%, so it needs about 38% winners and gets 29%.
The score holds for nearby settings and without any single feature group; market mood matters most ([rows](results_svm_features.csv)).
The live SVM does not use news.

**8. Feature round, exploratory** ([rules](PROTOCOL.md)). 108 new inputs from published work and technical analysis, 20 input sets made by choosing or
compressing them (plus a rescaled version for scale-sensitive models), 11 models, and training outcomes recovered for 2020 to 2024.

*Move size:* the full new set beat the old inputs for all eight models on the same 46,034 reports ([rows](results_features_stage1.csv)): XGBoost
0.333 to 0.351, LightGBM 0.332 to 0.350. For the 25 stocks alone there was no clear gain (XGBoost -0.021, -0.072 to +0.037).

*Separate model per stock:* still worse than the shared model, 0.14 to 0.24 against 0.27 to 0.32 ([rows](results_features_perstock.csv)).

*Straddle value* (618 reports, 365 combinations, [rows](results_features_stage2.csv)):

| | Rank correlation | Days to expiry removed | Buys | After costs (95% interval) |
|---|---:|---:|---:|---|
| Live SVM, old inputs | 0.155 | 0.101 | 84 | -4.0% (-10.2% to +3.1%) |
| Nested: model and inputs chosen from earlier quarters only | 0.103 | 0.045 | 15 | -8.3% (-18.5% to +4.0%) |
| Nested, average of the ten best | 0.145 | 0.093 | 4 | -4.9% (too few) |
| Best of the whole grid in hindsight: SVM on 20 components | 0.182 | 0.143 | 12 | -10.4% |

- With all new inputs, 7 of 11 models ranked straddles better than with the old ones. They started near zero; none caught the SVM.
- The best of this grid by luck alone would reach 0.145 one time in twenty. PCA's 0.182 fell to 0.095 once yes/no inputs stopped being over-weighted.
- Nested minus live SVM: -0.052 (-0.136 to +0.040). **By the rule set beforehand the live model did not change.**
- Inputs the selectors kept most often ([rows](results_features_picks.csv)): days to expiry; recent volatility against option volatility; the step 1
  forecast; the move priced for the report itself against normal movement; option volatility against its own past year; past moves against priced moves.
  Moving averages, MACD and RSI were rarely kept, and scored 0.034 in the SVM on their own.
- The 25 C++ bots with each of the 11 models on all new inputs: between -$308 and +$1,969 on 0 to 5 trades; six models never bought. The top result rests on one trade
  (+$1,277 of +$1,969). Nested choice: 6 trades, 1 win, -$252. Live SVM: 9 trades, +$1.60. Far too few trades to mean anything.

**9. The corrected rerun** (rules in [PROTOCOL.md](PROTOCOL.md); `rerun.sh`, `check_fixes.py`). An audit found mistakes in the first version. All are fixed,
everything was fitted again, and `check_fixes.py` recomputes each fix another way to prove it is in the saved results.

| | First version | Corrected |
|---|---|---|
| Live SVM, score | 0.153 (0.049 to 0.227) | 0.155 (0.054 to 0.234) |
| Live SVM, buys after costs | 83, 29% win, -3.2% (commission left out) | 84, 29% win, -4.0% (-10.2% to +3.1%) |
| Buy everything after costs | -8.6% (commission left out) | -9.0% (-11.3% to -6.3%) |
| Neural net, score | 0.106 (one lucky start) | 0.085; single starts average 0.063, 0.002 to 0.116 |
| Nested choice, score | 0.152 | 0.103 (0.003 to 0.191) |
| Nested choice, buys after costs | 61, -0.8% (commission left out) | 15, 20% win, -8.3% (-18.5% to +4.0%) |
| 25 bots, live SVM | 10 trades, 4 wins, -$170 | 9 trades, 4 wins, +$1.60 |
| 25 bots, nested choice | 9 trades, -$1,871 | 6 trades, 1 win, -$252 |
| 25 bots, 11 models on all new inputs | -$1,242 to +$6,077 on 0 to 13 trades | -$308 to +$1,969 on 0 to 5 trades |

- **Fixed:** commission in every figure; averaged neural nets; weights in nearest neighbours; 15 rows with stale analyst estimates; random ties; one level
  correction for all models; scores with days to expiry removed; results without exits that cannot be checked.
- **The nested gain is gone.** Its first result needed the uneven level correction. It now does worse than the live SVM.
- **The bots' +$1.60 is not an improvement.** One borderline trade (-$171.60) was no longer bought. Without the best trade the total is -$826.80.
- **Exits that cannot be checked flattered the results.** 108 of 618 have no pair quote. They lost 5.2% on average against 9.8% for the rest. Without them the SVM
  scores 0.111 (0.009 to 0.196), and 0.067 (-0.033 to 0.150) with days to expiry removed too: no longer clearly above chance.
- The SVM's buys beat random picks with the same expiry mix (p = 0.07) and buying everything by 5.0 points (-1.2 to +11.8): suggestive, not shown.
- Tree models also depend on the random start: over 8 starts, XGBoost scores -0.009 to 0.040 and CatBoost -0.005 to 0.067. None comes near the SVM.
- **Found in the live bots:** the nightly script dropped an input the SVM needs, so the first real forecast would have stopped with an error. Fixed and tested.

Known and left as is: 5 of 623 tradeable reports have no outcome (all five would have lost, by estimate). The splits file has wrong dates for some stocks and some
tickers were reused by another company; this touches 29 of 6,116 step 2 rows and 2 of the 618 test reports. Fix it before the next retrain.

Checked and sound: no sealed outcome was read; dates are in order; no report is counted twice; the luck check holds when whole days are shuffled (0.146).
Not removable: these 618 reports have now been studied many times, and the 25 stocks were chosen with later data.

## Limits

- Prices are closing quotes from a free source. Real daytime spreads may be tighter; that would change the cost, not the ranking.
- 29% of tradeable exits are estimated because the strike was dropped.
- Intervals resample report dates, but results across a season are still related.
- The 25 were picked using move sizes through November 2026.

## Bots

[`backend/services/straddle_bot`](../../backend/services/straddle_bot) holds the C++ bots. In a day-by-day rehearsal over 2025-01 to 2026-06
with walk-forward predictions, the 25 accounts saw 103 forecasts. The level-corrected SVM, the live model at the user's request, made 9
trades: 4 wins, +$1.60 in total, and -$826.80 without the best one.
The SVM was picked and corrected after seeing this period, so only new reports can test it. C++ and Python forecasts agree within 0.0006 on 6,116 past reports.

## Reproduce

From `backend/data/options` (git-ignored data), with `S=../../../experiments/earnings-straddle`:

1. `duckdb analysis/o.duckdb < $S/tables.sql`
2. `cat $S/features.sql $S/outcomes.sql | duckdb analysis/s.duckdb`, then `duckdb analysis/s.duckdb < $S/model_inputs.sql`
3. `duckdb analysis/f2.duckdb < $S/features2.sql` (needs about 9 GB of disk), then `duckdb < $S/exit_quotes.sql`
4. `$S/rerun.sh first`, `$S/rerun.sh second`, `$S/rerun.sh bots`: both rounds and all bot rehearsals, about 4 hours
5. In `$S` with `P=../../backend/data/options/venv/bin/python`: `$P followups.py`, `$P audit.py`, `$P audit2.py`, `$P audit3.py`
6. News: `$P news_prep.py`, `score_small.py`, `score_llm.py` (needs Ollama with `qwen3:4b`), `stage3.py`, `svm_news.py`
7. Live model: `$P train_live.py ../../backend/deploy/straddle_models`, `./parity.sh`, `$P check_fixes.py`

Built with PriorLabs-TabPFN. Option, price and earnings data: DoltHub `post-no-preference`, CC BY-SA 4.0. News: Finnhub, private.
