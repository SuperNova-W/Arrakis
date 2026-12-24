# Arrakis operations runbook

This runbook applies to the local Docker Compose research environment. It is not a production on-call
policy: the broker is single-node, replication factor is one, no Alertmanager receiver is configured,
and no numeric freshness/correctness SLO has been selected. Prometheus alerts currently appear in
its UI only. Do not describe an alert firing threshold as an accepted SLO.

For component details see [`backend/docs/local-operations-runbook.md`](../../backend/docs/local-operations-runbook.md)
and delivery guarantees in [`backend/docs/stream-delivery-semantics.md`](../../backend/docs/stream-delivery-semantics.md).

## Before operating the stack

- Use fixture/replay input unless provider use is explicitly authorized and Finnhub account
  entitlement, rate limits, symbol limits and local-retention terms have been checked.
- Keep raw captures and derived provider data out of public repositories and shared reports.
- Confirm Docker, storage, ports and configured environment. Compose includes development fallback
  passwords; do not expose the local services to an untrusted network.
- Preserve the `market_ingestion_spool` and `postgres_data` volumes during ordinary restart.
  `docker compose down --volumes` deletes local durable state.
- Record source label (`synthetic`, `real_captured_replay`, or `live`), run ID, config, image tags,
  dataset checksum where applicable, and start/end timestamps for every evidence run.

Run from `backend/`:

```sh
docker compose config --quiet
docker compose up -d postgres kafka
docker compose ps
docker compose logs --since=5m postgres kafka kafka-init
```

Use the configured image tags from Compose and local `.env`; never substitute `latest` for a recorded
benchmark image. `kafka-init` must finish topic creation before consumers start. Check API health at
`http://localhost:8080/health`, Prometheus targets at `http://localhost:9090/targets`, alerts at
`http://localhost:9090/alerts`, and Grafana at `http://localhost:3001` when enabled.

## Triage by symptom

### Ingestion restarts or spool grows

1. Check `docker compose ps market-ingestion kafka` and recent service logs.
2. Inspect `market_ingestion_spool_pending_records`, `market_ingestion_spool_pending_bytes`,
   `market_ingestion_spool_capacity_failures_total`, `market_ingestion_spool_replay_failures_total`,
   and `kafka_trade_publish_failure_total` in Prometheus.
3. Confirm broker health and disk headroom. A full spool deliberately stops before accepting another
   frame. Fix the cause before raising a bound; preserve the spool volume.
4. On recovery, ingestion drains the local spool before opening a new provider connection. This
   protects frames already received locally only. A Finnhub WebSocket gap has no durable source
   offset and may require historical backfill.
5. Do not claim market completeness until any provider interval is reconciled.

### Aggregator or feature engine stops

1. Check service logs, PostgreSQL health and Kafka health.
2. Inspect database retries/failures, producer backpressure, dedup/cache capacity,
   `kafka_offset_commit_deferrals_total`, and consumer-lag availability/coverage.
3. Restore dependencies and restart consumers. Uncommitted source work is expected to replay.
4. If logs report an offset outside retention, compare group commits to topic low/high watermarks and
   restore missing input first. Never reset offsets blindly. If missing input is unavailable, record
   the interval and label the chosen replay incomplete.

### Consumer lag unavailable or partial

The estimate uses committed offsets and librdkafka cached high watermarks. It can omit partitions
without a usable sample. Compare `kafka_consumer_lag_partitions_estimated` with
`kafka_consumer_lag_partitions_assigned`; unavailable or partial means unknown, not zero.

```sh
docker compose exec -T kafka kafka-consumer-groups.sh --bootstrap-server kafka:9092 --describe --group bar-aggregator-v1
docker compose exec -T kafka kafka-consumer-groups.sh --bootstrap-server kafka:9092 --describe --group feature-engine-v1
```

### Freshness metric coverage unavailable

The `feature_source_first_receive_to_checkpoint_seconds` histogram is measured only for timestamps
that are present, not in the future, and no more than one hour old. It begins at the first raw
receive timestamp represented in a feature checkpoint; it is not exchange-event-time lag and does
not cover source-to-UI latency. Inspect its `_count` together with
`feature_source_latency_unavailable_total` and `feature_source_latency_out_of_window_total`. A
missing histogram sample or a zero observation count means the freshness ratio cannot be measured;
the dashboard intentionally leaves that state unknown instead of converting it to healthy zero.
Synthetic replay can make exchange-event time and local source-receive time differ substantially.

