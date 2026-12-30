#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/../../.." && pwd)
out="$root/backend/data/factors/vol_positioning/raw"
mkdir -p "$out/cot"
for id in VIXCLS VXVCLS VXNCLS RVXCLS OVXCLS GVZCLS; do
  f="$out/${id}.csv"
  if [ ! -s "$f" ]; then
    curl -fL --retry 4 --retry-delay 2 "https://fred.stlouisfed.org/graph/fredgraph.csv?id=$id" -o "$f.part"
    mv "$f.part" "$f"
    sleep 1
  fi
done
normalize() {
  local family=$1 outname=$2
  local tmp; tmp=$(mktemp)
  printf 'report_date,market_code,trader_class,longs,shorts,open_interest\n' > "$out/$outname"
  for archive in "$out/cot/${family}_txt_"*.zip; do
    [ -s "$archive" ] || continue
    unzip -p "$archive" | awk -F',' '
      NR==1 { for(i=1;i<=NF;i++){gsub(/\"/,"",$i); col[$i]=i}
        date=col["Report_Date_as_YYYY-MM-DD"]; code=col["CFTC_Contract_Market_Code"]; oi=col["Open_Interest_All"]
        if ("fut_fin"==family) { aL=col["Asset_Mgr_Positions_Long_All"];aS=col["Asset_Mgr_Positions_Short_All"];lL=col["Lev_Money_Positions_Long_All"];lS=col["Lev_Money_Positions_Short_All"] }
        else { aL=col["M_Money_Positions_Long_All"];aS=col["M_Money_Positions_Short_All"] }
        next
      }
      { for(i=1;i<=NF;i++)gsub(/\"/,"",$i); if(!date||!code||!oi)next
        if("fut_fin"==family){printf "%s,%s,asset_managers,%s,%s,%s\n",$date,$code,$aL,$aS,$oi;printf "%s,%s,leveraged_funds,%s,%s,%s\n",$date,$code,$lL,$lS,$oi}
        else printf "%s,%s,managed_money,%s,%s,%s\n",$date,$code,$aL,$aS,$oi
      }' family="$family" >> "$tmp"
  done
  cat "$tmp" >> "$out/$outname"; rm -f "$tmp"
}
for family in fut_fin fut_disagg; do
  for year in $(seq 2015 2026); do
    f="$out/cot/${family}_txt_${year}.zip"
    if [ ! -s "$f" ]; then
      curl -fL --retry 4 --retry-delay 2 "https://www.cftc.gov/files/dea/history/${family}_txt_${year}.zip" -o "$f.part"
      mv "$f.part" "$f"
      sleep 1
    fi
  done
done
normalize fut_fin cot_tff.csv
normalize fut_disagg cot_disagg.csv
