# Arrakis resume claims: status and completion plan

Reviewed 2026-11-08 against the Arrakis source, checked-in model and benchmark artifacts, and
project requirements. This is an evidence-based status snapshot, not a performance claim. Tests
listed under implementation progress were run during this implementation session; other dated CI
and experiment reports remain historical evidence rather than fresh verification.

## Implementation progress — 2026-11-08

Raw trade receipt-time provenance now survives aggregation into 1-minute/5-minute MarketBar events
and aligned FeatureEvent messages through additive protobuf fields. The feature engine exposes
earliest/latest raw-receipt-to-checkpoint histograms after its output flush (when present) and
PostgreSQL processed-bar commit; missing, future, and over-one-hour-old values are counted and
excluded. Histogram buckets extend through 10 minutes to cover five-minute bar maturation. The
replay fixture now timestamps fixture receipt at publication time and waits for this
histogram. The streaming, feature-engine, and protobuf compatibility test targets build, and their
focused CTest run passes 3/3. This measures only the market-to-feature checkpoint stage; the
inference/API end-to-end benchmark is still open.

The FinBERT/XGBoost news prediction consumer now exports a separate daily-feature-to-signal
checkpoint histogram, beginning at `NewsDailyFeatures.metadata.produced_time_unix_ms` and ending
after XGBoost inference, citation/theme work, PostgreSQL persistence, and Kafka output flush. It
excludes FinBERT and market/news feature construction, market ingestion, UI delivery, and offset
commit. Prometheus and Grafana include this stage, and its Docker integration fixture now asserts a
fresh latency sample. The service and fixture compile; the Docker-backed assertion remains unrun
while the local containerd image store cannot read the Kafka image blob.

The local FNSPID corpus is present at
`backend/data/fnspid/raw/nasdaq_exteral_data.csv` (23,232,979,597 bytes), though
it remains excluded from git. A no-write deterministic scan found that the older
normalized sector CSV did not match the current importer; that file was left
untouched. The importer now renders and hashes before writing, requires a
configurable free-space reserve (512 MiB by default), stages output, verifies its
byte count and digest, and atomically replaces the destination only after
verification.

A fresh import completed to
`backend/data/fnspid/normalized/sector_articles_fresh_2026-11-08.csv`: 260,560
normalized rows, 1,900 `fnspid_utc_unverified` records, and 258,660
`fnspid_date_only` records. Its manifest binds the raw source (SHA-256
`1a7a3eb8e6b97ec19f286f2cfca3371542bddb272ab1eb8f36e33ad98fa5c4da`) to the
1,203,113,943-byte normalized CSV (SHA-256
`566974c3583eb92fa1f45acc95daf1e0114a086ce3a3d1fae7d384c7d6d8bd97`). The C++
builder's source-only validation passed.

A real XLK FinBERT run for 2023-11-20 through 2023-11-29 inferred 109 eligible
articles and produced pooled embeddings; all 109 retained timestamps are
date-only. The latest retained XLK article session is 2023-11-29, while the
checked-in holdings history ends 2023-11-27. A December market-only slice now
records `embedding_output_present: false` when there are no eligible articles.
These results establish byte lineage and a narrow inference smoke run, not
publication-time accuracy or production validity.

The sector ETF detail page now surfaces the research evidence already returned by the API: dated
article citations with safe external links, company mentions, matched keyword themes, and SEC-based
affected holdings with the existing partial/stale/missing-data explanations. Article lists are
collapsed after eight entries with an expand control. The chronological hold-out panel also shows
the same-window majority-class accuracy baseline, so imbalanced-set accuracy is not presented
without its trivial reference point. `npm run build`, `npm run lint`, and `git diff --check` pass.
The build and lint validate the frontend source, and mock-API browser reviews confirmed that
citations, themes, holdings, the partial-mapping caveat, and the hold-out baseline render on the ETF
detail route. A second review also rendered a 2.0% “Uncalibrated strength” value for a 52% probability
and 50% threshold. These mocks do not verify the live API-to-UI path, which still depends on the
Docker-backed full product fixture currently blocked by the local Docker content-store failure.

The daily inference document now persists `uncalibrated_signal_strength` as the absolute distance
between model probability and decision threshold, and the detail panel labels and explains that
value without presenting it as confidence. Database/API assertions were added to the prediction and
full-product integration fixtures. The C++ `news-prediction-service` target and frontend build/lint
pass; shell syntax passes. Those container-backed assertions still need a healthy Docker runtime.

AWS deployment preflight was refreshed on 2026-11-08 with Terraform 1.17.1 and the configured
read-only AWS identity. `terraform fmt -check -recursive`, `terraform validate`, and a fresh saved
plan all pass; the plan remains 30 additions, zero changes, and zero destroys. Read-only checks
returned no matching GitHub OIDC provider, Arrakis IAM role, VPC CIDR, either ECR repository, or
`/arrakis` CloudWatch log group. The principal lacks `secretsmanager:DescribeSecret` and
`elasticloadbalancing:DescribeLoadBalancers`, so conflicts for those resource types are not ruled
out. No provisioning or secret writes were made. The documented ~$96/month base is a rough 730-hour
estimate: $61 EC2, $16 ALB hourly charge, $8 100-GiB gp3 storage, and $11 for three public IPv4s;
it excludes ALB LCU, logs, image storage, data transfer, taxes, and possible T3 CPU credits. AWS's
published inputs are linked in `backend/docs/deployment-plan.md`; confirm the region-specific total
in the AWS Pricing Calculator before any apply.

The Kafka failure suite now has a new build-gated crash boundary for the aggregator's dead-letter
path: stop after the DLQ flush is acknowledged but before the source offset commit, restart the same
group, and require replay with matching DLQ event identity and source coordinates. This is the
documented at-least-once outcome. The script passes `bash -n`, `bar-aggregator` and
`market-stream-fixture` build, and the non-container `arrakis_streaming_tests` passes 1/1. The
container-backed replay assertion remains unrun while Docker's content store is failing. During this
work, the local CMake preset also exposed unconditional registration of integration tests using the
disabled `feature-engine` target; test registration now checks for that target, allowing the local
preset to regenerate and build the aggregator and fixture.

Kafka consumer startup now sets `auto.offset.reset=error`. A group without a stored offset explicitly
seeks its assigned partition to the beginning, preserving the prior first-run behavior; a stored
offset outside the broker's current low/high range now stops with a diagnostic instead of silently
skipping expired raw events. The commit/rebalance fixture covers both Kafka's delete-records API and
a new accelerated time-based segment-expiry case (5-second retention, 1-second segment rolling and
retention checks). The fixture builds, its shell syntax and isolated Compose override validate, and
the streaming unit suite passes. The broker-backed assertions remain unrun because the local Kafka
image blob still returns an input/output error during inspection.

Kafka producers now have finite queue caps (50,000 records or 262,144 KiB) and retry queue-full
publishes while polling callbacks for at most 30 seconds by default (bounded configurable timeout).
Queue-full retries are exported in service
metrics and graphed; Prometheus warns when backpressure or market-ingestion publish failure occurs.
The Kafka failure fixture forces a one-record queue, stops the isolated broker, requires an observed
queue-full retry, restarts Kafka, and checks that exactly the two submitted records arrive in order.
Live market ingestion now separates invalid input from Kafka failure. It fsyncs each validated frame
to a bounded local write-ahead spool before Kafka publication, acknowledges it only after a successful
producer flush, and drains pending records before reconnecting to Finnhub. The spool is locked to one
writer, checksummed, recovers only an incomplete final append, and stops on corruption or capacity
exhaustion. Its at-least-once behavior can duplicate event IDs after the Kafka-delivered/spool-ack
crash boundary; no exactly-once claim is made. The code and test fixture build,
all 18 selected non-container CTest entries pass, and Prometheus, dashboard, Compose, shell, and diff
checks pass. The broker-backed failure assertions remain unverified while Docker cannot read its
Kafka content blob; Finnhub still requires historical backfill to repair an outage gap. The broker
suite now also forces a short bounded queue timeout in `market-ingestion` and checks it logs a Kafka
publish failure and enters its reconnect path without misclassifying the event as malformed input.
That new assertion awaits a healthy Kafka runtime.