```sh
docker compose exec -T prometheus promtool query instant http://localhost:9090 \
  'feature_source_first_receive_to_checkpoint_seconds_count'
docker compose exec -T prometheus promtool query instant http://localhost:9090 \
  'feature_source_latency_unavailable_total'
docker compose exec -T prometheus promtool query instant http://localhost:9090 \
  'feature_source_latency_out_of_window_total'
```

### Late, malformed or duplicate input increases

Preserve source topic, partition, offset, key, raw bytes, reason and event ID. Distinguish malformed
input, true retained-ID duplicates, late events, post-retention duplicates, and any probabilistic
filter false positives. Do not combine them as one “bad event” counter. The current primary
completeness denominator is not established; a late-event rate alone cannot demonstrate
completeness. Finalized bars expose `arrakis_correctness_audit_available`,
`arrakis_correctness_checked_total`, and `arrakis_correctness_violations_total` for constituent count,
constituent identity, and receive-bound invariants. These are bar-internal checks; they do not audit
whether every expected source occurrence contributed to a primary output and do not establish an
accepted correctness SLO. Replay a DLQ/late event only with declared identity, idempotency and
corrected-output semantics, preferably in an isolated topic first.

### Research signal is absent or stale

Inspect `news-enricher`/`news-prediction-service` logs, consumer offsets, model/schema/FinBERT/tokenizer
compatibility, and `research_signals`. Verify trading date, New York publication cutoff, daily bars,
news coverage and `news.daily.features`. The signal histogram starts after feature construction and
does not include API/UI latency or input commit. An experimental score is not calibrated confidence;
no signal authorizes a trade.

## Restart and restore

### Graceful restart

Restart affected services while retaining volumes and offsets:

```sh
docker compose restart bar-aggregator feature-engine
docker compose ps
docker compose logs --since=5m bar-aggregator feature-engine
```

Verify health, group progress, lag coverage, and relevant PostgreSQL row/checkpoint counts. A clean
shutdown does not create an atomic Kafka/PostgreSQL checkpoint.

### Kafka restart

The local broker has replication factor one:

```sh
docker compose stop kafka
docker compose start kafka
docker compose ps kafka bar-aggregator feature-engine
docker compose logs --since=5m kafka bar-aggregator feature-engine
```

Wait for metadata and health, then verify consumers remain alive, transport errors stop increasing,
and groups progress. Permanent broker-volume loss is not protected by this topology.

### PostgreSQL restart

Restore the same PostgreSQL volume, verify migration/health, then restart consumers:

```sh
docker compose up -d postgres
docker compose ps postgres
docker compose up -d postgres-migrations bar-aggregator feature-engine
docker compose logs --since=10m postgres-migrations bar-aggregator feature-engine
```

Consumers replay after the last acknowledged source offset. Check rows, pending outbox, checkpoints
and offsets. Kafka publication can still duplicate across a crash boundary.

### Database backup and restore

No automatic local backup is configured. Stop writers and export to a protected local path:

```sh
docker compose stop market-ingestion bar-aggregator feature-engine news-enricher news-prediction-service
docker compose exec -T postgres pg_dump -U market_app -d market_data --format=custom > /secure/local/path/arrakis-market_data.dump
```

Check exit status and checksum. Do not commit or share a dump containing restricted data. Restore
only to an isolated target after confirming its identity; `pg_restore --clean` is destructive.
Kafka topics are not in this database dump, and PostgreSQL backup cannot replace a raw Kafka archive
or source capture.

### Outbox replay and expired offsets

The aggregator publishes pending outbox rows before consuming new raw trades. Inspect, but do not
manually mark rows published to hide a backlog:

```sh
docker compose exec -T postgres psql -U market_app -d market_data -c "SELECT COUNT(*) AS pending FROM market_bar_outbox WHERE published_at IS NULL;"
docker compose exec -T postgres psql -U market_app -d market_data -c "SELECT COUNT(*) AS retained_trade_ids FROM market_processed_trade_events;"
```

Replay is at least once; a duplicate is safer than silently losing an output. Verify downstream
idempotence before replaying to external consumers. For an expired source offset, inspect group
offsets and topic retention:

```sh
docker compose exec -T kafka kafka-consumer-groups.sh --bootstrap-server kafka:9092 --describe --group bar-aggregator-v1
docker compose exec -T kafka kafka-get-offsets.sh --bootstrap-server kafka:9092 --topic market.raw.trades --time -2
docker compose exec -T kafka kafka-get-offsets.sh --bootstrap-server kafka:9092 --topic market.raw.trades --time -1
```

Restore/backfill first. If unavailable, record the exact topic/partition/range and mark output
incomplete before choosing a recovery point. Never call a skipped retention gap a complete rebuild.

