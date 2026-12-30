"""Step 2: Hybrid TSLA straddle pipeline (simple walk-forward rules + ML, NO Logistic Regression).

Usage:
    python 03_models.py dev        # 2021-2024 development only (safe to iterate)
    python 03_models.py validate   # ONE-SHOT check on 2025-01-01..2026-06-30 (run only once rules are frozen!)

Rules:
- Strictly chronological expanding walk-forward: each test quarter trains ONLY on straddles
  whose expiry (xd and x) finished strictly BEFORE the test quarter began (zero overlap).
- 15-45 DTE ATM TSLA straddles filled at the NEXT quoted session (<=4d later), $0.65/leg fees.
- Never reads anything on or after 2026-07-01.
- One open trade at a time, pretend money ($10,000 fixed reference / % per trade).
"""
import os
import sys
import numpy as np
import pandas as pd
from sklearn.impute import SimpleImputer
from sklearn.linear_model import Ridge
from sklearn.pipeline import make_pipeline
from sklearn.preprocessing import StandardScaler
from sklearn.svm import SVR
import xgboost as xgb

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, "../../../backend/data/options/tsla/straddles.parquet")

FEATURES = [
    "dte",
    "iv_ann",
    "rv5",
    "rv21",
    "rv63",
    "iv_over_rv21",
    "iv_over_rv63",
    "iv_over_rv5",
    "term_ratio",
    "iv_rank252",
    "ret5",
    "ret21",
    "vsurge",
    "vix",
    "vix_rel",
    "vix_ch5",
    "spread_pct",
    "has_earnings",
    "d2e",
]

# Fixed hyperparameters chosen before looking at 2025-2026H1 validation
BUY_THRESHOLD = 0.05  # Require >= +5% predicted after-cost return to buy


def boot_ci(vals: np.ndarray, months: np.ndarray, reps: int = 4000) -> tuple[float, float]:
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


def one_open(df: pd.DataFrame) -> pd.DataFrame:
    """Keep at most one open trade at a time, choosing the highest-scoring expiry on ties."""
    d = df.sort_values(["f_d", "score"], ascending=[True, False], kind="stable")
    keep, free = [], pd.Timestamp(0)
    for r in d.itertuples():
        if r.f_d >= free:
            keep.append(r.Index)
            free = r.xd
    return df.loc[keep].copy()


def fit_predict_model(name: str, tr: pd.DataFrame, te: pd.DataFrame) -> np.ndarray:
    """Return predicted after-cost return (buy_ret) for each row in te."""
    y_tr = tr["buy_ret"].clip(-1.0, 3.0).values
    X_tr = tr[FEATURES].replace([np.inf, -np.inf], np.nan).values
    X_te = te[FEATURES].replace([np.inf, -np.inf], np.nan).values

    if name == "always_buy":
        return np.full(len(te), 1.0)
    if name == "earn_only":
        return np.where(te["has_earnings"].values == 1, 1.0, -1.0)
    if name == "no_earn":
        return np.where(te["has_earnings"].values == 0, 1.0, -1.0)
    if name == "iv_rv_rule":
        # Buy only when implied vol is cheap relative to recent 21-day realized vol (threshold from train only!)
        med = float(np.nanmedian(tr["iv_over_rv21"].values))
        return np.where(te["iv_over_rv21"].values < med, BUY_THRESHOLD + 0.05, -1.0)
    if name == "ridge":
        pipe = make_pipeline(SimpleImputer(strategy="median"), StandardScaler(), Ridge(alpha=500.0))
        pipe.fit(X_tr, y_tr)
        return pipe.predict(X_te)
    if name == "svr":
        # Same RBF kernel idea as the repo's live earnings straddle bot, shrunk strongly for single-stock noise
        pipe = make_pipeline(SimpleImputer(strategy="median"), StandardScaler(), SVR(kernel="rbf", C=0.5, epsilon=0.1))
        pipe.fit(X_tr, y_tr)
        return pipe.predict(X_te)
    if name == "xgb":
        model = xgb.XGBRegressor(
            n_estimators=100,
            max_depth=2,
            learning_rate=0.05,
            min_child_weight=50,
            subsample=0.7,
            colsample_bytree=0.7,
            reg_lambda=20.0,
            random_state=0,
            n_jobs=4,
        )
        model.fit(X_tr, y_tr)
        return model.predict(X_te)
    if name == "hybrid_buy_or_ironfly":
        # Hybrid strategy: buy straddle when IV/RV21 <= train Q1; sell defined-risk iron butterfly when IV/RV21 >= train Q3
        # Returns +1 = buy, -1 = sell ironfly, 0 = skip (handled separately in eval)
        q1, q3 = np.nanpercentile(tr["iv_over_rv21"].values, [25, 75])
        ivrv = te["iv_over_rv21"].values
        return np.where(ivrv <= q1, 1.0, np.where((ivrv >= q3) & te["ib_ret_on_risk"].notna().values, -1.0, 0.0))
    raise ValueError(f"Unknown model: {name}")


