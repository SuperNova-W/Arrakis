#!/usr/bin/env bash
set -euo pipefail
if [[ $# != 4 ]]; then
  echo "usage: $0 METRICS-SAMPLES.tsv LOAD-START-UNIX-NS OFFER-RATE OUTPUT.tsv" >&2
  exit 2
fi
input=$1
start_ns=$2
rate=$3
output=$4
[[ -r "$input" && "$start_ns" =~ ^[0-9]+$ && "$rate" =~ ^[1-9][0-9]*$ ]] || { echo "invalid input, start time, or rate" >&2; exit 2; }
tmp="${output}.values.tmp"
sorted="${output}.sorted.tmp"
trap 'rm -f "$tmp" "$sorted"' EXIT
awk -F '\t' -v start="$start_ns" -v rate="$rate" '
  $1 ~ /^[0-9]+$/ && $1 >= start && $1 < start+60000000000 && $2 ~ /^[0-9]+$/ {
    bucket=int(($1-start)/10000000000)
    print bucket "\t" (($2+0)*1000/rate)
  }
' "$input" > "$tmp"
sort -t $'\t' -k1,1n -k2,2n "$tmp" > "$sorted"
printf 'bucket_start_seconds\tsamples\tp50_estimated_lag_ms\tp99_estimated_lag_ms\n' > "$output"
awk -F '\t' -v out="$output" '
  function flush(    p50i,p99i) {
    if (n==0) return
    p50i=int((n-1)*0.50)+1; p99i=int((n-1)*0.99)+1
    printf "%d\t%d\t%.6f\t%.6f\n", bucket*10,n,values[p50i],values[p99i] >> out
    delete values; n=0
  }
  NR==1 {bucket=$1; values[++n]=$2; next}
  $1!=bucket {flush(); bucket=$1}
  {values[++n]=$2}
  END {flush()}
' "$sorted"
