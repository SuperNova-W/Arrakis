# Operations

How to run, deploy and recover Arrakis.

## Homelab deployment

| Item | Value |
|---|---|
| Host | `yash-server` (Ubuntu, UTC), reached over Tailscale |
| Directory | `~/apps/arrakis`, Compose project `arrakis` |
| Private UI | `127.0.0.1:3087` on the server; `3088` is the public gateway and `9101` the feed metrics, also local only |
| Public UI | https://arrakis-ten.vercel.app (Vercel project `arrakis`), using the API through Tailscale Funnel |
| Secrets | `homelab.env`, mode 600, never committed: `ARRAKIS_HOMELAB_PORT`, `POSTGRES_PASSWORD`, `FINNHUB_API_KEY`, `TWELVE_DATA_API_KEY`, `CORS_ALLOWED_ORIGINS` |
| Intraday schedule | cron `*/5 13-21 * * 1-5`, log `~/apps/arrakis/context.log` |
| Daily schedule | cron `30 22 * * 1-5`, log `~/apps/arrakis/daily.log` |
| News archive | cron `15 23 * * *`, log `~/apps/arrakis/news-archive.log` |

From a Tailscale-connected machine: `ssh -L 3087:127.0.0.1:3087 yash@<tailscale-ip>`, then http://localhost:3087.

All commands below run in `~/apps/arrakis` with:

```sh
dc() { docker compose -p arrakis --env-file homelab.env \
  -f backend/docker-compose.yml -f backend/docker-compose.homelab.yml "$@"; }
```

### Deploy a new version

```sh
# copy the source to ~/apps/arrakis first, keeping homelab.env, backups/ and data
dc build --build-arg ARRAKIS_BUILD_JOBS=4 market-api
dc build market-ui
dc up -d
docker restart arrakis-market-ui-1
dc ps && curl -fsS -o /dev/null -w '%{http_code}\n' http://127.0.0.1:3087/
```

- Restart `market-ui` whenever `market-api` is recreated. nginx caches the old address and returns 502.
- `up --wait` exits 1 because `daily-bar-loader` is a one-shot container. That is harmless.
- FinBERT files must exist before the build; run `backend/scripts/bootstrap_finbert_assets.sh`.

### Profiles that are off by default

`observability` (Kafka UI, Prometheus, Grafana).

### Public access

Tailscale Funnel on the host → `edge` on `127.0.0.1:3088` → `market-api`. [`edge`](../backend/deploy/edge/nginx.conf.template)
allows only `GET /api/v1/*` and `/ws/v1/market` from the Vercel origin, with per-visitor rate and connection limits.
`/metrics`, `/health`, Kafka and PostgreSQL are not reachable. A new UI domain must be added to both
`CORS_ALLOWED_ORIGINS` and the edge template.

`edge` also serves quotes and price bars under `/api/v1/prices/`. It adds the Finnhub and Twelve Data keys on the
server, accepts only the 18 ETFs, and caches answers, so no key is in the browser. After changing a key in
`homelab.env`, run `dc up -d`.

The address is free and survives restarts. It was set up once with:

```sh
sudo tailscale funnel --bg --https=443 --set-path=/arrakis http://127.0.0.1:3088
tailscale funnel status                                            # shows the address
sudo tailscale funnel --https=443 --set-path=/arrakis off          # stop public access
```

After a frontend change, publish the committed version from a machine logged in to Vercel:

```sh
backend/scripts/publish_site.sh <server>.<tailnet>.ts.net/arrakis
```

### Live trade feed

`market-ingestion` streams 18 ETFs from the Finnhub WebSocket into `market.raw.trades`; `market-api` pushes
updates to browsers on `/ws/v1/market`. On weekends and holidays it stays connected with no trades.

```sh
dc exec -T market-ingestion curl -s localhost:9101/metrics | grep -E '^(finnhub|kafka_trade)'
dc stop market-ingestion     # turn the feed off
```

Finnhub allows one WebSocket per API key, so do not run a second copy with the same key. The service
reconnects if it receives nothing for 180 seconds, including Finnhub's own pings.

A connection can also stay alive and deliver no trades. That happened on 2026-12-28: Finnhub drops every connection
at 12:30 UTC, the feed subscribed again at once, and only pings arrived until an unrelated reconnect after the close.
So while the market is open, 180 seconds without a trade also forces a reconnect. `finnhub_open_market_silence_seconds`
shows the current silence (0 when the market is closed, holidays included) and `finnhub_silent_reconnects_total` counts
these reconnects. The homelab's Grafana rule "No live prices" fires after 10 minutes; no alert is sent anywhere (user, 2026-12-28).

## Intraday predictions

While the regular New York session is open, predictions refresh from the live feed:

- **11 sectors:** `news-enricher` rechecks every 60 seconds and publishes only when a price input or the
  article count changed, so about once per closed 5-minute bar. `news-ingestion` polls company news every 120 seconds.
- **7 context ETFs:** cron runs `homelab_context_signals.sh live` every 5 minutes. It exits quietly when the
  market is closed or any of the 7 has no bar from the last 15 minutes.

These rows have `run_kind = intraday` and are provisional: the models were trained on full days. The daily job
below writes the final `post_close` row. Until the close, volume uses the mean of the last 5 finished sessions.
Edited stories are not rescored; they go to `dead-letter.events` as `revised_news_article`.

Turn it off: `dc stop news-enricher news-ingestion` and remove the `*/5` cron line. The daily job restarts
only the services that were running.

## Daily job

[`backend/scripts/homelab_daily.sh`](../backend/scripts/homelab_daily.sh) `[YYYY-MM-DD]`:

