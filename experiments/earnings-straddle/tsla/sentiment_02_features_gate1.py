"""TSLA Sentiment Pipeline — Stage 3 (Daily Aggregation & Causal Z-Score) & Gate 1 Sanity Check.

Builds daily straddle-ready features per source (FNSPID and Finnhub normalized separately with
strictly causal rolling 60-trading-day z-scores, shift(1) = prior days only, zero future peeking):
  - Weighted by w = 1 + log(repost_count)
  - Per model (finbert, distilroberta, deberta_absa) + 3-model ensemble (ens):
      pol_mean, int_mean, pol_std (disagreement), max_pos, max_neg
  - Shared attention: buzz_raw = log1p(sum(repost_count)), n_unique = log1p(count)
  - Time decay: EMA(3d), EMA(20d), shock = EMA(3d) - EMA(20d) on pol_mean, int_mean, buzz_raw

Gate 1 ONLY (stops before any options ML!):
  1. Shows top 5 most positive & top 5 most negative cleaned FNSPID headlines per model (eyeball check!)
  2. Checks correlation with next 1-day and 5-day TSLA stock moves (r for polarity, |r| for intensity/buzz/disagreement/extremes)
  3. Compares FNSPID (+1 trading day) vs FNSPID (+2 calendar days) leakage check vs Finnhub (15:45 ET) vs 5-seed shuffled control!

All outputs stay strictly in git-ignored backend/data/options/tsla/ (never commit Finnhub results).
"""
import os
import numpy as np
import pandas as pd
from scipy.stats import spearmanr

HERE = os.path.dirname(os.path.abspath(__file__))
TSLA_DIR = os.path.abspath(os.path.join(HERE, "../../../backend/data/options/tsla"))
SCORED_PATH = os.path.join(TSLA_DIR, "news_scored_PRIVATE.parquet")
PRICES_PATH = os.path.join(TSLA_DIR, "prices.parquet")
TAGS = ("finbert", "distilroberta", "deberta_absa", "ens")


def agg_source_daily(df_src: pd.DataFrame, trading_days: pd.DatetimeIndex, date_col: str = "avail_d") -> pd.DataFrame:
    """Aggregate articles of one source onto every trading day in that source's span, then EMA + causal 60d z-score."""
    sub = df_src[df_src[date_col].notna()].copy()
    sub["w"] = 1.0 + np.log(sub["repost_count"].clip(lower=1).astype(float))
    d_min, d_max = sub[date_col].min(), sub[date_col].max()
    cal = trading_days[(trading_days >= d_min) & (trading_days <= d_max)]

    recs = []
    grouped = dict(tuple(sub.groupby(date_col)))
    for d in cal:
        g = grouped.get(d)
        row = {"d": d, "has_news": int(g is not None and len(g) > 0)}
        if g is None or len(g) == 0:
            row["n_unique"] = 0.0
            row["buzz_raw"] = 0.0
            for t in TAGS:
                row[f"{t}_pol_mean"] = np.nan
                row[f"{t}_int_mean"] = np.nan
                row[f"{t}_pol_std"] = np.nan
                row[f"{t}_max_pos"] = np.nan
                row[f"{t}_max_neg"] = np.nan
        else:
            w = g["w"].values
            ws = w.sum()
            row["n_unique"] = np.log1p(len(g))
            row["buzz_raw"] = np.log1p(g["repost_count"].sum())
            for t in TAGS:
                pol = g[f"{t}_pol"].values
                itn = g[f"{t}_int"].values
                pos = g[f"{t}_pos"].values
                neg = g[f"{t}_neg"].values
                pm = float(np.sum(w * pol) / ws)
                row[f"{t}_pol_mean"] = pm
                row[f"{t}_int_mean"] = float(np.sum(w * itn) / ws)
                row[f"{t}_pol_std"] = float(np.sqrt(np.sum(w * (pol - pm) ** 2) / ws)) if len(g) >= 2 else 0.0
                row[f"{t}_max_pos"] = float(np.max(pos))
                row[f"{t}_max_neg"] = float(np.max(neg))
        recs.append(row)

    out = pd.DataFrame(recs).sort_values("d").reset_index(drop=True)
    # Forward-fill quiet days only for EMA/tone memory; keep raw buzz/count as 0
    raw_cols = ["buzz_raw", "n_unique"]
    for t in TAGS:
        for m in ("pol_mean", "int_mean", "pol_std", "max_pos", "max_neg"):
            c = f"{t}_{m}"
            if m in ("pol_mean", "int_mean"):
                out[c] = out[c].ffill()
            raw_cols.append(c)

    # EMA(3d), EMA(20d), and shock = EMA(3d) - EMA(20d)
    ema_cols = []
    for base in ["buzz_raw"] + [f"{t}_pol_mean" for t in TAGS] + [f"{t}_int_mean" for t in TAGS]:
        e3 = out[base].ewm(halflife=3, min_periods=1).mean()
        e20 = out[base].ewm(halflife=20, min_periods=1).mean()
        out[f"{base}_ema3"] = e3
        out[f"{base}_ema20"] = e20
        out[f"{base}_shock"] = e3 - e20
        ema_cols.extend([f"{base}_ema3", f"{base}_ema20", f"{base}_shock"])

    # Strictly CAUSAL per-source rolling 60-trading-day z-score (shift(1) = PRIOR 60 days only!)
    z_targets = raw_cols + [c for c in ema_cols if c.endswith("_shock") or c.endswith("_ema3")]
    for c in z_targets:
        prior = out[c].shift(1)
        mu = prior.rolling(60, min_periods=15).mean()
        sd = prior.rolling(60, min_periods=15).std().replace(0, np.nan)
        out[f"{c}_z"] = ((out[c] - mu) / sd).clip(-5, 5)
    out["warmup_ok"] = np.arange(len(out)) >= 20
    return out


