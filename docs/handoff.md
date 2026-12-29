# Handoff (2026-12-29)

Where work stopped and what a new agent needs that is not in the other docs. Update or delete this file
when it goes stale; do not add a dated copy.

**Also read `docs/handoff.private.md`** (git-ignored, on the user's Mac only): news findings that may not be published, and open security items.

## Start here: the any-day options model

The user's direction since 2026-12-28: one model that decides on any day whether an option is worth buying, which one (call, put or straddle, strike,
expiry) and how much to put in. Rules, results and code: [anytime/](../experiments/earnings-straddle/anytime/README.md).

**State (2026-12-29): every planned test is finished and none passed.** No job is running on the Mac. Work is committed locally on `earnings-straddles`, not pushed.

- On 2021 to 2024 nothing beat the market's own price, and the picks were no better than random options of the same kind.
- The same test on complete prices (Theta Data): 24 trades, **not a pass**. The time-stamped news test ran too; its result is in the private file.
- The pipeline was checked and corrected first (Part 5 of the [rules](../experiments/earnings-straddle/anytime/PROTOCOL.md)). Every trade was recomputed from raw files, and two controls passed.
- No trade was run on 2025 or later. July to December 2026 is sealed. Do not open the confirmation period for a model that failed in development, and ask the user before opening the final test.

**The user was asked on 2026-12-29 what to do next. No answer yet. Ask again before starting either:**

1. **Test selling options with a capped loss** (my recommendation): sell one option and buy a further one, so the worst loss is known. Reason: buying lost 2% to 5% (calls), 7% (straddles) and more (puts) on
   average. It can still fail, because each trade pays two price gaps and wins are small against losses. If yes:
   - It changes the user's "buy only" rule, so agree on the rules first: which structures, days to expiry, and whether 1% of the pot means the *largest possible loss* (I suggest yes).
   - Write them as Part 6 of `PROTOCOL.md` before looking at any result. Sell at the bid, buy at the ask, $0.65 a contract each way, decide on one day's close and fill at the next session's.
   - American options can be exercised early, mostly calls just before an ex-dividend date. The current code ignores this because it only buys; a seller cannot ignore it.
   - Average returns hide the risk here. Report the worst month and the worst trade beside the average, and compare with selling the same kind of option at random.
   - `trade.py` values one option or a straddle; a two-option spread needs a new kind there and in `simulate.py`. `recheck.py` and `controls.py` need the same. The prices are ready: `quotes.parquet` in both data folders.
   - Develop on 2021 to 2024, as before. The complete prices reach 2026-06-30 but only go up to 2025-03-31 in `theta/work`.
2. **Stop here** and write it up for the portfolio. Then delete the Theta prices: `backend/data/options/theta/eod`, `theta/work` and `theta/liq_downloaded.parquet`.

**Running it again:** `experiments/earnings-straddle/anytime/run.sh old | theta | news`, one at a time.

**Data (all in `backend/data/options/`, git-ignored, this Mac only, 14 GB):**

| Folder | What | Can it be replaced? |
|---|---|---|
| `parquet/`, `options/`, `stocks/`, `earnings/` | Free option, price, split and report-date data (DoltHub) | Yes, download again |
| `theta/eod/` | Complete end-of-day option prices, June 2023 to June 2026: 4,686 files, 69 million quotes, 772 sessions, finished 2026-12-29 | Yes, about 8 hours |
| `theta/work/` | The same prices in the old format, with forecasts and trades | Yes, `run.sh theta` |
| `anytime/news/` | One year of company news, 7,332 files, finished 2026-12-29 (private) | **No**, the free history covers one year only |
| `anytime/` | Rows, forecasts and trades of the 2021 to 2024 study; `*_PRIVATE.csv` holds the news result | Yes, `run.sh old` and `run.sh news` |

- **Theta Data rules.** The user approved the download after being told that the terms ban archiving and data mining, and wants the prices only briefly: **delete them when the tests end. Never publish them.** The
  free account starts 2023-06-01, allows one request at a time and about 20 a minute. `theta/run.sh` starts the terminal (port 25503, this Mac only, key in `theta/.env`) and resumes the download.
  Missing on purpose: PSTG for May and June 2026 (its ticker became P in April 2026); not needed so far.
- **Traps already met.** The duckdb program (1.5) and the Python one (2.0) accept different words as column names (`last`, `days`, `both`). torch must load before xgboost, or both hang. Forecasts are matched to rows
  by position, so keep the `.key` fingerprints. The pot's total profit swings by up to $100,000 from tiny changes: judge by the average per trade.
