#!/usr/bin/env bash
set -euo pipefail

repo_root=$(cd "$(dirname "$0")/../.." && pwd)
fixture_dir="$repo_root/backend/data/metadata/sec_nport/fixtures"
tmp_dir=$(mktemp -d)
trap 'rm -rf "$tmp_dir"' EXIT INT TERM

cp "$fixture_dir/2023q4_nport.zip" "$tmp_dir/2023q4_nport.zip"
"$repo_root/backend/data/metadata/sec_nport/extract_sector_holdings.sh" \
    "$tmp_dir" "$tmp_dir/holdings.csv" "$fixture_dir/company_tickers.json"

expected=$(cat <<'CSV'
sector,symbol,effective_from,available_from,effective_to,weight,source
XLK,AAPL,2023-09-30,2023-11-28,2099-12-31,60.0,SEC-NPORT-2023q4
XLK,MSFT,2023-09-30,2023-11-28,2099-12-31,40.0,SEC-NPORT-2023q4
CSV
)
actual=$(cat "$tmp_dir/holdings.csv")
if [[ "$actual" != "$expected" ]]; then
    printf 'unexpected fixture extraction output\nexpected:\n%s\nactual:\n%s\n' "$expected" "$actual" >&2
    exit 1
fi

expected_manifest='sector,quarter,report_date,available_from,accession,issuer_rows,unresolved_rows
XLK,2023q4,2023-09-30,2023-11-28,0000000000-23-000001,2,0'
actual_manifest=$(cat "$tmp_dir/holdings.csv.manifest.csv")
if [[ "$actual_manifest" != "$expected_manifest" ]]; then
    printf 'unexpected fixture manifest\nexpected:\n%s\nactual:\n%s\n' "$expected_manifest" "$actual_manifest" >&2
    exit 1
fi

if env -u SEC_USER_AGENT "$repo_root/backend/data/metadata/sec_nport/download_nport_archive.sh" 2026q3 "$tmp_dir/no-network" >/dev/null 2>&1; then
    echo 'downloader unexpectedly accepted a missing SEC_USER_AGENT' >&2
    exit 1
fi
if [[ -e "$tmp_dir/no-network/2026q3_nport.zip" ]]; then
    echo 'downloader created an archive without SEC_USER_AGENT' >&2
    exit 1
fi

echo 'SEC N-PORT fixture parser and missing-User-Agent guard passed'
