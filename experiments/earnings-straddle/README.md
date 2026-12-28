# Earnings straddle study

Can a model tell when options underprice an earnings move? **Not after costs, on this data.** Rules: [PROTOCOL.md](PROTOCOL.md).
Development data only; reports from July 2026 are still sealed for outcomes.

## Results

**1. The size of a move is predictable.** 46,034 unseen reports, 2023Q1 to 2026Q2, trained on earlier reports back to 2020
([all rows](results_stage1.csv)).

| Model | Rank correlation | Error cut vs a constant |
|---|---:|---:|
| Blend of four | 0.337 | 15.7% |
| CatBoost / XGBoost | 0.334 | 15.5% |
| LightGBM | 0.333 | 15.0% |
| Random forest / extra trees | 0.324 / 0.323 | 14.9% / 13.9% |
| Neural net / elastic net / ridge | 0.318 / 0.313 / 0.304 | 14.5% / 13.4% / 13.1% |
| The stock's own past average | 0.246 | 1.8% |

Favouring recent reports made LightGBM slightly worse (half-life 2 years 0.329, 1 year 0.328, 6 months 0.325, none 0.333).

**2. One shared model beats a model per stock.** 245 reports of the 25 stocks ([rows](results_perstock.csv)). Each stock had about
18 past reports to learn from.

| | Rank correlation | Typical error (RMSE) |
|---|---:|---:|
| Shared | 0.313 | 2.50 |
| Shared, adjusted to each stock | 0.285 | 2.52 |
| Own average / own linear / own XGBoost | 0.143 / 0.172 / 0.156 | 2.68 / 2.80 / 3.04 |

**3. Options already include it.** 618 tradeable reports, 2025Q1 to 2026Q2 ([rows](results_stage2.csv)). Buying every one: -8.6% after costs,
-1.0% before, 24% winners. For the 25 (81 reports): -1.1% after, +3.6% before, 36% winners.

| Model | Rank correlation (95% interval) | Buys | Net return on buys |
|---|---|---:|---:|
| SVM | 0.153 (0.049 to 0.227) | 1 | +39.0% |
| Neural net | 0.106 (0.016 to 0.183) | 107 | -6.8% |
| Extra trees | 0.072 | 9 | -7.6% |
| Random forest | 0.069 | 53 | -8.8% |
| Blend | 0.069 | 24 | -3.5% |
| Ridge / elastic net | 0.059 / 0.050 | 51 / 52 | -10.0% / -12.3% |
| TabPFN v2 | 0.053 | 0 | - |
| CatBoost / nearest neighbours | 0.038 / 0.033 | 37 / 69 | -8.2% / -6.1% |
| XGBoost / LightGBM | 0.007 / -0.006 | 65 / 72 | -4.5% / -6.9% |

Two models rank straddles slightly better than chance, partly by picking longer expiries, which lose less time value (0.117 and 0.104 after
removing that). Even with free trading, the best fifth by the SVM made +1.1% (-3.5% to +6.2%). **None passed.**

**4. News.** Every numbers model was also tested with FinBERT, DeBERTa, a financial RoBERTa and a local LLM (Qwen3 4B). The scores come from Finnhub
news, whose terms forbid sharing derived results, so the findings are not published here.

**5. Selling loses too.** Selling every straddle: -6.9% of the price on average, and the worst trade lost 2.4 times the price. With a free
cap at 1 times the price it is still -5.7%. The spread is what both sides lose.

**6. One lead, exploratory.** Buying 1 to 5 sessions earlier and selling *before* the report gained 1.3% to 2.8% before costs, all intervals
above zero ([rows](results_early_entry.csv)). That agrees with published work. It lost 8% to 9% after closing spreads, and 22% to 44% of
exit prices are missing, so the size is unreliable. It is worth pursuing only with quotes from during the day.

**7. SVM follow-up, exploratory** ([rules](PROTOCOL.md), `svm.py`, `svm_news.py`). The SVM hardly ever bought because it predicts the typical
result, not the average. After a correction learned from training data only ([rows](results_svm_rules.csv)):