def eval_trades(name: str, trades: pd.DataFrame, all_buy_avg: float) -> dict:
    if not len(trades):
        return {"model": name, "trades": 0}
    v = trades["pnl_ret"].values
    mo = trades["f_d"].dt.to_period("M").astype(str).values
    lo, hi = boot_ci(v, mo)
    # Without single best trade (checks if one lucky spike carries everything)
    no_best = np.delete(v, int(np.argmax(v))).mean() if len(v) > 1 else np.nan
    # Compounded equity curve on 20% notional per trade (illustrative)
    eq = np.cumprod(1.0 + 0.20 * v)
    peak = np.maximum.accumulate(np.insert(eq, 0, 1.0))[1:]
    max_dd = (eq / peak - 1.0).min()
    return {
        "model": name,
        "trades": len(trades),
        "win_pct": round((v > 0).mean() * 100, 1),
        "avg_pct": round(v.mean() * 100, 1),
        "ci_lo": round(lo * 100, 1),
        "ci_hi": round(hi * 100, 1),
        "vs_always_buy": round((v.mean() - all_buy_avg) * 100, 1),
        "no_best_trade": round(no_best * 100, 1),
        "worst_trade": round(v.min() * 100, 1),
        "max_dd_20pct_size": round(max_dd * 100, 1),
        "earn_trades": int((trades["has_earnings"] == 1).sum()),
    }


def run(mode: str) -> None:
    st = pd.read_parquet(DATA)
    # Universe: filled 15-45 DTE TSLA ATM straddles with spread <= 25%
    df = st[st["dte"].between(15, 45) & st["f_d"].notna() & (st["f_spread_pct"] <= 0.25)].copy()
    df["q"] = df["d"].dt.to_period("Q")

    if mode == "dev":
        # Train begins 2021Q1; test 2022Q1..2024Q4 (gives >= 1 year of expired training data!)
        test_quarters = pd.period_range("2022Q1", "2024Q4", freq="Q")
        df = df[df["x"] <= "2024-12-31"].copy()
        out_csv = os.path.join(HERE, "results_models_dev.csv")
        out_trades = os.path.join(HERE, "../../../backend/data/options/tsla/trades_dev.parquet")
    elif mode == "validate":
        # ONE-SHOT validation on 2025Q1..2026Q2 (strictly before 2026-07-01!)
        test_quarters = pd.period_range("2025Q1", "2026Q2", freq="Q")
        df = df[df["x"] < "2026-07-01"].copy()
        out_csv = os.path.join(HERE, "results_models_validate.csv")
        out_trades = os.path.join(HERE, "../../../backend/data/options/tsla/trades_validate.parquet")
    else:
        raise SystemExit("Usage: python 03_models.py [dev|validate]")

    print(f"=== TSLA HYBRID PIPELINE [{mode.upper()}] ({test_quarters[0]} -> {test_quarters[-1]}) ===")
    models = ["always_buy", "earn_only", "no_earn", "iv_rv_rule", "ridge", "svr", "xgb", "hybrid_buy_or_ironfly"]
    preds = {m: [] for m in models}

    for q in test_quarters:
        tr = df[(df["xd"] < q.start_time) & (df["x"] < q.start_time)]
        te = df[df["q"] == q]
        if len(te) == 0 or len(tr) < 50:
            continue
        for m in models:
            p = fit_predict_model(m, tr, te)
            preds[m].append(te.assign(score=p))

    # Reference baseline: always_buy (1 open trade at a time)
    ab_all = pd.concat(preds["always_buy"], ignore_index=True)
    ab_trades = one_open(ab_all.assign(pnl_ret=ab_all["buy_ret"]))
    ab_avg = float(ab_trades["pnl_ret"].mean())

    summary = []
    all_trade_rows = []
    for m in models:
        full = pd.concat(preds[m], ignore_index=True)
        if m == "hybrid_buy_or_ironfly":
            act = full[full["score"] != 0].copy()
            act["pnl_ret"] = np.where(act["score"] > 0, act["buy_ret"], act["ib_ret_on_risk"])
            act["side"] = np.where(act["score"] > 0, "buy_straddle", "sell_ironfly")
            # Prioritize either extreme evenly by |score| on tie-break
            act["score"] = np.where(act["score"] > 0, 1.0, 0.9)
            t = one_open(act)
        else:
            thr = 0.0 if m in ("always_buy", "earn_only", "no_earn") else BUY_THRESHOLD
            act = full[full["score"] >= thr].copy()
            act["pnl_ret"] = act["buy_ret"]
            act["side"] = "buy_straddle"
            t = one_open(act)
        summary.append(eval_trades(m, t, ab_avg))
        if len(t):
            all_trade_rows.append(t[["d", "f_d", "x", "xd", "k", "dte", "f_ask_adj", "f_bid_adj", "st_exp", "has_earnings", "side", "pnl_ret", "src"]].assign(model=m))

    res = pd.DataFrame(summary)
    print(res.to_string(index=False))
    res.to_csv(out_csv, index=False)
    if all_trade_rows:
        pd.concat(all_trade_rows, ignore_index=True).to_parquet(out_trades, index=False)
    print(f"\nSaved -> {os.path.basename(out_csv)}")
    print(f"Saved trade ledger -> {out_trades}")


if __name__ == "__main__":
    run(sys.argv[1] if len(sys.argv) > 1 else "dev")