- **Watch the Mac's memory and disk** (23 GB free, 98% full). On 2026-12-29 another project's program used 32 GB of memory and swap filled the disk for a few minutes. All downloaded files were read again
  afterwards: none damaged.

## Where things stand

- **Direction:** ETFs are paused. 25 pretend-money earnings straddle bots are built, tested and rehearsed. They are **not scheduled or
  deployed**, so nothing runs by itself. Details: [earnings-straddle-plan.md](earnings-straddle-plan.md).
- **The corrected rerun is finished** (2026-12-28). Every mistake in section 9 of the study README is fixed and everything was refitted. The live SVM stayed, refitted
  as `straddle-svm-2026-12-28-r2`: 84 buys, -4.0% each after all costs; 25-bot rehearsal, 9 trades, 4 wins, +$1.60. Decision D026. Do not tune on these 618 reports again.
- **Bug fixed on the way:** `straddle_nightly.sh` dropped an input the SVM needs, so the first real forecast would have failed.
- **Before the next retrain:** take the split and ticker handling from `anytime/rows.sql` into `features.sql` and `features2.sql`. The splits file has wrong dates for
  28 of 173 splits of stocks with options. It touches 2 of the 618 test reports.
- **Dates that matter:** NFLX reports January 21 after the close; DIS and PLTR February 1. Other dates disagreed between sources on 2026-12-28.
  To record these the nightly script must be running before then.
- **News archive:** a homelab cron job saves company news every night at 23:15 UTC since 2026-12-28 ([operations.md](operations.md#nightly-news-archive)).
- **Platform:** all 11 Arrakis services on the homelab were up on 2026-12-29; the last after-close set (18 predictions) is from 2026-12-28. Deployment,
  rollback and the daily job are in [operations.md](operations.md).
- **Live prices work in a real session** (checked 2026-12-29, 12:31 New York): trades arrived from the 9:30 opening on, all 36 five-minute slots had bars, all 18 ETFs had prices and
  504 intraday predictions were written. The day before, the feed had connected but stayed silent, so it now reconnects after 3 minutes without trades in an open market
  ([operations.md](operations.md#live-trade-feed)); that rule was tested at night with a shifted clock but has not been needed in a session yet. The free feed is thin for some ETFs, so their bars have gaps
  (numbers in the private file).
- **The homelab's 1 TB disk is damaged** (1,248 replaced sectors, 8 unreadable, 131 past read errors; no errors logged since 2026-12-25). It holds `/home`:
  project files, settings and the news archive. The databases are on the healthy SSD. The user chose to leave it and to have no backups (2026-12-28).
- **Factor study:** two rounds finished 2026-12-27 for all 18 ETFs; no group beat the base rate reliably, and round 1's rates/credit
  lead did not repeat. Results are in [research.md](research.md#factor-study-2026-12-27). One useful fix, not deployed: lower the
  up-probability on known ex-dividend dates (large for HYG and TLT).
- **Prediction markets:** on hold. Nothing is built or running.
- **Git:** `earnings-straddles` is on the public repo and is the branch to work on. It is a cleaned copy: Finnhub-derived findings were
  removed from its history. The uncleaned history is the local branches `model-push-2026-12-24` and `keep/full-history-2026-12-28`. **Never push those two.**
  Nothing was merged into `master`. Commits from 2026-12-28 on are local until the user approves a push.
- **Only on the user's Mac, not backed up:** `backend/data/options/` (table above). The one-year news download is the only part that cannot be downloaded again.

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

- **Next step for the any-day model** (top of this file): test selling with a capped loss, or stop and delete the Theta prices.
- Push the local commits from 2026-12-28 on to GitHub? Always ask first.
- Approve deleting `VITE_SUPABASE_URL` and `VITE_SUPABASE_ANON_KEY` from Vercel, and the Supabase project.
- A small battery backup (UPS) for the router? Power cuts took the network down on 2026-12-26 and 2026-12-28.
- Decide whether to add the ex-dividend correction to live predictions.
- Straddle bots: schedule them on this Mac or the homelab, before Netflix reports on January 21?
- Pay about $80 for one month of daytime option quotes?

## What the user has and has not approved (options)

Approved: local commits, Python for research in the study folder, free public downloads, the Theta Data download, pretend money ($10,000 per earnings bot; one $250,000 pot for the any-day
model), buying only, running unproven bots with that label, the nightly news archive on the homelab. **Not approved:** real trades, paid data, scheduling or deploying
the bots, opening the July to December 2026 outcomes, pushing without asking, sending their email to SEC.

## Working with this user

Short, plain-language replies with honest numbers. Secrets only through a secure prompt, never in chat.
