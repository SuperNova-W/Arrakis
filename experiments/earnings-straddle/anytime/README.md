# Any-day options model

Can a model look at any day, stock, strike and expiry, and tell which option is worth more than it costs? **Not so far.** Rules, written before each
result: [PROTOCOL.md](PROTOCOL.md). Everything here is development data, 2021 to 2024. No trade was run on 2025 or later, and July to December 2026 is sealed.
All results were run again on 2026-12-29 after the corrections in Part 5 of the rules; the conclusions did not change.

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
| Option price, half-adjusted for how cheap a stock's options look against others that day (*shrunk*, chosen) | +0.01% (-0.01 to +0.03) |
| Same, fully adjusted (*cross*) | -0.01% (-0.04 to +0.03) |
| XGBoost, 39 inputs, size of the move (*scale*) | -0.49% (-0.74 to -0.24) |
| Past price swings only (*history*) | -0.62% (-0.82 to -0.40) |
| XGBoost that may lean up or down (*quantile*) | -2.4% (-5.2 to +0.2) |
| Neural net that may lean up or down (*net*) | -6.2% (-10.1 to -2.5) |

The two that may lean were better in 2021, when most stocks rose, and worse in each of the next three years.

**2. Buying options costs more than it returns.** Average result of buying every option at the ask, held to expiry ([rows](results_option_prices_dev.csv)):
calls -2% to -5%, puts -7% to -57%, straddles -7%. The market rose over these years, which helped calls and hurt puts. Far from the stock price is worst.

**3. The model's picks were no better than random options of the same kind.** One equal bet per trade, stocks chosen each quarter only by the quarter before
([trades](results_trades_dev.csv), [checks](results_checks_dev.csv)):

| Forecast | Trades | It expected | It got (95% interval) | Against random, held to expiry | Shared pot |
|---|---:|---:|---|---|---:|
| *shrunk* (chosen) | 97 | +15% | +0.3% (-19.3% to +23.9%) | -7.3 points (-51.0 to +15.0) | -$8,855 |
| market | 113 | +15% | +15.7% (-5.7% to +71.3%) | +10.2 (-11.6 to +27.3) | +$15,411 |
| *cross* | 425 | +15% | -4.2% (-18.9% to +14.4%) | -0.9 (-16.6 to +16.9) | -$37,593 |
| *history* | 7,436 | +19% | +0.7% (-7.5% to +11.5%) | -0.7 (-7.3 to +6.1) | +$52,389 |
| *scale* | 5,111 | +19% | -10.7% (-16.4% to -4.5%) | -6.5 (-13.9 to +2.9) | -$100,086 |
| *quantile* | 15,816 | +25% | -7.0% (-15.9% to +1.5%) | -0.6 (-4.8 to +4.0) | -$128,296 |
| *net* | 18,238 | +32% | -7.4% (-15.1% to +0.4%) | +1.1 (-3.2 to +5.7) | -$131,972 |

- **The options a model likes most are mostly its own mistakes.** Each expected 15% to 32% and none got that reliably.
- The market row's profit is one trade (Public Storage calls, +$13,824 of +$15,411). Most of its trades fell in 2021, right after it learned from the 2020 crash.
- **Don't read the pot's total as a result.** It depends on which trades happen to come first. Rebuilding the same data, where only ties between equal prices and the split fix changed, moved *scale* from
  +$1,160 to -$100,086 and *history* from +$2,588 to +$52,389. The average per trade is the fairer number; it moved by up to 5 points.
- For scale: holding the S&P 500 fund SPY over the same four years gained 59% before dividends, about +$147,000 on the same pot.
- On the user's 25 stocks the pots ran from -$81,208 to +$86,483. Those stocks were picked in December 2026, after many had soared, so this is not evidence.

