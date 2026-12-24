# FNSPID sector ETF research data

The raw FNSPID CSV is intentionally not checked into git. The upstream file is
approximately 23 GB. The Hugging Face dataset card and the upstream repository's
`LICENSE` declare CC BY-NC 4.0. The repository README also has a July 2025 notice
releasing commercial and research rights, followed by a prohibition on commercial
use without permission. These statements conflict. The corpus includes articles
collected from third-party news publishers, and the dataset maintainers' authority
to license those articles has not been independently established. Treat FNSPID as
non-commercial research input only; do not redistribute article text or use it in
a commercial product without rights clarification from the relevant rights holders.

The declared license and scope caveat are recorded in each sector-import manifest.
The importer records the exact raw input byte count and SHA-256 while parsing, then
records the normalized CSV path, byte count, and SHA-256 after closing that output.
This binds the normalization result to its source file without redistributing the
raw corpus. The checksums prove file identity, not timestamp correctness or
licensing scope. The synthetic importer fixture checks both digests, including
the timestamp-quality counts and conservative session assignment for a date-only
row.

The importer calculates the normalized byte count and digest before writing,
checks that the output plus a 512 MiB free-space reserve fits, writes to a
`.partial` file, verifies that staged file, then atomically replaces the
destination. Use `--minimum-free-space-mib` to raise the reserve for large local
imports. A local 23,232,979,597-byte source copy was present at the documented
raw path on 2026-11-08; it remains excluded from git. The existing normalized
`sector_articles.csv` failed a deterministic byte-count audit against the current
importer, so it must not be paired with a new source manifest. A separate fresh
import is available at
`normalized/sector_articles_fresh_2026-11-08.csv` with its source-bound manifest
at `manifests/sector_import_fresh_2026-11-08.json`. It contains 260,560 rows and
passed the combined-dataset builder's no-model lineage check. A real XLK
FinBERT run for 2023-11-20 through 2023-11-29 inferred 109 eligible articles
and produced pooled embeddings; all retained timestamps were date-only. The
latest retained XLK article session is 2023-11-29, and the checked-in holdings
history ends on 2023-11-27. A December market-only slice has no eligible news
and is marked `embedding_output_present=false`. The manifest records 258,660
date-only timestamps and 1,900 unverified UTC timestamps; these labels do not
establish publication-time accuracy.

FNSPID's `Date` field is retained as source data but is not accepted as a verified
publication time. The sector importer labels records `fnspid_utc_unverified` (or
`fnspid_date_only`) and assigns the next market session under its conservative
policy. This avoids same-day use but cannot establish whether an article was
actually available by the assigned cutoff. FNSPID results are therefore
exploratory and cannot satisfy the production point-in-time news requirement.

Provenance was checked on 2026-11-07 against the [upstream repository README and
license](https://github.com/Zdong104/FNSPID_Financial_News_Dataset) and the
[Hugging Face dataset card](https://huggingface.co/datasets/Zihan1004/FNSPID).
The [paper](https://arxiv.org/abs/2402.06698) describes news sourced from four
financial-news websites; this does not itself grant rights to those publishers'
content.

Before importing, create `backend/data/metadata/sector_holdings_history.csv`
from an auditable historical constituent source. It must contain:

```text
symbol,effective_from,effective_to,weight,source
```

The sector importer fails if this file is missing. It never substitutes current
holdings for historical dates, because that would introduce survivorship bias.
Each SEC N-PORT filing date is treated as a complete point-in-time snapshot.
The latest applicable snapshot fully supersedes the prior snapshot, including
for symbols that leave a sector ETF; there is no current-holdings fallback. The
applied policy is recorded in the import manifest.

After downloading the upstream file to `data/fnspid/raw/nasdaq_exteral_data.csv`:

```sh
./build/local/arrakis-import-fnspid-sectors \
  --input data/fnspid/raw/nasdaq_exteral_data.csv \
  --holdings data/metadata/sector_holdings_history.csv \
  --market-calendar data/history/SPY.csv \
  --output data/fnspid/normalized/sector_articles.csv \
  --manifest data/fnspid/manifests/sector_import.json \
  --from 2019-01-01 --to 2023-12-31
```

The output is normalized, deduplicated, and filtered to symbols in the
point-in-time sector membership snapshots. The conservative timestamp policy
assigns unverified FNSPID dates to the first SPY session strictly after the
source calendar date. The import manifest records the source and normalized
file hashes, byte counts, timestamp-quality counts, date policy, and license
scope caveat. The combined-dataset builder requires this manifest and verifies
the normalized file's byte count, SHA-256, and per-row timestamp-quality counts
before FinBERT inference. Its output manifest preserves the importer manifest
hash and raw-source checksum.

For combined FinBERT features, select the XLK rows in `sector_articles.csv` and
join each assigned event session to the preceding session's market row: market
features use information through close `t`, news is eligible through the next
session's 09:20 ET cutoff, and the label is `close[t+1] > close[t]`. The
training script passes `sector_import.json` to `arrakis-build-xlk-combined`;
the builder's `--verify-source-only true` mode checks this lineage without
loading FinBERT or market data. Pass a cache directory for full inference; its
exact token-input hashes and pooled outputs are flushed per batch so an
interruption can resume without recomputing completed inference.

To reuse the fresh import above, set `ARRAKIS_SKIP_FNSPID_IMPORT=1`; the
training script verifies the normalized CSV against its manifest before it
runs full inference and XGBoost training. The output paths below keep this
experiment separate from prior datasets and model artifacts:

```sh
ARRAKIS_SKIP_FNSPID_IMPORT=1 \
ARRAKIS_FNSPID_NORMALIZED=data/fnspid/normalized/sector_articles_fresh_2026-11-08.csv \
ARRAKIS_FNSPID_IMPORT_MANIFEST=data/fnspid/manifests/sector_import_fresh_2026-11-08.json \
ARRAKIS_XLK_COMBINED_DATASET=data/fnspid/sector_training/xlk_combined_fresh_2026-11-08.csv \
ARRAKIS_FINBERT_CACHE_DIR=data/fnspid/cache/finbert_fresh_2026-11-08 \
ARRAKIS_XLK_MODEL_OUTPUT=artifacts/xlk_news_xgboost_fresh_2026-11-08.json \
./scripts/run_xlk_news_training.sh
```
