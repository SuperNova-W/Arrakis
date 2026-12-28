#!/bin/bash
# Refreshes free data, records tonight's forecasts and settles the 25 pretend-money straddle bots.
# Run once per trading day, after DoltHub publishes the last session and before the next close. Safe to rerun.
#   STRADDLE_NO_PULL=1  use the data already on disk
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
data="${STRADDLE_DATA_DIR:-$root/backend/data/options}"
bin="${STRADDLE_BIN_DIR:-$root/backend/build/debug}"
study="$root/experiments/earnings-straddle"
live="$data/live"
mkdir -p "$live"/{parquet,macro,analysis,finnhub}
if ! mkdir "$live/lock" 2>/dev/null; then echo "another run is active (or remove $live/lock)" >&2; exit 1; fi
trap 'rmdir "$live/lock"' EXIT
symbols="$root/backend/config/straddle_symbols.txt"
cp "$symbols" "$live/symbols.txt"
in_list="$(awk '{printf "%s\x27%s\x27", (NR>1?",":""), $1}' "$symbols")"
days_ago() { date -v-"$1"d +%F 2>/dev/null || date -d "$1 days ago" +%F; }

if [[ -z "${STRADDLE_NO_PULL:-}" ]]; then
  for db in options stocks earnings; do (cd "$data/$db" && dolt fetch origin master && dolt reset --hard origin/master) >"$live/fetch.log" 2>&1 || { tail -c 500 "$live/fetch.log" >&2; exit 1; }; done
  curl -fsSL -m 60 https://cdn.cboe.com/api/global/us_indices/daily_prices/VIX_History.csv -o "$live/macro/VIX.tmp"
  mv "$live/macro/VIX.tmp" "$live/macro/VIX.csv"
  # The key goes through standard input so it never shows in the process list.
  key="$(sed -nE 's/^(export )?FINNHUB_API_KEY=//p' "$root/backend/.env" | tr -d "\"' ")"
  [[ -n "$key" ]] || { echo "FINNHUB_API_KEY is not set in backend/.env" >&2; exit 1; }
  to="$(date -v+60d +%F 2>/dev/null || date -d '60 days' +%F)"
  while read -r s; do
    printf 'header = "X-Finnhub-Token: %s"\n' "$key" |
      curl -fsS -m 30 --retry 3 -K - "https://finnhub.io/api/v1/calendar/earnings?symbol=$s&from=$(date +%F)&to=$to" -o "$live/finnhub/$s.json"
    sleep 1.2
  done < "$symbols"
fi

export_parquet() { (cd "$data/$1" && dolt sql -r csv -q "$3") | duckdb -c "copy (from read_csv('/dev/stdin',header=true,sample_size=-1)) to '$live/parquet/$2.parquet'"; }
export_csv() { (cd "$data/$1" && dolt sql -r csv -q "$3") > "$live/parquet/$2.csv"; }
export_parquet options chain "select date,act_symbol,expiration,strike,call_put,bid,ask,vol,delta from option_chain where date>='$(days_ago 30)' and act_symbol in ($in_list)"
export_parquet options volhist "select date,act_symbol,hv_current,hv_month_ago,hv_year_high,hv_year_low,iv_current,iv_week_ago,iv_month_ago,iv_year_high,iv_year_low from volatility_history where date>='$(days_ago 30)'"
export_parquet stocks ohlcv "select date,act_symbol,open,high,low,close,volume from ohlcv where date>='$(days_ago 1300)'"
export_csv stocks split "select * from split"
export_csv stocks symbol "select * from symbol"
export_csv earnings earnings_calendar "select * from earnings_calendar"
export_parquet earnings eps_est "select * from eps_estimate where period='Current Quarter' and date>='$(days_ago 100)'"
export_parquet earnings sales_est "select * from sales_estimate where period='Current Quarter' and date>='$(days_ago 100)'"
export_csv earnings eps_hist "select * from eps_history"

cd "$live"
rm -f analysis/o.duckdb analysis/s.duckdb
duckdb -bail analysis/o.duckdb < "$study/live_tables.sql"
duckdb -bail analysis/s.duckdb < "$study/features.sql"
duckdb -bail analysis/s.duckdb < "$study/model_inputs.sql"
as_of="$(duckdb analysis/o.duckdb -noheader -list -c "select max(date) from ch join past on past.d=ch.date")"
[[ "$as_of" == 20??-??-?? ]] || { echo "no option prices found" >&2; exit 1; }
# Only reports entered at the next session, and only before that session closes.
duckdb -bail analysis/s.duckdb -c "copy (select * exclude(sprl) from model_inputs where as_of='$as_of' and sprl<=0.10 and \"symbol\" in ($in_list) and entry_date + interval 16 hour > (now() at time zone 'America/New_York')) to 'inputs.csv' (header)"
"$bin/straddle-predict" "$root/backend/deploy/straddle_models" inputs.csv forecasts.csv
"$bin/straddle-bot" --symbols symbols.txt --ledger ledger.jsonl --quotes quotes.csv --forecasts forecasts.csv --as-of "$as_of" --summary summary.json
duckdb -bail -c "copy (select s,rep,finnhub_date,w,confirmed from read_csv('upcoming.csv',header=true)) to 'upcoming.json' (array true)"
# </script> cannot occur: both files hold only symbols, dates and numbers.
awk -v s="$(cat summary.json)" -v u="$(tr -d '\n' < upcoming.json)" '{ if ($0 ~ /__SUMMARY__/) print "const summary=" s ";"; else if ($0 ~ /__UPCOMING__/) print "const upcoming=" u ";"; else print }' "$root/backend/deploy/straddle_page/template.html" > page.tmp
mv page.tmp index.html
echo "page: $live/index.html"
