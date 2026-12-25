# AAA U.S. daily regular gas: Polymarket US research note

**Snapshot:** 2026-12-24 ET. **Scope:** US event contracts settling on the AAA national average price of regular gasoline. Research only; no account, order, funding, or trade actions.

## Contract and source

AAA’s page showed **$3.3541**, “Price as of 12/24/26” when checked Dec. 24; the prior-day value supplied for the comparison snapshot was **$3.3592**, a one-day change of −$0.0051. AAA says its fuel page updates daily around 3 a.m. ET, using OPIS data from station credit-card transactions, direct retailer feeds, and crowdsourced reports, followed by automated quality checks. AAA’s page content is protected; its stated license is limited to personal, non-commercial retrieval/printing with attribution. Do not assume that license authorizes bulk historical collection or redistribution. [AAA Fuel Prices / About](https://gasprices.aaa.com/about-aaa/)

The Polymarket US event endpoint for `usgas-day-2026-12-25` contains the market `aaagaspc-usgas-day-2026-12-25-gt3pt3500`. Its event-specific description says **Yes iff** the AAA U.S. national average for regular gas is **strictly greater than $3.3500** for Dec. 25. It uses the price published by AAA at 10:00 a.m. ET if updated for that date; otherwise the first price updated for Dec. 25 is used. If the date’s price has not been published within three calendar days (ET), the event description says it settles **No**. [Polymarket US event](https://polymarket.us/event/usgas-day-2026-12-25) · [Official US API event payload](https://gateway.polymarket.us/v1/events/slug/usgas-day-2026-12-25)

**Material rules conflict:** The event description’s “No after three calendar days” language conflicts with the linked generic US AAAGASPC contract terms. Under “No Data by Expiration,” the PDF says the exchange may adjust expiration for delayed data and, if no figure is published by expiration (or AAA announces none), the contract settles using the most recently available AAA release. These can produce different outcomes when the date’s AAA value is missing. Treat no-print/late-publication cases as unresolved for this research because no authoritative resolution of the conflict was found. Exclude them from retrospective evaluation and prospective simulated economics unless a recorded official settlement resolves the case. [Linked official AAAGASPC terms (PDF)](https://polymarketexchange.com/files/product-terms/AAAGASPC.pdf). Rule 10.2 says applicable Product Specifications and Contract Terms both matter; it does not resolve this conflict. [Exchange Notice, June 26, 2026, p. 2](https://www.polymarketexchange.com/files/notices/Exchange%20Notice%20-%20Weekly%20Notification%20of%20Rule%20Change%20%282026.06.26%29.pdf#page=2)

This contract is a strict daily threshold, not a categorical range market and not a weekly “hit any day” market. A value exactly equal to $3.3500 is **No** under “greater than.” Other strike thresholds on this date are all derived from the same underlying AAA daily value. Count the date once; do not treat strikes as independent observations.

## Snapshot and forecast-only check

At the supplied Dec. 24 snapshot, the Dec. 25 `>$3.3500` contract was **8¢ bid / 9¢ ask** and `>$3.3450` was **97¢ bid / 98¢ ask**. The root research capture of the public BBO at **2026-12-24 22:21:50 UTC** recorded displayed size **1,900** at the 8¢ bid and **8,900** at the 9¢ ask for the former contract. This is a timestamped live-book snapshot, not historical depth or a promise that an order would fill; it also does not validate quotes from other times.

Using the latest AAA print as a naive persistence forecast gives `>$3.3500 = Yes` because $3.3541 exceeds the threshold. This is only a forecast for a Dec. 25 price actually published by AAA. It must not silently assume the no-publication settlement, given the official-text conflict above. The margin is just $0.0041: a drop of $0.0042 or more makes the threshold false. The `>$3.3450` contract is already true of the known Dec. 24 value, but that alone does not establish the next day’s result.

The snapshot is not a retrospective scored observation: Dec. 25’s settlement is not verified in this research pass. AAA’s current page and comparison row are not a point-in-time historical archive. A backtest requires licensed, timestamped captures demonstrating what was published by the contract cutoff; using later revised/current values can introduce lookahead. Keep the daily date as the independent unit, group adjacent dates in weekly blocks, and score threshold calibration/Brier score and accuracy against the exact event-specific outcome. Compare persistence with simple seasonal/drift baselines. Exclude dates whose missing-publication resolution remains ambiguous.

## Data access and execution limits

Polymarket US documents a public price-history API. `longPrice` is the Yes display price (normally derived from best ask) and `shortPrice` is the No display price (normally one minus best bid); they may sum to more than $1 and are not individual trades. The documented series has 3-hour samples for week/month windows and mixed daily/3-hour samples for all-history; custom 1-minute history is intended for ranges up to 24 hours. It does not establish historical displayed size/depth. [Official price-history documentation](https://docs.polymarket.us/api-reference/price-history/get-price-history)

The parent research track found 557 indicative price-history observations for the checked gas slug. That provides quote-path observations, not a long independent forecasting sample or executable historical order book. Public Time & Sales shows completed trades, not historical displayed bids/asks. Keep forecast scoring separate from after-cost profitability and do not infer hypothetical fills from chart prices.

Using the shared fee convention, taker fee is banker-rounded to cents from `k × Q × p × (1−p)`, with `k=0.11` app/web or `0.0695` API, and no temporary rebate. At a one-contract ask of $0.09, app/web fee is $0.009009, rounding to **$0.01**; at $0.98, it is $0.002156, rounding to **$0.00**. A zero fee after cent rounding does not remove the 2¢ gross maximum upside at $0.98, spread, slippage, or settlement uncertainty. The 9¢ quote’s size was observed in one supplied BBO snapshot, but no fill was simulated. No positive after-cost edge is demonstrated.

## Research decision

The source and numeric criterion are legible for ordinary published-date outcomes, but the official event description and generic product terms conflict on missing AAA data. This note therefore makes **no trading recommendation or profitability claim**. With about $500 in savings and beginner experience, this study’s appropriate risk budget is **$0**. Resolve the rule conflict and obtain a licensed point-in-time AAA archive before making a retrospective or prospective edge claim.

## Reproducibility record

Verified event payload with:

```sh
curl -fsS 'https://gateway.polymarket.us/v1/events/slug/usgas-day-2026-12-25' \
  | jq '.event.markets[] | select(.slug|endswith("gt3pt3500")) | {slug,description}'
```

Verified the linked US terms by downloading `AAAGASPC.pdf` and extracting its text with `pdftotext -layout`; the “No Data by Expiration” paragraph states the latest-release fallback. The referenced Rule 10.2 notice confirms both Product Specifications and Contract Terms apply; no text found here resolves their specific missing-print conflict. Source checks were made Dec. 24, 2026 ET. No project code or downloaded dataset is retained in this note.