The sector FNSPID importer manifest hashes the normalized CSV and records its path and byte count,
in addition to hashing and counting the raw input. Its synthetic fixture covers a timestamped row
and a midnight/date-only row, verifies each row's conservative next-session assignment and quality
class, and independently checks both file digests and byte counts. The importer builds and its
focused CTest passes 1/1. A real import from the available 23 GB corpus produced a separate
source-bound normalized file and manifest; the builder's no-model lineage check passed. A real
109-article XLK FinBERT slice also completed. The builder now reports
`embedding_output_present=false` when the selected window has no eligible news.
The older normalized CSV remains untouched because its bytes differ from
deterministic output. Timestamp accuracy and rights to third-party article text
remain unresolved, so this dataset is exploratory.

The XLK combined-dataset builder now requires that sector-import manifest and verifies normalized
CSV bytes, SHA-256, and per-row timestamp-quality totals before initializing FinBERT. Its combined
manifest carries the import-manifest hash, raw-source byte count and digest, timestamp policy and
quality counts, and the declared license/scope caveat; it remains marked ineligible for promotion.
The shared synthetic fixture verifies source-only preflight and rejects a tampered normalized CSV.
The XLK training script and data instructions now call the sector importer and pass the manifest.
The builder/importer targets build, the fixture passes 1/1, shell syntax and `git diff --check` pass.
This closes the local artifact-lineage gap only; the 23 GB source corpus, timestamp accuracy, and
production-valid news provenance remain unresolved.

The feature-engine replay audit replaced its lifetime-growing processed-ID set with a configurable
event-time cache (30-day default retention, 200,000-ID cap) and bounded the in-flight dedup map
(100,000-ID cap, 120-minute event-time horizon). Startup restores processed IDs with timestamps;
memory pruning and PostgreSQL marker cleanup run during long-lived process operation, and a new
database index supports retention deletes. Capacity is checked before Kafka output publication, and
IDs enter the processed cache only after output flush and marker persistence, preserving replay
after failed output. Out-of-order timestamps no longer prevent in-flight IDs from aging out, and
unknown symbols or conflicting bars are dead-lettered before they can grow alignment buckets.
Added cache/cleanup metrics, a dashboard panel, two alert rules, runbook recovery steps, and unit
coverage for cache configuration, duplicate identity, retention boundaries, capacity, and feature
error metadata. The feature engine and 17 local non-container CTest entries passed after the change,
as did Compose parsing, JSON/YAML parsing, shell syntax checks, and `git diff --check`. The replay
integration now seeds an expired marker and tests both cache-capacity failures plus replay recovery.
Its latest CTest attempt failed before assertions because Docker Desktop could not open a Kafka image
blob, so those new cases remain unverified. The Prometheus config and all 13 alert rules now pass
local `promtool check config` and `promtool check rules`. I corrected `rule_files` to use the path
available both to local validation and the mounted Prometheus container; Compose config validation
also passes. The hosted CI job has not run. Docker Desktop's content-store I/O failure still blocks
local container-based replay validation.

The SEC N-PORT importer now streams the large holdings TSV and keeps only the
11 configured sector-fund accessions, avoiding a multi-gigabyte temporary
expansion. A one-quarter downloader validates each archive, writes a SHA-256
sidecar, and requires an identifying `SEC_USER_AGENT` with a real contact
address. The synthetic fixture passed `arrakis_sec_nport_extractor_test`
(1/1); CMake registers it when `jq`, `zip`, and `unzip` are available, and CI
now installs `jq`. No newer holdings archive has been imported yet: the
checked-in sector history still ends in
2023, and SEC downloads from this environment returned HTTP 403 without the
owner's contact identity. The SEC data page lists coverage through September
2026; after the contact header is configured, download quarterly archives
one at a time and regenerate the history and manifest. This does not extend
the news-feature dataset or create a later untouched model holdout.

