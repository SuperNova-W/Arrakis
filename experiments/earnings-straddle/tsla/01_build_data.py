"""Step 0: Build the clean, TSLA-only hybrid dataset (DoltHub 2021-01..2023-05 + Theta 2023-06..2026-06).

Safety & honesty rules:
- Reads NO data on or after 2026-07-01 (sealed final test period).
- Fixes TSLA's 2020-08-31 split (5:1, listed as 4:1 in split.csv) and verified 2022-08-25 split (3:1).
- Restores TSLA's missing Q4 2021 earnings date (2022-01-26, After market close).
- Every option is filled at the NEXT quoted session (<= 4 days later), split-adjusted.
- Output stays local in backend/data/options/tsla/ (git-ignored; never commit Theta quotes).
"""
import os
import duckdb
import numpy as np
import pandas as pd

HERE = os.path.dirname(os.path.abspath(__file__))
OPT = os.path.abspath(os.path.join(HERE, "../../../backend/data/options"))
OUT = os.path.join(OPT, "tsla")
os.makedirs(OUT, exist_ok=True)

SEALED = "2026-07-01"
THETA_START = "2023-06-01"
FEE_PER_LEG = 0.0065  # $0.65 / contract = $0.0065 / share

# Verified TSLA splits (override split.csv where 2020-08-31 is wrongly listed as 4:1)
TSLA_SPLITS = [
    ("2020-08-31", 5.0),
    ("2022-08-25", 3.0),
]

# Missing from DoltHub earnings_calendar.csv (verified via tesla.com press release)
MISSING_EARNINGS = [
    ("2022-01-26", "After market close"),
]


