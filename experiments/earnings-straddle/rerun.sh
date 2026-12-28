#!/bin/zsh
# Runs the study in order once the input tables exist (README, steps 1 and 2). Usage: rerun.sh first|second|bots
# JOBS is threads per model and WORKERS is parallel processes. Logs go to backend/data/options/analysis.
set -e; here="${0:A:h}"; cd "$here"; O="$here/../../backend/data/options"; A="$O/analysis"; P="$O/venv/bin/python"
run() { local log=$1; shift; echo "$(date +%T) $*"; "$P" "$@" > "$A/$log.log" 2>&1 || { tail -5 "$A/$log.log"; echo "FAILED $*"; exit 1; }; }
case $1 in
 first) echo xgboost > $A/stage1_choice.txt; echo tabpfn > $A/skip.txt; run stage1 stage1.py; run perstock perstock.py; run stage2_inputs stage2.py inputs; run tabpfn tabpfn_run.py ${TABPFN_DEVICE:-mps}; run stage2 stage2.py; run svm svm.py;;
 second) echo 'xgboost|all' > $A/stage1b_choice.txt; run stage1b stage1b.py; run perstock2 perstock2.py; run stage2b stage2b.py; run stage2c stage2c.py; run tabpfn2 tabpfn2.py mps; run stage2b_eval stage2b_eval.py;;
 bots) : > $A/bots.txt
  for m in svm svm_raw neural_net 'nested#' 'nested10#' {ridge,elastic_net,xgboost,lightgbm,catboost,random_forest,extra_trees,neural_net,svm,nearest_neighbors,tabpfn}'|all|more#'; do
   ./replay.sh "$m" > $A/replay.log 2>&1 || { tail -5 $A/replay.log; exit 1; }
   duckdb -noheader -list -separator ' ' -c "select '$m',forecasts,trades,wins,round(profit,2),estimated,best from (select sum((b->>'trades')::int) trades,sum((b->>'wins')::int) wins,sum((b->>'realized_profit')::double) profit,sum((b->>'forecasts')::int) forecasts,sum((b->>'estimated_exits')::int) estimated from (select unnest(bots) b from (select json_extract(content,'\$.bots[*]') bots from read_text('$A/replay/summary.json')))), (select round(coalesce(max(profit),0),2) best from read_json('$A/replay/ledger.jsonl',format='newline_delimited',columns={event:'VARCHAR',profit:'DOUBLE'}) where event='close')" | tee -a $A/bots.txt
   if [[ $m == svm ]]; then rm -rf $A/replay-live; cp -R $A/replay $A/replay-live; fi
  done;;
 *) echo "usage: rerun.sh first|second|bots" >&2; exit 2;;
esac; echo "$(date +%T) done $1"