**4. Old news did not help** (FNSPID, 368 stocks, 2022 to September 2023, FinBERT scores). *How far:* -0.001% against no news (-0.012 to +0.011), -0.001% against another
stock's news (-0.011 to +0.009) ([rows](results_news_far.csv)). *Which way:* daily rank correlation -0.002 (-0.028 to +0.024) from news alone, and -0.008 (-0.015 to -0.001) added to price
inputs ([rows](results_news_way.csv)). These stories only have dates, so they were used two days late. The test with time-stamped news was run on 2026-12-29; its source does not allow publishing
results, so they are kept private.

**5. Complete prices did not change the answer** (Theta Data, July 2023 to December 2024, the 100 stocks with the smallest price gaps each quarter).

| Forecast | Trades | It expected | It got (95% interval) | Without the best trade | Against random, held to expiry |
|---|---:|---:|---|---:|---|
| *shrunk* (chosen) | 24 | +15% | +22.6% (-55.3% to +144.9%) | -3.1% | +25.6 points (-78.5 to +147.9) |
| market | 13 | +18% | -9.0% (-71.6% to +66.4%) | -24.8% | +54.7 (-107.7 to +229.6) |

- **Not a pass.** The money rules let so few trades through that one put on Target decides the average. A small edge can't be ruled out either.
- The chosen forecast was slightly worse than the market's own price on 210,777 rows: -0.06% (-0.12 to 0.00).
- What the better data fixed: on 4,151 earlier trades, the option could be sold on 79% of the days between purchase and expiry, against 21% before. 31% of them could never be sold with the old prices, now 0.5%.
- The purchase price was the same: 99.6% of 50,335 shared quotes from November 2023 agree within 2 cents. Trades within 14 days of expiry: 9, longer ones: 15; too few to compare ([rows](results_theta_side_by_side.csv)).

## Checks

- `recheck.py` recomputes every trade from the raw quotes and closing prices without the pipeline's code: all 49,260 trades on the old prices and all 47 on the new ones match.
- `run.sh theta` was run from start to end a second time: the same forecasts, trades and controls.
- `controls.py`: a forecast secretly told part of each outcome earned +14.5% a trade (12.3 to 16.8), and the same forecast handed to the wrong stocks lost 5.1% (-6.1 to -4.0). So the test can see an edge and does not invent one.
- Found and fixed on 2026-12-29: open options kept their old strike number after a split (it had not changed any sale), ties were broken at random, saved forecasts could be matched to
  the wrong rows, Gap's change of ticker looked like the end of the stock, and the random comparison drew 20 options per trade, so it changed from run to run (now the average of all matching options).
- The splits file has wrong dates for 28 of 173 splits of these stocks, and some tickers changed owner (META was a fund until 2022). `rows.sql` dates a split by the real
  price jump, restarts history when a ticker changes hands, and leaves out windows with ten known spin-offs, mergers and bad ticks. Smaller spin-offs may remain.
- Fills are at the next quote's ask, not the quote used to decide.

## Limits

- Closing quotes from a free source, three days a week until late 2024, about three expiries a day. An option without a later quote can only be held to expiry.
- Report dates are the real ones; for expiries far out the exact date may not have been public yet.
- Failed banks such as SBNY settle at a price from after the trading halt.

## Reproduce

`./run.sh old` (free source, all seven forecasts, about an hour), `./run.sh theta` (complete prices, needs a Theta Data download) and `./run.sh news` (private results). The script shows each step.

| File | Job |
|---|---|
| `build.sql`, `rows.sql`, `quotes.sql` | Forward prices, inputs and outcomes, quotes for trading |
| `ranges.py`, `trade.py`, `simulate.py`, `checks.py` | Forecasts, value of each option, following the trades, comparison with random options |
| `controls.py`, `recheck.py` | Can the test see an edge, and does every trade match the raw files |
| `theta_prep.py`, `theta_quotes.sql`, `theta_report.py` | The complete prices in the old format, and both sources side by side |
| `news_score.py`, `news_test.py`, `news_recent.py` | Old news, and time-stamped news |

Option, price and earnings data: DoltHub `post-no-preference`, CC BY-SA 4.0. Old news: FNSPID, non-commercial research only.
