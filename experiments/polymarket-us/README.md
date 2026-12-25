# Polymarket US research

These studies use public data to test forecasts and paper-trade event contracts.
The research budget is $0. All market observations come from Polymarket US.
They require neither a funded account nor trading authorization.

| Study | Forecast target |
|---|---|
| [Gas prices](gas.md) | The next daily AAA national average for regular gas |
| [City temperatures](temperature.md) | The official daily maximum at the contract's named station |
| [GDP and inflation](macro.md) | The reading named by the contract from the designated economic release |

## Shared data check

A public gateway audit on December 24, 2026 at 22:21:50 UTC retrieved a six-hour
price history and a current best bid and ask for one market in each study.
Each response contained 361 timestamped price observations. The historical
records contained only `timestamp`, `longPrice`, and `shortPrice`.

| Event and contract | Current Yes bid / ask | Average historical Yes + No display prices minus $1 |
|---|---:|---:|
| December 25 gas above $3.3500 | 8¢ / 9¢ | 2.05¢ |
| December 25 Central Park maximum 55–56°F | 38¢ / 42¢ | 3.47¢ |
| 2026 Q4 real GDP growth above 1.0% | 67¢ / 71¢ | 4.89¢ |

The final historical sample matched the current ask and complementary No
offer for all three markets. Polymarket defines the historical values as
display prices normally derived from those offers. The history does not
provide executable size or proof that our hypothetical order would have
filled. The spread statistic is descriptive. The 361 observations per row
all concern one underlying event. [Market history documentation](https://docs.polymarket.us/api-reference/price-history/get-price-history)

The exchange also publishes Time & Sales files. Each has the timestamp, price,
size, and instrument for completed trades. That is helpful for reviewing
historical activity, but the files omit standing quotes and the aggressor
side. [Execution tape documentation](https://docs.polymarket.us/faqs/execution-tape)

### Joining prices to completed events

A separate spot check retrieved one hour of display-price history capped
before each event and an exchange settlement value for the same market slug.
Each window returned 61 rows. The numbers below are the last observations
at or before the stated cutoff.

| Previously settled contract | Cutoff in UTC | Yes / No display prices | Yes settlement |
|---|---|---:|---:|
| December 23 gas above $3.3550 | Dec 23, 02:00 | 96¢ / 5¢ | $1 |
| December 23 Central Park maximum 62–63°F | Dec 23, 02:00 | 34¢ / 69¢ | $1 |
| 2026 Q3 real GDP growth above 2.5% | Oct 28, 22:00 | 77¢ / 25¢ | $1 |

Other strikes on two of those same events settled at $0. These selected
examples establish that a price-to-settlement join is possible. Three selected
contracts give no estimate of forecast skill, fill quality or returns.
[Settlement API](https://docs.polymarket.us/api-reference/markets/get-market-settlement)

## Forecast and paper-trade rules

1. Record the contract text, cutoff, finalization rules and official outcome
   source. Record release vintages for revised statistics. Use observations
   published by the decision time.
2. Use an earlier period to set the model and selection criteria. Evaluate on
   later events. Count all brackets or thresholds from the same data release
   as one event for uncertainty calculations. For temperatures, keep all
   stations for a given day together when grouping related market observations.
3. Report forecast accuracy separately from financial results. Compare
   probabilities with a prespecified simple forecast and a market benchmark.
   Use only two-sided, valid quotes when defining a bid/ask midpoint.
4. For a proposed immediate fill, preserve the acquisition timestamp, open
   state, bid, ask and their displayed sizes. Take the Yes buy price from the
   ask and the No buy price from the explicit No offer when provided. Preserve
   empty books. Record when the book data are too thin or the timestamp cannot
   be established. Keep historical display-only tests descriptive.
5. Record the fee schedule and execution assumptions with each simulated fill.
   A quantity `Q` Yes position costing `Q × price + fee` pays `Q` if Yes
   wins under ordinary binary settlement. The break-even probability is
   `price + fee / Q` for that binary case. Use the exchange's actual settlement
   data, retain cash requirements until settlement, and report exceptional
   settlements separately.

For standard immediate fills, the published fee formula is
`coefficient × quantity × price × (1 − price)` with nearest-cent, half-to-even
rounding. For sensitivity use 0.0695 for the standard API coefficient and
0.11 for the regular lowest-volume app/web tier on the audit date. Exclude
temporary promotions and model rebates only when eligibility can be verified.
These assumptions illustrate the effect of fees. Check the schedule applicable
to each future observation. [Polymarket US fee schedule](https://docs.polymarket.us/fees)

## Reproduce the public data check

These read-only requests use `curl` and `jq`. They show current data when
rerun. The six-hour history uses the documented one-minute fidelity.

```sh
gateway=https://gateway.polymarket.us/v1
for market in \
  aaagaspc-usgas-day-2026-12-25-gt3pt3500 \
  tc-temp-nychigh-2026-12-25-gte55lt56f \
  gdpc-us-saa-q4-2027-01-28-gt1pt0
do
  curl -fsS --max-time 12 "$gateway/price-history?symbol=$market&fixedInterval=INTERVAL_6H&fidelity=1" |
    jq --arg market "$market" '
      .history as $history |
      {market:$market, samples:($history|length), last:$history[-1],
       mean_display_gap:(if ($history|length)>0
         then ([$history[]|(.longPrice+.shortPrice-1)]|add)/($history|length)
         else null end)}'
  curl -fsS --max-time 12 "$gateway/markets/$market/bbo" |
    jq '.marketData | {marketSlug, state, bestBid, bestAsk, bidShares, askShares}'
done
```

For the settled examples, use the same gateway with these market slugs and
Unix-second cutoffs:

```text
aaagaspc-usgas-day-2026-12-23-gt3pt3550       1797991200
tc-temp-nychigh-2026-12-23-gte62lt63f        1797991200
gdpc-us-saa-q3-2026-10-29-gt2pt5            1793224800
```

```sh
gateway=https://gateway.polymarket.us/v1
market=aaagaspc-usgas-day-2026-12-23-gt3pt3550
end=1797991200
start=$((end - 3600))
curl -fsS --max-time 12 \
  "$gateway/price-history?symbol=$market&timestamp.startTimestamp=$start&timestamp.endTimestamp=$end&fidelity=1" |
  jq --argjson end "$end" '.history | map(select(.timestamp <= $end)) | max_by(.timestamp)'
curl -fsS --max-time 12 "$gateway/markets/$market/settlement"
```
