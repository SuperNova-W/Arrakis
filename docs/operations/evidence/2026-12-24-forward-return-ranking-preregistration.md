# Forward-return ranking preregistration — 2026-12-24

## Question and status

Can an XGBoost cross-sectional ranker sort the 11 sector ETFs by their next-week return using
only information available after the close on each feature date? This is a pre-registered design;
no new ranking training or 2023 evaluation has run. The prior binary-label ranker was audited
separately in `2026-12-24-ranker-audit.md` and is not the candidate described here.

## Fixed protocol

- Dataset: `backend/data/features_v3_1/pooled.csv`, with local ETF daily history used only to derive
  labels. The feature library schema is `features-v3.2`, 106 named columns, fingerprint
  `9b2b14121f5742f9`; feature panel checksum recorded in the feature-screen evidence is
  `31377960a57fa6dd36b327c8e9b72a40915a9f72c935e177d0bad270df30295e`.
- Primary target: return from the first tradable next-session open to the close `h` sessions after
  feature date `t`, where `h=5`; rank the value within each date. Secondary, development-only target:
  the same next-session-open-to-close return at `h=20`. Future prices are label-only; no label or
  future-derived feature may enter the model inputs. Restrict feature rows to 2022-10-31 and label
  prices to 2022-12-31, keeping the entire 20-session target inside 2022.
- Primary feature family: price, volume, volatility, relative and context features. News features
  are excluded until FNSPID publication-time availability is independently verified. Revised
  monthly FRED histories remain a separate caveat and are excluded from the primary family unless
  point-in-time ALFRED vintages are present.
- Validation: expanding monthly test folds July 2019 through October 2022 (40 folds), 6-month trailing
  validation windows for early stopping, at least 20 complete sessions purged at each boundary for
  the 20-session maximum label horizon, deterministic seed 42 and at most two XGBoost threads.
  No random splits. No fold's test labels participate in tuning, feature choice or stopping.
- Primary metrics: monthly within-date Spearman rank IC (predicted score vs realized forward
  return); top-1 and top-3 realized forward return; top-3 excess return vs equal weight; turnover;
  fold-bootstrap 95% CIs (10,000 draws, seed 42). Do not pool raw rank scores across separately
  fitted monthly models.
- Strategy rule: rebalance weekly into equal-weight top 3 predicted sectors; charge 1 bp fee,
  2 bp half-spread and 2 bp slippage per unit turnover. Compare on identical dates and cost
  assumptions with buy-and-hold, equal-weight weekly rebalance, 21-session momentum top 3, and a
  20/50-session moving-average trend top 3. Report net Sharpe, Sortino, CAGR, maximum drawdown,
  turnover, hit rate and profit factor. The cost rule and baselines must be implemented before any
  2023 look.

## Development gate and holdout boundary

The 5-session candidate may be frozen for one 2023 evaluation only if the development-period mean
rank IC is positive with a 95% fold-bootstrap lower bound above zero, and the net weekly top-3
strategy has positive mean excess return over equal weight after the fixed costs. The 20-session
result is descriptive and cannot become a second holdout look. If either gate fails, stop and
record a negative or inconclusive result without opening 2023 for this candidate.

If the gates pass, freeze and record the exact feature order/hash, training window, fold boundaries,
model parameters, target, threshold/rebalance rule, candidate binary/model hashes and dataset
manifest before using 2023. The single look is H007 in `experiments/HOLDOUT_LEDGER.md`. Holdout
results cannot change the candidate or trigger another attempt on 2023.

## Limits

The stored feature library contains news features with unresolved publication-time provenance and
macro fields derived from revised FRED histories. The primary family excludes news and revised
monthly macro inputs. This ranking experiment is not a probability model and cannot by itself
provide calibrated Bullish/Neutral/Bearish confidence. No predictive edge is claimed by this
preregistration.

The initial runner invocation requested January 2019 as the first test month but stopped before
training because the 20-session purge left no training rows before its first six-month validation
window. No prediction was produced. The selected feature panel's complete 11-ETF sessions begin
2018-06-19, so the first eligible test month is July 2019. This window correction used only panel
coverage and fold-feasibility checks, not any test-period outcome.