The current implementation connects finalized 1-minute and 5-minute bars from the aggregator to
Kafka, enables the feature engine in local Compose, and restores its bounded rolling history from
PostgreSQL after restart. Consumers hold source offsets until database writes or Kafka output
flushes succeed; malformed and too-late trades retain their original payload and source coordinates
in the dead-letter topic. Pending alignment and held work have explicit memory bounds. Processed
bar IDs allow the feature engine to detect replayed work. A fresh local Docker Kafka/PostgreSQL
integration run passed persisted-bar and feature-marker checks, duplicate replay after restart, a
PostgreSQL outage with bounded aggregator exit and service restart/recovery, malformed-event dead
lettering, and a single-node broker stop/start with both consumers kept running. During the outage,
both report transient client errors, remain alive, then reconnect and process 18 additional bars and
feature checkpoints. A temporary second member also joins while the original aggregator has held
bar offsets, consumes new records without committing them, then leaves; the original consumer
remains alive and the fixture verifies all 18 bars and feature checkpoints after reassignment. It
also tests two build-gated crash points: after PostgreSQL persistence before Kafka output, and after
Kafka output flush before source-offset release. Both recover all 18 bars and feature checkpoints;
the publication-before-commit case increases downstream duplicate accounting while database rows
remain idempotent. It also verifies that a +58-second
trade arriving after +61 seconds is retained inside the 5-second lateness allowance and contributes
to stored OHLCV, while a second trade after the finalizing watermark is dead-lettered with source
metadata for all configured symbols. The aggregator and feature engine now export a five-second
consumer-lag estimate
with sampled/assigned partition gauges and an explicit availability flag. The estimate uses cached
high watermarks and can be partial; it is not a broker-side group query. Both stream services also
export Prometheus per-record processing-duration histograms. The updated recovery fixture passed,
including lag metric availability and nonempty handler histograms; the histogram timing excludes
Kafka poll wait and is not source-to-output latency. The preceding full CTest run completed 20 entries:
19 passed and the optional external news-inference integration skipped because its external
runtime/model prerequisites were unavailable. The latest focused Docker replay integration covers a
PostgreSQL statement fault, process exit, server stop and network-endpoint interruption inside open
transactions, a real Kafka flush timeout, exact normalized window parity, and a fresh-group rebuild
from the full retained raw-topic fixture. It passed 1/1 in 206.88 seconds, rebuilt 1,548 persisted
bar rows across 90 event-time minutes, and decoded every valid raw trade. The last full suite also
included broker-restart recovery, in-place client reconnect with transient error metrics, group
reassignment while offsets were held, both build-gated crash/replay boundaries, the in-window
ordering and post-watermark dead-letter fixture, metrics and recovery checks, the news-snapshot
integration, and an FNSPID import-manifest fixture that verified the raw input hash, byte count,
timestamp-quality classification, and conservative session assignment.
The current failure review fixed cross-symbol event-time pruning that could forget a recent trade ID
when another symbol advanced; late trades no longer consume dedup entries. The aggregator reads its
symbol allowlist from `etf_universe.json`, dead-letters out-of-universe records, and caps its exact-ID
cache at 1,000,000 entries by default. A full cache fails closed before state mutation or source-offset
release. Finalized one-minute bars, constituent raw trade IDs, and serialized Kafka outputs now commit
in one PostgreSQL transaction. Startup restores recent IDs within the configured event-time horizon
and flushes pending outbox entries before consuming raw input. A crash after output flush but before
outbox acknowledgement can still duplicate Kafka output, consistent with the documented at-least-once
semantics. Unit regressions cover cross-symbol pruning, late-trade cache use, capacity, and restored
IDs. The expanded replay integration passed in 223.06 seconds, including pending-outbox recovery,
startup ID restoration, duplicate-output suppression, and a cold 90-minute rebuild with fewer than
1,000 retained trade IDs. The complete C++ build succeeded; the other 20 CTest entries passed with
the optional external news-inference integration skipped for unavailable runtime/model prerequisites.
The later Kafka group-change audit found that `rd_kafka_commit` was asynchronous while the local
offset frontier advanced immediately. Manual commits are now synchronous and inspect the per-
partition result; a revoked or generation-stale partition leaves the local frontier unadvanced for
replay. The aggregator and feature engine count deferred commits, and other direct-commit services
log deferrals. The 245.08-second Docker replay suite passed with a new two-member group fixture: it
verifies an owned partition commit receives broker acknowledgement and an unowned partition commit
is deferred. The wrapper also rejects commits to topics it did not subscribe to. Rebalance recovery
has evidence for this eager-assignment/local-broker case; broader production coordinator failure
modes and redundant-broker durability remain open.
The focused `arrakis_kafka_commit_rebalance_integration` was also run independently after adding
the 5-second synchronous commit timeout; it passed in 17.36 seconds against a fresh local Kafka
container. The test verifies both broker-acknowledged commit on an owned partition and deferral on
a revoked partition. This narrows the feedback loop for future offset-ownership changes; it does not
expand the broker failure coverage above.
The sector overview and ETF outlook pages now label unvalidated outputs as experimental research
signals and describe their values as model probability estimates, with an explicit notice that they
are not calibrated confidence scores.
The news API now returns stored company mentions with each cited article and reports that their
historical ETF holdings membership is not verified; it no longer drops entity IDs from the research
document.
The C++ news enricher now restores its current-window article aggregate from PostgreSQL before
polling Kafka, including stored FinBERT probabilities, the feature schema version, and the eight
pooled-embedding dimensions used by the daily model schema. It rebuilds only complete rows inside
the configured publication window and fails closed when stored FinBERT/tokenizer/schema versions or
embedding dimensions do not match the active runtime. A disposable PostgreSQL integration test verified start/end cutoffs, exclusion of
incomplete rows, deterministic article/entity recovery, and aggregate feature values. This covers
same-window process restart state; transactional publication of daily model predictions through
Kafka is still open.
The default news window now uses New York midnight with DST-aware boundaries, and its UTC cutoff
matches the actual evaluation instant (clamped to 16:00 ET after the session and on weekends).
When current-session daily market bars are not ready, the long-running enricher keeps article-level
FinBERT processing alive and retries the combined daily snapshot after close; the explicit one-shot
batch still fails if end-of-day market features are unavailable. Pure clock tests cover DST changes,
weekends, and close-time clamping.
The C++ research backtest now requires the explicit `forward_return_1d_open_to_close_up` target,
one-session execution delay, and intraday liquidation. Before calculating metrics it recomputes every
held-out label from the following session's open and close and rejects any mismatch. Profit factor is
calculated from net closed-trade returns, and reports state the target, alignment check, and metric
definition. The evaluator now emits a 0.5×–2× cost sweep, prior-close ETF and optional broad-market
VIX volatility strata, and deterministic block-bootstrap intervals for Sharpe and paired excess returns.
Rebuilt the pooled XLK
calibrated, raw, and cost-stress reports from the C++ evaluator; all 752 labels matched, and the
calibrated net Sharpe remains −0.009. The focused eight-case evaluator suite passed. The full CTest
run completed 20 entries in 217.16 seconds: 19 passed and the optional external news-inference test
skipped because its external runtime/model prerequisites were unavailable. The full retained-topic
replay integration passed in 211.16 seconds.
Compose parsing,
dashboard JSON/YAML validation, whitespace checks, Prometheus config/rule validation, and local rule
loading also passed. The backend and frontend Docker images now build successfully. The frontend
build context is about 118 KB after excluding local dependencies, model binaries, and infrastructure
state. An isolated Kafka/PostgreSQL/API stack reported healthy and loaded 11 news models plus 18
market models; a frontend container served the bundle and proxied `/api/v1/system/status` to the
API. This verifies local images and the UI-to-API route, not a clean-clone full-stack build or the
full Finnhub-to-inference streaming path. A lockfile-only `npm audit fix` removed all five reported
high-severity frontend dependency findings; the production dependency audit is clean. Ten moderate
findings remain in the ESLint/minimatch development-tool chain, where npm recommends a breaking
ESLint major downgrade. The current build-time findings are recorded for a deliberate tooling
migration rather than forcing that downgrade here. Delivery details and remaining failure cases are in
[`stream-delivery-semantics.md`](../backend/docs/stream-delivery-semantics.md).

The research run now rebuilds the open-to-close target separately for all 11 configured ETFs and
records each source feature dataset and target-price-history checksum in its monthly evaluation
artifact. Each model has 36 expanding-window monthly folds from 2021-01 through 2023-12 (752 OOS rows
per ETF); the combined portfolio evaluator verified all 8,272 labels and produced monthly portfolio
metrics and daily constituents. A small evaluator bug that reported the first prediction date as the
first execution date is fixed; the portfolio report now records 2021-01-05 as the first execution
date. The costed portfolio finished at Sharpe −1.547 and CAGR −19.6%; pooled AUC was 0.491. The
individual costed reports include buy-and-hold, momentum, and moving-average baselines; all 11 model
strategies had negative Sharpe. These negative results keep the models experimental. The 2024+
feature period and FNSPID timestamp quality remain unresolved. See
[`sector-portfolio-walk-forward-2026-11-07.md`](../backend/docs/sector-portfolio-walk-forward-2026-11-07.md)
for results, protocol, and reproducible artifacts.

The CMake build now has selectable AddressSanitizer+UndefinedBehaviorSanitizer and ThreadSanitizer
modes, and CI has a two-mode Ubuntu 24.04 job for Kafka, Protocol Buffer compatibility, and
feature-engine unit targets. Both
modes built and passed those two suites in a local Ubuntu 24.04 container with GCC 13.3, Protobuf
3.21.12, and the repository's `-Werror` settings. GCC surfaced and prompted fixes for misleading
indentation and Protobuf string-view setter portability. The ThreadSanitizer build emits GCC's
`-Wtsan` warning for Boost.Asio's atomic fences; that warning remains visible while other warnings
stay errors. The new GitHub Actions job has not run yet. A separate AppleClang/Homebrew ASan run
faulted inside Protobuf 36.2's hardened has-bit check during serialization; the cause is unknown,
so sanitizer evidence is from the Linux configuration that matches the container target.

The raw `market.raw.trades` topic now has an explicit 72-hour retention setting, and the replay
integration reads the effective Kafka topic configuration before exercising the retained fixture.
That fixture passed in 217.49 seconds. It spans 90 event-time minutes and does not simulate 72 hours
of record aging. A Protocol Buffer compatibility test now verifies both an older v1 reader consuming
the additive current message and the current reader consuming the earlier field set. The test passed
on the normal local build and under Ubuntu 24.04 GCC 13.3 AddressSanitizer+UndefinedBehaviorSanitizer
and ThreadSanitizer with Protobuf 3.21.12. The AppleClang/Homebrew Protobuf 36.2 sanitizer runtime
also crashed during the new fixture's serialization path; Linux remains the verified sanitizer
platform. This fixture checks only the additive-field wire contract, not Schema Registry policy or
all possible schema changes.

After these changes, the complete local C++ build succeeded and the full CTest run completed 21
entries in 227.67 seconds: 20 passed and the optional external news-inference integration skipped
because its runtime/model prerequisites were unavailable. This includes the new compatibility test,
the retention-configured Kafka/PostgreSQL replay integration (218.33 seconds), and the API snapshot
integration. `git diff --check` and Compose configuration validation also passed.

