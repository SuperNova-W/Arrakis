#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 2 ]]; then
    echo "usage: $0 <arrakis-import-fnspid-sectors> <arrakis-build-xlk-combined>" >&2
    exit 2
fi

importer="$1"
builder="$2"
backend_dir="$(cd "$(dirname "$0")/.." && pwd)"
temp_dir="$(mktemp -d "${TMPDIR:-/tmp}/arrakis-fnspid-manifest.XXXXXX")"
trap 'rm -rf "$temp_dir"' EXIT

cat >"$temp_dir/holdings.csv" <<'CSV'
sector,symbol,effective_from,available_from,effective_to,weight,source
XLB,AAA,2019-01-01,2019-01-01,2099-12-31,1.0,fixture
XLC,AAA,2019-01-01,2019-01-01,2099-12-31,1.0,fixture
XLE,AAA,2019-01-01,2019-01-01,2099-12-31,1.0,fixture
XLF,AAA,2019-01-01,2019-01-01,2099-12-31,1.0,fixture
XLI,AAA,2019-01-01,2019-01-01,2099-12-31,1.0,fixture
XLK,AAA,2019-01-01,2019-01-01,2099-12-31,1.0,fixture
XLP,AAA,2019-01-01,2019-01-01,2099-12-31,1.0,fixture
XLRE,AAA,2019-01-01,2019-01-01,2099-12-31,1.0,fixture
XLU,AAA,2019-01-01,2019-01-01,2099-12-31,1.0,fixture
XLV,AAA,2019-01-01,2019-01-01,2099-12-31,1.0,fixture
XLY,AAA,2019-01-01,2019-01-01,2099-12-31,1.0,fixture
CSV

cat >"$temp_dir/news.csv" <<'CSV'
Date,Article_title,Stock_symbol,Url,Publisher,Article
2021-01-05 12:00:00 UTC,"Example earnings outlook",AAA,https://example.test/item,Fixture,"Company outlook raised"
2021-01-05 00:00:00 UTC,"Date-only example",AAA,https://example.test/date-only,Fixture,"No verified publication clock"
CSV

"$importer" \
    --input "$temp_dir/news.csv" \
    --holdings "$temp_dir/holdings.csv" \
    --market-calendar "$backend_dir/data/history/SPY.csv" \
    --output "$temp_dir/out/articles.csv" \
    --manifest "$temp_dir/out/manifest.json" \
    --from 2021-01-01 --to 2021-12-31

expected_sha="$(openssl dgst -sha256 "$temp_dir/news.csv" | awk '{print $NF}')"
expected_bytes="$(wc -c <"$temp_dir/news.csv" | tr -d '[:space:]')"
expected_output_sha="$(openssl dgst -sha256 "$temp_dir/out/articles.csv" | awk '{print $NF}')"
expected_output_bytes="$(wc -c <"$temp_dir/out/articles.csv" | tr -d '[:space:]')"
grep -Fq "\"input_sha256\": \"$expected_sha\"" "$temp_dir/out/manifest.json"
grep -Fq "\"input_bytes\": $expected_bytes," "$temp_dir/out/manifest.json"
grep -Fq "\"normalized_output_sha256\": \"$expected_output_sha\"" "$temp_dir/out/manifest.json"
grep -Fq "\"normalized_output_bytes\": $expected_output_bytes," "$temp_dir/out/manifest.json"
grep -Fq '"fnspid_utc_unverified": 11' "$temp_dir/out/manifest.json"
grep -Fq '"fnspid_date_only": 11' "$temp_dir/out/manifest.json"
grep -Fq '"declared_dataset_license": "CC-BY-NC-4.0' "$temp_dir/out/manifest.json"
grep -Fq '"license_scope_status": "third-party article rights' "$temp_dir/out/manifest.json"
grep -Fq '2021-01-06' "$temp_dir/out/articles.csv"
grep -Fq '2021-01-05 00:00:00Z,fnspid_date_only,2021-01-05,2021-01-06' "$temp_dir/out/articles.csv"

"$importer" \
    --input "$temp_dir/news.csv" \
    --holdings "$temp_dir/holdings.csv" \
    --market-calendar "$backend_dir/data/history/SPY.csv" \
    --output "$temp_dir/out/articles.csv" \
    --manifest "$temp_dir/out/replacement-manifest.json" \
    --from 2021-01-01 --to 2021-12-31
