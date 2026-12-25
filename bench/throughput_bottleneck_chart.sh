#!/usr/bin/env bash
set -euo pipefail
if [[ $# != 3 ]]; then
  echo "usage: $0 BEFORE-SUMMARY.tsv AFTER-SUMMARY.tsv OUTPUT.svg" >&2
  exit 2
fi
before=$1
after=$2
output=$3
[[ -r "$before" && -r "$after" ]] || { echo "missing throughput summary" >&2; exit 2; }
mkdir -p "$(dirname "$output")"
awk -F '\t' '
BEGIN {
  W=1420; H=850; left=105; plot=1260; panel_h=285; top=112; panel_gap=82; ymax=600;
  rate[1]=180; rate[2]=270; rate[3]=360; rate[4]=540;
  rate[5]=720; rate[6]=1080; rate[7]=1440; rate[8]=2160;
  mode[1]="legacy-legacy"; label[1]="Legacy"; color[1]="#2563eb";
  mode[2]="hybrid-per_record"; label[2]="Hybrid per-record"; color[2]="#d97706";
  mode[3]="hybrid-batch-8"; label[3]="Hybrid batch 8"; color[3]="#0f9f73";
  mode[4]="hybrid-batch-32"; label[4]="Hybrid batch 32"; color[4]="#9333ea";
  print "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" W "\" height=\"" H "\" viewBox=\"0 0 " W " " H "\">";
  print "<rect width=\"100%\" height=\"100%\" fill=\"white\"/>";
  print "<text x=\"34\" y=\"40\" font-family=\"Arial,sans-serif\" font-size=\"25\" font-weight=\"700\" fill=\"#0f172a\">Consumer throughput before and after the 2.0.2 fix</text>";
  print "<text x=\"34\" y=\"66\" font-family=\"Arial,sans-serif\" font-size=\"13\" fill=\"#475569\">Synthetic open-loop offers; six partitions, one consumer; 60 s offer plus 20 s drain; PostgreSQL synchronous_commit=on.</text>";
}
FNR==1 { next }
{
  build=$1; m=$2; r=$4+0; idx=0;
  for (j=1;j<=8;j++) if (rate[j]==r) idx=j;
  if (idx) { throughput[build SUBSEP m SUBSEP idx]=$8+0; sustainable[build SUBSEP m SUBSEP idx]=$13; }
}
END {
  for (panel=1;panel<=2;panel++) {
    build=(panel==1?"BEFORE":"AFTER"); panel_top=top+(panel-1)*(panel_h+panel_gap);
    print "<text x=\"" left "\" y=\"" panel_top-30 "\" font-family=\"Arial,sans-serif\" font-size=\"19\" font-weight=\"700\" fill=\"#0f172a\">" (panel==1?"Before fix — Debian librdkafka 2.0.2-1":"After fix — Debian librdkafka 2.0.2-1") "</text>";
    for (g=0;g<=6;g++) {
      y=panel_top+panel_h-(g*100/ymax*panel_h);
      print "<line x1=\"" left "\" y1=\"" y "\" x2=\"" left+plot "\" y2=\"" y "\" stroke=\"#e2e8f0\"/>";
      print "<text x=\"" left-14 "\" y=\"" y+4 "\" text-anchor=\"end\" font-family=\"Arial,sans-serif\" font-size=\"11\" fill=\"#64748b\">" g*100 "</text>";
    }
    for (j=1;j<=8;j++) {
      x=left+plot*log(rate[j]/180)/log(12);
      print "<line x1=\"" x "\" y1=\"" panel_top "\" x2=\"" x "\" y2=\"" panel_top+panel_h "\" stroke=\"#f1f5f9\"/>";
      print "<text x=\"" x "\" y=\"" panel_top+panel_h+19 "\" text-anchor=\"middle\" font-family=\"Arial,sans-serif\" font-size=\"11\" fill=\"#64748b\">" rate[j] "</text>";
    }
    for (midx=1;midx<=4;midx++) {
      line=""; started=0;
      for (j=1;j<=8;j++) {
        key=build SUBSEP mode[midx] SUBSEP j;
        if (!(key in throughput)) continue;
        x=left+plot*log(rate[j]/180)/log(12);
        y=panel_top+panel_h-(throughput[key]/ymax*panel_h);
        line=line (started?" ":"") (started?"L":"M") x "," y; started=1;
      }
      if (started) print "<path d=\"" line "\" fill=\"none\" stroke=\"" color[midx] "\" stroke-width=\"2.5\"/>";
      for (j=1;j<=8;j++) {
        key=build SUBSEP mode[midx] SUBSEP j;
        if (!(key in throughput)) continue;
        x=left+plot*log(rate[j]/180)/log(12);
        y=panel_top+panel_h-(throughput[key]/ymax*panel_h);
        fill=(sustainable[key]=="true"?color[midx]:"white");
        print "<circle cx=\"" x "\" cy=\"" y "\" r=\"5\" fill=\"" fill "\" stroke=\"" color[midx] "\" stroke-width=\"2\"><title>" build " " label[midx] ": offer=" rate[j] "/s, consumed=" sprintf("%.3f",throughput[key]) "/s, sustainable=" sustainable[key] "</title></circle>";
      }
    }
    print "<text x=\"" left+plot/2 "\" y=\"" panel_top+panel_h+40 "\" text-anchor=\"middle\" font-family=\"Arial,sans-serif\" font-size=\"12\" fill=\"#64748b\">Offered trades/s (log scale)</text>";
  }
  for (midx=1;midx<=4;midx++) {
    x=220+(midx-1)*250;
    print "<line x1=\"" x "\" y1=\"84\" x2=\"" x+30 "\" y2=\"84\" stroke=\"" color[midx] "\" stroke-width=\"2.5\"/>";
    print "<circle cx=\"" x+15 "\" cy=\"84\" r=\"4\" fill=\"white\" stroke=\"" color[midx] "\" stroke-width=\"2\"/>";
    print "<text x=\"" x+38 "\" y=\"88\" font-family=\"Arial,sans-serif\" font-size=\"12\" fill=\"#334155\">" label[midx] "</text>";
  }
  print "<circle cx=\"1060\" cy=\"829\" r=\"5\" fill=\"#334155\"/><text x=\"1073\" y=\"833\" font-family=\"Arial,sans-serif\" font-size=\"11\" fill=\"#475569\">sustainable</text>";
  print "<circle cx=\"1185\" cy=\"829\" r=\"5\" fill=\"white\" stroke=\"#334155\" stroke-width=\"2\"/><text x=\"1198\" y=\"833\" font-family=\"Arial,sans-serif\" font-size=\"11\" fill=\"#475569\">not sustainable</text>";
  print "</svg>";
}' "$before" "$after" > "$output"
