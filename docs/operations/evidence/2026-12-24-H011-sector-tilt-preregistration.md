# H011 sector tilt preregistration — 2026-12-24

## Scope and prior work

This is a development-only portfolio construction check, using only H007's 5-session
out-of-sample predictions with feature dates through 2022-10-31. It does not access 2023 or later
outcomes. H007's raw-return ranker failed its development gate, and H009's volatility-scaled
ranker failed both primary gates. H011 asks only whether shrinking rank-based active sector weights
around an equal-weight core can reduce the turnover and cost penalty seen in top-three portfolios.
This is a dependent follow-up to H007, not independent confirmation.

## Frozen rule

At each H007 non-overlapping 5-session rebalance date, center the frozen predicted rank scores
across the 11 ETFs. Set active weight to `0.10 * centered_score / sum(abs(centered_score))` and
portfolio weight to `1/11 + active_weight`. This allocates 10% gross active tilt and 90% equal
weight core. No parameter tuning or score transformation is allowed. All weights must remain
nonnegative and sum to one. Compare with 11-sector equal weight and the existing 21-session
momentum top-three baseline.

Use executable `open[t+1]` to `close[t+5]` returns and charge 1 bp fee, 2 bp spread and 2 bp
slippage per one-way turnover. Include initial entry and final liquidation. Report net Sharpe,
Sortino, CAGR, maximum drawdown, turnover, hit rate, profit factor and interval return series.

## Data boundary and interpretation

Read only H007 OOS prediction rows dated at or before 2022-10-31. Outcomes through that cutoff
are development data, not an untouched holdout. Do not inspect 2023 or 2024+ outcomes. This run
cannot authorize a holdout look or promotion. No claim of predictive edge or profitability is
permitted. Prior XLK reports include 2024–2025 and 2026 market tests; those periods are outside
H011's scope and are not called untouched here.