| Rule | Trades | Winners | Before costs | After costs (95% interval) |
|---|---:|---:|---:|---|
| Buy everything | 618 | 24% | -1.0% | -8.6% (-11.0% to -6.0%) |
| Level-corrected SVM | 83 | 29% | +2.5% | -3.2% (-9.2% to +3.7%) |
| SVM's top 10% (primary) | 78 | 28% | +0.3% | -6.8% (-11.0% to -2.2%) |
| SVM's top 5% / 2.5% | 46 / 20 | 28% / 30% | +2.2% / +4.7% | -4.9% / -1.7% (both include zero) |

It loses less than buying everything but did not make money. Winners averaged +28% and losers -16%, so it needs about 36% winners.
The score holds for nearby settings and without any single feature group; market mood matters most ([rows](results_svm_features.csv)).
The live SVM does not use news.

**8. Feature round, exploratory** ([rules](PROTOCOL.md)). 108 new inputs from published work and technical analysis, 20 input sets made by choosing or
compressing them (plus a rescaled version for scale-sensitive models), 11 models, and training outcomes recovered for 2020 to 2024.

*Move size:* the full new set beat the old inputs for all eight models on the same 46,034 reports ([rows](results_features_stage1.csv)): XGBoost
0.334 to 0.351, LightGBM 0.333 to 0.350. PCA (20 components) was worse than the full set for all eight. For the 25 stocks alone there was no clear gain.

*Separate model per stock:* still worse than the shared model, 0.139 to 0.234 against 0.296 to 0.313 ([rows](results_features_perstock.csv)).

*Straddle value* (618 reports, 365 combinations, [rows](results_features_stage2.csv)):

| | Rank correlation | Buys | After costs (95% interval) |
|---|---:|---:|---|
| Live SVM, old inputs | 0.153 | 83 | -3.2% (-9.0% to +4.5%) |
| Nested: model and inputs chosen from earlier quarters only | 0.152 | 61 | -0.8% (-7.2% to +6.8%) |
| Nested, average of the ten best | 0.143 | 37 | -4.3% (-11.5% to +6.5%) |
| Best of the whole grid in hindsight: SVM on 20 components | 0.183 | 75 | -8.2% |

- With all new inputs, 8 of 11 models ranked straddles better than with the old ones. They started near zero; none caught the SVM.
- The SVM scores 0.13 to 0.18 on most input sets. The best of this grid by luck alone would reach 0.147 one time in twenty.
- PCA's 0.183 fell to 0.096 once yes/no inputs stopped being over-weighted, so it was a scaling accident.
- No nested result beat the live SVM (difference 0.000, -0.082 to +0.080). **By the rule set beforehand the live model did not change.**
- Inputs the selectors kept most often ([rows](results_features_picks.csv)): days to expiry; recent volatility against option volatility; the
  move priced for the report itself against normal movement; option volatility against its own past year; past moves against priced moves; the
  step 1 forecast; the slope between expiries. Moving averages, MACD and RSI were rarely kept, and scored 0.034 in the SVM on their own.
- The 25 C++ bots with each model on all new inputs: between -$1,242 and +$6,077 on 0 to 13 trades. The top result was one trade; without it, -$2,970.
  Nested choice: 9 trades, -$1,871. Live SVM: 10 trades, -$170.

**9. Audit of the tests** (`audit.py`, `audit2.py`, `audit3.py`). Mistakes found, and what they change:

- **Commission was left out.** "After costs" in sections 3 to 8 means after the bid-ask spread only. Commission ($0.65 a contract, each way) takes about 0.4 points
  more: buy everything -9.0%, live SVM -3.6% (-9.6% to +3.2%), nested -1.3% (-7.7% to +6.4%). The C++ bots always charged it.
