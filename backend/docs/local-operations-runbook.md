# Local market-stream operations runbook

This runbook covers the Docker Compose Kafka, PostgreSQL, market-stream, news-enrichment,
news-prediction, and feature-engine paths.
The local broker is single-node with replication factor one. Legacy boundaries are at-least-once and may
publish duplicates across a crash boundary. The opt-in hybrid bar-aggregation mode adds Kafka transactions
and PostgreSQL checkpoint reconciliation, but has bounded fault evidence only and no global exactly-once
claim; see [delivery semantics](stream-delivery-semantics.md) and
`../../handoff/ARRAKIS_V2_HANDOFF.md` (Verified evidence item 1).

## Check service state

From `backend/`, inspect Compose services and recent logs:

```sh
docker compose ps --all
docker compose logs --since=10m kafka postgres bar-aggregator feature-engine news-enricher news-prediction-service
```

Prometheus is available at `http://localhost:9090`. Grafana is available at
`http://localhost:${GRAFANA_HOST_PORT:-3001}` and loads the provisioned Arrakis market-stream
dashboard. Set `GRAFANA_ADMIN_PASSWORD` before exposing Grafana outside the local machine. The
dashboard reports throughput, error/backlog counters, cache utilization, and estimated lag for the
bar-aggregator and feature-engine consumer groups. Lag is estimated from committed offsets and each consumer's cached
high watermarks. Compare `kafka_consumer_lag_partitions_estimated` with
`kafka_consumer_lag_partitions_assigned`; a partial estimate may omit partitions without cached
offsets. Lag remains unavailable until a consumer has an assignment and at least one usable
partition. The dashboard also shows per-record handler duration p50 and p95 for the aggregator and
feature engine. This timer starts after Kafka poll and ends after the record's handler, including
database or Kafka work performed there; it is not end-to-end event latency.
The dashboard also reports raw-trade-receive to feature-checkpoint latency. It spans completed-bar
alignment, any generated feature Kafka flush, and the PostgreSQL processed-bar marker; it does not
include model inference, API delivery, or the Kafka source-offset commit. The engine ignores missing,
future-dated, and over-one-hour-old receive timestamps so historical replay does not pollute the
live latency histograms. The Prometheus histogram has finite buckets through 10 minutes to cover
the five-minute bar and alignment cadence.
The news prediction panels show daily-feature publication through inference, PostgreSQL signal
persistence, and Kafka output flush. They exclude FinBERT and market/news feature construction,
market ingestion, API/UI delivery, and the consumer offset commit.

Prometheus evaluates local rules from `prometheus-alerts.yml`; inspect their current state at
`http://localhost:9090/alerts`. The rules cover scrape failures, unavailable/partial/high lag
estimates, lag-query errors, repeated transient Kafka client errors, handler p95, dead-letter/rejected
traffic, and stream event-ID cache utilization. It warns on market-ingestion spool backlog and raises
a critical alert when ingestion reaches spool capacity. It also alerts when persisted feature-ID
retention cleanup fails. No Alertmanager receiver
is configured, so these rules appear in Prometheus but do not send notifications.

The aggregator reports `bar_aggregator_deduplication_cache_entries`,
`bar_aggregator_deduplication_cache_capacity`, and
`bar_aggregator_deduplication_entries_restored`. The default cap is 1,000,000 IDs. If startup
recovery or the live cache reaches the cap, the service exits before accepting the next new ID or
committing past its source offset. Inspect the fatal log and cache utilization, then adjust the
configured cap only after checking available memory and expected 15-minute event volume. Finalized
minute bars, their raw trade IDs, and output payloads are stored in one PostgreSQL transaction;
startup replays pending output before consuming raw trades. Delivery remains at least once: a crash
after Kafka flush and before the outbox status update may publish a duplicate. Downstream consumers
must tolerate duplicate bar IDs.

To inspect an output backlog and the durable deduplication-window size:

```sh
docker compose exec -T postgres psql -U market_app -d market_data -c \
  "SELECT COUNT(*) AS pending_bar_outputs FROM market_bar_outbox WHERE published_at IS NULL;"
docker compose exec -T postgres psql -U market_app -d market_data -c \
  "SELECT COUNT(*) AS retained_trade_ids FROM market_processed_trade_events;"
```

