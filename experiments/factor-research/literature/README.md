# Literature screen (2026-12-26)

Scope: daily close-known features for SPY, QQQ, IWM, sectors and context ETFs, predicting 1–20 sessions. “Verified” means the opened source says it. Missing magnitudes are explicitly not verified.

| Rank / candidate | Verified finding | Horizon / effect / OOS | 17:00 ET feature; source and prior |
|---|---|---|---|
| 1 Overnight vs intraday | Lou et al., [Overnight returns of stock indexes](https://www.sciencedirect.com/science/article/pii/S1059056016301563), SPY and nine sectors, 1999–2014: overnight positive, daytime negative; overnight predicts first 30m negatively and last 30m positively, no middle-day relation. | Intraday intervals; OOS robustness reported via Clark–West; numerical effect not verified. This is not next-close direction. | Close→open and open→close return. Negative first-30m, positive last-30m conditional prior. Historical OHLC source licensing unresolved. |
| 2 VIX futures curve | Fassas & Siriopoulos, [VIX Futures as a Market Timing Indicator](https://www.mdpi.com/1911-8074/12/3/113), sample 2010–17: backwardation is contrarian; lowest slope percentiles significant at 1d, 1w, 2w, 1m and 1q. | Exact coefficients/R² not verified; no true OOS test verified. | Daily slope fit to spot and futures maturities; backwardation prior positive for SPY. CFE data free/terms unresolved. |
| 3 Short-term reversal | No primary estimate opened in this pass. | Effect and OOS not verified. | Lagged 1–5d return, negative prior; free OHLC license unresolved. |
| 4 Time-series momentum | Broad evidence exists, but not verified for requested ETF horizons in a primary source opened here. | Not verified. | Trailing 20/60d return, positive prior. |
| 5 Sector relative momentum / lead-lag | Plausible but no ETF-level 1–20d primary estimate verified. | Not verified. | Lagged sector ranks/returns, winners positive relative prior. |
| 6 Breadth | No magnitude/source verified. | Not verified. | Point-in-time advancing fraction / above-MA; historical constituents are a blocker. |
| 7 VRP / implied volatility | Opened paper summarizes earlier VRP evidence, insufficient to certify effect. | Not verified. | Implied minus realized variance; historical options access unresolved. |
| 8 Rates, credit, dollar, commodities | Economically relevant, but no 1–20d estimate verified here. | Not verified. | Lagged FRED vintage-safe changes and ETF returns; revisions/availability must be handled. |
| 9 FOMC/CPI/payrolls | Event timing can be known; release effects are contemporaneous. No directional estimate verified. | No 1–20d effect verified. | Known calendar indicator; surprise only from first-release timestamped values. |
| 10 News sentiment/novelty | No permitted timestamp-verified free pre-2019 feed confirmed. Repo reports FNSPID timing concerns and later holdout AUC 0.477. | Replication failure in local research. | Do not use FNSPID absent timestamp/license resolution. |

## Requested topics not established

Skew, dealer gamma, put/call, expiry, COT, shorting, ETF creations/flows, leveraged ETF rebalancing, index/pension rebalancing, turn-of-month, auctions, Fed balance sheet/TGA/RRP, policy/geopolitical uncertainty, attention, earnings, buyback windows and seasonality: no source opened here supporting a credible 1–20 session effect alongside a verified free permitted point-in-time data path. These are not verified, not declared ineffective. Many are likely contemporaneous, slow-moving, costly, or publication-time/multiple-testing sensitive (inference).

## Replication and ceiling

Goyal & Welch, [A Comprehensive Look at the Empirical Performance of Equity Premium Prediction](https://breesefine7110.tulane.edu/wp-content/uploads/sites/16/2015/10/Goyal-and-Welch-2008.pdf), find most traditional predictors unstable and poor OOS through 2005. This is monthly premium forecasting, not daily ETF direction. No universal daily/weekly accuracy ceiling was verified. Near 50% hit rate / AUC 0.50 is the appropriate null; higher ceilings require a study-specific independent OOS result. Arrakis’ historical holdouts are near 0.5 (docs/research.md).

No service was contacted and no account created. A data source being free does not establish permission. Stooq, Cboe and FRED terms, availability and vintage/timestamp rules require project-level verification before use. Where timestamp is unknown, lag to the next session. Hypotheses are priors, not reported findings.
