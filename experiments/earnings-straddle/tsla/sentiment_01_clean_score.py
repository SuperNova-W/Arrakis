"""TSLA Sentiment Pipeline — Stage 1 (Clean/Filter/Dedup/Timestamp) & Stage 2 (3-Model Scoring).

Design choices locked in step-by-step:
  - Sources: FNSPID (2022-05..2023-12, public) + Finnhub (2026-01..2026-06, private; 2026-07+ SEALED)
  - Cleaning: headline + summary, strip HTML/URLs (keep negation/punctuation/numbers/case),
    Tesla relevance filter + spam drop, same-day near-duplicate collapse keeping repost_count
  - Timestamps: Finnhub cutoff 15:45 ET (weekends/holidays roll forward);
    FNSPID +1 trading day (plus +2 calendar day column for leakage sanity check)
  - Models (all cached locally, max_length=256, saving p_pos/p_neg/p_neu separately):
      1. ProsusAI/finbert
      2. mrm8488/distilroberta-finetuned-financial-news-sentiment-analysis
      3. yangheng/deberta-v3-base-absa-v1.1 (text_pair="Tesla")

All outputs stay strictly in git-ignored backend/data/options/tsla/ (never commit Finnhub-derived files).
"""
import glob
import gzip
import html
import json
import os
import re
import time
import numpy as np
import pandas as pd
from sklearn.feature_extraction.text import TfidfVectorizer
from sklearn.metrics.pairwise import cosine_similarity

HERE = os.path.dirname(os.path.abspath(__file__))
OPT = os.path.abspath(os.path.join(HERE, "../../../backend/data/options"))
TSLA_DIR = os.path.join(OPT, "tsla")
FNSPID_CSV = os.path.join(OPT, "../fnspid/normalized/sector_articles_fresh_2026-11-08.csv")
FINNHUB_GLOB = os.path.join(OPT, "anytime/news/*_TSLA.json.gz")
PRICES_PATH = os.path.join(TSLA_DIR, "prices.parquet")

SEALED = pd.Timestamp("2026-07-01")
NY = "America/New_York"

# Relevance & boilerplate rules (case-insensitive)
TESLA_RE = re.compile(
    r"\b(tesla|tsla|musk|cybertruck|model\s*[3ysx]|fsd|full\s*self[\s-]*driving|"
    r"autopilot|supercharger|megapack|powerwall|optimus|robotaxi|roadster|"
    r"gigafactory|giga\s*(texas|berlin|shanghai)|4680|tesla\s*semi)\b",
    re.IGNORECASE,
)
SPAM_RE = re.compile(
    r"(pre[\s-]*market most active|after[\s-]*hours most active|"
    r"notable etf (outflow|inflow)|guru fundamental report|"
    r"most active for \w+ \d+|etf (outflow|inflow) detected|"
    r"stocks making the biggest moves|market movers:|top \d+ dividend stocks)",
    re.IGNORECASE,
)
HTML_RE = re.compile(r"<[^>]+>")
URL_RE = re.compile(r"https?://\S+|www\.\S+", re.IGNORECASE)
WS_RE = re.compile(r"\s+")
NON_ALNUM_RE = re.compile(r"[^a-z0-9\s]+")

MODELS = [
    ("finbert", "ProsusAI/finbert", None, 64),
    ("distilroberta", "mrm8488/distilroberta-finetuned-financial-news-sentiment-analysis", None, 64),
    ("deberta_absa", "yangheng/deberta-v3-base-absa-v1.1", "Tesla", 32),
]


def clean_text(s: str) -> str:
    """Strip HTML tags/entities, URLs, and extra spaces — KEEP negation, punctuation, case, and numbers."""
    if not isinstance(s, str):
        return ""
    s = html.unescape(s)
    s = HTML_RE.sub(" ", s)
    s = URL_RE.sub(" ", s)
    return WS_RE.sub(" ", s).strip()


def norm_for_dedup(s: str) -> str:
    return WS_RE.sub(" ", NON_ALNUM_RE.sub(" ", s.lower())).strip()


