# Any-day options model: rules

Written 2026-12-28 before any forecast, trade or profit of this model was computed. Already seen: the earnings straddle study in the
parent folder, and data coverage, price gaps and price-estimation error for the 25 stocks.

**Question.** On any day, does a forecast of the *range* of future prices find calls, puts or straddles worth more than they cost?

**The user's choices (2026-12-28).** Buy calls, puts or straddles only. Learn from many stocks, trade 25. One shared pretend $250,000.
Earnings days allowed. Sell whenever it looks best. Sentiment is tested as a separate step. Outcomes from 2026-07-01 are saved for one
final test, opened only after asking the user again.

## Periods

| Period | Use |
|---|---|
| 2021Q1 to 2024Q4 | Development. Models, inputs and trading rules are chosen here. |
| 2025Q1 to 2026Q2 | Confirmation. Run once with everything fixed. The earnings study already used these months, so it is not untouched. |
| From 2026-07-01 | Final test, sealed. A row whose expiry falls on or after this date is never read. |

Every quarter is forecast by a model trained only on options that expired before the quarter began.

## Part 1: the range forecast

- **Row.** One stock, day and expiry, 5 to 75 days out. The forward price F is where the call and put cost the same. The market's own
  forecast is the straddle price at F. Rows need a straddle price gap of at most 25% and F within 3% of the closing price.
- **Outcome.** The closing price on expiry day divided by F, adjusted for splits.
- **Forecast.** 39 quantiles (2.5% to 97.5%) of that ratio, in units of the market's expected move.
- **Candidates.** (1) *market*: the same quantiles for every row, learned from past rows, so it only scales the option price.
  (2) *history*: like (1) but scaled by past volatility instead of the option price. (3) *scale*: XGBoost predicts how large the move will be
  relative to the option price; the shape is learned from past rows. (4) *quantile*: XGBoost predicts all quantiles, so it can lean up or down.
  For speed it learns
  from at most 250,000 random past rows in 80 larger steps. (5) *net*: a small neural network predicting all quantiles, average of 5 random starts.
- **Score.** Average quantile loss, in units of the market's expected move, averaged over days so that busy days don't dominate.
- **Choice.** The candidate with the best development score. It counts as better than the market only if the 95% interval of the
  difference, resampling whole months, is above zero.

- **Added after the first three candidates were scored on development data.** *scale* lost to *market* (0.46% worse). Likely cause: inputs that
  are the same for every stock on a day (VIX, market trend, how recent options turned out) let it memorise past periods, and four years hold few
  independent periods. Two more candidates: (6) *cross*: like *scale*, but it only learns which stocks' options are cheap or dear compared with
  others on the same day, without market-wide inputs, in smaller trees (depth 3, 2,000 rows' weight per leaf). (7) *shrunk*: half of the *cross*
  adjustment. All seven are reported. No other candidate is added.

## Part 2: the trade

- **Value.** The average payoff at expiry over the forecast. It must beat the ask plus commission.
- **Price paid.** Buy at the ask, sell at the bid, $0.65 a contract each way. At expiry the option pays its value at the closing price.
- **Sell rule.** On every later day with a real quote, sell if the bid is above the value of keeping it, from that day's forecast.
  Days without a quote cannot be used to sell. No price is estimated.
- **Primary fill.** Decide on one day's quotes and buy at the next session's ask, only if it still passes. Buying at the same quotes used to
  decide is reported too, but it favours stale prices.
- **The user's money rules (2026-12-28, chosen before any profit was computed).** At most 1% of the $250,000 pot ($2,500) in one trade, at most 20%
  ($50,000) in open trades. Buy only if the model gives at least a 25% chance of profit and at least 10% expected gain after the ask and fees.
- **Which prices.** The forecast is moved so that its average equals the forward price, so a shape learned from rising years does not favour calls.
  Only *quantile* and *net* may lean, and their lean is reported apart. Forecast tails beyond 2.5% follow a t curve with 4 degrees of freedom.
- **Which options.** Ask of at least $0.10 and a price gap of at most 25% of the mid price. Straddles are a call and put at one strike.
- **Which trade.** For each stock and day, the passing option with the highest expected growth of the pot (expected gain squared over expected
  squared return), one open trade per stock. When money is short, higher expected growth goes first.
- **Bet size.** A quarter of the growth-optimal share of the pot, capped at $2,500, rounded down to whole contracts. Zero contracts means no trade.
- **Entry window.** The purchase must happen at the next quote of the same option, at most 4 days later, or it is dropped.
- **Tested alone.** Per-trade returns with one equal bet each, months resampled, are the main measure. The pot's profit is shown beside it.
- **Which forecast.** The one chosen in Part 1. The others are run too and reported, but do not replace it.
- Development trades expire by 2024-12-31. Confirmation trades start on 2025-01-01 and expire by 2026-06-30.
- A stock merged or delisted before expiry is settled at its last price.

## Honest reporting

- **The 25 stocks were picked in December 2026.** Many had already risen a lot, so buying their calls in the past looks better than it was. The fair
  test uses stocks chosen each quarter only by the previous quarter's price gaps. Results for the 25 are shown beside it, not as evidence.
- Compare with: buying the same kind of option at random on the same days, buying every option, and holding the stock.
- Report earnings and ordinary days separately, and results without the best trade, the best stock and the best month.
- Everything tried is reported. A good result is a candidate for the final test, not proof.

## Part 3: news sentiment (written 2026-12-28, before any news result of this model)

- **Old news.** FNSPID, 2020 to November 2023, about 500 large stocks. It only has dates, not times, and nobody has verified them. So a story dated D
  is used from D+2 on. Results are exploratory.
- **Recent news.** Finnhub, January to June 2026, with real time stamps, used from the next session on. Results stay private (license).
- **Scores.** FinBERT (frozen) on each headline: positive minus negative.
- **Inputs.** Story count over 3 and 30 days, count compared with the stock's normal level, average score over 3, 7 and 30 days, change in score (3 against
  30 days), most negative and most positive score over 7 days, and days since the last story.