## Rebalance, retention and replay

### Kafka named-volume migration

The current Compose definition stores Kafka logs in a named `kafka_data` volume. Earlier local
containers may have stored logs only in the container writable layer. Recreating such a container
after adding the named volume can make the old log directory appear empty because the mounted volume
overlays that path. Before applying the new Compose definition to an existing Arrakis stack, inspect
the actual container mounts and data directory, stop that stack, take and verify a backup, then copy
the old log directory into the named volume and verify broker metadata/topics before allowing
producers to resume. Do not infer the source path from this runbook when the image or Compose file
differs. The synthetic integration test uses a unique disposable Compose project and does not
migrate or modify any existing stack.

Manual commits remain behind the durability frontier. A deferral during rebalance allows replay;
check group membership and ownership rather than treating a short deferral as data loss. The local
raw topic is configured for 72-hour retention, but a setting is not proof of 72-hour survival; no
full-duration retention soak is established. The broker has one replica. Align outage assumptions
with retention and archive policy. Replay must preserve arrival order and disorder, occurrence IDs,
event timestamps, source label, checksum, speed and injected duplicates; do not sort by event time.

## Capture privacy and limits

The `market-ingestion --capture` mode offers optional live raw-frame capture. It is disabled by
default; enabling it requires an explicit output path and all four caps. This mode writes raw frames
directly to the capture writer and does not start Kafka or read the market-ingestion spool. The
implementation has been tested with synthetic in-process frames and the full CLI against a local
TLS WebSocket peer using an explicitly trusted local test certificate. No Finnhub connection has
been made. The CLI shape is:

```sh
market-ingestion --capture /private/path/run.arrcap \
  --capture-max-records 10000 --capture-max-bytes 67108864 \
  --capture-max-seconds 600 --capture-idle-seconds 30
```

The configured caps are bounded to 5 million frames, 256 MiB, 3,600 seconds, and 120 seconds idle.
Capture stores malformed text frames before parsing, along with receive wall and monotonic stamps.
Normal ingestion reconnects preserve one session/frame counter; capture-only mode stops at its idle
cap rather than reconnecting. A `.frames.partial.*` file means finalization did not
complete; preserve it privately and do not treat it as a checksummed `.arrcap` artifact. Completed
captures refuse overwrite, include a checksum, and are atomically finalized. Frame capture itself
does not repair provider-side gaps. The duration cap bounds socket operations; disk writes and final
checksum/fsync can extend process exit after the capture window.

Before live capture, verify account entitlement, connection/symbol limits, rate limits, retention and
redistribution terms. The project instructions treat raw **and derived** Finnhub data as restricted
from sharing. Keep captures local with restrictive permissions; exclude payloads, screenshots,
manifests and model-derived artifacts from public Git and shared drives. Ignore rules are not access
control. Avoid credentials, headers and raw payloads in broadly collected logs. Capture manifests
should record source label, local path, session, checksum, capture version, receive clock, retention
deadline and permission review without copying the capture itself.

## Observability and shutdown

Prometheus rules have no notification receiver. Before treating a rule as operational, confirm metric
existence, unit/labels, missing-data behavior and controlled trigger/clear behavior. No numeric
freshness/correctness target, error budget, or permitted-loss count is selected. A target must be
explicitly supplied, never inferred from a default.

Diagnostic stage traces are disabled unless `ARRAKIS_STAGE_TRACE` names a new per-process file.
The writer creates the path exclusively and refuses to truncate existing evidence; set
`ARRAKIS_TRACE_SOURCE` to `synthetic`, `live`, or `real_captured_replay` and use unique paths for
every process. The bounded C++ reporter reports same-process monotonic p50/p99/p99.9 timings and
separate lineage edge fan-in/fan-out/receive-bound coverage. It leaves exchange and cross-process
durations unmeasured. Traces are synchronous diagnostics that can perturb the service and may contain
provider-derived identifiers; keep them private and do not treat them as a WAL or completeness proof.

Stop source ingestion first and preserve volumes:

```sh
docker compose stop market-ingestion news-ingestion bar-aggregator feature-engine news-enricher news-prediction-service
docker compose down
```

Use `docker compose down --volumes` only when deletion of local database and spool state is intended.

## Evidence checks

```sh
promtool check rules backend/prometheus-alerts.yml
jq -e '.panels | length > 0' backend/grafana/dashboards/market-stream.json
bench/summarize.sh bench/results/2026-12-03-open-loop-trial-{1,2,3}/result.json
```

Record command, tool version, exit status and log path. Local success does not imply external CI or
deployment success.
