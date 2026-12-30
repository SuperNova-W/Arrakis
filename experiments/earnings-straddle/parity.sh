#!/bin/zsh
# Compares the C++ forecasts with Python's on every past report. Usage: parity.sh [MODEL_DIR]. Run after train_live.py; needs s.duckdb. Fails above 0.001.
set -e; here="${0:A:h}"; root="$here/../.."; model="${${1:-$root/backend/deploy/straddle_models}:A}"; cd "$root/backend/data/options"
duckdb -bail -readonly analysis/s.duckdb -c "copy (select * from model_inputs where sprl<=0.25) to 'analysis/inputs_hist.csv' (header)"
../../build/debug/straddle-predict "$model" analysis/inputs_hist.csv analysis/fc_hist.csv
duckdb -bail -c "create table c as select p.s,p.rep,p.pred,f.predicted_ratio q from 'analysis/live_parity.csv' p left join 'analysis/fc_hist.csv' f on f.symbol=p.s and f.report_date=p.rep;
select count(*) reports,count(q) in_cpp,max(abs(pred-q)) largest_gap,avg(abs(pred-q)) mean_gap from c;
select case when count(q)=count(*) and max(abs(pred-q))<=0.001 then 'parity ok' else error('C++ and Python forecasts differ') end from c;"
