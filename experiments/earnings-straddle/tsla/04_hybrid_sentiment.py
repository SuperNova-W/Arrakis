"""Hybrid TSLA straddle pipeline: FinBERT news sentiment + XGBoost / SVR / Ridge (no Logistic Regression).

Compares on the EXACT same TSLA 15-45 DTE straddle rows:
  1. numbers_only      options/price/VIX/earnings features only
  2. sentiment_only    10 FinBERT headline sentiment features only
  3. hybrid            numbers + FinBERT sentiment features
  4. shuffled_control  numbers + TSLA's sentiment randomly shuffled across days (luck check)

Usage:
  python 04_hybrid_sentiment.py fnspid    # Public academic news (2022-05..2023-12, D+2 lag); saves results_hybrid_fnspid.csv
  python 04_hybrid_sentiment.py finnhub   # Private timestamped news (2026-01..2026-06, <2026-07-01); saves ONLY in git-ignored data folder!

Note on data privacy: Finnhub-derived results must NEVER be committed to the public repo.
"""
import os
import sys
import numpy as np
import pandas as pd
from scipy.stats import spearmanr
from sklearn.impute import SimpleImputer
from sklearn.linear_model import Ridge
from sklearn.pipeline import make_pipeline
from sklearn.preprocessing import StandardScaler
from sklearn.svm import SVR
import xgboost as xgb

HERE = os.path.dirname(os.path.abspath(__file__))
OPT = os.path.abspath(os.path.join(HERE, "../../../backend/data/options"))
TSLA_DATA = os.path.join(OPT, "tsla/straddles.parquet")
FNSPID_SCORES = os.path.join(OPT, "anytime/fnspid_scores.parquet")
FINNHUB_SCORES = os.path.join(OPT, "anytime/finnhub_scores.parquet")
PRIVATE_OUT = os.path.join(OPT, "tsla/results_hybrid_finnhub_PRIVATE.csv")
PUBLIC_OUT = os.path.join(HERE, "results_hybrid_fnspid.csv")

NUM_FEATURES = [
    "dte", "iv_ann", "rv5", "rv21", "rv63",
    "iv_over_rv21", "iv_over_rv63", "iv_over_rv5",
    "term_ratio", "iv_rank252", "ret5", "ret21",
    "vsurge", "vix", "vix_rel", "vix_ch5",
    "spread_pct", "has_earnings", "d2e",
]

SENT_FEATURES = [
    "sent_cnt_3d", "sent_cnt_30d", "sent_cnt_ratio",
    "sent_mean_3d", "sent_mean_7d", "sent_mean_30d",
    "sent_shift", "sent_min_7d", "sent_max_7d", "sent_abs_3d",
]

BUY_THRESHOLD = 0.05


