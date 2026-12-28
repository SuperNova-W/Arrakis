# Any-day options model

Can a model look at any day, stock, strike and expiry, and tell which option is worth more than it costs? **Not so far.** Rules, written before each
result: [PROTOCOL.md](PROTOCOL.md). Everything here is development data, 2021 to 2024. The confirmation period (2025 to June 2026) has not been used by this model,
and July to December 2026 is sealed.

## How it decides

1. **Range.** Forecast the spread of possible prices at expiry, not one price.
2. **Value.** Average what each call, put and straddle would pay over that range, for every strike and expiry (5 to 75 days).
3. **Odds.** Buy only if it expects at least 10% after the ask and fees, with at least a 25% chance of profit. Otherwise do nothing.
4. **Size.** A quarter of the growth-optimal bet, at most 1% of a shared pretend $250,000, at most 20% in open trades.
5. **Exit.** Each day, sell if the bid beats the value of keeping it.

## Results

**1. No forecast beat the price already in the options.** 1.07 million rows ([rows](results_ranges_dev.csv)).

| Range forecast | Against the option price (95% interval) |
|---|---|
| Option price, half-adjusted for how cheap a stock's options look against others that day (*shrunk*, chosen) | +0.02% (0.00 to +0.03) |
| Same, fully adjusted (*cross*) | 0.00% (-0.04 to +0.03) |
| XGBoost, 39 inputs, size of the move (*scale*) | -0.46% (-0.71 to -0.21) |
| Past price swings only (*history*) | -0.62% (-0.83 to -0.40) |
| XGBoost that may lean up or down (*quantile*) | -2.3% (-5.1 to +0.2) |
| Neural net that may lean up or down (*net*) | -6.3% (-10.2 to -2.6) |

The two that may lean were better in 2021, when most stocks rose, and worse in each of the next three years.

**2. Buying options costs more than it returns.** Average result of buying every option at the ask, held to expiry ([rows](results_option_prices_dev.csv)):
calls -2% to -5%, puts -7% to -57%, straddles -7%. The market rose over these years, which helped calls and hurt puts. Far from the stock price is worst.

**3. The model's picks were no better than random options of the same kind.** One equal bet per trade, stocks chosen each quarter only by the quarter before
([trades](results_trades_dev.csv), [checks](results_checks_dev.csv)):

| Forecast | Trades | It expected | It got (95% interval) | Against random, held to expiry | Shared pot |
|---|---:|---:|---|---|---:|
| *shrunk* (chosen) | 95 | +15% | -1.2% (-17.7% to +19.9%) | -8.1 points (-47.8 to +11.9) | -$11,960 |
| market | 113 | +15% | +15.7% (-5.7% to +71.3%) | +11.7 (-8.8 to +32.8) | +$15,411 |
| *cross* | 435 | +15% | -9.1% (-23.1% to +5.9%) | -6.1 (-21.8 to +9.1) | -$66,825 |
| *history* | 7,334 | +19% | +1.9% (-6.4% to +11.5%) | -2.4 (-8.3 to +3.3) | +$2,588 |
| *scale* | 5,083 | +18% | -8.7% (-15.6% to -1.5%) | -4.3 (-10.1 to +2.0) | +$1,160 |
| *quantile* | 15,535 | +24% | -7.6% (-17.0% to +1.5%) | +3.6 (-2.5 to +9.5) | -$119,301 |
| *net* | 18,251 | +32% | -8.0% (-15.6% to -0.1%) | +1.2 (-4.3 to +7.4) | -$116,191 |

- **The options a model likes most are mostly its own mistakes.** Each expected 15% to 32% and none got that reliably.
- The market row's profit is one trade (Public Storage calls, +$13,824 of +$15,411). Most of its trades fell in 2021, right after it learned from the 2020 crash.
- The pot's total depends on the order of trades: rounding differences alone moved two of these totals by $11,000 to $22,000. The average per trade is the fairer number.
- For scale: holding the S&P 500 fund SPY over the same four years gained 59% before dividends, about +$147,000 on the same pot.
- On the user's 25 stocks the pots ran from -$118,236 to +$30,571. Those stocks were picked in December 2026, after many had soared, so this is not evidence.

**4. Old news did not help** (FNSPID, 368 stocks, 2022 to September 2023, FinBERT scores). *How far:* 0.011% better than no news (0.000 to 0.024), 0.003% better than another
stock's news (-0.004 to +0.011) ([rows](results_news_far.csv)). *Which way:* daily rank correlation 0.000 from news alone, and -0.001 (-0.012 to +0.010) added to price inputs
([rows](results_news_way.csv)). These stories only have dates, so they were used two days late. A fair test needs time stamps, which the nightly archive now records.

## Checks

- Every one of the 86 pot trades of *shrunk* was recomputed from the raw files: all match.
- The splits file has wrong dates for 28 of 173 splits of these stocks, and some tickers changed owner (META was a fund until 2022). `rows.sql` dates a split by the real
  price jump, restarts history when a ticker changes hands, and leaves out windows with ten known spin-offs, mergers and bad ticks. Smaller spin-offs may remain.
- Fills are at the next quote's ask, not the quote used to decide.

## Limits

- Closing quotes from a free source, three days a week until late 2024, about three expiries a day. An option without a later quote can only be held to expiry.
- Report dates are the real ones; for expiries far out the exact date may not have been public yet.
- Failed banks such as SBNY settle at a price from after the trading halt.

## Reproduce

From `backend/data/options` with `S=../../../experiments/earnings-straddle/anytime`: `duckdb anytime/a.duckdb < $S/build.sql`, then `rows.sql`, then `quotes.sql`.
In `$S` with `P=../../../backend/data/options/venv/bin/python`: `$P ranges.py dev market history scale quantile cross shrunk`, `$P ranges.py dev net` (alone, or it hangs),
`$P ranges.py dev` for the table, `$P trade.py NAME` for each, `$P simulate.py market history scale quantile net cross shrunk`, `$P checks.py`, `$P news_score.py`, `$P news_test.py`.

Option, price and earnings data: DoltHub `post-no-preference`, CC BY-SA 4.0. Old news: FNSPID, non-commercial research only.
