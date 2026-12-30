#!/bin/sh
set -eu
psql -v ON_ERROR_STOP=1 -c 'CREATE TABLE IF NOT EXISTS schema_migrations (version TEXT PRIMARY KEY, applied_at TIMESTAMPTZ NOT NULL DEFAULT NOW())'
for file in /migrations/V*.sql; do
    version=$(basename "$file" | cut -d_ -f1)
    if ! psql -tAc "SELECT 1 FROM schema_migrations WHERE version='$version'" | grep -q 1; then
        psql -v ON_ERROR_STOP=1 -f "$file"
        psql -v ON_ERROR_STOP=1 -c "INSERT INTO schema_migrations(version) VALUES ('$version')"
    fi
done