def build_daily_sentiment(scores_path: str, days: pd.DatetimeIndex, lag_days: int = 0) -> pd.DataFrame:
    """Aggregate TSLA FinBERT headline scores into strictly causal daily features.

    scores_path has columns: s, nd, score (positive - negative).
    lag_days=2 for date-only FNSPID news (a story dated D is usable from D+2 onward).
    lag_days=0 for timestamped Finnhub news (nd is already the first session opening after publication).
    """
    r = pd.read_parquet(scores_path, columns=["s", "nd", "score"])
    r = r[r["s"] == "TSLA"].copy()
    r["avail_d"] = pd.to_datetime(r["nd"]).dt.normalize() + pd.Timedelta(days=lag_days)
    r["abs_score"] = r["score"].abs()

    # Daily aggregates
    g = r.groupby("avail_d").agg(
        cnt=("score", "size"),
        sum_s=("score", "sum"),
        sum_abs=("abs_score", "sum"),
        min_s=("score", "min"),
        max_s=("score", "max"),
    )
    all_cal = pd.date_range(min(g.index.min(), days.min()), days.max(), freq="D")
    g = g.reindex(all_cal).fillna({"cnt": 0.0, "sum_s": 0.0, "sum_abs": 0.0})

    out = pd.DataFrame(index=all_cal)
    out["sent_cnt_3d"] = g["cnt"].rolling(3, min_periods=1).sum()
    out["sent_cnt_30d"] = g["cnt"].rolling(30, min_periods=1).sum()
    out["sent_cnt_ratio"] = out["sent_cnt_3d"] / (out["sent_cnt_30d"] / 10.0 + 1.0)

    s3 = g["sum_s"].rolling(3, min_periods=1).sum()
    s7 = g["sum_s"].rolling(7, min_periods=1).sum()
    s30 = g["sum_s"].rolling(30, min_periods=1).sum()
    c7 = g["cnt"].rolling(7, min_periods=1).sum()
    a3 = g["sum_abs"].rolling(3, min_periods=1).sum()

    out["sent_mean_3d"] = s3 / out["sent_cnt_3d"].replace(0, np.nan)
    out["sent_mean_7d"] = s7 / c7.replace(0, np.nan)
    out["sent_mean_30d"] = s30 / out["sent_cnt_30d"].replace(0, np.nan)
    out["sent_shift"] = out["sent_mean_3d"] - out["sent_mean_30d"]
    out["sent_min_7d"] = g["min_s"].rolling(7, min_periods=1).min()
    out["sent_max_7d"] = g["max_s"].rolling(7, min_periods=1).max()
    out["sent_abs_3d"] = a3 / out["sent_cnt_3d"].replace(0, np.nan)

    # Filter strictly to trading days in `days`
    return out.reindex(days).reset_index().rename(columns={"index": "d"})


def make_model(name: str):
    if name == "xgb":
        return xgb.XGBRegressor(
            n_estimators=100,
            max_depth=2,
            learning_rate=0.05,
            min_child_weight=30,
            subsample=0.7,
            colsample_bytree=0.7,
            reg_lambda=20.0,
            random_state=0,
            n_jobs=4,
        )
    if name == "svr":
        return make_pipeline(SimpleImputer(strategy="median"), StandardScaler(), SVR(kernel="rbf", C=0.5, epsilon=0.1))
    if name == "ridge":
        return make_pipeline(SimpleImputer(strategy="median"), StandardScaler(), Ridge(alpha=500.0))
    raise ValueError(name)


def shuffle_sent(df: pd.DataFrame, seed: int) -> pd.DataFrame:
    """Shuffle SENT_FEATURES across distinct dates (keeps same-day coherence & distribution)."""
    rng = np.random.default_rng(seed)
    ud = df["d"].drop_duplicates().sort_values().values
    perm = rng.permutation(ud)
    day_map = dict(zip(ud, perm))
    src = df[["d"] + SENT_FEATURES].drop_duplicates("d").set_index("d")
    mapped = df["d"].map(day_map)
    out = df.copy()
    for c in SENT_FEATURES:
        out[c] = mapped.map(src[c]).values
    return out


def one_open(df: pd.DataFrame) -> pd.DataFrame:
    d = df.sort_values(["f_d", "pred"], ascending=[True, False], kind="stable")
    keep, free = [], pd.Timestamp(0)
    for r in d.itertuples():
        if r.f_d >= free:
            keep.append(r.Index)
            free = r.xd
    return df.loc[keep].copy()


def boot_ci(vals: np.ndarray, months: np.ndarray, reps: int = 3000) -> tuple[float, float]:
    if len(vals) < 2:
        return (np.nan, np.nan)
    rng = np.random.default_rng(0)
    um, idx = np.unique(months, return_inverse=True)
    if len(um) < 2:
        return (np.nan, np.nan)
    s = np.bincount(idx, vals)
    n = np.bincount(idx)
    J = rng.integers(0, len(um), (reps, len(um)))
    lo, hi = np.percentile(s[J].sum(1) / n[J].sum(1), [2.5, 97.5])
    return float(lo), float(hi)


