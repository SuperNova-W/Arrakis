#!/bin/zsh
# Rebuild and rerun the any-day study. Usage: run.sh old | theta | news   (one at a time; the Mac needs about 6 GB of memory and 6 GB of free disk)
#   old    the free source, 2021 to 2024, all seven forecasts, about an hour. Rewrites results_*_dev.csv and results_news_*.csv.
#   theta  the complete prices, July 2023 to December 2024, about 15 minutes. Needs theta/eod; run `old` first. Rewrites results_*_theta*.csv.
#   news   the time-stamped news test. Its results are private and stay in the data folder.
# Forecasts are reused only when the fingerprint of their rows matches.
set -e
S=${0:A:h}; O=${S:h:h:h}/backend/data/options; P=($O/venv/bin/python -W ignore); cd $O
case $1 in
old)
  rm -f anytime/a.duckdb; for f in build rows quotes; do duckdb anytime/a.duckdb < $S/$f.sql > /dev/null; done; rm -f anytime/a.duckdb; cd $S
  $P ranges.py dev market history scale cross shrunk quantile; $P ranges.py dev net; $P ranges.py dev   # net alone: with the others it hangs
  for n in market shrunk cross history scale quantile net; do $P trade.py $n > /dev/null; done
  $P simulate.py market history scale quantile net cross shrunk; $P checks.py; $P recheck.py "$O/parquet/chain_202*.parquet" $O/parquet/ohlcv.parquet; $P news_test.py;;
theta)
  W=$O/theta/work; mkdir -p $W/parquet $W/anytime/tmp $W/new
  # Gap changed its ticker from GPS to GAP in August 2024: one stock here
  duckdb -c "set memory_limit='3GB'; set threads=3; copy (select * replace(case act_symbol when 'GAP' then 'GPS' else act_symbol end as act_symbol) from 'parquet/ohlcv.parquet') to '$W/parquet/ohlcv.parquet' (compression zstd);
    copy (select * replace(case act_symbol when 'GAP' then 'GPS' else act_symbol end as act_symbol) from read_csv('parquet/earnings_calendar.csv',header=true,all_varchar=true)) to '$W/parquet/earnings_calendar.csv' (header true)"
  ln -sf ../../../parquet/split.csv $W/parquet/split.csv; ln -sf ../../../parquet/symbol.csv $W/parquet/symbol.csv; ln -sfn ../../macro $W/macro
  $P $S/theta_prep.py; cd $W; rm -f anytime/a.duckdb; for f in build rows theta_quotes; do duckdb anytime/a.duckdb < $S/$f.sql; done; rm -f anytime/a.duckdb parquet/chain_20*.parquet; cp $O/theta/liq_downloaded.parquet anytime/liq.parquet
  export ANYTIME_DIR=$W/anytime/ QUARTERS="2023Q3 2024Q4" TAG=theta TOP=100; cd $S
  $P -c "from ranges import *; b,X=load(); run(b,X,['market','shrunk'],DEV)"; $P controls.py   # read nothing below if a control fails
  for n in market shrunk; do $P trade.py $n > /dev/null; done
  $P simulate.py market shrunk; $P checks.py; $P recheck.py "$W/new/*.parquet" $W/parquet/ohlcv.parquet; $P theta_report.py $O/anytime/ $W/anytime/;;
news) cd $S; [ -f $O/anytime/finnhub_scores.parquet ] || $P news_recent.py score; for s in features control luck test; do $P news_recent.py $s; done;;
*) sed -n 2,6p $0; exit 1;;
esac
