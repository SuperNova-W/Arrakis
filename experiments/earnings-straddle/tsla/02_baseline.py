"""Step 1: Plain-English baseline check on TSLA straddles (2021-2024 development data ONLY).

Never reads 2025-2026H1 outcomes. Writes results_baseline_dev.csv.
"""
import os
import numpy as np
import pandas as pd

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, "../../../backend/data/options/tsla/straddles.parquet")


def boot_ci(vals: np.ndarray, months: np.ndarray, reps: int = 4000) -> tuple[float, float]:
    """Month-resampled 95% confidence interval so overlapping trades do not fake precision."""
    if len(vals) == 0:
        return (np.nan, np.nan)
    rng = np.random.default_rng(0)
    um, idx = np.unique(months, return_inverse=True)
    if len(um) < 2:
        return (np.nan, np.nan)
    s = np.bincount(idx, vals)
    n = np.bincount(idx)
    draws = rng.integers(0, len(um), (reps, len(um)))
    m = s[draws].sum(1) / n[draws].sum(1)
    lo, hi = np.percentile(m, [2.5, 97.5])
    return float(lo), float(hi)


def one_open(df: pd.DataFrame, exit_col: str = "xd") -> pd.DataFrame:
    """Keep at most one open trade at a time (earliest signal wins; for same day, closest to 30 DTE)."""
    d = df.assign(dte_dist=(df["dte"] - 30).abs()).sort_values(["f_d", "dte_dist"], kind="stable")
    keep, free = [], pd.Timestamp(0)
    for r in d.itertuples():
        if r.f_d >= free:
            keep.append(r.Index)
            free = getattr(r, exit_col)
    return df.loc[keep].copy()


def summarize(label: str, df: pd.DataFrame, ret_col: str, exit_col: str = "xd", dedup: bool = True) -> dict:
    sub = df[df[ret_col].notna()].copy()
    if dedup:
        sub = one_open(sub, exit_col)
    if not len(sub):
        return {"group": label, "trades": 0}
    mo = sub["f_d"].dt.to_period("M").astype(str).values
    v = sub[ret_col].values
    lo, hi = boot_ci(v, mo)
    m_avg = sub.groupby(mo)[ret_col].mean()
    return {
        "group": label,
        "trades": len(sub),
        "win_pct": round((v > 0).mean() * 100, 1),
        "avg_pct": round(v.mean() * 100, 1),
        "ci_lo": round(lo * 100, 1),
        "ci_hi": round(hi * 100, 1),
        "worst_trade_pct": round(v.min() * 100, 1),
        "worst_month_pct": round(m_avg.min() * 100, 1),
        "med_spread_pct": round(sub["f_spread_pct"].median() * 100, 2),
        "real_div_iv": round(sub["real_over_iv"].mean(), 3),
    }