def is_relevant_not_spam(headline: str, summary: str) -> bool:
    if len(headline) < 12:
        return False
    if SPAM_RE.search(headline):
        return False
    # Reject ticker-list spam like "NIO, X, ARQT, CNHI, TSLA, EBIX" (4+ comma-separated ALL-CAPS tickers)
    if len(re.findall(r"\b[A-Z]{2,5}(?=\s*,|\s*:|\s*$)", headline)) >= 5:
        return False
    # Require Tesla entity/product in headline OR first 220 chars of summary
    return bool(TESLA_RE.search(headline) or TESLA_RE.search(summary[:220]))


def map_fnspid_day(dates: pd.Series, trading_days: np.ndarray, mode: str) -> pd.Series:
    """Map date-only FNSPID articles to trading sessions strictly AFTER source_calendar_date."""
    d64 = pd.to_datetime(dates).dt.normalize().values.astype("datetime64[ns]")
    if mode == "td1":
        # First trading day STRICTLY after source_calendar_date
        idx = np.searchsorted(trading_days, d64, side="right")
    elif mode == "cd2":
        # First trading day >= source_calendar_date + 2 calendar days
        d2 = d64 + np.timedelta64(2, "D")
        idx = np.searchsorted(trading_days, d2, side="left")
    else:
        raise ValueError(mode)
    out = pd.Series(pd.NaT, index=dates.index, dtype="datetime64[ns]")
    ok = idx < len(trading_days)
    out.iloc[np.flatnonzero(ok)] = trading_days[idx[ok]]
    return out


def map_finnhub_day(t_unix: pd.Series, trading_days: np.ndarray) -> tuple[pd.Series, pd.Series]:
    """Convert Unix UTC timestamps -> America/New_York, cutoff 15:45 ET (15-min buffer before 4:00 PM close)."""
    dt_ny = pd.to_datetime(t_unix, unit="s", utc=True).dt.tz_convert(NY)
    mins = dt_ny.dt.hour * 60 + dt_ny.dt.minute
    day_naive = dt_ny.dt.tz_localize(None).dt.normalize()
    # If >= 15:45 ET (945 min), shift to next calendar day before snapping to trading day
    eff = (day_naive + pd.to_timedelta((mins >= 945).astype(int), unit="D")).values.astype("datetime64[ns]")
    idx = np.searchsorted(trading_days, eff, side="left")
    out = pd.Series(pd.NaT, index=t_unix.index, dtype="datetime64[ns]")
    ok = idx < len(trading_days)
    out.iloc[np.flatnonzero(ok)] = trading_days[idx[ok]]
    return dt_ny, out


def load_raw_sources(trading_days: np.ndarray) -> tuple[pd.DataFrame, dict]:
    funnel = {}

    # 1) FNSPID (public academic archive, 2022-05..2023-12)
    parts = []
    for ch in pd.read_csv(
        FNSPID_CSV,
        usecols=["symbol", "source_calendar_date", "title", "summary"],
        dtype=str,
        chunksize=50000,
    ):
        m = ch["symbol"] == "TSLA"
        if m.any():
            parts.append(ch[m])
    fn = pd.concat(parts, ignore_index=True)
    n_fn_raw = len(fn)
    fn["headline"] = fn["title"].map(clean_text)
    fn["summary"] = fn["summary"].map(clean_text)
    fn["source"] = "fnspid"
    fn["pub_date"] = pd.to_datetime(fn["source_calendar_date"])
    fn["pub_ts_ny"] = pd.NaT
    fn["avail_d"] = map_fnspid_day(fn["pub_date"], trading_days, "td1")
    fn["avail_d_lag2"] = map_fnspid_day(fn["pub_date"], trading_days, "cd2")
    fn["publisher"] = ""
    fn = fn[fn["avail_d"].notna() & (fn["avail_d"] < SEALED)].copy()
    fn = fn.drop_duplicates(["pub_date", "headline"])
    keep_fn = [is_relevant_not_spam(h, s) for h, s in zip(fn["headline"], fn["summary"])]
    n_fn_after_filter = int(sum(keep_fn))
    fn = fn[keep_fn].copy()
    funnel["fnspid"] = {"raw": n_fn_raw, "after_exact_and_date": int(len(keep_fn)), "after_relevance_spam": n_fn_after_filter}

    # 2) Finnhub (private timestamped archive, strictly < 2026-07-01!)
    rows = []
    for fp in sorted(glob.glob(FINNHUB_GLOB)):
        for x in json.load(gzip.open(fp)):
            rows.append((x.get("id"), x.get("datetime"), x.get("source", ""), x.get("headline", ""), x.get("summary", "")))
    fh = pd.DataFrame(rows, columns=["id", "t", "publisher", "title", "summary"]).drop_duplicates("id")
    dt_ny, avail_d = map_finnhub_day(fh["t"], trading_days)
    fh["pub_ts_ny"] = dt_ny.dt.tz_localize(None)  # store local NY wall-clock time cleanly
    # Strictly exclude anything published on or after 2026-07-01 00:00 ET (sealed!)
    fh = fh[dt_ny < pd.Timestamp(SEALED, tz=NY)].copy()
    n_fh_raw = len(fh)
    fh["headline"] = fh["title"].map(clean_text)
    fh["summary"] = fh["summary"].map(clean_text)
    fh["source"] = "finnhub"
    fh["pub_date"] = fh["pub_ts_ny"].dt.normalize()
    fh["avail_d"] = avail_d.loc[fh.index]
    fh["avail_d_lag2"] = fh["avail_d"]  # exact timestamps need no extra date-only lag
    fh = fh[fh["avail_d"].notna() & (fh["avail_d"] < SEALED)].copy()
    keep_fh = [is_relevant_not_spam(h, s) for h, s in zip(fh["headline"], fh["summary"])]
    n_fh_after_filter = int(sum(keep_fh))
    fh = fh[keep_fh].copy()
    funnel["finnhub"] = {"raw_pre_sealed": n_fh_raw, "after_date_cap": int(len(keep_fh)), "after_relevance_spam": n_fh_after_filter}

    cols = ["source", "pub_date", "pub_ts_ny", "avail_d", "avail_d_lag2", "publisher", "headline", "summary"]
    return pd.concat([fn[cols], fh[cols]], ignore_index=True), funnel


