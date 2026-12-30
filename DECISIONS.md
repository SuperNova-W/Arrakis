# Decisions

What was chosen, why, and what would change it. Dates are 2026. Early gate decisions (D001–D006) were made by
the user on 12-03; D007–D015 were delegated to the agent on 12-05 with a $0 limit and Finnhub's free tier.
Full original text: git tag `pre-cleanup-2026-12-25`.

## Streaming

| ID | Decision | Why | Revisit if |
|---|---|---|---|
| D001 | Heuristic (feed-idleness) watermark is the target policy; fixed lag stays the baseline | User preference; no measured advantage yet | Real data shows no gain at equal latency |
| D002 | Late trades go to a side output; finalized bars are never rewritten | Keeps evidence without downstream retractions | Late trades often change signals materially |
| D003 | Bloom filter only as a memory hint before exact verification | Lower memory without losing events | Never use filter-only suppression |
| D004 | Hybrid recovery: Kafka transactions plus checkpointed IDs in PostgreSQL | Kafka-only steps are atomic; external state is reconciled by identity | A simpler design shows the same recovery |
| D005 | Checkpoints live in PostgreSQL, not RocksDB or a custom WAL | One durability and recovery system | Measured PostgreSQL limits break requirements |
| D006 | Per-record checkpoint is the correctness baseline and the code default | Smallest replay tail | See D014 |
| D008 | Choose lateness by rule: smallest bound with ≥ 99.9% completeness on held-out captures | Avoids hand-picking. Needs real captures, so still open | – |
| D009 | Zero valid-event loss; size the Bloom hint for ≤ 1% false positives | A false positive costs one lookup | – |
| D014 | Recommended hybrid setting: batch 32, `synchronous_commit=on` | Best measured throughput with identical recovery; `off` could let Kafka outrun a lost checkpoint | Consumer I/O becomes parallel |
| D015 | Tune for the highest throughput with p99 within 1.5× the unloaded baseline; set SLOs only after real data | Numbers come from measurements | – |

## Operations and release

| ID | Decision | Status |
|---|---|---|
| D007 | Live Finnhub capture allowed privately on the free tier | **On hold.** The user later answered "Not yet"; ask before starting |
| D010 | Scale tests use logical nodes on one Docker host and are labelled that way | Not run |
| D011 | $0 spend. Finnhub data and derived results are not published, because its terms prohibit it | In force |
| D012 | MIT license and a sanitized export for any public release; never rewrite `master` | Not done; no LICENSE file yet |
| D013 | 1,000 randomized fault trials, then 2,000 on the fixed build | 998/1,000 passed; the user stopped the 2,000-trial rerun |
| D020 (12-24) | Homelab replaces GitHub Actions and Supabase | Deployed; private access over Tailscale |
| D021 (12-25) | Repository cleanup: closed experiments, the old prediction service and duplicate docs removed | Recoverable from the tag |
| D030 (12-28) | Price provider keys stay in the `edge` gateway; the public address moves from a Cloudflare quick tunnel to Tailscale Funnel | Keys in a browser bundle are public. The new address is free and survives restarts |
| D031 (12-28) | No automatic backups and no alert messages | User's choice |
| D022 (12-25) | Predictions refresh during the session; the after-close run stays the signal of record | Models were trained on full days, so intraday output is provisional |

## Research

| ID | Decision | Why |
|---|---|---|
| D016 (12-23) | Stop trying to match the legacy sector datasets; compare capped and full news with the new C++ builder | Legacy manifests lack sampling details, and holding weights were not applied |
| D017 (12-24) | Test cross-sectional multi-week ranking instead of more next-close classifiers | Better match for a portfolio question |
| D018 (12-24) | No promotion after H007; H008 closed before training | Ranker missed its development gate and trailed equal weight |
| D019 (12-24) | No promotion after H006 and H009 | No consistent gain from full news coverage; H009 failed its gates |
| D023 (12-28) | Pause ETFs; build pretend-money earnings straddle bots with one shared model | User's choice. A shared model beat per-stock models; nothing beat trading costs, so the bots are marked unproven |
| D024 (12-28) | Straddle bots use a level-corrected SVM, without news | User's choice. Loses less than buying everything but is not shown to make money |
| D025 (12-28) | Keep the live SVM after the feature round | New inputs improved move-size forecasts, but no honestly chosen pipeline beat the live SVM or trading costs |
| D026 (12-28) | Keep the live SVM after the corrected rerun, refitted as `straddle-svm-2026-12-28-r2` | The nested choice scored lower (0.103 against 0.155) and lost money; the rule was set beforehand |
| D027 (12-28) | New direction: one model that picks option, strike, expiry and size on any day | User's choice. The earnings bots pick strike and expiry by fixed rules |
| D028 (12-28) | Any-day limits: calls, puts or straddles; learn from many stocks, trade 25; one $250,000 pretend pot; 1% a trade, 20% open; 25% chance and 10% expected gain or no trade | User's choice, made before any profit was computed |
| D029 (12-28) | Save company news nightly on the homelab | User's approval. Sentiment cannot be tested fairly without history |

Results are in [docs/research.md](docs/research.md).