def main() -> None:
    st = pd.read_parquet(DATA)
    # STRICT DEV PERIOD: 2021-01-01 to 2024-12-31 (expiries <= 2024-12-31)
    dev = st[(st["d"] >= "2021-01-01") & (st["d"] <= "2024-12-31") & (st["x"] <= "2024-12-31") & st["f_d"].notna()].copy()
    dev = dev[dev["f_spread_pct"] <= 0.25].copy()
    print(f"TSLA dev dataset: {len(dev)} filled straddles ({dev.d.min().date()} -> {dev.d.max().date()})")
    print(f"Sources: {dev.src.value_counts().to_dict()}\n")

    # Table A: Buy ATM straddle (1 open trade at a time), by DTE bucket & earnings
    rows_a = [
        summarize("Buy 5-14 DTE (all)", dev[dev["dte"].between(5, 14)], "buy_ret"),
        summarize("Buy 15-45 DTE (all)", dev[dev["dte"].between(15, 45)], "buy_ret"),
        summarize("Buy 46-75 DTE (all)", dev[dev["dte"].between(46, 75)], "buy_ret"),
        summarize("Buy 15-45 DTE (ordinary)", dev[dev["dte"].between(15, 45) & (dev["has_earnings"] == 0)], "buy_ret"),
        summarize("Buy 15-45 DTE (earnings)", dev[dev["dte"].between(15, 45) & (dev["has_earnings"] == 1)], "buy_ret"),
    ]
    print("=== A. BUY ATM STRADDLE (1 open trade at a time, after next-session ask + $0.65/leg) ===")
    ta = pd.DataFrame(rows_a)
    print(ta.to_string(index=False))

    # Table B: Year-by-year (all 15-45 DTE filled straddles, to check regime consistency)
    print("\n=== B. BUY 15-45 DTE BY YEAR (all straddles avg, shows bull vs bear) ===")
    rows_b = []
    for y in sorted(dev["d"].dt.year.unique()):
        sub = dev[dev["dte"].between(15, 45) & (dev["d"].dt.year == y)]
        rows_b.append(summarize(f"Year {y} (all rows)", sub, "buy_ret", dedup=False))
    tb = pd.DataFrame(rows_b)
    print(tb.to_string(index=False))

    # Table C: Earnings-specific (1 trade per quarterly report: shortest expiry >= 5 DTE that includes report, bought 3-7 days before)
    er_sub = dev[(dev["has_earnings"] == 1) & (dev["d2e"].between(1, 7)) & (dev["dte"].between(5, 21))].copy()
    er_pick = er_sub.sort_values(["first_pre_d", "dte", "d"], ascending=[True, True, False]).groupby("first_pre_d").head(1)
    rows_c = [
        summarize("Earnings: hold to expiry (1/qtr)", er_pick, "buy_ret", dedup=False),
        summarize("Earnings: sell BEFORE report (1/qtr)", er_pick, "pre_earn_ret", exit_col="pe_d", dedup=False),
    ]
    print("\n=== C. EARNINGS-ONLY CHECK (1 straddle per report, entered <=7d before) ===")
    tc = pd.DataFrame(rows_c)
    print(tc.to_string(index=False))

    # Table D: Defined-risk selling (ATM iron butterfly, wings ~1.2x expected move)
    rows_d = [
        summarize("Sell IronFly 15-45 DTE (all)", dev[dev["dte"].between(15, 45)], "ib_ret_on_risk"),
        summarize("Sell IronFly 15-45 DTE (ordinary)", dev[dev["dte"].between(15, 45) & (dev["has_earnings"] == 0)], "ib_ret_on_risk"),
        summarize("Sell IronFly 15-45 DTE (earnings)", dev[dev["dte"].between(15, 45) & (dev["has_earnings"] == 1)], "ib_ret_on_risk"),
    ]
    print("\n=== D. DEFINED-RISK SELLING (Iron Butterfly, % of max possible loss, 4 legs) ===")
    td = pd.DataFrame(rows_d)
    print(td.to_string(index=False))

    # Table E: Data source comparison inside dev (DoltHub vs Theta)
    print("\n=== E. HYBRID DATA SOURCE QUALITY (dev period) ===")
    te = dev.groupby("src").agg(
        straddles=("id", "size"),
        days=("d", "nunique"),
        first_d=("d", lambda s: str(s.min().date())),
        last_d=("d", lambda s: str(s.max().date())),
        med_spread_pct=("f_spread_pct", lambda s: round(s.median() * 100, 2)),
        ib_available=("ib_ret_on_risk", lambda s: int(s.notna().sum())),
    ).reset_index()
    print(te.to_string(index=False))

    out = pd.concat([
        ta.assign(section="A_buy_dte"),
        tb.assign(section="B_by_year"),
        tc.assign(section="C_earnings"),
        td.assign(section="D_ironfly"),
    ], ignore_index=True)
    out.to_csv(os.path.join(HERE, "results_baseline_dev.csv"), index=False)
    print("\nSaved -> results_baseline_dev.csv")


if __name__ == "__main__":
    main()