def print_eyeball_fnspid(scored: pd.DataFrame) -> None:
    """Print top 5 most positive & most negative cleaned FNSPID headlines per model (public data only!)."""
    fn = scored[scored["source"] == "fnspid"].copy()
    print("=== EYEBALL CHECK: CLEANED FNSPID TSLA ARTICLES ===")
    for t in ("finbert", "distilroberta", "deberta_absa"):
        print(f"\n--- {t}: TOP 5 MOST POSITIVE ---")
        for r in fn.nlargest(5, f"{t}_pol").itertuples():
            print(f"  pos={getattr(r, f'{t}_pos'):.2f} neg={getattr(r, f'{t}_neg'):.2f} neu={getattr(r, f'{t}_neu'):.2f} | {r.headline[:88]}")
        print(f"--- {t}: TOP 5 MOST NEGATIVE ---")
        for r in fn.nsmallest(5, f"{t}_pol").itertuples():
            print(f"  pos={getattr(r, f'{t}_pos'):.2f} neg={getattr(r, f'{t}_neg'):.2f} neu={getattr(r, f'{t}_neu'):.2f} | {r.headline[:88]}")


def check_stock_moves(daily: pd.DataFrame, px: pd.DataFrame, label: str) -> pd.DataFrame:
    """Correlate causal daily sentiment z-scores with NEXT 1-day and 5-day TSLA stock moves (r and |r|)."""
    p = px[["d", "adj_close"]].sort_values("d").copy()
    # Future returns STRICTLY after day d close (from close d -> close d+1 and close d+5)
    p["r1"] = np.log(p["adj_close"].shift(-1) / p["adj_close"])
    p["r5"] = np.log(p["adj_close"].shift(-5) / p["adj_close"])
    p["ar1"] = p["r1"].abs()
    p["ar5"] = p["r5"].abs()

    m = daily[daily["warmup_ok"]].merge(p[["d", "r1", "r5", "ar1", "ar5"]], on="d", how="inner").dropna(subset=["r1", "r5"])
    rng = np.random.default_rng(0)
    tests = []
    # Polarity tests -> signed return (r1, r5)
    for t in TAGS:
        tests.append((f"{t}_pol_mean_z", "r1", "dir_1d"))
        tests.append((f"{t}_pol_mean_z", "r5", "dir_5d"))
        tests.append((f"{t}_pol_mean_shock_z", "r1", "dir_shock_1d"))
        tests.append((f"{t}_pol_mean_shock_z", "r5", "dir_shock_5d"))
        # Volatility/magnitude tests -> absolute move (|r1|, |r5|)
        tests.append((f"{t}_int_mean_z", "ar1", "vol_int_1d"))
        tests.append((f"{t}_int_mean_z", "ar5", "vol_int_5d"))
        tests.append((f"{t}_pol_std_z", "ar1", "vol_disagree_1d"))
        tests.append((f"{t}_max_pos_z", "ar1", "vol_maxpos_1d"))
        tests.append((f"{t}_max_neg_z", "ar1", "vol_maxneg_1d"))
    tests.extend([
        ("buzz_raw_z", "ar1", "vol_buzz_1d"),
        ("buzz_raw_z", "ar5", "vol_buzz_5d"),
        ("buzz_raw_shock_z", "ar1", "vol_buzzshock_1d"),
    ])

    rows = []
    for col, tgt, kind in tests:
        sub = m[[col, tgt]].dropna()
        if len(sub) < 20 or sub[col].std() < 1e-9:
            continue
        sp = spearmanr(sub[col].values, sub[tgt].values)
        # 5-seed shuffled control (expected ~0)
        shuf = [spearmanr(rng.permutation(sub[col].values), sub[tgt].values).statistic for _ in range(5)]
        rows.append({
            "dataset": label,
            "feature": col,
            "target": tgt,
            "kind": kind,
            "n_days": len(sub),
            "spearman": round(float(sp.statistic), 3),
            "p_val": round(float(sp.pvalue), 3),
            "shuf_mean": round(float(np.mean(shuf)), 3),
        })
    return pd.DataFrame(rows)