Restarting `bar-aggregator` drains pending output before it consumes the raw topic. Published outbox
rows older than seven days and trade IDs outside each symbol's event-time horizon are pruned by the
service.

The feature engine reports `feature_processed_bar_id_cache_entries` and
`feature_processed_bar_id_cache_capacity`. It restores only processed IDs within the configured
`processed_bar_retention_days` horizon (30 days by default), prunes its in-memory index as events
age out, and deletes older database markers hourly. If the restored or live cache reaches its
`maximum_processed_bar_ids` bound (200,000 by default), the service stops before publishing or
committing that alignment bucket so Kafka can replay it after capacity is addressed. Inspect
retained event counts with:

```sh
docker compose exec -T postgres psql -U market_app -d market_data -c \
  "SELECT COUNT(*) AS retained_feature_ids, min(event_time), max(event_time) FROM feature_engine_processed_bars;"
```

Capacity is checked before output publication, then IDs are cached after the output flush and
database marker write. A crash between publication and marker persistence can replay and republish
the feature/error event; this remains at-least-once delivery. Increasing the cache cap should follow
a memory review. `feature_processed_bar_prune_failures_total` indicates the database retention job
is failing and can cause the marker table to grow.

The separate in-flight deduplication map is bounded by `maximum_seen_event_ids` (100,000 by
default) and `deduplication_window_minutes` (120 by default). It prunes against the highest event
time seen, so out-of-order arrivals do not prevent old IDs from aging out. The dashboard shows its
utilization beside the processed-ID cache. If it reaches capacity, the service stops with the
current source offsets uncommitted; correct the ordering/input-rate cause or adjust the bound after
checking memory.

The dashboard also plots `kafka_consumer_transient_errors_total`. These counters record librdkafka
transport, resolver, and all-brokers-down errors observed by the consumer client. During a local
broker restart the consumers should remain running and resume work when Kafka returns; persistent
growth outside a planned outage warrants checking broker health and service logs.
For the legacy ingestion boundary, market ingestion writes each validated Finnhub frame to a local write-ahead spool and calls `fsync`
before publishing its trades to Kafka. A frame is acknowledged and removed from the pending journal
only after Kafka flush reports successful delivery. On a Kafka failure the service closes the source
connection, retries with bounded backoff, and drains the oldest pending spool records before opening
a new Finnhub connection. Ingestion delivery remains at-least-once: a crash after Kafka delivery and before the
durable spool acknowledgement can publish duplicate event IDs, which downstream consumers must
deduplicate. The ingestion producer does not transact the PostgreSQL spool with Kafka, and no
global exactly-once guarantee is established.

The default spool is `var/spool/market-ingestion`, capped at 200,000 records or 256 MiB. Compose
mounts it on the persistent `market_ingestion_spool` volume at
`/var/lib/arrakis/ingestion-spool`. `ARRAKIS_MARKET_INGESTION_SPOOL_PATH`,
`ARRAKIS_MARKET_INGESTION_SPOOL_MAX_RECORDS`, and
`ARRAKIS_MARKET_INGESTION_SPOOL_MAX_BYTES` configure the path and bounds. Inspect
`market_ingestion_spool_pending_records`, `market_ingestion_spool_pending_bytes`,
`market_ingestion_spool_replayed_records_total`, and `kafka_trade_publish_failure_total` in
Prometheus or the Grafana spool panel. A capacity limit, lock conflict, or journal integrity failure
stops the process before it accepts another source frame; Compose may restart it, but it will remain
stopped until the underlying storage/configuration issue is fixed. Preserve the spool volume during
normal recovery; `docker compose down --volumes` deletes it.