- **Question A, how far.** *cross* with and without news on the same rows. Measure: quantile loss.
- **Question B, which way.** Shift the market's range by a small XGBoost forecast of the outcome (signed, in expected moves), once from price inputs
  alone and once with news added. Depth 3, 2,000 rows' weight per leaf, 200 rounds, outcome minus that day's average. Measures: average daily rank
  correlation with the outcome, and quantile loss.
- **Luck check.** The same with the news of a random other stock on the same day.
- **Pass.** News beats no news with a 95% interval above zero (months resampled) *and* beats shuffled news. Only then does it go into Part 2.
- Test quarters: 2022Q1 to 2023Q3 for old news (training from 2020). For recent news: trained on old news only, tested on January to June 2026.

## Part 4: the same test on complete prices (written 2026-12-28, while the data was downloading and before any result)

- **Why.** The free source has about three expiries a day and misses days, so many options could not be sold early. Theta Data has every strike, 7 or 8 expiries and
  every session from June 2023. Closing price gaps are the same, so no gain from cheaper trading is expected.
- **Stocks.** Each quarter from 2023Q3, the 100 with the smallest price gaps in the quarter before (`liq.parquet`), kept three months longer to follow open trades,
  plus the user's 25, which are reported apart.
- **Development: 2023Q3 to 2024Q4.** These months were already seen with the old prices, so this checks the old result; it is not new evidence.
- **Unchanged.** *shrunk* as the chosen forecast with *market* beside it, inputs, valuation, money rules, next-quote purchase, sell rule, per-trade measure and random-option
  comparison. Ranges are learned from the old data plus the new expiries that ended before each quarter.
- **Reported.** The same trades on old and new prices side by side; how often a trade could be sold on any given day; expiries of 5 to 14 days apart from longer ones.
- **Pass.** Per-trade result after costs with a 95% interval above zero (months resampled) *and* better than random options of the same kind. Only a pass, or a pass of the
  timestamped news test, opens the confirmation period. Otherwise it stays closed.
- **Data care.** Prices stay on the user's Mac, are never committed or shared, and are deleted when these tests end. Nothing after 2026-06-30 is downloaded.

## Part 5: corrections found by checking the pipeline (written 2026-12-29, before any result of Part 4 or of the recent-news test)

Found by reading the code, rebuilding the data and comparing the two price sources. No new outcome was looked at.

- **Splits.** After a split an open option was looked up under its old strike number, which can belong to a different option. Now the strike, price and fee are converted by the
  split factor. No trade of the first run was sold after a split.
- **Ties.** Two equally good strikes were picked at random, so two builds differed slightly. The lower strike now wins. All seven forecasts are run again on the
  rebuilt rows, and saved forecasts carry a fingerprint of their rows, so they can't be matched to the wrong ones.
- **Renamed stock.** Gap changed its ticker from GPS to GAP in August 2024. It is one stock here, not one that ended.
- **Mixing sources (Part 4).** Each stock and day uses one source: Theta where it was downloaded (to 2025-03-31), the old one otherwise. Theta has no deltas, so they are computed from its own
  prices (Black's formula on the forward price). They only sort options into groups and find the strikes near the forward price.
- **Last days (Part 4).** There is no forecast for the last four days before expiry, as before, so nothing is sold then.
- **Two controls (Part 4).** A forecast that was secretly told part of the outcome must make money, and the same forecast handed to the wrong stocks must not. If either fails, the test is not read.
- **When a story counts (Part 3, recent news).** From the first session that opens (9:30 New York) after it was published. Also reported: everything one day later, in case time stamps are too early.
- **Story counts (Part 3, recent news).** The two sources cover stocks very differently, so a model trained on the raw
  numbers of one can meet values it never saw in the other. So every news input becomes the stock's rank among that day's stocks, in training and in the test. **This version decides.** The raw version
  first registered is reported beside it.
- **Period (Part 3, recent news).** Test days 2026-01-09 to 2026-06-30, so that seven days of stories exist. Training stops at 2023-09-30 for both quarters.
- **Luck check (Part 3, recent news).** Five random swaps of news between stocks instead of one, averaged.
- **Two controls (Part 3, recent news).** A made-up score that contains part of the outcome must be found, and outcomes shuffled between stocks must show nothing.
- **Random comparison (changed 2026-12-29, after the results).** It drew 20 matching options per trade, so it differed between runs. It now uses the average of all matching options, which is what
  such a draw estimates. No conclusion changed.
- **Limit known in advance.** Six months hold only six independent blocks, so the interval is rough and only a large effect can pass.
