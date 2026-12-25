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

More features or tuning on the current data is unlikely to help.

## Reproduce

| Task | Entry point |
|---|---|
| Train one sector news model | `backend/scripts/run_xlk_news_training.sh` |
| Full-coverage sector news build | `backend/scripts/build_and_train_full_sector_news.sh` |
| Train the market-only bundle | `backend/scripts/train_market_models.sh` |
| Pooled model | `backend/scripts/train_pooled_sector_model.sh` |
| Verify a deployed news model | `backend/scripts/verify_news_model.sh` |
| Feature screen | target `arrakis-screen-features` |

Datasets and `backend/artifacts/` stay local and are not in git. Dated evidence notes are in
[operations/evidence/](operations/evidence/).