def eval_walk_forward(df: pd.DataFrame, test_blocks: list, target: str, feature_sets: dict, mode_label: str) -> pd.DataFrame:
    """Strictly chronological walk-forward: train ONLY on rows with x < block_start and xd < block_start."""
    rows = []
    for fset_name, cols in feature_sets.items():
        for mname in ("xgb", "svr", "ridge"):
            if fset_name == "shuffled_control":
                # Average 5 shuffles so luck control isn't noisy
                corrs, rmses, t_avgs, t_ns, n_ev = [], [], [], [], []
                for sd in range(5):
                    ds = shuffle_sent(df, sd)
                    c, rm, ta, tn, ne = _run_one(ds, test_blocks, target, cols, mname)
                    corrs.append(c); rmses.append(rm); t_avgs.append(ta); t_ns.append(tn); n_ev.append(ne)
                rows.append({
                    "source": mode_label, "target": target, "model": mname, "features": fset_name,
                    "n_rows": int(round(np.mean(n_ev))),
                    "spearman": round(float(np.nanmean(corrs)), 3),
                    "rmse": round(float(np.nanmean(rmses)), 3),
                    "trades": round(float(np.nanmean(t_ns)), 1),
                    "trade_avg_pct": round(float(np.nanmean(t_avgs)) * 100, 1) if target == "buy_ret" else np.nan,
                    "ci_lo": np.nan, "ci_hi": np.nan,
                })
            else:
                parts = _run_preds(df, test_blocks, target, cols, mname)
                if not len(parts):
                    continue
                y = parts["y"].values
                p = parts["pred"].values
                corr = float(spearmanr(y, p).statistic) if np.std(p) > 1e-10 else 0.0
                rmse = float(np.sqrt(np.mean((y - p) ** 2)))
                if target == "buy_ret":
                    act = parts[parts["pred"] >= BUY_THRESHOLD]
                    trd = one_open(act) if len(act) else act
                    tn = len(trd)
                    tavg = float(trd["buy_ret"].mean()) if tn else np.nan
                    lo, hi = boot_ci(trd["buy_ret"].values, trd["f_d"].dt.to_period("M").astype(str).values) if tn else (np.nan, np.nan)
                else:
                    tn, tavg, lo, hi = np.nan, np.nan, np.nan, np.nan
                rows.append({
                    "source": mode_label, "target": target, "model": mname, "features": fset_name,
                    "n_rows": len(parts),
                    "spearman": round(corr, 3),
                    "rmse": round(rmse, 3),
                    "trades": tn,
                    "trade_avg_pct": round(tavg * 100, 1) if np.isfinite(tavg) else np.nan,
                    "ci_lo": round(lo * 100, 1) if np.isfinite(lo) else np.nan,
                    "ci_hi": round(hi * 100, 1) if np.isfinite(hi) else np.nan,
                })
    return pd.DataFrame(rows)


def _run_preds(df: pd.DataFrame, test_blocks: list, target: str, cols: list, mname: str) -> pd.DataFrame:
    out = []
    for b_start, b_end in test_blocks:
        tr = df[(df["x"] < b_start) & (df["xd"] < b_start)]
        te = df[(df["d"] >= b_start) & (df["d"] <= b_end)]
        if len(te) == 0 or len(tr) < 40:
            continue
        y_tr = tr[target].clip(-1.0, 3.0).values if target == "buy_ret" else tr[target].clip(0.0, 4.0).values
        X_tr = tr[cols].replace([np.inf, -np.inf], np.nan).values
        X_te = te[cols].replace([np.inf, -np.inf], np.nan).values
        model = make_model(mname)
        model.fit(X_tr, y_tr)
        p = model.predict(X_te)
        y_te = te[target].clip(-1.0, 3.0).values if target == "buy_ret" else te[target].clip(0.0, 4.0).values
        out.append(te[["d", "f_d", "x", "xd", "buy_ret", "real_over_iv"]].assign(y=y_te, pred=p))
    return pd.concat(out, ignore_index=True) if out else pd.DataFrame()