def dedup_near_same_day(df: pd.DataFrame, sim_thr: float = 0.75) -> pd.DataFrame:
    """Collapse near-duplicate headlines within each (source, avail_d) using TF-IDF cosine similarity >= 0.75.

    Keeps the article with the longest summary and records repost_count = cluster size.
    """
    keep_rows = []
    for (src, ad), grp in df.groupby(["source", "avail_d"], sort=True):
        grp = grp.sort_values("summary", key=lambda s: s.str.len(), ascending=False).reset_index(drop=True)
        if len(grp) == 1:
            r = grp.iloc[0].to_dict()
            r["repost_count"] = 1
            keep_rows.append(r)
            continue
        texts = grp["headline"].map(norm_for_dedup).tolist()
        try:
            vec = TfidfVectorizer(ngram_range=(1, 2), min_df=1).fit_transform(texts)
            S = cosine_similarity(vec)
        except ValueError:
            S = np.eye(len(grp))
        used = np.zeros(len(grp), dtype=bool)
        for i in range(len(grp)):
            if used[i]:
                continue
            cluster = np.flatnonzero((~used) & (S[i] >= sim_thr))
            used[cluster] = True
            r = grp.iloc[i].to_dict()
            r["repost_count"] = int(len(cluster))
            keep_rows.append(r)
    return pd.DataFrame(keep_rows).sort_values(["source", "avail_d"]).reset_index(drop=True)


def compose_input(headline: str, summary: str) -> str:
    """Combine headline + summary without duplicating when summary just repeats the headline."""
    if not summary:
        return headline
    if norm_for_dedup(summary[: len(headline) + 10]).startswith(norm_for_dedup(headline)[:40]):
        return summary
    return f"{headline}. {summary}"