def build_prices_and_earnings(con: duckdb.DuckDBPyConnection) -> tuple[pd.DataFrame, pd.DataFrame]:
    print("1) Building TSLA daily prices & earnings calendar...", flush=True)
    px = con.execute(f"""
        select date as d, open, high, low, close, volume::double as volume
        from '{OPT}/parquet/ohlcv.parquet'
        where act_symbol = 'TSLA' and date < '{SEALED}' and close > 0
        order by date
    """).df()
    px["d"] = pd.to_datetime(px["d"])
    assert (px["d"] < SEALED).all()

    # Apply verified split factors
    split_map = {pd.Timestamp(dt): fac for dt, fac in TSLA_SPLITS}
    px["split_f"] = px["d"].map(split_map).fillna(1.0)
    px["cf"] = px["split_f"].cumprod()  # cumulative factor: price_today * cf = split-forward equivalent
    px["adj_close"] = px["close"] * px["cf"]
    px["r"] = np.log(px["adj_close"] / px["adj_close"].shift(1))

    # Sanity check: split-adjusted return on 2020-08-31 should be ~+12.6% (not -10%!), and 2022-08-25 ~-0.35%
    r_2020 = px.loc[px["d"] == "2020-08-31", "r"].iloc[0]
    r_2022 = px.loc[px["d"] == "2022-08-25", "r"].iloc[0]
    assert abs(np.exp(r_2020) - 1 - 0.1257) < 0.005, f"Unexpected 2020-08-31 return: {r_2020}"
    assert abs(np.exp(r_2022) - 1 + 0.0035) < 0.005, f"Unexpected 2022-08-25 return: {r_2022}"

    # Realized volatility (annualized) and momentum (strictly backward-looking)
    px["rv5"] = px["r"].rolling(5).apply(lambda x: np.sqrt(np.mean(x * x)), raw=True) * np.sqrt(252)
    px["rv21"] = px["r"].rolling(21).apply(lambda x: np.sqrt(np.mean(x * x)), raw=True) * np.sqrt(252)
    px["rv63"] = px["r"].rolling(63).apply(lambda x: np.sqrt(np.mean(x * x)), raw=True) * np.sqrt(252)
    px["ret5"] = px["r"].rolling(5).sum()
    px["ret21"] = px["r"].rolling(21).sum()
    px["ret63"] = px["r"].rolling(63).sum()
    px["vsurge"] = px["volume"].rolling(5).mean() / px["volume"].rolling(63).mean()

    # Macro context: VIX (causal join by date)
    vix = con.execute(f"""
        select "DATE"::date as d, "CLOSE"::double as vix
        from read_csv('{OPT}/macro/VIX.csv', header=true)
        where "DATE"::date < '{SEALED}'
        order by 1
    """).df()
    vix["d"] = pd.to_datetime(vix["d"])
    vix["vix_rel"] = vix["vix"] / vix["vix"].rolling(252, min_periods=20).mean()
    vix["vix_ch5"] = np.log(vix["vix"] / vix["vix"].shift(5))
    px = pd.merge_asof(px.sort_values("d"), vix.sort_values("d"), on="d", direction="backward")

    # Earnings calendar (add missing 2022-01-26)
    er = con.execute(f"""
        select date as ed, "when" as timing
        from read_csv('{OPT}/parquet/earnings_calendar.csv', header=true)
        where act_symbol = 'TSLA' and date between '2020-01-01' and '2026-06-30'
        order by date
    """).df()
    er["ed"] = pd.to_datetime(er["ed"])
    extra = pd.DataFrame([{"ed": pd.Timestamp(d), "timing": t} for d, t in MISSING_EARNINGS])
    er = pd.concat([er, extra], ignore_index=True).drop_duplicates("ed").sort_values("ed").reset_index(drop=True)
    assert er["timing"].notna().all(), "Found TSLA earnings with unknown timing!"

    # Map each earnings announcement to the first trading session that reacts to it
    trading_days = px["d"].values
    react_dates = []
    prev_dates = []
    for row in er.itertuples():
        ed = row.ed.to_datetime64()
        if str(row.timing).startswith("After"):
            idx = np.searchsorted(trading_days, ed, side="right")
            prev_idx = idx - 1  # close on report day itself (before release)
        else:
            idx = np.searchsorted(trading_days, ed, side="left")
            prev_idx = idx - 1
        assert idx < len(trading_days) and prev_idx >= 0, f"Earnings out of range: {row.ed}"
        react_dates.append(pd.Timestamp(trading_days[idx]))
        prev_dates.append(pd.Timestamp(trading_days[prev_idx]))
    er["react_d"] = react_dates
    er["pre_d"] = prev_dates

    px.to_parquet(os.path.join(OUT, "prices.parquet"), index=False)
    er.to_parquet(os.path.join(OUT, "earnings.parquet"), index=False)
    print(f"   prices: {len(px)} days ({px.d.min().date()} -> {px.d.max().date()}), earnings: {len(er)} reports", flush=True)
    return px, er


def build_quotes(con: duckdb.DuckDBPyConnection) -> pd.DataFrame:
    print("2) Building hybrid TSLA option quotes (DoltHub + Theta)...", flush=True)
    # DoltHub: 2021-01-01 to 2023-05-31 (exclude sealed expiries just in case)
    con.execute(f"""
        copy (
            select date as d, expiration as x, strike::double as k,
                   (call_put = 'Call') as cl, bid::double as bid, ask::double as ask,
                   'dolthub' as src
            from read_parquet('{OPT}/parquet/chain_202[123].parquet')
            where act_symbol = 'TSLA'
              and date >= '2021-01-01' and date < '{THETA_START}'
              and expiration < '{SEALED}'
              and expiration - date between 1 and 75
              and bid > 0 and ask >= bid
            union all
            select d, x, k::double as k, cl, bid::double as bid, ask::double as ask,
                   'theta' as src
            from read_parquet('{OPT}/theta/eod/202[3456]-*_TSLA.parquet')
            where d >= '{THETA_START}' and d < '{SEALED}'
              and x < '{SEALED}'
              and x - d between 1 and 75
              and bid > 0 and ask >= bid
            order by 1, 2, 3, 4
        ) to '{OUT}/quotes.parquet' (compression zstd)
    """)
    stats = con.execute(f"""
        select src, count(*) n_quotes, count(distinct d) n_days,
               min(d)::varchar d0, max(d)::varchar d1, max(x)::varchar x_max
        from '{OUT}/quotes.parquet' group by 1 order by 1
    """).df()
    print(stats.to_string(index=False), flush=True)
    assert (pd.to_datetime(stats["x_max"]) < SEALED).all(), "Sealed expiry leaked into quotes.parquet!"
    return stats