def main():
    scored = pd.read_parquet(SCORED_PATH)
    px = pd.read_parquet(PRICES_PATH)
    trading_days = pd.DatetimeIndex(sorted(pd.to_datetime(px["d"]).unique()))

    print("Building strictly causal daily features (60d rolling z-score, shift(1))...", flush=True)
    fn_daily = agg_source_daily(scored[scored["source"] == "fnspid"], trading_days, "avail_d").assign(source="fnspid")
    fn_daily_l2 = agg_source_daily(scored[scored["source"] == "fnspid"], trading_days, "avail_d_lag2").assign(source="fnspid_lag2")
    fh_daily = agg_source_daily(scored[scored["source"] == "finnhub"], trading_days, "avail_d").assign(source="finnhub")

    combined = pd.concat([fn_daily, fh_daily], ignore_index=True)
    combined.to_parquet(os.path.join(TSLA_DIR, "news_daily_PRIVATE.parquet"), index=False)
    fn_daily_l2.to_parquet(os.path.join(TSLA_DIR, "news_daily_lag2_PRIVATE.parquet"), index=False)

    print(f"   fnspid (+1td): {len(fn_daily)} trading days ({fn_daily.warmup_ok.sum()} post-warmup)")
    print(f"   fnspid (+2cd): {len(fn_daily_l2)} trading days ({fn_daily_l2.warmup_ok.sum()} post-warmup)")
    print(f"   finnhub (15:45 ET): {len(fh_daily)} trading days ({fh_daily.warmup_ok.sum()} post-warmup)\n")

    print_eyeball_fnspid(scored)

    print("\n=== GATE 1: NEXT 1-DAY & 5-DAY TSLA STOCK MOVE SANITY CHECK ===")
    g1 = pd.concat([
        check_stock_moves(fn_daily, px, "fnspid_td1"),
        check_stock_moves(fn_daily_l2, px, "fnspid_cd2"),
        check_stock_moves(fh_daily, px, "finnhub_1545_PRIV"),
    ], ignore_index=True)
    out_csv = os.path.join(TSLA_DIR, "gate1_summary_PRIVATE.csv")
    g1.to_csv(out_csv, index=False)

    # Print key rows: ens + best single-model comparison + buzz (compact, readable)
    print("\n--- DIRECTION (polarity z-score -> signed return r1, r5) ---")
    dtab = g1[g1["kind"].isin(["dir_1d", "dir_5d", "dir_shock_1d"])]
    print(dtab.pivot_table(index=["dataset", "kind"], columns="feature", values="spearman").round(3).to_string())

    print("\n--- VOLATILITY / MOVE SIZE (intensity, disagreement, extremes, buzz -> |r1|, |r5|) ---")
    vtab = g1[g1["kind"].isin(["vol_int_1d", "vol_disagree_1d", "vol_maxneg_1d", "vol_maxpos_1d", "vol_buzz_1d", "vol_buzzshock_1d"])]
    print(vtab[["dataset", "feature", "target", "n_days", "spearman", "p_val", "shuf_mean"]].to_string(index=False))

    print(f"\n--- STRONGEST SIGNALS ACROSS ALL TESTS (|spearman| >= 0.12) ---")
    strong = g1[g1["spearman"].abs() >= 0.12].sort_values("spearman", key=np.abs, ascending=False)
    print(strong.to_string(index=False) if len(strong) else "  (none with |spearman| >= 0.12)")
    print(f"\nSaved -> {out_csv}")


if __name__ == "__main__":
    main()
