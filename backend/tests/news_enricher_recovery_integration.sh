#!/usr/bin/env bash
set -euo pipefail

test_binary=${1:?news recovery test binary is required}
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
for migration in V001__create_etf_metadata.sql V007__create_news_nlp_tables.sql; do
    docker exec -i "$container_id" psql -U postgres -v ON_ERROR_STOP=1 -q < "$backend_root/migrations/$migration"
done
docker exec -i "$container_id" psql -U postgres -v ON_ERROR_STOP=1 -q <<'SQL'
INSERT INTO etf_metadata(symbol,name,category) VALUES ('XLK','Technology','sector');
INSERT INTO news_articles(article_id,canonical_url,normalized_content_hash,source_id,headline,body,published_at,retrieved_at)
VALUES
('opening-boundary','https://example.com/opening','hash0','Example','Opening','', '2026-09-08T04:00:00Z','2026-09-08T04:05:00Z'),
('eligible','https://example.com/eligible','hash1','Example','Eligible','', '2026-09-08T15:00:00Z','2026-09-08T15:05:00Z'),
('incomplete','https://example.com/incomplete','hash2','Example','Incomplete','', '2026-09-08T16:00:00Z','2026-09-08T16:05:00Z'),
('too-new','https://example.com/new','hash3','Example','After cutoff','', '2026-09-08T20:00:01Z','2026-09-08T20:05:00Z'),
('too-old','https://example.com/old','hash4','Example','Before window','', '2026-09-08T03:59:59Z','2026-09-08T04:05:00Z');
INSERT INTO news_article_entities(article_id,entity_type,entity_id)
SELECT article_id,'etf','XLK' FROM news_articles;
INSERT INTO news_article_entities(article_id,entity_type,entity_id) VALUES
('eligible','company','MSFT'),('eligible','company','NVDA'),('opening-boundary','company','IBM');
INSERT INTO news_nlp_features(article_id,model_version,tokenizer_version,positive_probability,neutral_probability,negative_probability,sentiment_score,pooled_embedding,feature_schema_hash)
VALUES
('opening-boundary','finbert-v1','finbert-tokenizer-v1',0.4,0.4,0.2,0.6,'[2,3,4,5,6,7,8,9,10]'::jsonb,'xlk-news-features-v1'),
('eligible','finbert-v1','finbert-tokenizer-v1',0.6,0.3,0.1,0.5,'[1,2,3,4,5,6,7,8,9]'::jsonb,'xlk-news-features-v1');
SQL

SUPABASE_DB_URL="postgresql://postgres:test-only@127.0.0.1:${pg_port}/postgres" "$test_binary"