The deployed news-serving contract has since been tightened. Compose now points the API at the
11 per-sector manifests and XGBoost artifacts under `deploy/news_models`; the image packages those
artifacts and the pooled-output FinBERT graph, while excluding ignored experiment artifacts and the
logits-only graph. Both serving processes require FinBERT's pooled embedding output and validate its
runtime graph and tokenizer against the checked-in FinBERT manifest. The API also checks each sector
model's booster checksum, ordered feature-name SHA-256, FinBERT/tokenizer checksums, versions, and
aggregation schema before registering it. Aggregated feature JSON carries the same feature-name
SHA-256 for API-side validation. `/health` reports loaded news and market model counts. The targeted
build of `market-api`, `news-enricher`, and the training/NLP targets passed. Four focused tests
passed: the NLP feature-schema hash test, pooled FinBERT smoke test, deployed model-contract test,
and snapshot inference integration. The integration loaded all 11 sector models and reproduced its
checked XLK output. Compose parsing, shell syntax checks, all 11 manifest-hash checks, the frontend
production build, both Docker image builds, and `git diff --check` passed. The API and frontend
containers also passed the isolated UI-to-API proxy smoke check. This does not verify the live
market-stream-to-inference path.

The API now loads `data/metadata/sector_holdings_history.csv` through a point-in-time resolver. It
chooses only a sector snapshot whose `effective_from` is no later than the research date and whose
SEC `available_from` is strictly earlier; it ignores the sentinel `effective_to`, rejects malformed
rows, and withholds matches when the holdings period is more than 180 days old. Matched company
symbols include filed NAV weights and the IDs of supporting articles. The response distinguishes
missing data, no pre-cutoff snapshot, stale membership, and partial SEC symbol mapping. The frontend
shows matched holdings with the filing date and warns that unresolved issuer rows can make the list
incomplete. The CSV is included in the app image and Compose points the API at it. The resolver unit
tests load the checked-in SEC history, verify filing cutoffs and stale-data rejection; the snapshot
integration verifies an older eligible filing is used while a same-day filing is excluded. This
history currently ends in 2023, so it does not provide current holdings for present-day sessions.

The daily serving path now has a separate C++ `news-prediction-service`: `news-enricher` writes the
combined daily market/news snapshot and emits a versioned `NewsDailyFeatures` Protobuf; the consumer
validates the point-in-time window, ordered 36-feature schema, model checksum, FinBERT graph, and
tokenizer before running the shared XGBoost runtime. It queries citations using the event cutoff,
stores a research document under a deterministic source event ID, publishes a versioned
`ResearchSignal` Protobuf, flushes Kafka output, and only then commits the input offset. The
PostgreSQL source-event key makes signal-row replay idempotent; Kafka publication remains at least
once, so a crash after output flush and before offset commit can still duplicate the Kafka signal.
Unpromoted artifacts produce a Neutral recommendation field while retaining the raw experimental
model direction and probability; the event explicitly marks the probability uncalibrated. A Docker
Kafka/PostgreSQL integration passed from daily feature event through XGBoost, cutoff-scoped article
citation, durable research row, and Kafka signal. A separate disposable PostgreSQL test verified
that replay updates one research row. The stream now resolves article company mentions against the
same historical SEC N-PORT data used by the API, requiring the filing to be available before the
trading date and rejecting holdings older than 180 days. `ResearchSignal` and the stored document
carry matched companies, filed weights, supporting article IDs, membership status, and effective /
available dates. Unresolved SEC issuer symbols remain explicitly marked as incomplete. The Docker
integration checks the December 2023 XLK/MSFT match against the checked-in filing history. News
articles also receive transparent, versioned keyword themes with matched terms, supporting article
IDs, and aggregate sentiment; the API, stored signal, Protobuf event, and research page expose this
evidence. This is an auditable taxonomy, not FinBERT topic understanding or a validated thematic
model. The integration fixtures exercise cloud, semiconductor, and AI terms. The C++ API
now prefers a persisted signal only when its model ID, schema, date, coverage, and exact publication
cutoff match the loaded model and current feature snapshot; it reuses the same snapshot to attach SEC
holdings context. The API integration verifies that it serves the persisted Kafka result. If no
matching stream result exists, it uses the existing runtime inference path and labels that source.
The full Finnhub-to-UI replay remains open.

The local Compose frontend now reads research from the same C++ API used by the stack, through its
existing Nginx `/api/` proxy; its live market WebSocket uses the corresponding `/ws/` proxy. Hosted
builds can still use the Supabase research view by leaving `VITE_MARKET_API_BASE_URL` unset. The API
accepts `latest=true`, selecting the newest stored feature document on or before the requested date
and returning its actual date. The news-snapshot integration now verifies that behavior together
with the XLK held-out prediction. ETF tiles now overlay a streamed Kafka trade only while its event
time is within two minutes; the Finnhub quote remains visible when the stream is disconnected or
stale. The frontend production build includes both proxy paths. The container smoke check served
the bundle and successfully proxied the API system-status response. This closes the local API-to-UI
data-source mismatch. A daily-feature-to-inference Kafka path is now integrated, while the complete
raw-market/news-to-API/UI replay remains open.

A new Docker-backed product replay runs the C++ Finnhub-format market fixture through the real
ingestion producer, Kafka, bar aggregation, aligned feature engine, PostgreSQL, and the C++ API; it
asserts the resulting XLK five-minute bar is served by the API. In the same disposable Kafka and
PostgreSQL stack, a clearly labeled synthetic news fixture is published by `news-ingestion`, filtered
at the December 28, 2023 close, scored by frozen FinBERT, combined with point-in-time daily market
features, inferred by XGBoost, persisted as a research signal, and served by the same API with its
citation. `arrakis_market_news_product_integration` passed in 48.50 seconds. This closes the
fixture-ingestion-to-API segments for both domains. The integration script now also starts the
frontend's Vite development server and checks its `/api/v1` proxy for market bars and persisted news
insights. That revised Docker test has not yet been rerun. A separate local smoke test confirmed the
Vite proxy forwarded a query-scoped API request to a mock API, and the script passes `bash -n`.
The daily model builds its named market features from completed daily bars plus eligible current-
session five-minute bars in PostgreSQL at the point-in-time cutoff. The revised product fixture
deletes the fixture-date XLK/SPY daily bars and asserts that persisted `ret_1` and `spy_ret_1` use
Kafka-derived current-session bars; this assertion has not run because Docker Desktop is unhealthy.
The separate incremental feature-engine vector is still not part of the daily model schema, and the
test does not run the production Nginx frontend container or a live Finnhub provider; the entire
raw-market/news-to-UI replay remains open.
After this integration, the local `news-enricher` target rebuilt successfully and seven focused CTest
suites passed: Kafka streaming, Protocol Buffer compatibility, news NLP, market features, XGBoost
model runtime, API live-market, and feature-engine tests. The current CTest inventory contains 26
entries; the full suite was not rerun in this pass.
The first combined replay had exposed that one-shot `news-enricher` could count empty polls before its
Kafka group was assigned. It now starts that idle-exit timer only after receiving an assignment; the
updated service compiles and the seven local suites still pass. The Docker-backed integration passed
before this final guard and should be rerun when Docker Desktop storage is healthy.