The spool protects frames already read by this client during Kafka outages. Finnhub does not provide
a durable event offset or historical WebSocket replay, so a provider disconnect or outage can still
leave an interval that requires historical backfill before treating the raw stream as complete.
Producer queue pressure is tracked with `kafka_producer_queue_full_retries_total` for ingestion and
feature publication, plus separate bar and dead-letter producer counters in the aggregator. A rise
means the bounded producer queue filled and the client had to poll delivery callbacks before it
could enqueue more data. Check broker availability, publish rate, and service logs; a sustained full
queue eventually causes `publish` to fail after 30 seconds. The bounded wait can be tuned from 1 to
300,000 ms with `ARRAKIS_KAFKA_PRODUCER_QUEUE_FULL_TIMEOUT_MS`; the default is 30,000 ms. Keep this
finite so source processing cannot block indefinitely during an outage.
The bar aggregator and feature engine also expose `kafka_offset_commit_deferrals_total`. A deferral
means the partition is no longer assigned or Kafka did not acknowledge that commit; the local
frontier remains behind it so restart or reassignment can replay the work. Brief increases during a
rebalance are expected; sustained increases with growing lag need investigation.
The replay integration also checks that the aggregator survives a group membership change while
bar offsets are held: a temporary second member consumes new records without committing them, then
leaves, and the original aggregator persists the complete window. A separate fixture verifies
synchronous commit acknowledgement for an owned partition and deferral for one revoked during group
reassignment. Test-only failpoints cover the
boundaries immediately after database persistence and Kafka output flush; failures inside those
operations are not injected.

Inspect committed consumer positions with the configured groups:

```sh
docker compose exec -T kafka kafka-consumer-groups.sh \
  --bootstrap-server kafka:9092 --describe --group bar-aggregator-v1
docker compose exec -T kafka kafka-consumer-groups.sh \
  --bootstrap-server kafka:9092 --describe --group feature-engine-v1
```

## Recover after a PostgreSQL outage

The bar-aggregator stops after bounded database retries. The feature engine also exits if a required
database operation fails. Compose restarts both services; if they are not running after PostgreSQL
is healthy, start them again:

```sh
docker compose up -d postgres
docker compose ps postgres
docker compose up -d bar-aggregator feature-engine
docker compose logs --since=5m bar-aggregator feature-engine
```

Both consumers resume from their last committed offsets. The aggregator replays trades whose bars
were not durably persisted. PostgreSQL bar keys and processed-feature markers make replayed writes
safe, while Kafka output can still contain duplicates if a crash lands after a successful publish
and before the source commit. Do not reset consumer offsets as a routine recovery action.

If a consumer exits with `outside retained offset range`, Kafka has expired data behind that group's
committed position. The consumer intentionally stops instead of skipping to the earliest remaining
record. Check the topic's low/high watermarks and the group's committed offsets before choosing a
recovery point:

```sh
docker compose exec -T kafka kafka-consumer-groups.sh \
  --bootstrap-server kafka:9092 --describe --group bar-aggregator-v1
docker compose exec -T kafka kafka-get-offsets.sh \
  --bootstrap-server kafka:9092 --topic market.raw.trades --time -2
docker compose exec -T kafka kafka-get-offsets.sh \
  --bootstrap-server kafka:9092 --topic market.raw.trades --time -1
```

Restore missing raw events from an archived source before restarting from an earlier offset. If no
archive exists, record the exact missing range and explicitly accept the incomplete replay before
changing the group position; that replay must not be described as a complete rebuild. New consumer
groups with no committed offsets initialize at the earliest retained record.

## Recover the news aggregate after an enricher restart

The news enricher reconstructs its active publication-window aggregate from PostgreSQL before it
polls `news.raw.articles`. It reads only articles with persisted NLP features and the target ETF
entity, restores their sentiment values and the first eight pooled-embedding dimensions, and checks
that the stored FinBERT/tokenizer versions and news-feature schema match the active model. Rows
without a completed NLP record are excluded, while incompatible versions or embedding dimensions
stop the service rather than mix feature contracts. Compose restarts the service automatically;
inspect restore failures in its logs:

```sh
docker compose logs --since=5m news-enricher
docker compose ps news-enricher postgres
```

The `arrakis_news_enricher_recovery_integration` test uses a disposable database to verify
publication-window boundaries, ordering, entity recovery, and reconstructed aggregate values.
Without an explicit `NEWS_PREDICTION_WINDOW_START_UNIX_MS`, the service uses midnight in New York
for the active date, including DST transitions. While the session is open it persists per-article
FinBERT results but waits for matching end-of-day bars before writing the combined daily snapshot;
after close it retries that snapshot while idle. A one-shot enrichment run fails if those bars are
not ready. Closed-session cutoffs stay fixed at 16:00 ET, including weekend restarts.

## Recover the daily XGBoost signal consumer

