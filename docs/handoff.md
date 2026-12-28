# Handoff (2026-12-28)

Where work stopped and what a new agent needs that is not in the other docs. Update or delete this file
when it goes stale; do not add a dated copy.

**Also read `docs/handoff.private.md`** (git-ignored, on the user's Mac only): news findings that may not be published, and open security items.

## Start here: the unfinished request

On 2026-12-28 the user asked to "fix them and rerun all 25 bots", meaning the mistakes in section 9 of the
[study README](../experiments/earnings-straddle/README.md), then interrupted to have everything saved and pushed. **Nothing was started.** To do it:

1. Charge commission ($0.65 a contract, each way) in `net` in `common.py`, so every table includes it. The C++ bots already do.
2. Train the neural net on several seeds and average them (`models.py`). One seed gave 0.106; 12 seeds average 0.058.
3. Rebuild `base.parquet` with the current `features.sql`: 15 of 3,305 rows carry stale analyst estimates.
4. Rebuild the second-round inputs. The random tie between expiries is already fixed in `features2.sql`, but the grid was not rerun.
5. Correct the prediction level the same way for the live and nested rows, so they can be compared.
6. Report the score with days to expiry removed beside the raw score.
7. For the 108 estimated exits with no pair quote, report results with and without them.
8. Rerun stage 1, stage 2, the feature round and `replay.sh` for all 25 bots, then `train_live.py`. Commands are at the end of the README.

Tell the user plainly that this makes the numbers right; it is not expected to make the bots profitable. Do not tune on these 618 reports again.

## Where things stand

- **Direction:** ETFs are paused. 25 pretend-money earnings straddle bots are built, tested and rehearsed. They are **not scheduled or
  deployed**, so nothing runs by itself. Details: [earnings-straddle-plan.md](earnings-straddle-plan.md).
- **Results so far:** the size of an earnings move is predictable (rank correlation 0.35). No model beat trading costs. The live model is an SVM
  with a level correction: 83 buys, -3.6% each after spread and commission; 25-bot rehearsal, 10 trades, 4 wins, -$170. Decisions D023 to D025.
- **Dates that matter:** NFLX reports January 21 after the close; DIS and PLTR February 1. Other dates disagreed between sources on 2026-12-28.
  To record these the nightly script must be running before then.
- **Platform:** all 12 homelab services were up on 2026-12-26 and the public site returned 200. Deployment,
  rollback and the daily job are in [operations.md](operations.md).
- **Not yet seen working:** intraday predictions on real trades. They passed a simulated session; the first
  real one is Monday 2026-12-28, 14:30 UTC. Check it: `~/apps/arrakis/{daily,context}.log`,
  `./dc.sh ps`, and that new rows have `run_kind: intraday`. The new UI was only checked as served, not
  opened in a browser.
- **Factor study:** two rounds finished 2026-12-27 for all 18 ETFs; no group beat the base rate reliably, and round 1's rates/credit
  lead did not repeat. Results are in [research.md](research.md#factor-study-2026-12-27). One useful fix, not deployed: lower the
  up-probability on known ex-dividend dates (large for HYG and TLT).
- **Prediction markets:** on hold. Nothing is built or running.
- **Git:** `earnings-straddles` is pushed to the public repo and is the branch to work on. It is a cleaned copy: Finnhub-derived findings were
  removed from its history, and the straddle and factor work is one commit. The uncleaned history is the local branches
  `model-push-2026-12-24` and `keep/full-history-2026-12-28`. **Never push those two.** Nothing was merged into `master`.
- **Only on the user's Mac, not backed up:** `backend/data/options/` (about 9 GB: DoltHub clones, news, model tables, Python environment). Option and price data can be
  downloaded again; news older than a year cannot. The disk is 98% full.

## Factor study: picking it up

Request: find more market-moving factors for all 18 ETFs, engineer features, improve accuracy, and make no procedural
mistakes. Answer so far: no factor group helps, and the ex-dividend correction does. The user has been told this and was asked
**whether to add the correction to the live predictions. No answer yet; do not deploy without one.**

Read in this order: [PROTOCOL.md](../experiments/factor-research/PROTOCOL.md), then the
[round 2 README](../experiments/factor-research/round2/README.md) (code map and commands). No jobs are running.

**If the user says yes:**

1. Test it on the deployed models' own held-out predictions first. The 52.95% to 53.64% result corrects the base rate, not
   those models. Confirm each deployed model's target is the next close; the correction is only defined for that.
2. Reference code: `dividend_correction` in `round2/src/model.cpp`; `is_known_ex_date` and `expected_dividend` in
   `round2/src/features.cpp`. Probabilities are written in `backend/src/news_prediction_service.cpp` (sectors) and
   `backend/services/market_api/src/main.cpp` (context ETFs, including HYG and TLT).
3. Do not copy the split handling. The study halves XLB, XLE, XLK, XLU and XLY dividends because its 2016-2022 prices are
   adjusted for a December 2025 split inferred from halved dividends. Dividends paid after the split must not be halved.
4. The HYG/TLT date rule (first session of the month, none in January) was inferred, not taken from an issuer calendar.
   Check it, and any extra December date, against the issuer. By that rule the next date is 2027-02-01. The SPDR dates come from
   State Street's file and need refreshing. QQQ and IWM have no permitted source of amounts, so they are left alone.
5. It needs live yields (10-year, Baa spread) for the expected HYG and TLT dividend.

**If the user wants more accuracy work:** two rounds on free daily data found nothing, so I advised against a third. A new
idea needs new data or a new reason. Test it on 2004-2016 first, against the base rate, with AUC inside each asset and year.
2018-2022 has been used many times. 2023-01-03 to 2026-07-27 needs a ledger row; later data is sealed.

**Not done:** a leakage review by a separate agent, strategy results after costs (nothing passed), and any holdout look.

**Traps:**

- Round 1's saved baseline panel is rounded to six decimals (`amihud21` is all zeros) and its harness pools AUC, which
  scores a constant at 0.493. It was left as scored. Reuse round 2's code instead.
- Data and artifacts are git-ignored and on this Mac only: `backend/data/factors/`, `backend/artifacts/factor-study-2026-12-27/`,
  `backend/artifacts/factor-round2-2026-12-27/`. On 2026-12-27 the round 2 code and inputs matched the stored checksums.
- SEC, BLS, EIA, NBER and the iShares TLT page refuse generic clients (403). Do not work around it. No Yahoo, Kalshi, paid
  data or new accounts.
- The user asked for Luna 6 subagents, then said to continue with Haiku when the Codex limit hit (it resets 2027-01-25 20:16 ET).

## Prediction-market findings

Exploratory work on Polymarket public data, June to 2026-12-23. "A" is Jun-Sep, "B" is Oct-Dec 23.
All these dates are spent: a new claim needs later data.

| Question | Result |
|---|---|
| Beat daily temperature markets with ECMWF+GFS (980 events) | No. Log loss 1.54 vs 1.08 for the market; best blend was 100% market |
| 281 simple rules for taking prices, ~35 market types | No edge. 16 passed in A, about what luck gives |
| Best rule: weekly stock price targets, "yes" at 60-92c, 369 unused events | Failed: -3.8% (95% CI -6.4 to -1.5) |
| Posting prices on big-league football exact scores | "Yes" side +0.4% (-0.1 to +0.8). "No" side +13.1% on a small capital base; not trusted |
| Posting prices on post-count markets (Elon Musk, Trump and others) | Weak lead, below |

**The post-count lead.** Return on cash tied up from being the other side of real trades 48-24 hours before
the market's end, held to the result, on about 200 events not used to find the idea:

| Side sold | Each market counts equally | Weighted by trade size |
|---|---|---|
| "Yes" | +4.0% (+3.2 to +4.9) | +3.2% (+0.4 to +5.7) |
| "No" | +6.3% (+3.6 to +9.3) | **+0.2% (-7.1 to +9.0)** |

- Use the size-weighted column; it is closer to money earned. **Only the "yes" side survives it.** The
  user was first told +4% and +6%; the size-weighted check came later.
- The size-weighted "yes" result comes from Musk markets (+3.3%, +0.3 to +5.8, 68 events). Trump is
  inconclusive (19 events) and the others are -2.6% (-9.1 to +4.8).
- Weekly and two-week blocks give similar conclusions, so overlapping events do not explain the "yes" result.
- Each trade is capped at $200. Results assume we get the same fills as existing market makers. Queue
  position, competition and being hit after new posts are not modelled. There is no order-book history.
- The size-weighted and per-person splits were made after seeing the first result.

**Files:** `backend/artifacts/prediction-markets-2026-12-26/` (git-ignored, this Mac only, 390 MB): scripts,
trade data and outputs. `python3 an6.py` reproduces the table above, `an5.py` the football and first
post-count results, `an4.py` the stock test, `an3.py` the 281 rules. `ser.py` or `tr*.py` download again and
overwrite data; run them only in a copy. Throwaway Python, not part of the implementation.

## Prediction markets: proposed next step (offered, not approved)

A pretend-money test on the homelab, in C++:

1. Record live order books and trades for post-count markets, and a live post count.
2. Simulate posting "yes" offers, last in the queue, with realistic delays.
3. Fix the pass mark before starting, run four weeks, and stop if it fails.

Unknown: a permitted source of live post counts and its price. Check that first.

## Limits

- No real trades (AGENTS.md rule 1).
- Polymarket's terms (2026-08-11) bar US residents from trading, ban scraping the site and restrict some
  data sharing. The public market-data API needs no login. Do not publish the archived data.
- Do not build on Kalshi data: its API agreement allows storage only to support your own trading there.

## Polymarket API notes

- Events: `gamma-api.polymarket.com/events` (`closed`, `end_date_min/max`, `limit`, `offset`).
- Prices: `data-api.polymarket.com/v2/prices-history?token_id=&as_of=`. The older CLOB history is retired.
- Trades: `data-api.polymarket.com/v2/trades?conditionId=&taker_only=true&limit=500&cursor=`. `start`/`end`
  are ignored without `user`, so page back and drop any event whose history is incomplete.
- Request gzip; large pages fail without it. Tennis end dates are about a week late.
- Do not filter outcomes by volume (winners trade more) or trust midpoints; use all outcomes and real trades.

## Waiting on the user

- Get a domain for a permanent tunnel. The quick-tunnel URL changes on restart; then rerun
  `backend/scripts/publish_tunnel_url.sh`.
- Approve deleting `VITE_SUPABASE_URL` and `VITE_SUPABASE_ANON_KEY` from Vercel, and the Supabase project.
- Decide whether to add the ex-dividend correction to live predictions.
- Straddle bots: schedule them on this Mac or the homelab? Pay for one month of daytime option quotes?

## What the user has and has not approved (straddles)

Approved: commits, pushing this work to GitHub (2026-12-28), Python for research in the study folder, free public downloads, $10,000 of pretend
money per bot, buying only, running unproven bots with that label. **Not approved:** real trades, paid data (about $80 for a month of daytime option quotes was
proposed twice), homelab deployment, scheduling, opening the July to December 2026 outcomes, sending their email to SEC.

## Working with this user

Short, plain-language replies with honest numbers. Secrets only through a secure prompt, never in chat.