The earlier logits-only walk-forward experiment paired a close-to-next-close label with a
next-open-to-same-day-close backtest. That mismatch invalidates its 1.232 and 0.539 net Sharpe
results. A new, aligned logits-only diagnostic produced 36 monthly OOS folds (752 predictions)
over 2021–2023 using the next-session open-to-close target and intraday execution. Its pooled AUC
was 0.486 and Brier score 0.274. With 1 bp fees, 2 bp half-spread, and 2 bp slippage per unit
turnover, the calibrated strategy returned a −0.851 Sharpe, −14.3% CAGR, and −43.8% maximum
drawdown; the raw strategy Sharpe was −0.424. Buy-and-hold returned 14.7% CAGR and 0.683 Sharpe
under the same report period. A market-only XGBoost control on the same folds had AUC 0.481 and net
Sharpe −0.264 raw / −0.452 calibrated, outperforming the logits-only strategy. These controls
exclude pooled embeddings and are not promoted. Their local reports are
`backend/artifacts/xlk_{market,logits}_open_to_close_*_2021_2023*`. A pooled-output FinBERT/XGBoost
run then used 36 monthly outer folds and 752 held-out predictions over 2021-01-04–2023-12-28.
The builder applied the next-session 09:20 ET cutoff and rechecked XLK company tickers against
historical SEC N-PORT snapshots using `available_from` strictly before the assigned article session;
58,230 articles passed membership and 9 were rejected. Article sentiment was weighted by filed
XLK NAV weight. Its manifest records the dataset, feature-schema, holdings, model and tokenizer
hashes and the membership/cutoff rules. Independent next-open-to-same-day-close label checks matched
all 752 labels. Dataset SHA-256 is
`8a484a249efe2af61f46ca38cff3003bfdf1e205daf03a86690d3291143cec8c`; manifest SHA-256 is
`910a06d6e0f2513bf4f800bf4f54afb5d6da4ce3bcf491453b20645cb07e602b`. However, FNSPID publication
timestamps remain `fnspid_utc_unverified` and have not been independently validated, so this remains
exploratory evidence. Raw classification accuracy was 0.509 versus a 0.528 positive rate, balanced
accuracy 0.484, AUC 0.470, and log loss 0.700. Fold-local calibration gave accuracy 0.519, balanced
accuracy 0.508, AUC 0.515, log loss 0.717, and ECE 0.076. At 1 bp fees, 2 bp half-spread and 2 bp
slippage per unit turnover, the calibrated strategy returned −0.009 Sharpe, −1.33% CAGR and −21.4%
maximum drawdown; raw returned −0.411 Sharpe and −9.73% CAGR. Buy-and-hold returned 0.683 Sharpe and
14.71% CAGR under the same period. A 2/5/8 bp-per-side raw cost stress returned −2.788 Sharpe and
−43.9% CAGR. This does not support the resume's 1.30 claim and the model remains unpromoted. Reports
are `backend/artifacts/xlk_finbert_pooled_open_to_close_*_2021_2023*`.

Every evaluator report now includes a 0.5×, 1×, 1.5×, and 2× sweep that scales the declared fee,
half-spread, and slippage assumptions together. For the calibrated XLK run, net Sharpe/CAGR range
from 0.555 / 7.7% at 0.5× to −1.138 / −17.2% at 2×; the baseline 1× case is −0.009 / −1.33%.
The optimistic 0.5× scenario shows material cost sensitivity and is not an empirical quote or
promotion result.

The C++ evaluator now adds a deterministic 20-session circular moving-block bootstrap (1,000
samples, seed 42) over aligned held-out daily net returns. The calibrated XLK Sharpe estimate is
−0.009 with a conditional 95% percentile interval of [−0.901, 1.044]; annualized excess return
versus buy-and-hold is −16.9 percentage points with interval [−36.6, 2.4] points. Raw strategy
annualized excess return versus buy-and-hold is −24.9 points with interval [−38.7, −11.7]. The
intervals are conditional on this fixed return path, block length, strategy, and costs; they do not
account for model selection or data-quality uncertainty. Reports record the requested and applied
block length, sample count, and seed; short histories cap the applied block length to their session
count.

The evaluator also groups XLK OOS predictions into low/high volatility using trailing 20-session
annualized close-to-close volatility as of the prior session close versus an expanding historical
median, after 60 prior volatility estimates. On the calibrated run, high-volatility observations
had AUC 0.521 and net Sharpe 0.054; low-volatility observations had AUC 0.511 and net Sharpe −0.192.
These are ETF-local descriptive strata, not independent macro regime evidence, and are not promotion
results.

The evaluator accepts a VIX history file for a separate broad-market volatility view. It classifies
the prior ETF session's VIX close against the expanding median of earlier VIX closes after 60 prior
observations, hashes the proxy file into the report, and reports classification and costed strategy
metrics for high-VIX, low-VIX, warmup, or unavailable groups. Synthetic tests verify the warmup and
both regimes and check that grouped performance rows align with assigned sessions. Re-running the
XLK evaluation with the checked-in VIX series produced 606 high-VIX and 146 low-VIX held-out rows.
The high-VIX group had AUC 0.525 and net Sharpe 0.402; the low-VIX group had AUC 0.471 and net Sharpe
−2.191. This descriptive split is imbalanced and does not establish a tradable conditional edge.
Reproduce the report with:

```sh
backend/build/debug/arrakis-research-backtest \
  --predictions backend/artifacts/xlk_finbert_pooled_open_to_close_36f_2021_2023.json.oos_predictions.csv \
  --prices backend/data/history/XLK.csv \
  --macro-regime-prices backend/data/history/VIX.csv \
  --output backend/artifacts/xlk_finbert_pooled_open_to_close_36f_2021_2023.json \
  --target-name forward_return_1d_open_to_close_up --bootstrap-samples 1000
```

The C++ report now repeats the deterministic paired circular-block bootstrap at requested lengths
of 5, 10, 20, and 40 sessions, using the same sample count and seed, and records both requested and
applied lengths. The CLI accepts `--bootstrap-sensitivity-block-sessions` to select unique positive
lengths. Unit coverage checks reproducibility and short-history capping. Rebuilt the pooled XLK
report with 1,000 samples across 752 predictions; every tested Sharpe interval still spans zero.
This makes dependence on the block-length assumption visible, but does not account for model
selection, timestamp, or dataset uncertainty. The focused test passed, and the complete C++ build
succeeded. The fast CTest set completed 20 entries with 19 passing and the optional external
news-inference integration skipped because its runtime/model prerequisites were unavailable. The
223-second Kafka/PostgreSQL replay integration had passed earlier in this implementation session,
before these research-only changes.

Broader host/firewall packet-loss modes, additional durability boundaries, physical 72-hour
retention replay, schema-compatible streaming inference, a full-path benchmark, robust
promotion evidence, AWS deployment, and a clean-clone full Compose build remain open. Backend and
frontend images have built locally, but existing predictions remain experimental.

## Resume claim status