def _run_one(df, test_blocks, target, cols, mname):
    parts = _run_preds(df, test_blocks, target, cols, mname)
    if not len(parts):
        return (np.nan, np.nan, np.nan, 0, 0)
    y, p = parts["y"].values, parts["pred"].values
    c = float(spearmanr(y, p).statistic) if np.std(p) > 1e-10 else 0.0
    rm = float(np.sqrt(np.mean((y - p) ** 2)))
    if target == "buy_ret":
        act = parts[parts["pred"] >= BUY_THRESHOLD]
        trd = one_open(act) if len(act) else act
        return (c, rm, float(trd["buy_ret"].mean()) if len(trd) else np.nan, len(trd), len(parts))
    return (c, rm, np.nan, 0, len(parts))


def main():
    mode = sys.argv[1] if len(sys.argv) > 1 else "fnspid"
    st = pd.read_parquet(TSLA_DATA)
    st = st[st["dte"].between(15, 45) & st["f_d"].notna() & (st["f_spread_pct"] <= 0.25)].copy()

    if mode == "fnspid":
        # Public academic news (2022-05-02 -> 2023-12-16), strict D+2 lag
        sub = st[(st["d"] >= "2022-05-05") & (st["d"] <= "2023-12-18") & (st["x"] <= "2024-03-31")].copy()
        sent = build_daily_sentiment(FNSPID_SCORES, pd.DatetimeIndex(sorted(sub["d"].unique())), lag_days=2)
        df = sub.merge(sent, on="d", how="left")
        # Monthly walk-forward starting 2022-11 (gives ~6 months of expired training straddles!)
        starts = pd.date_range("2022-11-01", "2023-12-01", freq="MS")
        blocks = [(s, s + pd.offsets.MonthEnd(0)) for s in starts]
        out_path = PUBLIC_OUT
        label = "fnspid_d+2"
    elif mode == "finnhub":
        # Private timestamped news (2026-01-09 -> 2026-06-30), strictly < 2026-07-01!
        sub = st[(st["d"] >= "2026-01-09") & (st["d"] < "2026-07-01") & (st["x"] < "2026-07-01")].copy()
        assert (sub["x"] < "2026-07-01").all()
        sent = build_daily_sentiment(FINNHUB_SCORES, pd.DatetimeIndex(sorted(sub["d"].unique())), lag_days=0)
        df = sub.merge(sent, on="d", how="left")
        # Train ONLY inside 2026-01-09..2026-06-30 using expanding monthly blocks (same source scale!)
        # Starts 2026-03-01 so >= 1 full month of expired 15-45 DTE straddles exists for training
        starts = pd.date_range("2026-03-01", "2026-06-01", freq="MS")
        blocks = [(s, s + pd.offsets.MonthEnd(0)) for s in starts]
        out_path = PRIVATE_OUT
        label = "finnhub_ts_PRIVATE"
    else:
        raise SystemExit("Usage: python 04_hybrid_sentiment.py [fnspid|finnhub]")

    fsets = {
        "numbers_only": NUM_FEATURES,
        "sentiment_only": SENT_FEATURES,
        "hybrid": NUM_FEATURES + SENT_FEATURES,
        "shuffled_control": NUM_FEATURES + SENT_FEATURES,
    }
    print(f"=== TSLA HYBRID (FINBERT SENTIMENT + ML) [{label}] ===")
    print(f"Total rows: {len(df)} ({df.d.min().date()} -> {df.d.max().date()}), trading days: {df.d.nunique()}")
    res = pd.concat([
        eval_walk_forward(df, blocks, "real_over_iv", fsets, label),
        eval_walk_forward(df, blocks, "buy_ret", fsets, label),
    ], ignore_index=True)
    print(res.to_string(index=False))
    res.to_csv(out_path, index=False)
    print(f"\nSaved -> {out_path}")


if __name__ == "__main__":
    main()
