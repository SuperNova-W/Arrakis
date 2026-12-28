# Volatility and CFTC positioning factors

`build.sh <repo_root> <data_dir>` builds date-keyed Cboe volatility, ETF variance-risk-premium, and
futures-only CFTC positioning features. It does not score features against returns. ETF prices are joined
by their UTC session date; an ETF has no row before its first observed session. Market-wide features occur
only on the `*` row. ETF-specific implied-volatility mappings are VXN for XLK/QQQ, RVX for IWM, GVZ for
GLD, OVX for USO/XLE, and VIX otherwise. VRP is blank for TLT and HYG.

`download.sh` normalizes the annual CFTC archives into `raw/cot_tff.csv` and `raw/cot_disagg.csv`. Both
put the Tuesday report date (ISO) first, then CFTC contract market code, trader class, long, short and
open interest. TFF rows include asset managers and leveraged funds; disaggregated rows include managed
money. All are futures-only. Contract matching uses these CFTC contract market codes:

| Market | Contract market code(s) | Source class | ETF rows |
|---|---|---|---|
| S&P 500 | `13874A` E-mini; `13874+` consolidated where present | TFF | SPY and all 11 sectors |
| Nasdaq-100 | `20974+` consolidated | TFF | QQQ, XLK |
| Russell 2000 | `239742` E-mini | TFF | IWM |
| 10-year Treasury note | `043602` | TFF | TLT, XLU, XLRE |
| Treasury bond | `020601` | TFF | TLT, XLU, XLRE |
| VIX | `1170E1` | TFF | all ETFs |
| WTI crude oil | `06765A` financial WTI | Disaggregated, managed money | USO, XLE |
| Gold | `088691` COMEX | Disaggregated, managed money | GLD |

Normal release availability is Friday 15:30 America/New_York, so the report is usable on Friday's session.
When a federal holiday falls in the Monday–Friday report week, availability is conservatively moved to the
following Monday session, or Tuesday if that Monday is a holiday. For the 2018–19 shutdown, reports dated
2018-12-22 through 2019-01-25 are held until 2019-03-04, a conservative date after the announced catch-up
publication sequence. For the 2025 shutdown, exact CFTC catch-up dates are used from its published tables;
the 2025 schedule was accelerated on December 9. Sources: [2018–19 CFTC schedule](https://www.cftc.gov/PressRoom/PressReleases/7864-19),
[2025 schedule](https://www.cftc.gov/PressRoom/PressReleases/9147-25).

Cboe index closes are assumed published by 16:15 ET and available before the protocol's 17:00 cutoff;
FRED CSV retrieval happens later but carries the original close date. This timing assumption is not a
claim that FRED itself publishes intraday. FINRA short volume remains excluded because its terms prohibit
bulk harvesting and predictive analytics. SEC fails-to-deliver remains excluded because automated access
requires contact details.

No feature has been scored. Prior directions and definitions are in the generated `dictionary.tsv`.
