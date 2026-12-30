# Research

What the models are, how they are evaluated, and what has been tried. **Conclusion so far: no model has
shown a reproducible edge, before or after costs.** Per-candidate detail is in
[experiments/LEADERBOARD.md](../experiments/LEADERBOARD.md); holdout use is in
[experiments/HOLDOUT_LEDGER.md](../experiments/HOLDOUT_LEDGER.md).

## Deployed models

| | Sector news models | Market-only models |
|---|---|---|
| ETFs | 11 sectors | 18; published for the 7 context ETFs |
| Input | 36 features: market, news counts and sentiment, pooled FinBERT embedding | Market features |
| Target | Next close above today's close | Same |
| Train / validate / test | 2019–2020 / 2021–2022 / 2023 | through 2020 / through 2022 / 2023 |
| 2023 test AUC | 0.465–0.542, mean 0.496 | 0.427–0.552 |
| Location | `backend/deploy/news_models/` | `backend/deploy/market_models/` |

FinBERT is one shared frozen ONNX model, 64 tokens per article. Each sector has its own XGBoost model. Training
used at most 1,000 sampled articles per sector. All are `promotion_eligible: false`.

ETF universe: XLB XLC XLE XLF XLI XLK XLP XLRE XLU XLV XLY; context SPY QQQ IWM TLT HYG GLD USO.

## Data

| Source | Used for | Limits |
|---|---|---|
| Daily ETF history | Market features and labels | From 2019 in the deployed path |
| FNSPID | Historical news | Publication timestamps unverified; license non-commercial and conflicting |
| SEC N-PORT | Point-in-time sector holdings | 2019-09-30 to 2023-09-30, so live sector news is mostly ETF-level |
| Finnhub | Live daily bars and company news | Personal use; no sharing of data or derived results |
| FRED, VIX | Research only | FRED series are not vintage-safe |
| Yahoo, Luckycat | Closed experiments | Date-only or shifted timestamps; Yahoo restricts automated collection |
| FinBERT weights | Text scoring | CC-BY-NC-SA-4.0; not committed |

Known live/training mismatch: `time_decayed_sentiment` has a different range live than in training. Fix it before the next retrain.

## Method

- Chronological expanding windows, monthly test folds, six-month validation, a purge between windows.
- Early stopping, calibration and thresholds use only the training and validation windows.
- Costs: 1 bp fee, 2 bp half-spread, 2 bp slippage per unit of turnover.
- Baselines: fold-local base rate; buy-and-hold, equal weight, 20-day momentum, 20/50-day moving average.
- Register a candidate before any holdout look. The 2023 holdout is spent for H001–H006. The
  2024–2026 period has also been inspected, so it cannot be used for tuning.

## Main results

| Test | Result |
|---|---|
| 11-sector walk-forward and portfolio, open-to-close, 36 months 2021–2023, 8,272 rows | AUC 0.491; net return −47.8%; Sharpe −1.55; max drawdown −51.7%. Every sector lost to buy-and-hold on Sharpe. |
| XLK next-close, 36 folds | AUC 0.484; accuracy 0.505; net return −22.3%; Sharpe −0.50 |
| Pooled sector model (H002) | AUC 0.485 vs base rate 0.495 |
| 81-feature classifier (H001) | Development AUC 0.518, 2023 AUC 0.511, costed Sharpe −0.89 vs equal weight 1.36. The development gain came from a leak (below). |
| Full vs capped news coverage (H006) | Mean AUC 0.503 vs 0.496; all paired intervals include zero |
| 5-session return ranker (H007) | Net Sharpe 0.275 vs equal weight 0.420 |
| Volatility-scaled ranker (H009) | Net Sharpe 0.174 vs equal weight 0.420 |
| Sector tilt (H011) | Net Sharpe 0.363 vs equal weight 0.420 |
| News-activity interaction (H012) | AUC fell from 0.523 to 0.505 |

H003 (excess-return target) and H010 (calibration correction) were inconclusive. H008 closed before training.

**Leak found and fixed.** In feature library v3.2, three 52-week fields read the next bar during the first 252
rows of each ETF. With the fix (v3.3), the H001 setup scores 0.484 against a base rate of 0.486. See the
[audit](operations/evidence/2026-12-24-prediction-research.md).

## Factor study (2026-12-27)

New inputs for all 18 ETFs, including SPY and QQQ, scored on 2019–2022 test months against a price-only model.
Rules and pass mark were fixed first: [PROTOCOL.md](../experiments/factor-research/PROTOCOL.md). All numbers:
[results.tsv](../experiments/factor-research/results.tsv). **No group passed. Nothing was deployed, and no holdout was opened.**

| Group (scored features) | Next close: AUC, p | 5 sessions: AUC, p |
|---|---|---|
| Price-only model | 0.483 | 0.479 |
| Moves in other ETFs (69) | 0.499, 0.38 | 0.480, 0.53 |
| VIX curve and futures positioning (93) | 0.487, 0.25 | 0.471, 0.23 |
| Rates, credit, liquidity (42) | 0.510, 0.018 | 0.521, 0.45 |
| Wikipedia attention, policy uncertainty (42) | 0.491, 0.27 | 0.471, 0.70 |
| Fed, data and expiry dates, Fed text (36) | 0.495, 0.26 | 0.494, 0.017 |
| All five | 0.517, 0.057 | 0.509, 0.12 |

- p is for the log-loss gain over the price-only model, before correction. After Holm correction the smallest is 0.20.
- The price-only model is worse than the base rate, so a gain over it can still be useless.
- Placebo (same features, dates shuffled in 63-session blocks, 20 seeds): rates/credit at next close beat all 20;
  Fed/calendar at 5 sessions lost to 2 of 20. Rates/credit was the only weak lead, picked after seeing the scores; round 2 did not confirm it.
