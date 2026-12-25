#!/usr/bin/env bash
set -euo pipefail
if [[ $# -ne 2 ]]; then
  echo "usage: $0 checkpoint-durability.tsv OUTPUT.svg" >&2
  exit 2
fi
input=$1
output=$2
[[ -r "$input" ]] || { echo "missing summary: $input" >&2; exit 2; }
awk -F '\t' '
NR==1 { next }
{
  key=$1 SUBSEP $2 SUBSEP $3
  configs[key]=$1 "\t" $2 "\t" $3
  if ($16=="true" && $4+0 > best_rate[key]+0) {
    best_rate[key]=$4+0; best_p50[key]=$6; best_p99[key]=$7; best_p999[key]=$8
    best_kafka_p50[key]=$17; best_kafka_p99[key]=$18; best_kafka_p999[key]=$19
  }
}
END {
  W=1180; left=300; plot=560; top=112; row=55; H=top+8*row+40
  print "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" W "\" height=\"" H "\" viewBox=\"0 0 " W " " H "\">"
  print "<rect width=\"100%\" height=\"100%\" fill=\"white\"/>"
  print "<text x=\"36\" y=\"42\" font-family=\"Arial,sans-serif\" font-size=\"24\" font-weight=\"700\">Hybrid checkpoint durability comparison</text>"
  print "<text x=\"36\" y=\"67\" font-family=\"Arial,sans-serif\" font-size=\"13\" fill=\"#475569\">Highest sustainable open-loop offer; sustained requires ≥99% drained, steady p99 growth ≤10%, and no persistent multi-second lag.</text>"
  for (i=0;i<=6;i++) { x=left+plot*i/6; val=i*300; print "<line x1=\"" x "\" y1=\"" top-12 "\" x2=\"" x "\" y2=\"" top+8*row-6 "\" stroke=\"#e2e8f0\"/>"; print "<text x=\"" x "\" y=\"" top-20 "\" text-anchor=\"middle\" font-family=\"Arial,sans-serif\" font-size=\"12\" fill=\"#64748b\">" val " trades/s</text>" }
  n=0
  for (s=1;s<=2;s++) { sync=(s==1?"on":"local"); for (m=1;m<=4;m++) { mode=(m==1?"per_record":"batch"); batch=(m==1?1:(m==2?8:(m==3?32:128))); key=sync SUBSEP mode SUBSEP batch; y=top+n*row; label=mode (mode=="batch"?" N=" batch:"") " · sync_commit=" sync; rate=best_rate[key]+0; p50=best_p50[key]; p99=best_p99[key]; p999=best_p999[key]; kp50=best_kafka_p50[key]; kp99=best_kafka_p99[key]; kp999=best_kafka_p999[key]; color=(sync=="on"?"#2563eb":"#0f9f73"); w=plot*rate/1800; if(w<0)w=0; selected=(sync=="local" && mode=="batch" && batch==32 && rate==180 ? " · selected per D014":""); print "<text x=\"" left-12 "\" y=\"" y+20 "\" text-anchor=\"end\" font-family=\"Arial,sans-serif\" font-size=\"13\" fill=\"#0f172a\">" label "</text>"; print "<rect x=\"" left "\" y=\"" y+5 "\" width=\"" w "\" height=\"22\" rx=\"4\" fill=\"" color "\"><title>" label "; highest sustainable offer=" rate " trades/s; PG checkpoint p50=" p50 " ms, p99=" p99 " ms, p99.9=" p999 " ms; Kafka transaction plus transactional offset p50=" kp50 " ms, p99=" kp99 " ms, p99.9=" kp999 " ms" selected "</title></rect>"; print "<text x=\"" left+w+8 "\" y=\"" y+21 "\" font-family=\"Arial,sans-serif\" font-size=\"12\" fill=\"#334155\">" (rate?rate " trades/s":"no sustainable step") selected "</text>"; n++ } }
  print "<text x=\"" left+plot/2 "\" y=\"" H-5 "\" text-anchor=\"middle\" font-family=\"Arial,sans-serif\" font-size=\"12\" fill=\"#64748b\">Offered trade events per second (tested steps: 180, 360, 720, 1440, 1800)</text>"
  print "</svg>"
}' "$input" > "$output"
