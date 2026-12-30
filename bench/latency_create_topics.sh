#!/usr/bin/env bash
set -euo pipefail
bootstrap=${KAFKA_BOOTSTRAP_SERVERS:-kafka:9092}
for topic in market.bars.1m market.bars.5m market.late.trades dead-letter.events; do
    kafka-topics.sh --bootstrap-server "$bootstrap" --create --if-not-exists \
        --topic "$topic" --partitions 6 --replication-factor 1 >/dev/null
done