- No group improved volatility forecasts beyond a simple HAR model (QLIKE 0.387; best group 0.433).
- 20 textbook predictors since 1963 ([long_history](../experiments/factor-research/long_history/README.md)): none held up
  with the expected sign in both 2005–2018 and 2019–2022. Training on the long history did not help the ETFs.
- Not done: a separate leakage review, and strategy results after costs (planned only for a group that passes).
  News tone from GDELT is missing because its API kept refusing requests.

### Round 2 (2026-12-27)

Round 1's scoring had faults, listed in [PROTOCOL.md](../experiments/factor-research/PROTOCOL.md): a price input rounded to
zero, AUC pooled across months (a constant forecast scored 0.493), a weak comparison model and very little training history.
Its table above is kept as scored. Round 2 tested ideas on 2004–2016 proxies (sector portfolios, Nasdaq-100, Treasuries, oil)
against the base rate, with history from 1990. **No group passed, and round 1's rates/credit lead did not repeat.**

| Group, next close, 2004–2016 | AUC inside asset and year | Log-loss gain p | Holm p |
|---|---:|---:|---:|
| Month position, expiry, holidays | 0.515 | 0.49 | 1 |
| Pension rebalancing signals | 0.513 | 0.43 | 1 |
| Oil | 0.504 | 0.74 | 1 |
| Rates and credit | 0.500 | 0.62 | 1 |
| Moves in other assets | 0.498 | 0.86 | 1 |
| Volatility | 0.497 | 0.75 | 1 |
| Own price | 0.494 | 1.00 | 1 |
| All | 0.498 | 0.96 | 1 |

- Rebalancing averaged AUC 0.524 in 2004–2010 and 0.501 in 2011–2016 (split chosen after scoring).
- **Ex-dividend correction.** ETF closes are not dividend-adjusted, so a fund usually closes "down" on its ex-dividend date. That
  date is known ahead. HYG closed up on 18% of its ex-dates in 2018–2022, against a base rate of 54%. Lowering the base rate by the
  expected dividend, with nothing fitted, raised accuracy on 349 such rows from 27.5% to 72.2%, and on all 22,644 rows from
  52.95% to 53.64% (log loss 0.6920 to 0.6896, p 0.0002). This is arithmetic about the price, not a market forecast, and
  gives no trading gain. The SPDR part rests on only 20 quarters. The deployed models do not use it.
- Trees given only the ex-dividend input learned nothing (p 0.86), as expected with so few rows.
- The 2023–2026 holdout was not opened.

## Earnings straddles (2026-12-28)

Move size is predictable (rank correlation 0.33 on 46,034 unseen reports), but options already include it: no model beat trading costs on
618 tradeable reports, before or after the corrected rerun. See [the study](../experiments/earnings-straddle/README.md).

## Any-day options (2026-12-28)

One model that values calls, puts and straddles at every strike and expiry on any day. On development data (2021 to 2024, 1.07 million
stock-day-expiry rows) no forecast of the price range beat the one already in option prices, and old news did not help.
See [the study](../experiments/earnings-straddle/anytime/README.md).

## Closed branches

Do not repeat these without new data or a new reason. Values are AUC; the second number is the later holdout.

| Branch | Development | Holdout |
|---|---:|---:|
| Pooled market features | 0.501 | 0.500 |
| Richer market features | 0.510 | 0.488 |
| Trend features | 0.507 | 0.498 |
| VIX features | 0.514 | 0.501 |
| SEC filing text (FinBERT) | 0.517 | 0.487 |
| SEC exhibits | 0.500 | – |
| SEC fundamentals | 0.513 | – |
| Insider filings | 0.506 | – |
| News counts only | 0.496 | – |
| Yahoo news, date-only | 0.505 | – |
| Luckycat news, corrected (one-day shift: 0.510) | 0.529 | – |
| Pairwise sector ranking | 0.513 | – |
| Temporal convolution network | 0.49–0.51 after corrections | – |
| FNSPID, next-session aligned | 0.722 | 0.477 |

- The FNSPID 0.722 is treated as a timestamp problem, not a signal: publication times are unverified and the
  later no-news holdout was below chance.
- Opening-gap "nowcast" scored 0.73 but only labels a gap that has already happened. The rest of the day
  after the open scored 0.483–0.489.
- A volatility classifier reached 0.581 on 2024–2025 but failed its strategy test; volatility regression was
  worse than an EWMA baseline.

The code for the closed SEC, Yahoo, Luckycat and TCN branches was removed; it is at git tag
`pre-cleanup-2026-12-25`.

## What would be a fair next attempt

1. A licensed news archive with verified publication timestamps.
2. A new sealed test period after July 2026 that nobody has looked at.
3. One registered candidate, judged against equal weight after costs.

More features or tuning on the current data is unlikely to help; the two factor rounds above found no edge.

## Reproduce

| Task | Entry point |
|---|---|
| Factor study scores, placebos | `experiments/factor-research/run_scoring.sh`, `run_placebos.sh` |
| Factor study round 2 | `experiments/factor-research/round2/README.md` |
| Train one sector news model | `backend/scripts/run_xlk_news_training.sh` |
| Full-coverage sector news build | `backend/scripts/build_and_train_full_sector_news.sh` |
| Train the market-only bundle | `backend/scripts/train_market_models.sh` |
| Pooled model | `backend/scripts/train_pooled_sector_model.sh` |
| Verify a deployed news model | `backend/scripts/verify_news_model.sh` |
| Feature screen | target `arrakis-screen-features` |

Datasets and `backend/artifacts/` stay local and are not in git. Dated evidence notes are in
[operations/evidence/](operations/evidence/).
