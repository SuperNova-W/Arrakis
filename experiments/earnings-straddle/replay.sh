#!/bin/zsh
# Runs the C++ bots day by day over 2025-01 to 2026-06 with walk-forward predictions.
# Usage: replay.sh [svm|svm_raw|neural_net|COLUMN]. Needs svm.parquet (svm.py), stage2.parquet (stage2.py), or for any other
# column, such as 'nested#' or 'ridge|all|more#', stage2b_test.parquet (stage2b_eval.py; '#' means level corrected).
set -e; root="${0:A:h}/../.."; cd "$root/backend/data/options"; R=analysis/replay; model=${1:-svm}; rm -rf $R; mkdir -p $R
venv/bin/python - "$root/experiments/earnings-straddle" "$model" <<'P'
import sys; sys.path.insert(0,sys.argv[1])
from common import *
src,col={'svm':('svm','fixed'),'svm_raw':('svm','p'),'neural_net':('stage2','neural_net')}.get(sys.argv[2],('stage2b_test',sys.argv[2])); P=pd.read_parquet(D+src+'.parquet')
if 'sprl' not in P: P=P[['s','rep',col]].merge(pd.read_parquet(D+'svm.parquet')[['s','rep','lg','en','ex','x','sprl']],on=['s','rep'])
f=P[P.s.isin(TOP25)&(P.sprl<=.1)][['s','rep','lg','en','ex','x',col]].copy(); f.columns=['symbol','report_date','as_of','entry_date','exit_date','expiry','predicted_ratio']; f['model_id']='walk-forward-'+sys.argv[2]
for k in ['report_date','as_of','entry_date','exit_date','expiry']: f[k]=pd.to_datetime(f[k]).dt.strftime('%Y-%m-%d')
f[['symbol','report_date','as_of','entry_date','exit_date','expiry','predicted_ratio','model_id']].sort_values('as_of').to_csv(D+'replay/all.csv',index=False); print('forecasts',len(f))
P
IN=$(sed "s/.*/'&'/" ../../config/straddle_symbols.txt | paste -sd, -)
duckdb -c "copy (with c as (from read_parquet('parquet/chain_202[56].parquet') where act_symbol in ($IN) and date<'2026-07-01') select c.date,c.act_symbol symbol,c.expiration expiry,c.strike,coalesce(c.delta,0) call_delta,coalesce(c.bid,0) call_bid,coalesce(c.ask,0) call_ask,coalesce(p.bid,0) put_bid,coalesce(p.ask,0) put_ask from c join c p on p.date=c.date and p.act_symbol=c.act_symbol and p.expiration=c.expiration and p.strike=c.strike and p.call_put='Put' and c.call_put='Call') to '$R/q.csv' (header)"
awk -F, -v r=$R 'NR==1{h=$0;next}{f=r"/q_"$1".csv"; if(!(f in s)){print h > f; s[f]=1} print >> f; close(f)}' $R/q.csv
for q in $R/q_*.csv; do d=${${q:t:r}#q_}
 awk -F, -v d=$d 'NR==1||$3==d' $R/all.csv > $R/f.csv
 ../../build/debug/straddle-bot --symbols ../../config/straddle_symbols.txt --ledger $R/ledger.jsonl --quotes $q --forecasts $R/f.csv --as-of $d --summary $R/summary.json >/dev/null
done
rm $R/q_*.csv; grep -o '"event":"[a-z]*"' $R/ledger.jsonl | sort | uniq -c; grep -o '"reason":"[^"]*"' $R/ledger.jsonl | sort | uniq -c