- **The first neural net result was a lucky start.** It used one random seed: 0.106. Over 12 seeds the average is 0.058 (0.008 to 0.106).
- **Part of the SVM's score is time decay, not skill at earnings.** It favours longer expiries. With days to expiry removed the score is 0.098
  (0.005 to 0.173) instead of 0.153. Its buys beat random picks with the same expiry mix (p = 0.06), and beat buying everything by 5.3 points
  (-0.8 to +12.1): suggestive, not shown.
- **Before and after were not like for like.** The live and nested rows in section 8 correct the level differently. The nested gain is
  2.4 points (-4.2 to +8.8), so it is no evidence of improvement. No single model's step 2 gain from new inputs is clear of zero either.
- **The step 1 gain does not show for the 25 stocks.** All stocks +0.017 (0.014 to 0.021); the 25 alone 0.000 (-0.061 to +0.056).
- **Weak exit prices.** 180 of 618 exits are estimated. 72 agree with a better method; for 108 there is no pair quote to check against.
- Small: 15 of 3,305 saved rows carried stale analyst estimates (without them the SVM scores 0.153 and its buys lose 4.2% instead of 3.6%); ties between expiries were broken at random (fixed in
  `features2.sql`, grid not rerun); 5 of 623 tradeable reports have no outcome; nearest neighbours ignores the training weights.

Checked and sound: no sealed outcome was read; dates are in order; no report is counted twice; rebuilding every input for one day with all
later data deleted changed nothing except the stale rows and random ties above; the luck check holds when whole days are shuffled (0.148).
Not removable: these 618 reports have now been studied many times, and the 25 stocks were chosen with later data.

## Limits

- Prices are closing quotes from a free source. Real daytime spreads may be tighter; that would change the cost, not the ranking.
- 29% of tradeable exits are estimated because the strike was dropped.
- Intervals resample report dates, but results across a season are still related.
- The 25 were picked using move sizes through November 2026.

## Bots

[`backend/services/straddle_bot`](../../backend/services/straddle_bot) holds the C++ bots. In a day-by-day rehearsal over 2025-01 to 2026-06
with walk-forward predictions, the 25 accounts saw 103 forecasts. The level-corrected SVM, now the live model at the user's request, made 10
trades: 4 wins, -$170 in total, and -$998 without the best one. The earlier neural net made 7 trades: 2 wins, -$2,081, one exit estimated.
The SVM was picked and corrected after seeing this period, so only new reports can test it.

## Reproduce

From `backend/data/options` (git-ignored data), with `P=venv/bin/python` and `S=../../../experiments/earnings-straddle`:

1. `duckdb analysis/o.duckdb < $S/tables.sql`
2. `cat $S/features.sql $S/outcomes.sql | duckdb analysis/s.duckdb`, then `duckdb analysis/s.duckdb < $S/model_inputs.sql`
3. `$P $S/stage1.py`; write `xgboost` to `analysis/stage1_choice.txt` and `tabpfn` to `analysis/skip.txt`
4. `$P $S/perstock.py`, `$P $S/stage2.py`, `$P $S/tabpfn_run.py cpu`, then `stage2.py` again to include TabPFN
5. `$P $S/news_prep.py`, `score_small.py`, `score_llm.py` (needs Ollama with `qwen3:4b`), `stage3.py`, `followups.py`
6. `$P $S/svm.py`, `$P $S/svm_news.py`, `$P $S/train_live.py ../../deploy/straddle_models`, then `$S/replay.sh svm`

7. Feature round: `duckdb analysis/f2.duckdb < $S/features2.sql`, `duckdb < $S/exit_quotes.sql`, then in `$S`: `stage1b.py`; write `xgboost|all` to
   `analysis/stage1b_choice.txt`; `stage2b.py`, `stage2c.py`, `tabpfn2.py mps`, `stage2b_eval.py`, `perstock2.py`, `replay.sh 'nested#'`

Built with PriorLabs-TabPFN. Option, price and earnings data: DoltHub `post-no-preference`, CC BY-SA 4.0. News: Finnhub, private.
