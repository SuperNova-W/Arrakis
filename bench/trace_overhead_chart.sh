#!/usr/bin/env bash
set -euo pipefail
if [[ $# != 2 ]]; then
  echo "usage: $0 trace-overhead-summary.tsv OUTPUT.svg" >&2
  exit 2
fi
input=$1
output=$2
[[ -r "$input" ]] || { echo "missing summary: $input" >&2; exit 2; }
awk -F '\t' '
NR==1 { next }
{
  mode=$1; trace=$2+0; row=mode SUBSEP trace
  rdk[row]=$3+0; agg[row]=$4+0; throughput[row]=$5+0
}
END {
  W=1040; H=470; left=245; plot=650; top=105; rowh=72
  print "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" W "\" height=\"" H "\" viewBox=\"0 0 " W " " H "\">"
  print "<rect width=\"100%\" height=\"100%\" fill=\"white\"/>"
  print "<text x=\"32\" y=\"38\" font-family=\"Arial,sans-serif\" font-size=\"23\" font-weight=\"700\">Stage-tracing overhead at an 1,800/s offer</text>"
  print "<text x=\"32\" y=\"62\" font-family=\"Arial,sans-serif\" font-size=\"13\" fill=\"#475569\">Pinned image; synthetic fixture; 999 Hz aggregator perf. Throughput is consumed events / offered-load elapsed time.</text>"
  print "<text x=\"32\" y=\"92\" font-family=\"Arial,sans-serif\" font-size=\"15\" font-weight=\"700\">__kernel_clock_gettime samples on rdk:main</text>"
  for (i=0;i<=6;i++) { x=left+plot*i/6; v=i*10; print "<line x1=\"" x "\" y1=\"" top-8 "\" x2=\"" x "\" y2=\"" top+rowh*2-8 "\" stroke=\"#e2e8f0\"/>"; print "<text x=\"" x "\" y=\"" top-18 "\" text-anchor=\"middle\" font-family=\"Arial,sans-serif\" font-size=\"11\" fill=\"#64748b\">" v "%</text>" }
  n=0
  for (m=1;m<=2;m++) { mode=(m==1?"legacy":"hybrid"); for (t=0;t<=1;t++) { key=mode SUBSEP t; y=top+n*rowh; color=(t==0?"#2563eb":"#f97316"); w=plot*rdk[key]/60; print "<text x=\"" left-12 "\" y=\"" y+21 "\" text-anchor=\"end\" font-family=\"Arial,sans-serif\" font-size=\"13\">" mode " · trace " (t?"on":"off") "</text>"; print "<rect x=\"" left "\" y=\"" y+3 "\" width=\"" w "\" height=\"20\" rx=\"3\" fill=\"" color "\"><title>" mode ", stage trace " (t?"on":"off") ": rdk:main __kernel_clock_gettime " rdk[key] "% of sampled CPU entries; bar-aggregator symbol " agg[key] "%</title></rect>"; print "<text x=\"" left+w+7 "\" y=\"" y+19 "\" font-family=\"Arial,sans-serif\" font-size=\"12\" fill=\"#334155\">" rdk[key] "% (aggregator thread " agg[key] "%)</text>"; n++ } }
  top2=top+rowh*4+24
  print "<text x=\"32\" y=\"" top2-16 "\" font-family=\"Arial,sans-serif\" font-size=\"15\" font-weight=\"700\">Consumed throughput during the saturated offer</text>"
  for (i=0;i<=7;i++) { x=left+plot*i/7; v=i*100; print "<line x1=\"" x "\" y1=\"" top2-3 "\" x2=\"" x "\" y2=\"" top2+rowh*2-8 "\" stroke=\"#e2e8f0\"/>"; print "<text x=\"" x "\" y=\"" top2-12 "\" text-anchor=\"middle\" font-family=\"Arial,sans-serif\" font-size=\"11\" fill=\"#64748b\">" v " events/s</text>" }
  n=0
  for (m=1;m<=2;m++) { mode=(m==1?"legacy":"hybrid"); for (t=0;t<=1;t++) { key=mode SUBSEP t; y=top2+n*rowh; color=(t==0?"#2563eb":"#f97316"); w=plot*throughput[key]/700; print "<text x=\"" left-12 "\" y=\"" y+21 "\" text-anchor=\"end\" font-family=\"Arial,sans-serif\" font-size=\"13\">" mode " · trace " (t?"on":"off") "</text>"; print "<rect x=\"" left "\" y=\"" y+3 "\" width=\"" w "\" height=\"20\" rx=\"3\" fill=\"" color "\"><title>" mode ", stage trace " (t?"on":"off") ": " throughput[key] " consumed events/s</title></rect>"; print "<text x=\"" left+w+7 "\" y=\"" y+19 "\" font-family=\"Arial,sans-serif\" font-size=\"12\" fill=\"#334155\">" throughput[key] " events/s</text>"; n++ } }
  print "</svg>"
}' "$input" > "$output"