def build_straddles(con: duckdb.DuckDBPyConnection, px: pd.DataFrame, er: pd.DataFrame) -> pd.DataFrame:
    print("3) Building ATM straddles + defined-risk iron butterflies + next-session fills...", flush=True)
    con.register("px_tbl", px[["d", "close", "cf", "adj_close", "rv5", "rv21", "rv63", "ret5", "ret21", "ret63", "vsurge", "vix", "vix_rel", "vix_ch5"]])
    con.register("er_tbl", er[["ed", "react_d", "pre_d"]])

    # Trading session counter for accurate annualized IV
    cal_df = px[["d"]].copy()
    cal_df["sess_i"] = np.arange(len(cal_df), dtype=np.int32)
    con.register("cal_tbl", cal_df)

    # One ATM straddle per (d, x) using put-call parity forward price F = k + (call_mid - put_mid)
    st = con.execute(f"""
        with q as (
            select d, x, k, cl, bid, ask, (bid+ask)/2 as mid, src
            from '{OUT}/quotes.parquet'
            where x - d between 5 and 75
        ),
        pairs as (
            select c.d, c.x, c.k, c.src,
                   c.bid as c_bid, c.ask as c_ask, p.bid as p_bid, p.ask as p_ask,
                   c.bid + p.bid as bid, c.ask + p.ask as ask,
                   (c.bid + p.bid + c.ask + p.ask)/2 as mid,
                   (c.ask - c.bid + p.ask - p.bid) as spread,
                   c.k + (c.mid - p.mid) as fwd,
                   abs(c.mid - p.mid) as cp_diff
            from q c
            join q p on p.d = c.d and p.x = c.x and p.k = c.k and c.cl and not p.cl
        ),
        atm as (
            select d, x,
                   arg_min(k, (round(cp_diff, 4), k)) as k,
                   arg_min(src, (round(cp_diff, 4), k)) as src,
                   arg_min(bid, (round(cp_diff, 4), k)) as bid,
                   arg_min(ask, (round(cp_diff, 4), k)) as ask,
                   arg_min(mid, (round(cp_diff, 4), k)) as mid,
                   arg_min(spread, (round(cp_diff, 4), k)) as spread,
                   arg_min(fwd, (round(cp_diff, 4), k)) as fwd
            from pairs
            group by 1, 2
        ),
        enriched as (
            select a.*, p.close, p.cf, p.adj_close,
                   p.rv5, p.rv21, p.rv63, p.ret5, p.ret21, p.ret63, p.vsurge,
                   p.vix, p.vix_rel, p.vix_ch5,
                   (a.x - a.d) as dte,
                   (cx.sess_i - cd.sess_i) as ns,
                   -- expiry close (strictly <= x; TSLA trades every session, verify below)
                   (select arg_max(adj_close, d) from px_tbl z where z.d <= a.x) as exp_adj_close,
                   (select max(d) from px_tbl z where z.d <= a.x) as xd,
                   -- earnings flags (strictly using calendar dates)
                   (select count(*) from er_tbl e where e.react_d > a.d and e.react_d <= a.x) as ne,
                   (select min(e.react_d) from er_tbl e where e.react_d > a.d) as next_react_d,
                   (select min(e.pre_d) from er_tbl e where e.react_d > a.d and e.react_d <= a.x) as first_pre_d
            from atm a
            join px_tbl p on p.d = a.d
            join cal_tbl cd on cd.d = a.d
            asof join cal_tbl cx on cx.d <= a.x
        )
        select * from enriched
        where ns > 0
          and ask >= 0.20
          and mid > 0
          and spread / mid <= 0.25
          and abs(ln(fwd / close)) <= 0.03
          and xd >= x - 4
        order by d, x
    """).df()

    for col in ("d", "x", "xd", "next_react_d", "first_pre_d"):
        st[col] = pd.to_datetime(st[col])

    # Derived point-in-time features
    st["spread_pct"] = st["spread"] / st["mid"]
    st["iv_move"] = (st["mid"] / 0.7979) / st["fwd"]
    st["iv_ann"] = st["iv_move"] / np.sqrt(st["ns"] / 252.0)
    st["iv_over_rv21"] = st["iv_ann"] / st["rv21"]
    st["iv_over_rv63"] = st["iv_ann"] / st["rv63"]
    st["iv_over_rv5"] = st["iv_ann"] / st["rv5"]
    st["has_earnings"] = (st["ne"] > 0).astype(int)
    st["d2e"] = (st["next_react_d"] - st["d"]).dt.days.clip(upper=100).fillna(100)

    # Same-day term-structure slope (this expiry IV / daily mean IV across 5-75 DTE expiries)
    day_iv = st.groupby("d")["iv_ann"].transform("mean")
    st["term_ratio"] = st["iv_ann"] / day_iv

    # Causal 252-day IV rank (based on daily mean TSLA 15-45 DTE IV, shifted by 0 = known at close of d)
    daily_iv = (
        st[(st["dte"] >= 15) & (st["dte"] <= 45)]
        .groupby("d")["iv_ann"]
        .median()
        .sort_index()
    )
    iv_rank = daily_iv.rolling(252, min_periods=40).apply(
        lambda w: (w[-1] - w.min()) / max(w.max() - w.min(), 1e-6), raw=True
    )
    st["iv_rank252"] = st["d"].map(iv_rank)

    # Expiry settlement in signal-day share units (split-adjusted!)
    st["st_exp"] = st["exp_adj_close"] / st["cf"]
    st["real_move"] = np.abs(np.log(st["st_exp"] / st["fwd"]))
    st["real_over_iv"] = st["real_move"] / st["iv_move"]

    # Join NEXT quoted session (<= 4 days later) for honest entry fill, split-adjusted!
    st["id"] = np.arange(len(st), dtype=np.int32)
    con.register("st_tbl", st[["id", "d", "x", "k", "cf", "first_pre_d", "mid"]])

    fills = con.execute(f"""
        with cand as (
            select s.id, q.d as fd, p.cf / s.cf as sp,
                   q.bid as leg_bid, q.ask as leg_ask, q.cl
            from st_tbl s
            join px_tbl p on p.d > s.d and p.d <= s.d + interval 4 day
            join '{OUT}/quotes.parquet' q
              on q.d = p.d and q.x = s.x
             and round(q.k * 100)::bigint = round(s.k * s.cf / p.cf * 100)::bigint
        ),
        pairs as (
            select id, fd, any_value(sp) as sp,
                   sum(leg_bid) as f_bid, sum(leg_ask) as f_ask
            from cand
            group by id, fd
            having count(*) = 2
        ),
        first_fill as (
            select id,
                   arg_min(fd, fd) as f_d,
                   arg_min(sp, fd) as f_sp,
                   arg_min(f_bid, fd) as f_bid,
                   arg_min(f_ask, fd) as f_ask
            from pairs
            group by id
        )
        select * from first_fill
    """).df()
    fills["f_d"] = pd.to_datetime(fills["f_d"])
    st = st.merge(fills, on="id", how="left")

    # Convert fill bid/ask back into signal-day share units
    st["f_bid_adj"] = st["f_bid"] * st["f_sp"]
    st["f_ask_adj"] = st["f_ask"] * st["f_sp"]
    st["f_mid_adj"] = 0.5 * (st["f_bid_adj"] + st["f_ask_adj"])
    st["f_spread_pct"] = (st["f_ask_adj"] - st["f_bid_adj"]) / st["f_mid_adj"]

    # Pre-earnings exit quote (last quoted session strictly on or before first_pre_d, after f_d)

    st_pre = st[st["first_pre_d"].notna() & st["f_d"].notna() & (st["first_pre_d"] > st["f_d"])][
        ["id", "x", "k", "cf", "f_d", "first_pre_d"]
    ].copy()
    if len(st_pre):
        con.register("st_pre_tbl", st_pre)
        pe = con.execute(f"""
            with cand as (
                select s.id, q.d as pe_d, p.cf / s.cf as sp, q.bid as leg_bid
                from st_pre_tbl s
                join px_tbl p on p.d > s.f_d and p.d <= s.first_pre_d
                join '{OUT}/quotes.parquet' q
                  on q.d = p.d and q.x = s.x
                 and round(q.k * 100)::bigint = round(s.k * s.cf / p.cf * 100)::bigint
            ),
            pairs as (
                select id, pe_d, any_value(sp) as sp, sum(leg_bid) as pe_bid
                from cand group by id, pe_d having count(*) = 2
            )
            select id, arg_max(pe_d, pe_d) as pe_d, arg_max(sp, pe_d) as pe_sp, arg_max(pe_bid, pe_d) as pe_bid
            from pairs group by id
        """).df()
        pe["pe_d"] = pd.to_datetime(pe["pe_d"])
        st = st.merge(pe, on="id", how="left")
        st["pe_bid_adj"] = st["pe_bid"] * st["pe_sp"]
    else:
        st["pe_d"] = pd.NaT
        st["pe_sp"] = np.nan
        st["pe_bid_adj"] = np.nan

    # Expiry payoff for ATM straddle (one exercise fee only if finishing ITM, 2 legs entry)
    st["payoff"] = np.abs(st["st_exp"] - st["k"])
    pay_net = np.maximum(st["payoff"] - FEE_PER_LEG * (st["payoff"] > 0), 0.0)
    buy_cost = st["f_ask_adj"] + 2 * FEE_PER_LEG
    sell_credit = st["f_bid_adj"] - 2 * FEE_PER_LEG
    st["buy_ret"] = pay_net / buy_cost - 1.0
    st["buy_ret_mid"] = st["payoff"] / st["f_mid_adj"] - 1.0
    st["sell_prem_ret"] = (sell_credit - st["payoff"]) / sell_credit  # uncapped, % of credit collected

    # Pre-earnings exit return (sell at bid before report)
    st["pre_earn_ret"] = np.where(
        st["pe_bid_adj"].notna(),
        (st["pe_bid_adj"] - 2 * FEE_PER_LEG) / buy_cost - 1.0,
        np.nan,
    )

    # Defined-risk IRON BUTTERFLY (sell ATM straddle, buy OTM call & put wings ~1.2 * iv_move away)
    # Filled on f_d (same next-session fill day as the straddle) with real quoted wings!
    st_ib = st[st["f_d"].notna()][["id", "f_d", "f_sp", "x", "k", "cf", "fwd", "iv_move", "st_exp", "f_bid_adj"]].copy()
    st_ib["k_call_target"] = st_ib["k"] * (1.0 + 1.2 * st_ib["iv_move"])
    st_ib["k_put_target"] = st_ib["k"] * (1.0 - 1.2 * st_ib["iv_move"])
    con.register("st_ib_tbl", st_ib)
    ib = con.execute(f"""
        with cq as (
            select s.id, q.k * s.f_sp as wk, q.ask * s.f_sp as w_ask, q.bid * s.f_sp as w_bid,
                   abs(q.k * s.f_sp - s.k_call_target) as dist
            from st_ib_tbl s
            join '{OUT}/quotes.parquet' q on q.d = s.f_d and q.x = s.x and q.cl
            where q.k * s.f_sp > s.k
        ),
        pq as (
            select s.id, q.k * s.f_sp as wk, q.ask * s.f_sp as w_ask, q.bid * s.f_sp as w_bid,
                   abs(q.k * s.f_sp - s.k_put_target) as dist
            from st_ib_tbl s
            join '{OUT}/quotes.parquet' q on q.d = s.f_d and q.x = s.x and not q.cl
            where q.k * s.f_sp < s.k
        ),
        bc as (select id, arg_min(wk, (dist, wk)) as cw_k, arg_min(w_ask, (dist, wk)) as cw_ask, arg_min(w_bid, (dist, wk)) as cw_bid from cq group by id),
        bp as (select id, arg_min(wk, (dist, wk)) as pw_k, arg_min(w_ask, (dist, wk)) as pw_ask, arg_min(w_bid, (dist, wk)) as pw_bid from pq group by id)
        select s.id, bc.cw_k, bc.cw_ask, bc.cw_bid, bp.pw_k, bp.pw_ask, bp.pw_bid
        from st_ib_tbl s
        join bc using(id) join bp using(id)
    """).df()
    st = st.merge(ib, on="id", how="left")

    # Iron butterfly cashflows at expiry (4 legs: $0.65 * 4 = $2.60/contract = $0.026/share)
    # Credit collected = ATM bid - call wing ask - put wing ask - 4-leg fee
    ib_credit = st["f_bid_adj"] - st["cw_ask"] - st["pw_ask"] - 4 * FEE_PER_LEG
    ib_width = np.maximum(st["cw_k"] - st["k"], st["k"] - st["pw_k"])
    ib_max_loss = ib_width - ib_credit
    # Long wings payoff offsets ATM short payoff
    wing_payoff = np.maximum(st["st_exp"] - st["cw_k"], 0.0) + np.maximum(st["pw_k"] - st["st_exp"], 0.0)
    ib_pnl = ib_credit - (st["payoff"] - wing_payoff)  # per share
    valid_ib = (ib_credit > 0.05) & (ib_max_loss > 0.05) & ((st["cw_ask"] - st["cw_bid"]) / np.maximum(0.5 * (st["cw_ask"] + st["cw_bid"]), 0.01) <= 0.35) & ((st["pw_ask"] - st["pw_bid"]) / np.maximum(0.5 * (st["pw_ask"] + st["pw_bid"]), 0.01) <= 0.35)
    st["ib_credit"] = np.where(valid_ib, ib_credit, np.nan)
    st["ib_max_loss"] = np.where(valid_ib, ib_max_loss, np.nan)
    st["ib_ret_on_risk"] = np.where(valid_ib, ib_pnl / ib_max_loss, np.nan)

    # Strict sanity / zero-leakage assertions
    assert (st["d"] < SEALED).all() and (st["x"] < SEALED).all() and (st["xd"] < SEALED).all()
    filled = st["f_d"].notna()
    assert (st.loc[filled, "f_d"] > st.loc[filled, "d"]).all(), "Fill date must be strictly after signal date!"
    assert (st.loc[filled, "f_d"] <= st.loc[filled, "x"]).all(), "Fill date past expiry!"

    st.to_parquet(os.path.join(OUT, "straddles.parquet"), index=False)
    print(f"   straddles: {len(st)} rows ({filled.sum()} next-session filled, {int(valid_ib.sum())} iron butterflies)", flush=True)
    return st


if __name__ == "__main__":
    con = duckdb.connect()
    con.execute("set memory_limit='3GB'; set threads=3;")
    px, er = build_prices_and_earnings(con)
    build_quotes(con)
    build_straddles(con, px, er)
    print("DONE ->", OUT)
