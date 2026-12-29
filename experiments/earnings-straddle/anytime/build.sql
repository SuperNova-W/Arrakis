-- One row per stock, day and expiry: forward price and the market's expected move, from call and put prices at the same strike.
-- Run in backend/data/options: duckdb anytime/a.duckdb < ../../../experiments/earnings-straddle/anytime/build.sql
set memory_limit='4GB'; set threads=4; set temp_directory='anytime/tmp'; set preserve_insertion_order=false;
create or replace table spl as select act_symbol s, ex_date d, exp(sum(ln(to_factor/for_factor))) f from read_csv('parquet/split.csv',header=true) where to_factor>0 and for_factor>0 group by 1,2;
create or replace macro pairs(y) as table
 with q as (select date d,act_symbol s,expiration x,strike k,call_put cp,bid,ask from read_parquet('parquet/chain_'||y||'.parquet')
   where bid>0 and ask>=bid and expiration-date between 5 and 75 and expiration<date '2026-07-01' and date<date '2026-07-01' and abs(delta) between .2 and .8),
 p as (select c.d,c.s,c.x,c.k,(c.bid+c.ask)/2 c,(p.bid+p.ask)/2 p,c.ask-c.bid+p.ask-p.bid gap,(round(abs(c.bid+c.ask-p.bid-p.ask),4),c.k) o from q c join q p using(d,s,x,k) where c.cp='Call' and p.cp='Put')
 select d,s,x,arg_min(k,o) k,arg_min(c-p,o) cp,arg_min(c+p,o) pr,arg_min(gap,o) gap,count(*)::int n from p group by 1,2,3;
create or replace table atm as from pairs('2019');
insert into atm from pairs('2020'); insert into atm from pairs('2021'); insert into atm from pairs('2022'); insert into atm from pairs('2023');
insert into atm from pairs('2024'); insert into atm from pairs('2025'); insert into atm from pairs('2026');