replacement_output_sha="$(openssl dgst -sha256 "$temp_dir/out/articles.csv" | awk '{print $NF}')"
if [[ "$replacement_output_sha" != "$expected_output_sha" || -e "$temp_dir/out/articles.csv.partial" ]]; then
    echo "staged replacement changed output bytes or left a partial file" >&2
    exit 1
fi

preserved_output_sha="$(openssl dgst -sha256 "$temp_dir/out/articles.csv" | awk '{print $NF}')"
if "$importer" \
    --input "$temp_dir/news.csv" \
    --holdings "$temp_dir/holdings.csv" \
    --market-calendar "$backend_dir/data/history/SPY.csv" \
    --output "$temp_dir/out/articles.csv" \
    --manifest "$temp_dir/out/preflight-manifest.json" \
    --from 2021-01-01 --to 2021-12-31 --minimum-free-space-mib 1000000000 \
    >"$temp_dir/preflight.stdout" 2>"$temp_dir/preflight.stderr"; then
    echo "importer ignored the required free-space reserve" >&2
    exit 1
fi
grep -Fq 'Insufficient free disk space for normalized FNSPID output' "$temp_dir/preflight.stderr"
after_preflight_sha="$(openssl dgst -sha256 "$temp_dir/out/articles.csv" | awk '{print $NF}')"
if [[ "$after_preflight_sha" != "$preserved_output_sha" ]]; then
    echo "failed disk-space preflight modified the existing normalized CSV" >&2
    exit 1
fi
if [[ -e "$temp_dir/out/articles.csv.partial" || -e "$temp_dir/out/preflight-manifest.json" ]]; then
    echo "failed disk-space preflight left staged output or a manifest" >&2
    exit 1
fi
if "$importer" --input "$temp_dir/news.csv" --holdings "$temp_dir/holdings.csv" \
    --minimum-free-space-mib 12MiB >"$temp_dir/invalid-space.stdout" 2>"$temp_dir/invalid-space.stderr"; then
    echo "importer accepted a malformed free-space reserve" >&2
    exit 1
fi
grep -Fq -- '--minimum-free-space-mib is invalid or too large' "$temp_dir/invalid-space.stderr"

"$importer" \
    --input "$temp_dir/news.csv" \
    --holdings "$temp_dir/holdings.csv" \
    --market-calendar "$backend_dir/data/history/SPY.csv" \
    --output "$temp_dir/out/articles.csv" \
    --manifest "$temp_dir/out/verified-manifest.json" \
    --from 2021-01-01 --to 2021-12-31 --verify-existing-output
verified_output_sha="$(openssl dgst -sha256 "$temp_dir/out/articles.csv" | awk '{print $NF}')"
if [[ "$verified_output_sha" != "$expected_output_sha" ]]; then
    echo "verify-existing-output changed the normalized CSV" >&2
    exit 1
fi
grep -Fq "\"input_sha256\": \"$expected_sha\"" "$temp_dir/out/verified-manifest.json"
grep -Fq "\"normalized_output_sha256\": \"$expected_output_sha\"" "$temp_dir/out/verified-manifest.json"

"$builder" "$temp_dir/out/articles.csv" "$backend_dir/data/history" "$temp_dir/unused.csv" \
    --source-manifest "$temp_dir/out/manifest.json" --verify-source-only true
cp "$temp_dir/out/articles.csv" "$temp_dir/tampered.csv"
printf 'tamper\n' >>"$temp_dir/tampered.csv"
if "$builder" "$temp_dir/tampered.csv" "$backend_dir/data/history" "$temp_dir/unused.csv" \
    --source-manifest "$temp_dir/out/manifest.json" --verify-source-only true \
    >"$temp_dir/tampered.stdout" 2>"$temp_dir/tampered.stderr"; then
    echo "builder accepted normalized news that differs from the import manifest" >&2
    exit 1
fi
grep -Fq 'Normalized FNSPID byte count does not match the source manifest' "$temp_dir/tampered.stderr"

line_count="$(wc -l <"$temp_dir/out/articles.csv" | tr -d '[:space:]')"
if [[ "$line_count" != 23 ]]; then
    echo "expected a header and 22 sector rows, found $line_count lines" >&2
    exit 1
fi

echo "PASS: FNSPID lineage, output preflight and staging, no-write audit, byte counts, timestamp-quality classes, license scope, and builder tamper rejection verified"