| Resume claim | Status | Evidence and remaining gap |
|---|---|---|
| Sector ETF Buy/Sell/Hold signals with confidence scores | **Partially implemented; not validated recommendations.** | The API, UI, and per-sector FinBERT/XGBoost artifacts cover the 11 sector ETFs. Model outputs include a direction, estimated probability, and an explicitly uncalibrated distance from the decision threshold. The overview and outlook label unvalidated outputs as experimental research signals and state that probability is not a calibrated confidence score. The ETF detail route displays dated article citations, company mentions, matched keyword themes, and holdings context with membership-status caveats. Point-in-time SEC holdings matching returns cited, filed-weight constituents when the N-PORT snapshot is available before the session and no more than 180 days old. A versioned keyword taxonomy supplies linked theme evidence; it is not a learned topic model. The source history ends in 2023, unresolved issuer rows remain, and probability calibration is incomplete. Artifacts are `model_validated: false`; keep the research surface fail-closed until a promotion gate passes. See [`sector-finbert-models-2026-09-09.md`](../backend/docs/sector-finbert-models-2026-09-09.md) and [`xlk-model-deployment-2026-09-09.md`](../backend/docs/xlk-model-deployment-2026-09-09.md). |
| C++20 Finnhub WebSocket → Kafka via Boost.Beast, feeding a sector signal engine | **Daily-feature inference is implemented; full streaming signal path remains incomplete.** | The C++ Finnhub client, protobuf serialization, Kafka producer/consumer, and live API path exist. A separate daily XGBoost consumer validates feature and model contracts, persists research output, and publishes a Protobuf signal; its Kafka/PostgreSQL fixture passes. The expanded `arrakis_market_news_product_integration` script covers a dated Finnhub-format market fixture through Kafka aggregation and feature checkpoints, plus a point-in-time news fixture through FinBERT, market/news feature join, XGBoost, durable signal storage, API citations, and the Vite API proxy. The latest CTest attempt failed before assertions because Docker could not read a Kafka image blob, so the expanded path is not yet verified in one run. A mock-API browser review now confirms the ETF detail page renders a dated citation, theme evidence, affected holding, SEC filing caveat, and hold-out baseline; it does not cover the live Finnhub provider or prove the full fixture. The daily model's market inputs are rebuilt from historical daily bars plus cutoff-filtered 5-minute stream rows; the product fixture asserts same-session return parity. The separate incremental `market.features` schema is not directly consumed by the daily XGBoost model. The benchmark records 340,795–441,354 events/sec and a worst-trial p95 of 42 ms (p99 48 ms) on a local one-broker, one-producer/one-consumer setup. It measures only protobuf + Kafka transport; it excludes feature computation, persistence, and inference. See [`kafka-benchmark-2026-07-29.md`](kafka-benchmark-2026-07-29.md) and [`hourly-signal.yml`](../.github/workflows/hourly-signal.yml). |
| Duplicate and out-of-order trades handled with per-symbol watermarks, 5s lateness, and 15-minute deduplication | **Durable recovery path implemented and locally verified.** | The bar aggregator has per-symbol event-time watermarks, source-aware dead lettering, and a 15-minute per-symbol trade-ID cache with a global 1,000,000-entry cap by default. Finalized one-minute bars, their raw event IDs, and serialized Kafka output are persisted atomically; startup restores recent IDs and drains the transactional outbox before consuming raw events. Unit tests cover cache restoration, cross-symbol watermark isolation, late-trade cache use, and fail-closed capacity. The 223.06-second Docker replay test asserts pending outbox recovery and duplicate-output suppression after restart, then cold-replays 90 event-time minutes and verifies fewer than 1,000 recent trade IDs remain. Delivery remains at least once because a crash after Kafka flush but before recording outbox completion can duplicate output. Physical 72-hour retention replay, broader host/firewall packet-loss, and redundant-broker durability remain open. See [`aggregation.cpp`](../backend/services/bar_aggregator/src/aggregation.cpp), [`postgres.cpp`](../backend/libs/database/src/postgres.cpp), [`bar_aggregator.json`](../backend/config/bar_aggregator.json), and [`streaming_core_test.cpp`](../backend/tests/streaming_core_test.cpp). |
| FinBERT + market-price XGBoost predicts next-day direction with Sharpe 1.30 | **Pipeline exists; the Sharpe claim is unsupported and the directional model is not promoted.** | FinBERT, fixed-schema XGBoost, sector artifacts, manifests, held-out predictions, and C++ inference exist. The latest pooled-embedding XLK experiment has raw AUC 0.470 and calibrated intraday Sharpe −0.009 after stated costs; buy-and-hold Sharpe was 0.683. A fresh 11-sector walk-forward has 36 monthly folds per ETF, pooled AUC 0.491, and net portfolio Sharpe −1.547; every per-ETF strategy has negative net Sharpe and trails its buy-and-hold baseline. FNSPID timestamps remain unverified, so these results are exploratory. The feature datasets end in 2023; a later untouched evaluation is still open. Keep all artifacts experimental; the 1.30 net Sharpe is unsupported. See [`sector-portfolio-walk-forward-2026-11-07.md`](../backend/docs/sector-portfolio-walk-forward-2026-11-07.md), the [portfolio report](../backend/artifacts/sector_portfolio_open_to_close_36fold_2021_2023_2026-11-07.json), and the existing XLK reports [`xlk-walk-forward-evaluation-2026-08-05.md`](../backend/docs/xlk-walk-forward-evaluation-2026-08-05.md) and [`xlk-xgboost-retrain-2026-08-10.md`](../backend/docs/xlk-xgboost-retrain-2026-08-10.md). |

### Current assessment

There is real implementation behind all four bullets. The transport benchmark is reproducible at
its documented, narrower scope. The ingestion, event-time aggregation, model training, inference,
and research UI are substantially present. The daily-feature-to-XGBoost path now has local
Kafka/PostgreSQL replay evidence, but the complete Finnhub-to-UI path remains open. New local integration evidence covers PostgreSQL and
single-node broker stop/restart recovery, in-place client reconnect, group reassignment with held
offsets, duplicate replay, in-window event-time reordering, post-watermark dead lettering, and
recovery at persistence-before-publication and publication-before-offset-release boundaries. The
latest focused integration also injects a PostgreSQL statement error and process exit inside an open
transaction, stops PostgreSQL during an open transaction, detaches its network endpoint while the
server stays healthy, and exercises a real Kafka flush timeout followed by replay. The database
adapter imposes a 10-second asynchronous I/O deadline and resets a timed-out connection. Normalized
snapshots verify 108-row window parity after database-stop and network-partition replay, plus a
1,548-row full-topic rebuild from a fresh consumer group. The latter spans 90 event-time minutes but
does not simulate 72 hours of broker residence. Broader host/firewall packet-loss modes, physical
long-retention replay, and the complete raw-market/news-to-UI path remain unverified. Backend and
frontend image builds succeeded; an isolated API-plus-UI container smoke check confirmed the
frontend proxy reaches the API.
Recommendations remain experimental.
A correctly aligned pooled FinBERT/XGBoost diagnostic also loses to buy-and-hold after costs and
has not been promoted. Its publication timestamps remain unverified. Do not use the 1.30 Sharpe
number; revise resume wording to match reproducible results unless later evidence clears the
predeclared promotion gate.

## Ordered completion plan

### 1. Freeze the product and evidence contract

- Define the public output for each sector ETF: direction, probability, calibration status, target
  horizon, as-of/cutoff time, signal strength, supporting themes, affected holdings, article
  citations, model/data versions, and research-only disclaimer.
- Label model probability as an estimate until held-out calibration is measured. Do not call it
  confidence or a recommendation when the artifact is experimental.
- Keep prediction display separate from model promotion. No order placement or brokerage execution.
- Create a single acceptance checklist mapping each resume statement to source, artifact, test, and
  benchmark evidence.

**Exit condition:** API and UI use the same versioned contract; experimental state and timestamps
are visible in exported data and the research surface.

### 2. Make the market stream correct under failure

- Keep the symbol as the Kafka ordering key and document partitioning, producer idempotence,
  acknowledgements, consumer groups, offset commits, and actual delivery semantics.
- Keep the repaired aggregator path in [`main.cpp`](../backend/services/bar_aggregator/src/main.cpp)
  fail-closed: persist bars before publishing them, flush publication before releasing held source
  offsets, and stop after bounded PostgreSQL retries so uncommitted work is replayed. Malformed and
  late trades now go to the dead-letter topic with source topic/partition/offset, input key, original
  bytes, and failure reason.
