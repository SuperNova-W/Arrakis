#!/usr/bin/env bash
set -euo pipefail

test_binary=${1:?research-signal persistence test binary is required}
command -v docker >/dev/null || exit 77
docker info >/dev/null 2>&1 || exit 77
backend_root=$(cd -- "$(dirname -- "$0")/.." && pwd)
container_id=''
cleanup() {
    [ -z "$container_id" ] || docker rm -f "$container_id" >/dev/null
}
trap cleanup EXIT

container_id=$(docker run --rm -d -e POSTGRES_PASSWORD=test-only -p 127.0.0.1::5432 postgres:16-alpine)
for _ in {1..30}; do
    docker exec "$container_id" pg_isready -U postgres >/dev/null 2>&1 && break
    sleep 1
done
pg_port=$(docker port "$container_id" 5432/tcp | sed 's/.*://')
for migration in V001__create_etf_metadata.sql V007__create_news_nlp_tables.sql \
    V009__create_research_signal_surface.sql V012__add_research_signal_event_id.sql; do
    docker exec -i "$container_id" psql -U postgres -v ON_ERROR_STOP=1 -q < "$backend_root/migrations/$migration"
done
docker exec -i "$container_id" psql -U postgres -v ON_ERROR_STOP=1 -q <<'SQL'
INSERT INTO etf_metadata(symbol,name,category) VALUES ('XLK','Technology','sector');
SQL

SUPABASE_DB_URL="postgresql://postgres:test-only@127.0.0.1:${pg_port}/postgres" "$test_binary"
result=$(docker exec -i "$container_id" psql -U postgres -v ON_ERROR_STOP=1 -Atq <<'SQL'
SELECT COUNT(*) || '|' || MAX((document->>'revision')::int)
FROM research_signals WHERE source_event_id='fixture-event-1';
SQL
)
if [ "$result" != '1|2' ]; then
    echo "FAIL: expected one upserted research signal with revision 2; got '$result'" >&2
    exit 1
fi
echo 'PASS: replayed signal updates the existing durable research row'