The enricher publishes named, ordered daily feature values to `news.daily.features`. The
`news-prediction-service` validates the Protobuf schema, ETF, trading date, New York publication
window, feature order, and model/FinBERT/tokenizer checksums before inference. It stores the research
document using a deterministic `source_event_id`, publishes `research.signals`, flushes the producer,
then commits the source offset. The database row is idempotent on replay; Kafka output is at least
once and can contain a duplicate if the service stops after publication but before committing.
Signals from unpromoted artifacts are marked experimental and use `Neutral` as the recommendation
field while retaining the raw model direction separately. Their probability is not calibrated.
Article citations are selected at the event cutoff. Affected holdings are resolved from
`ARRAKIS_SECTOR_HOLDINGS_HISTORY` with the same strict filing cutoff and 180-day freshness limit
used by the API. Each match includes its filed weight and supporting article IDs; membership status
and filing dates are preserved in the Protobuf and stored document. The mapping is explicitly
marked incomplete because SEC issuer-to-ticker resolution does not cover every filing. News themes
use the versioned `headline-body-keyword-themes-v1` taxonomy; theme records carry matched terms,
supporting article IDs, and aggregate sentiment. The API returns these in `supporting_themes`, while
the UI shows each theme beside its supporting citation. This taxonomy is transparent keyword evidence,
not a FinBERT topic model.
For `/insights` and `/prediction`, the API prefers a stored signal when the date, cutoff, coverage,
schema, model ID, and loaded model threshold match the feature snapshot. It then reuses that exact
snapshot to return citations and point-in-time SEC holdings context. If no matching stream signal has
arrived, the API uses its existing runtime inference path and marks the prediction source.

Inspect its state and recent signal records with:

```sh
docker compose ps news-enricher news-prediction-service
docker compose logs --since=10m news-enricher news-prediction-service
docker compose exec -T kafka kafka-consumer-groups.sh \
  --bootstrap-server kafka:9092 --describe --group news-prediction-v1
docker compose exec -T postgres psql -U market_app -d market_data -c \
  "SELECT symbol,trading_date,run_kind,model_validated,source_event_id FROM research_signals ORDER BY generated_at DESC LIMIT 20;"
```

`arrakis_news_prediction_service_integration` verifies daily-feature Protobuf inference, a
cutoff-scoped citation, database persistence, and signal publication on a disposable Kafka and
PostgreSQL stack. A source event rejected for malformed metadata or a stale feature contract is
written to `dead-letter.events` before its source offset is committed. Database or publication
failures stop the process with the input offset uncommitted so Compose restart can replay the event.

## Recover after a local Kafka restart

The local integration verifies that the bar-aggregator and feature-engine reconnect after a short
single-node broker stop without restarting either consumer. For a supervised local restart:

```sh
docker compose stop kafka
docker compose start kafka
docker compose ps kafka bar-aggregator feature-engine
docker compose logs --since=5m kafka bar-aggregator feature-engine
```

Wait for the Kafka health check and topic metadata to recover, then confirm that both stream
services remain healthy, their transient-error counters stop increasing, and consumer lag returns
to normal. The local broker has replication factor one; this procedure does not provide broker
redundancy or protect against permanent broker-volume loss.

## Inspect persisted bars and feature checkpoints

```sh
docker compose exec -T postgres sh -c 'psql -U "$POSTGRES_USER" -d "$POSTGRES_DB"' <<'SQL'
SELECT bar_resolution, symbol, count(*) FROM (
  SELECT '1m' AS bar_resolution, symbol FROM etf_bars_1m
  UNION ALL
  SELECT '5m' AS bar_resolution, symbol FROM etf_bars_5m
) bars GROUP BY bar_resolution, symbol ORDER BY bar_resolution, symbol;
SQL

docker compose exec -T postgres sh -c 'psql -U "$POSTGRES_USER" -d "$POSTGRES_DB"' <<'SQL'
SELECT count(*), min(processed_at), max(processed_at) FROM feature_engine_processed_bars;
SQL
```

Malformed and late events are published to `dead-letter.events` with their source topic,
partition, offset, key, original bytes, and failure reason. Decode the protobuf envelope using
`proto/dead_letter_event.proto`; do not treat the original payload as a text log.

## Shut down

```sh
docker compose stop market-ingestion news-ingestion bar-aggregator feature-engine
docker compose down
```

`docker compose down -v` removes the local PostgreSQL volume and should be used only when deleting
the local database is intended. No broker or database backup is configured in this development
stack.