1. Fetches daily bars for 18 ETFs and loads them.
2. Stops cleanly if any ETF has no bar for the date (holiday or late data).
3. Stops the live news services, fetches company news for the 11 sectors, runs the enricher once; the prediction service writes documents.
4. Exports market-only predictions for the 7 context ETFs and stores them, then restarts the live news services.
5. Prints `research documents for DATE: 18/18`.

It holds a lock, so overlapping runs exit. Rerunning a date is safe. For fewer than 18 documents, check
`daily.log`, then `dc logs --since=1h news-prediction-service market-api`.

## Nightly news archive

[`backend/scripts/homelab_news_archive.sh`](../backend/scripts/homelab_news_archive.sh) saves company news for the 141 stocks in
[`news_archive_symbols.txt`](../backend/config/news_archive_symbols.txt) every night at 23:15 UTC, so sentiment can later be tested on what was
known at the time. Approved by the user on 2026-12-28.

- Output: `~/apps/arrakis/news-archive/YYYY-MM-DD.jsonl.gz`, readable only by the owner. It is private provider data: never copy it into the repo.
- Each story has `seen`, the time it was fetched. Nights overlap by a day; keep the first copy of each symbol and id.
- A failed night saves nothing, and the next run reaches back to the last good one. Up to 10% of symbols may fail without stopping the run.
- Scores are not stored. The models are frozen, so scoring later gives the same answer.
- It takes about 10 minutes and uses about 24 of the 60 requests a minute the live services share.
- Turn it off: remove its cron line.

## Local stack

From `backend/`: `cp .env.example .env`, then `docker compose up --build`. UI on port 3000, API on 8080,
Prometheus 9090, Grafana 3001. The default passwords are for local use only. A missing `FINNHUB_API_KEY`
stops only live ingestion. For test data without a key, use the fixture mode in
[backend/README.md](../backend/README.md).

`docker compose down --volumes` deletes the database, topics and spool. Plain `down` keeps them.

## Troubleshooting

| Symptom | Check |
|---|---|
| Everything loses the network for a few minutes | A power cut restarts the router while the server, a laptop, runs on its battery. It happened on 2026-12-26 and 2026-12-28. Services reconnect alone. Check `node_power_supply_online`. |
| File errors under `/home` on the server | Drive health: `curl -s 127.0.0.1:9633/metrics \| grep smartctl_device_attribute`. `/dev/sda` is known to be damaged; see [handoff.md](handoff.md) |
| A container stops with exit code 137 | It reached its `mem_limit` in `docker-compose.homelab.yml` |
| UI returns 502 | Restart `market-ui`; then `market-api` health |
| Prediction missing or stale | Daily bars for the date, `news.daily.features`, model/schema/FinBERT version errors in `news-prediction-service` logs |
| Ingestion stops, spool grows | Broker health and disk; `market_ingestion_spool_pending_records`, `market_ingestion_spool_capacity_failures_total`. Keep the spool volume. |
| Aggregator or feature engine exits | PostgreSQL and Kafka health, ID-cache capacity, offset errors. Fix the dependency and restart; uncommitted input replays. |
| Consumer lag missing or partial | It means unknown, not zero. Use `kafka-consumer-groups.sh --describe --group bar-aggregator-v1` |
| Rising late, malformed or duplicate counts | They are different problems; inspect the original record in its side topic |

Restart services with `restart`; volumes and offsets are kept. After a PostgreSQL or Kafka outage, bring the
dependency back first, then the consumers.

### Outbox

```sh
dc exec -T postgres psql -U market_app -d market_data -c \
  "SELECT count(*) FROM market_bar_outbox WHERE published_at IS NULL;"
```

Pending rows publish on aggregator restart. Never mark rows published by hand.

### Expired Kafka offsets

A consumer that stops with an offset outside retention needs a person to decide:

```sh
dc exec -T kafka kafka-consumer-groups.sh --bootstrap-server kafka:9092 --describe --group bar-aggregator-v1
dc exec -T kafka kafka-get-offsets.sh --bootstrap-server kafka:9092 --topic market.raw.trades --time -2
```

Restore the missing input if possible. If not, record the topic, partition and range, and treat the output for
that interval as incomplete before choosing a new offset. Do not reset offsets blindly.

## Backup and restore

There is no automatic backup, by the user's choice (2026-12-28). Manual dumps go in `~/apps/arrakis/backups/`:

```sh
dc exec -T postgres pg_dump -U market_app -d market_data --format=custom > backups/market_data-$(date +%F).dump
```

Restore into a separate database first; `pg_restore --clean` is destructive. A dump does not include Kafka
topics. Dumps contain Finnhub-derived data, so keep them private.

## Raw frame capture

Off by default and not approved to run. It needs the live feed stopped first. `bench/capture_live.sh --duration 3600` records raw Finnhub frames
locally: one connection, 18 symbols, regular US session only, at most one hour and 256 MiB per run (allow
512 MiB of disk). Finnhub allows one WebSocket per API key.

Finnhub terms (checked 2026-12-05) limit plans to personal use and prohibit sharing data **or derived
results** without written approval. This also applies to exposing the UI publicly.

## Other deployment targets

- [`backend/deploy/aws/`](../backend/deploy/aws/README.md): Terraform for one host. Never provisioned; costs
  money, so it needs approval.
- [`cloud/`](../cloud/README.md): Pub/Sub adapter, tested on the emulator only.

## Alerts and incidents

Prometheus rules in `backend/prometheus-alerts.yml` have no receiver and no agreed SLO; see
[backend/observability/README.md](../backend/observability/README.md). Past incidents are in
[docs/incidents/](incidents/).
