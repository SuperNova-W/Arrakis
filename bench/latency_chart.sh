#!/usr/bin/env bash
set -euo pipefail
if [[ $# -ne 4 ]]; then
  echo "usage: $0 REPORT-1.json REPORT-2.json REPORT-3.json OUTPUT.svg" >&2
  exit 2
fi
command -v jq >/dev/null
tmp=$(mktemp)
trap 'rm -f "$tmp"' EXIT
for i in 1 2 3; do
  report=${!i}
  jq -r --arg run "Run $i" '
    [
      ["Receive to parse", .stages.websocket_receive_to_parse_complete.p99_us],
      ["Parse to spool append", .stages.parse_complete_to_spool_append_complete.p99_us],
      ["Spool append to enqueue", .stages.spool_append_complete_to_producer_enqueue_begin.p99_us],
      ["Enqueue call", .stages.producer_enqueue_begin_to_producer_enqueue_return.p99_us],
      ["Enqueue return to ack", .stages.producer_enqueue_return_to_produce_ack.p99_us],
      ["Enqueue begin to ack (composite)", .stages.producer_enqueue_begin_to_produce_ack.p99_us],
      ["Ack to consume", .stages.produce_ack_to_consume.p99_us],
      ["Consume to watermark", .stages.consume_to_watermark_passed.p99_us],
      ["Watermark to emit", .lineage_spans.raw_occurrence_to_emit_watermark_passed_to_emit.duration.p99_us],
      ["Receive to emit", .lineage_spans.raw_occurrence_to_emit_to_emit.duration.p99_us]
    ][] | [$run, .[0], (.[1] / 1000)] | @tsv
  ' "$report" >> "$tmp"
done
awk -F '\t' '
BEGIN {
  W=1120; H=680; left=285; plot=740; top=88; row=52; bar=9; gap=3; minlog=-2; maxlog=4; n=0;
  color[1]="#2563eb"; color[2]="#0f9f73"; color[3]="#d97706";
  print "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" W "\" height=\"" H "\" viewBox=\"0 0 " W " " H "\">";
  print "<rect width=\"100%\" height=\"100%\" fill=\"white\"/>";
  print "<text x=\"36\" y=\"42\" font-family=\"Arial,sans-serif\" font-size=\"24\" font-weight=\"700\">Latency anatomy: steady-state stage p99</text>";
  print "<text x=\"36\" y=\"66\" font-family=\"Arial,sans-serif\" font-size=\"13\" fill=\"#475569\">First 30 seconds are reported separately; independent HDR spans are not additive. E2E is shown separately.</text>";
  for (j=0;j<=6;j++) { x=left+plot*j/6; val=10^(minlog+j); print "<line x1=\"" x "\" y1=\"" top-8 "\" x2=\"" x "\" y2=\"" top+10*row-4 "\" stroke=\"#e2e8f0\"/>"; print "<text x=\"" x "\" y=\"" top-17 "\" text-anchor=\"middle\" font-family=\"Arial,sans-serif\" font-size=\"12\" fill=\"#64748b\">" sprintf("%g",val) " ms</text>"; }
}
{
  run=$1; stage=$2; value=$3+0;
  if (!(stage in rownum)) { rownum[stage]=n; labels[n]=stage; n++; }
  r=substr(run,5)+0;
  vals[rownum[stage],r]=value;
}
END {
  for (i=0;i<n;i++) {
    y=top+i*row;
    print "<text x=\"" left-12 "\" y=\"" y+21 "\" text-anchor=\"end\" font-family=\"Arial,sans-serif\" font-size=\"13\" fill=\"#0f172a\">" labels[i] "</text>";
    for (r=1;r<=3;r++) { v=vals[i,r]; if (v<=0) v=0.01; pos=(log(v)/log(10)-minlog)/(maxlog-minlog); if(pos<0)pos=0; if(pos>1)pos=1; w=plot*pos; yy=y+(r-1)*(bar+gap); print "<rect x=\"" left "\" y=\"" yy "\" width=\"" w "\" height=\"" bar "\" rx=\"3\" fill=\"" color[r] "\"><title>" labels[i] ", Run " r ": " sprintf("%.3f",v) " ms p99</title></rect>"; }
  }
  for (r=1;r<=3;r++) { x=left+(r-1)*145; print "<rect x=\"" x "\" y=\"" H-28 "\" width=\"12\" height=\"12\" fill=\"" color[r] "\"/><text x=\"" x+18 "\" y=\"" H-18 "\" font-family=\"Arial,sans-serif\" font-size=\"12\" fill=\"#334155\">Run " r "</text>"; }
  print "<text x=\"" left+plot/2 "\" y=\"" H-2 "\" text-anchor=\"middle\" font-family=\"Arial,sans-serif\" font-size=\"12\" fill=\"#64748b\">p99 latency (milliseconds, logarithmic scale)</text>";
  print "</svg>";
}' "$tmp" > "$4"