- Bound in-memory queues and dedup/replay state. Kafka producers now cap their queue at 50,000
  messages/262,144 KiB and poll delivery callbacks to retry a full-queue enqueue for up to 30 seconds;
  exhaustion fails explicitly, and source-offset consumers leave the input uncommitted. Live Finnhub
  ingestion fsyncs each parsed frame into a bounded local journal (200,000 trades/256 MiB by default),
  persists the spool in Compose, and replays it before reconnecting to the provider. Finnhub still has
  no durable source offset, so provider disconnects can require historical backfill. The Kafka failure suite now contains a one-message-queue recovery
  probe that stops its isolated broker, requires an observed queue-full retry, restarts Kafka, then
  checks that both records arrive once and in order. The fixture builds, shell/Compose checks pass,
  and all 18 selected non-container CTest entries pass; the broker-backed assertion remains unrun
  because of the local Kafka image-store I/O failure. The
  producer retry totals are exposed for ingestion, feature, bar, and DLQ publication and shown in the
  Grafana stream dashboard, with a Prometheus warning on observed queue saturation. Ingestion now
  stops and reconnects after synchronous Kafka enqueue errors or asynchronous delivery failures;
  those failures are no longer misclassified as malformed trades and trigger an operational alert.
  A broker-backed test now checks that all trades in the failed frame replay before a fixture resumes,
  with duplicates accepted as at-least-once delivery; it remains unrun while Docker cannot read its
  Kafka image blob. Unit coverage verifies restart recovery, capacity rejection, corruption failure,
  single-writer locking, and recovery from a torn final append.
  The aggregator
  now reads allowed symbols from the
  canonical universe file, routes unsupported symbols to the DLQ, and caps its rolling per-symbol
  exact-ID cache globally at 1,000,000 entries by default. Hitting the cap stops before adding the trade and
  leaves its source offset uncommitted; Prometheus reports utilization and warns near capacity.
  Finalized one-minute bars, raw trade IDs, and serialized output records now share a PostgreSQL
  transaction; startup restores the 15-minute ID horizon and delivers pending outbox records before
  consuming new input. Export consumer-lag estimates, sampled/assigned
  partitions, event throughput, error counts, late/duplicate counts, and per-record processing
  histograms. These metrics are integrated in the aggregator and feature engine and the recovery
  fixture verifies their availability. Local Prometheus rules cover scrape health, lag availability,
  partial/high estimates, query failures, handler p95, dead-letter traffic, repeated transient
  Kafka client errors, producer queue backpressure, market-ingestion publish failures, and dedup-cache utilization. The fixture verifies in-place reconnect, group reassignment with held
  offsets, and restart after persistence-before-publication and publication-before-source-commit.
  The fixture also injects an SQL error and a process exit inside bar persistence, stops PostgreSQL
  during an open transaction, and stops Kafka while the aggregator is about to publish. It verifies
  transaction rollback/retry, process-death/server-stop/network-partition recovery, and flush-timeout
  replay. The database adapter bounds I/O operations at ten seconds and resets timed-out connections
  before the existing bounded retries run.
- The current Docker integration covers malformed protobuf metadata, duplicate feature replay,
  database outage fail-stop, an injected PostgreSQL statement error with rollback/retry, process death
  and database server stop inside open transactions, service restart recovery, accepted out-of-order
  trades inside the
  5-second lateness window, post-watermark dead letters, in-place consumer reconnect after a
  single-node broker restart, second-member group reassignment while offsets are held, two crash
  boundaries, transaction rollback/retry, process-death/server-stop/network-partition rollback, and
  a real Kafka flush timeout followed by replay. It verifies that `market.raw.trades` has an
  explicit 259,200,000 ms retention setting, but does not wait 72 hours to test physical expiry. A
  separate accelerated topic-retention fixture now exercises actual segment expiry; it still needs
  a healthy broker run and does not replace a 72-hour survival check.
  It compares all normalized rows in the 1-minute and 5-minute bar windows against a clean-ingestion
  snapshot, then cold-replays the complete retained raw-topic fixture into cleared bar tables and
  compares all persisted rows. Actual 72-hour record survival, broader packet-loss injection, and
  failures at the remaining durability boundaries remain open.
- Document graceful shutdown and recovery. Do not claim exactly-once; use and document the verified
  delivery semantics.

**Exit condition:** automated integration evidence demonstrates no silent event loss across the
specified retry, persistence, interruption, and replay cases; duplicate persistence is harmless.

### 3. Rebuild and gate the research experiment

- Keep the approved production research path FinBERT ONNX plus one XGBoost head per sector ETF.
  Keep model inputs numeric, named, ordered, and hashed. Record dataset checksum, feature schema,
  target/cutoff, train/validation/test boundaries, threshold, FinBERT/tokenizer/aggregation
  versions, and held-out predictions in every artifact.
- The sector batch builder resolves company tickers against SEC N-PORT snapshots, requires
  `available_from` strictly before the article session, weights sentiment by filed NAV weight, and
  records the holdings file hash and membership counts. The sector importer records raw and
  normalized FNSPID byte counts and SHA-256 values; the combined-dataset builder verifies and
  propagates that lineage. The declared CC BY-NC 4.0 license was checked
  against the dataset card and upstream repository, but the repository has contradictory reuse
  notices and third-party article rights remain unverified; see
  [`FNSPID data provenance`](../backend/data/fnspid/README.md). The timestamp field still has
  `fnspid_utc_unverified` status and has not been independently validated. SEC N-PORT coverage begins
  in 2019; do not backfill earlier membership by carrying future constituents backward.
- Freeze the target, features, promotion criteria, and final untouched period before tuning.
  Evaluate at least 28 documented chronological out-of-sample periods across multiple regimes;
  fit preprocessing, selection, calibration, and thresholds only inside each training/validation
  window. Keep later data sealed for prospective confirmation.
- Report accuracy, balanced accuracy, ROC AUC, log loss, and calibration separately from financial
  performance. Include buy-and-hold, momentum, and moving-average baselines.
- The C++ event-driven backtest charges fees, spread, slippage, turnover, and execution delay and
  enforces a configured maximum long exposure. It now fails closed unless the declared
  next-session open-to-close target, one-session delay, and intraday hold mode match every OOS label
  recomputed from price bars. Profit factor uses net closed-trade returns. The evaluator now reports
  deterministic circular-block uncertainty for aggregate net Sharpe and paired annualized excess
  return versus buy-and-hold, a 0.5×–2× sensitivity sweep over the declared transaction-cost
  components, ETF-local volatility strata, and optional broad-market VIX strata using only prior
  data. The new multi-sector portfolio evaluator accepts one held-out prediction CSV per ETF,
  recomputes every label against that ETF's next-session open and close, ranks above-threshold
  signals deterministically, and enforces both a total position count and per-ETF and whole-portfolio
  gross-exposure caps. It allocates equal weights up to those caps, charges entry and same-session
  exit costs, records daily constituents and exposures, and emits net Sharpe, Sortino, CAGR, drawdown,
  hit rate, profit factor, and first/last execution dates for every monthly fold. Its JSON includes
  SHA-256 hashes for every prediction and price file. The 12-case backtest suite passes. The CLI also
  reproduced the prior pooled XLK result from 752 held-out rows over 36 monthly folds (net Sharpe
  −0.009127, Sortino −0.012965, CAGR −0.013327), providing a single-ETF parity check. An all-ETF
  portfolio report is now produced from 11 separate target-rebuilt XGBoost evaluations, with 36
  monthly folds per ETF over 2021–2023 and 8,272 verified portfolio prediction rows. Portfolio
  pooled AUC is 0.491; after-cost Sharpe is −1.547, CAGR −19.6%, and maximum drawdown −51.7%. Every
  per-ETF model strategy has negative net Sharpe and trails its individual buy-and-hold Sharpe; the
  reports also include momentum and moving-average baselines. The target-price-history checksum is
  recorded for each model, and the portfolio report hashes each prediction and price input. This
  clears the multi-sector artifact and fold-count sub-gate, not the research promotion gate: FNSPID
  timestamps are not verified and no later untouched feature period is available in these inputs.
  Keep the 1.30 net Sharpe unsupported. The parity output is checked in as
  [`xlk_portfolio_backtest_parity_2021_2023.json`](../backend/artifacts/xlk_portfolio_backtest_parity_2021_2023.json)
  with the matching [daily return series](../backend/artifacts/xlk_portfolio_backtest_parity_2021_2023.returns.csv).
  The debug and core-only builds of the evaluator pass, and all 18 non-container CTest entries pass.
  Container-backed replays were not rerun: Docker's local image listing fails on a missing
  containerd content-store blob with an input/output error.
- Promote only if pre-registered gates pass across the required periods and later holdout. Treat
  1.30 net Sharpe as a result to test, not an optimization target. If the result is null or negative,
  retain the negative finding and keep directional output experimental or neutral.

**Exit condition:** a clean, reproducible report package covers 28+ folds, costed baselines,
calibration, a sealed final period, and every artifact checksum; no claim depends on a retrospectively
selected window.

### 4. Connect the validated research path to the streaming product

