# Earnings straddles on 25 stocks

Chosen by the user on 2026-12-27. ETF work is paused; its services still run on the homelab. The newer direction, a model for any day, strike
and expiry, is in [anytime/](../experiments/earnings-straddle/anytime/README.md).

**Goal.** Before a company reports, predict how far its stock will move, compare that with what its options price in, and buy a straddle (a
call and a put) with pretend money only when our guess is higher by more than the trading cost. One bot and one $10,000 pretend account per stock:
[straddle_symbols.txt](../backend/config/straddle_symbols.txt).

**Status, 2026-12-28.** Built and rehearsed; all numbers were corrected and rerun. **No model beat trading costs in past data.** Numbers and code:
[experiments/earnings-straddle](../experiments/earnings-straddle/README.md). The user asked for the bots to run anyway, marked unproven.
They are not scheduled yet; start them as below.

## Run the bots

```sh
backend/scripts/straddle_nightly.sh     # about 3 minutes; safe to rerun
open backend/data/options/live/index.html
```

- Run it each trading day, after the free data publishes the previous session and before that day's 16:00 New York close. A report whose entry has
  passed is skipped, never filled later.
- It needs `dolt`, `duckdb`, the three DoltHub clones in `backend/data/options/`, `FINNHUB_API_KEY` in `backend/.env`, and
  `cmake --build --preset debug --target straddle-bot straddle-predict`.
- The page and ledger stay on this Mac. Deploying to the homelab was not approved.
- The ledger `live/ledger.jsonl` is the only record of the accounts. Back it up; do not edit it.

## How it works

1. Refresh option prices, stock prices, earnings dates, analyst estimates and VIX.
2. Confirm each report date in two sources (DoltHub and Finnhub). If they disagree, no forecast is made.
3. Build the inputs in SQL ([features.sql](../experiments/earnings-straddle/features.sql)) from data up to the evening before entry.
4. `straddle-predict` (C++) runs XGBoost for the move, then an SVM for the straddle's value. It matches the Python research models to
   0.0006 or better on 6,116 past reports.
   Strike and expiry are not predicted: the expiry with the tightest prices within 45 days, and the strike nearest the stock price.
5. `straddle-bot` (C++) records the forecast, buys at the closing ask only if it still looks cheap, and sells at the next closing bid.
6. If the free data drops the strike, the exit uses a cautious floor and is marked as estimated.

## Data

| Input | Source | Notes |
|---|---|---|
| Option prices | DoltHub `options`, CC BY-SA 4.0 | Closing quotes, daily from about late 2024, limited strikes |
| Stock prices, splits | DoltHub `stocks` | From 2011 |
| Dates, analyst estimates, surprises | DoltHub `earnings` | Calendar from 2020 |
| VIX | Cboe public file | |
| News | Finnhub, existing key | About one year back. Data and findings are private |

SEC filings were not approved (they need a contact email).

## Next, in order of value

1. **Collect the live record** through the January and February reports.
2. **Daytime option quotes.** Closing spreads cost about 7% to 9% a round trip, more than any signal found. One month of a paid feed would show the
   real cost and test the lead of buying a few days early and selling before the report. Needs the user's approval to spend.
3. **The sealed check** of July to December 2026. Not approved, and not worth using until a model passes on development data.
4. More news history, from a source that allows it.

Do not keep trying model types on the same data: 11 model types and 365 input combinations have been tried.
