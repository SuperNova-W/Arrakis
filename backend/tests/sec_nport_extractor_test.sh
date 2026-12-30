#!/usr/bin/env bash
set -euo pipefail

extractor=${1:?extract_sector_holdings.sh path is required}
test_dir=$(mktemp -d "${TMPDIR:-/tmp}/arrakis-nport-extractor.XXXXXX")
trap 'rm -rf "$test_dir"' EXIT INT TERM

mkdir "$test_dir/input"
cat > "$test_dir/company_tickers.json" <<'JSON'
{"0":{"title":"MICROSOFT CORPORATION","ticker":"MSFT"}}
JSON
printf 'ACCESSION_NUMBER\tSERIES_NAME\n0000000001\tThe Technology Select Sector SPDR Fund\n' \
    > "$test_dir/FUND_REPORTED_INFO.tsv"
printf 'ACCESSION_NUMBER\tFILING_DATE\tA\tB\tC\tREPORT_DATE\n0000000001\t28-Aug-2026\t-\t-\t-\t30-Jun-2026\n' \
    > "$test_dir/SUBMISSION.tsv"
awk 'BEGIN {
    for (i=1; i<=13; ++i) printf "%s%s", (i==1 ? "" : "\t"), "COL" i
    print ""
    for (i=1; i<=13; ++i) {
        value = i==1 ? "0000000001" : (i==2 ? "1" : (i==3 ? "MICROSOFT CORPORATION" : (i==13 ? "12.5" : "-")))
        printf "%s%s", (i==1 ? "" : "\t"), value
    }
    print ""
}' > "$test_dir/FUND_REPORTED_HOLDING.tsv"
(cd "$test_dir" && zip -q input/2026q3_nport.zip FUND_REPORTED_INFO.tsv SUBMISSION.tsv FUND_REPORTED_HOLDING.tsv)

"$extractor" "$test_dir/input" "$test_dir/sector_holdings.csv" "$test_dir/company_tickers.json"
grep -qx 'XLK,MSFT,2026-06-30,2026-08-28,2099-12-31,12.5,SEC-NPORT-2026q3' \
    <(tail -n +2 "$test_dir/sector_holdings.csv")
grep -qx 'XLK,2026q3,2026-06-30,2026-08-28,0000000001,1,0' \
    <(tail -n +2 "$test_dir/sector_holdings.csv.manifest.csv")