def score_models(df: pd.DataFrame) -> pd.DataFrame:
    import torch
    from transformers import AutoModelForSequenceClassification, AutoTokenizer

    device = "mps" if torch.backends.mps.is_available() else "cpu"
    print(f"\nScoring {len(df)} unique cleaned articles on device={device} (max_length=256)...", flush=True)
    texts = [compose_input(h, s) for h, s in zip(df["headline"], df["summary"])]
    order = np.argsort([len(t) for t in texts])  # sort by length to minimize padding waste
    texts_sorted = [texts[i] for i in order]

    out = df.copy()
    for tag, model_id, aspect, bs in MODELS:
        t0 = time.time()
        print(f"  -> {tag}: {model_id}" + (f" (aspect={aspect!r})" if aspect else ""), flush=True)
        tok = AutoTokenizer.from_pretrained(model_id, local_files_only=True)
        mod = AutoModelForSequenceClassification.from_pretrained(model_id, local_files_only=True).to(device).eval()
        lab = {v.lower(): k for k, v in mod.config.id2label.items()}
        assert {"positive", "negative", "neutral"} == set(lab.keys()), f"Unexpected labels: {lab}"

        probs_sorted = np.empty((len(texts_sorted), 3), dtype="float32")
        for i in range(0, len(texts_sorted), bs):
            chunk = texts_sorted[i : i + bs]
            with torch.no_grad():
                if aspect is None:
                    enc = tok(chunk, padding=True, truncation=True, max_length=256, return_tensors="pt").to(device)
                else:
                    enc = tok(chunk, [aspect] * len(chunk), padding=True, truncation=True, max_length=256, return_tensors="pt").to(device)
                p = mod(**enc).logits.float().softmax(-1).cpu().numpy()
            probs_sorted[i : i + len(chunk), 0] = p[:, lab["positive"]]
            probs_sorted[i : i + len(chunk), 1] = p[:, lab["negative"]]
            probs_sorted[i : i + len(chunk), 2] = p[:, lab["neutral"]]

        probs = np.empty_like(probs_sorted)
        probs[order] = probs_sorted
        out[f"{tag}_pos"] = probs[:, 0]
        out[f"{tag}_neg"] = probs[:, 1]
        out[f"{tag}_neu"] = probs[:, 2]
        out[f"{tag}_pol"] = probs[:, 0] - probs[:, 1]
        out[f"{tag}_int"] = 1.0 - probs[:, 2]
        print(f"     done in {round(time.time() - t0, 1)}s | mean pol={out[f'{tag}_pol'].mean():+.3f}, mean int={out[f'{tag}_int'].mean():.3f}", flush=True)
        del mod, tok
        if device == "mps":
            torch.mps.empty_cache()

    # 3-model equal probability ensemble + Shannon entropy (uncertainty/disagreement inside article)
    for k in ("pos", "neg", "neu"):
        out[f"ens_{k}"] = ((out[f"finbert_{k}"] + out[f"distilroberta_{k}"] + out[f"deberta_absa_{k}"]) / 3.0).astype("float32")
    out["ens_pol"] = out["ens_pos"] - out["ens_neg"]
    out["ens_int"] = 1.0 - out["ens_neu"]
    eps = 1e-7
    out["ens_ent"] = -(
        out["ens_pos"].clip(eps) * np.log(out["ens_pos"].clip(eps))
        + out["ens_neg"].clip(eps) * np.log(out["ens_neg"].clip(eps))
        + out["ens_neu"].clip(eps) * np.log(out["ens_neu"].clip(eps))
    ).astype("float32")
    return out


def main():
    px = pd.read_parquet(PRICES_PATH, columns=["d"])
    trading_days = np.sort(pd.to_datetime(px["d"]).values.astype("datetime64[ns]"))

    print("1) Loading, cleaning, relevance-filtering, and timestamp-aligning TSLA news...", flush=True)
    raw, funnel = load_raw_sources(trading_days)
    print("2) Collapsing same-day near-duplicates (TF-IDF cosine >= 0.75)...", flush=True)
    clean = dedup_near_same_day(raw, sim_thr=0.75)
    for src in ("fnspid", "finnhub"):
        sub = clean[clean["source"] == src]
        funnel[src]["after_near_dedup"] = int(len(sub))
        funnel[src]["total_reposts"] = int(sub["repost_count"].sum())
        funnel[src]["distinct_days"] = int(sub["avail_d"].nunique())
        print(f"   {src}: {funnel[src]}", flush=True)

    assert (clean["avail_d"] < SEALED).all(), "Sealed date leaked into clean news!"
    clean_path = os.path.join(TSLA_DIR, "news_clean_PRIVATE.parquet")
    clean.to_parquet(clean_path, index=False)

    scored = score_models(clean)
    scored_path = os.path.join(TSLA_DIR, "news_scored_PRIVATE.parquet")
    scored.to_parquet(scored_path, index=False)
    print(f"\nSaved -> {clean_path}\nSaved -> {scored_path}")


if __name__ == "__main__":
    main()