- Join finalized market bars and point-in-time news features using explicit event/session cutoffs.
- Make the API load only artifacts whose ETF, target, feature hash/order, runtime versions, and
  promotion metadata pass validation. Fail closed on missing/stale features, incompatible models,
  or failed prediction checks.
- Return direction and probability with the contract from step 1. Include supporting article links
  and point-in-time holdings context. The API now maps matched company entities against SEC N-PORT
  snapshots only when their `available_from` precedes the session and the holdings report is no
  older than 180 days; the UI marks mapped holdings as partial because unresolved issuer rows remain.
  Current-date membership is unavailable because the checked-in source ends in 2023. Show all-sector
  experimental predictions as research output, never as proven trade advice.
- Local development and Compose build the frontend against the C++ `/api/v1` and `/ws/v1/market`
  same-origin proxies; Vite proxies both paths to port 8080, and ETF tiles display only streamed
  trades no older than two minutes. Hosted builds retain Supabase when `VITE_MARKET_API_BASE_URL` is
  unset, and do not attempt a localhost WebSocket connection. The C++ API supports
  latest-on-or-before date selection, and the API integration verifies the returned date and
  experimental model ID. The expanded product fixture now exercises Finnhub market replay and
  news-driven prediction through the API proxy, but its latest CTest attempt failed before
  assertions because Docker could not read a Kafka image blob. A narrower daily-feature-to-XGBoost-
  to-database/Kafka integration remains verified. Browser-rendered UI behavior and the live Finnhub
  provider are still outside the fixture.
- Exercise the full path from Finnhub fixture/live input through Kafka, aggregation, feature/news
  join, inference, persistence, API, and UI using replayable fixtures.

**Exit condition:** deterministic fixture replay produces the same stored and displayed research
result, and no stale or invalid model can produce a promoted signal.

### 5. Re-measure the resume performance claims end to end

- Preserve the existing Kafka transport benchmark as a transport-only result.
- Market-bar and FeatureEvent schemas now carry minimum and maximum raw-trade receive timestamps.
  The feature engine exports latency histograms from raw receipt to feature checkpoint, including
  any generated feature output flush and the PostgreSQL processed-bar marker. Missing, future, and
  over-one-hour-old timestamps are excluded. This makes the market-to-feature-checkpoint stage
  measurable, but it still excludes
  inference, API delivery, and source-offset commit; it is not the full-path benchmark.
- The news prediction consumer separately measures daily-feature publication through XGBoost
  inference, citation/theme lookup, PostgreSQL signal persistence, and Kafka signal flush. It starts
  after FinBERT and market/news feature assembly and excludes API/UI delivery and offset commit.
  Prometheus and Grafana expose this stage; its Docker fixture assertion awaits a healthy local
  Kafka image store.
- Add a separate full-pipeline benchmark that includes ingestion/serialization, Kafka, aggregation,
  feature calculation, inference, and the selected persistence boundary. Record hardware, OS/build,
  dataset or generator, message size, partitions, concurrency, duration, warmup, sample count,
  failures, and percentile method.
- Publish p50/p95/p99 and throughput together with the benchmark artifact. Verify the resume's
  340K+ events/sec and 42 ms p95 targets with repeated trials at the declared scope before using
  them. Do not relabel the current transport-only measurement as end-to-end latency.
- Profile before optimization and retain before/after benchmark evidence for any performance
  claim.

**Exit condition:** a clean repeated run supports the stated scope and percentiles, or the resume
uses the narrower measured result.

### 6. Complete packaging, CI, and deployment evidence

- Keep the Docker Compose stack reproducible across ingestion, Kafka, PostgreSQL, migrations,
  aggregation, API, news enrichment, frontend, Prometheus, and Grafana. Add readiness/health checks,
  bounded-resource configuration, dashboards, and alerts.
- A local [market-stream runbook](../backend/docs/local-operations-runbook.md) now covers service
  inspection, offsets, database recovery, metrics, dead-letter decoding, and shutdown. Local
  Prometheus alert rules cover stream target health, consumer-lag availability/partial/high
  estimates, lag query errors, repeated transient Kafka client errors, handler p95, dead-letter/
  rejected input, producer backpressure, ingestion publish failures, both cache limits, and feature-ID cleanup failures. The full 13-rule file and
  Prometheus config pass local `promtool` validation, and Compose configuration parses. This also
  fixes a rules-file path mismatch that made the config fail host-side validation. The hosted CI job
  has not run. Backend and frontend images build and the UI-to-API route passed an isolated
  container smoke check. Still verify a clean full-stack Compose build and exercise all services
  together from a fresh checkout.
  A fresh Compose image build was attempted on 2026-11-07: the frontend production bundle built and
  the backend compiled all 105 CMake targets in its Debian container, but Docker Desktop then
  failed to export the repeated `arrakis-backend:local` service builds with containerd content-store
  and `metadata.db` input/output errors. Subsequent image listing and inspection returned missing
  content-blob errors. The backend image export and full-stack Compose build are therefore not
  verified by this attempt. I consolidated the backend build declaration to `market-api` to avoid
  requesting concurrent exports of the same tag, and Compose configuration validation passed;
  Docker Desktop storage recovery is still needed before retrying the image export.
- A single-host AWS Terraform stack now defines the VPC, public ALB, ECR, encrypted EC2 host,
  Secrets Manager metadata, scoped host/GitHub IAM roles, branch-limited GitHub OIDC, manual image
  publishing, SSM deployment, smoke checks, and app rollback. On 2026-11-08, Terraform 1.17.1
  formatting, validation, and a refreshed read-only plan against account `878553493463` succeeded:
  30 resources to add, none to change or destroy. The plan uses the Canonical Ubuntu 24.04 LTS amd64
  us-east-1 image pinned in the example variables. It has not been applied or exercised. The
  configured AWS principal cannot read Canonical's public SSM parameter or describe AMIs/AZ names,
  so the stack takes an explicit, region-specific AMI ID and Availability Zone IDs instead.
  Read-only preflight found no existing OIDC provider, Arrakis roles, matching VPC, ECR repositories,
  or log groups. The principal lacks permission to inspect the candidate secret and load balancers,
  and the plan cannot guarantee create permissions for every resource. No write call has been made.
  The estimated $96/month base is itemized in `backend/docs/deployment-plan.md` and excludes
  usage-based charges; a region-specific calculator estimate and conflict/permission review are
  still required before apply.
- CI now defines C++ build/tests, frontend checks, model-artifact integrity, Protocol Buffer
  compatibility coverage, and an Ubuntu 24.04 Address+Undefined/Thread sanitizer matrix for the
  streaming, compatibility, and feature-engine suites. The instrumented suites pass locally on
  Ubuntu 24.04; the GitHub Actions workflow still needs its first successful hosted run.
- The repository now has a single-host AWS infrastructure and manual deployment path, with a
  clean read-only plan for 30 additions. Remaining work is to review/authorize billable provisioning,
  confirm AWS create permissions and resource conflicts, populate AWS secrets, build and scan both
  images in CI, deploy through GitHub OIDC/SSM, run post-deploy smoke and recovery checks, and decide
  whether the project needs a later multi-AZ deployment design.

**Exit condition:** a fresh clone can build and exercise the local stack in CI, and the AWS
deployment can be reproduced, observed, recovered, and rolled back without storing credentials in
the repository.

## Suggested milestone order

1. **Truth and correctness:** freeze the API/evidence contract; repair offset/error handling; add
   retry/DLQ and stream recovery integration coverage.
2. **Research gate:** freeze data and evaluation protocol; complete the cost-aware backtest and
   28+ period evaluation; retain rejected results.
3. **Product integration:** connect only schema-valid artifacts to the complete market/news/API/UI
   path and show citations plus calibration state.
4. **Performance and operations:** run the full-pipeline benchmark; finish container/CI/monitoring
   and AWS deployment evidence.
5. **Resume update:** use only statements whose evidence links to a checked-in artifact, passing
   test/CI run, or reproducible deployment report.
