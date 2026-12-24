#!/usr/bin/env bash
set -euo pipefail

checkpoint_test=${1:?checkpoint API test binary is required}
command -v docker >/dev/null 2>&1 && docker info >/dev/null 2>&1 || exit 77
backend_root=$(cd -- "$(dirname -- "$0")/.." && pwd)
project="arrakis-checkpoint-${$}"
port=$((34000 + ($$ % 20000)))
export POSTGRES_HOST_PORT=$port
export POSTGRES_HOST=127.0.0.1
export POSTGRES_PORT=$port
export POSTGRES_PASSWORD=arrakis-checkpoint-test-only
compose=(docker compose --project-name "$project" -f "$backend_root/docker-compose.yml")
cleanup() { "${compose[@]}" down --volumes --remove-orphans >/dev/null 2>&1 || true; }
trap cleanup EXIT

"${compose[@]}" up -d postgres postgres-migrations
for _ in $(seq 1 60); do
    if "${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc \
        "SELECT 1 FROM schema_migrations WHERE version='V018'" 2>/dev/null | grep -qx 1; then
        break
    fi
    sleep 1
done
"${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc \
    "SELECT 1 FROM schema_migrations WHERE version='V018'" 2>/dev/null | grep -qx 1 || {
        echo 'V018 migration did not complete before the C++ checkpoint API test' >&2
        exit 1
    }
"$checkpoint_test"
