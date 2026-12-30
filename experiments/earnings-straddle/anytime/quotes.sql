-- Option quotes for the stocks that may be traded. Run after rows.sql, same database and folder.
-- `liq`: stocks allowed in a quarter, judged only by the quarter before (median straddle price gap at most 12% on 20 or more days). `t25`: the user's 25.
set memory_limit='4GB'; set threads=4; set temp_directory='anytime/tmp'; set preserve_insertion_order=false;
create or replace table liq as select s,date_trunc('quarter',d)+interval 3 month q,median(gap) mg from rows group by 1,2 having median(gap)<=.12 and count(distinct d)>=20;
create or replace table t25 as select unnest(string_split('NFLX UNH TSLA META INTC PLTR DIS AMD UBER AMZN NVDA MSFT GOOGL AVGO MU ORCL CRM NOW DELL HOOD COIN WMT NKE CVNA BA',' ')) s;
copy (select c.date d,c.act_symbol s,c.expiration x,c.strike k,(c.call_put='Call') cl,c.bid,c.ask,c.delta dl
  from read_parquet('parquet/chain_20*.parquet') c semi join (select s from liq union select s from t25) u on u.s=c.act_symbol semi join rows r on r.d=c.date and r.s=c.act_symbol and r.x=c.expiration
  where c.date between '2021-01-01' and '2026-06-30' and c.bid>0 and c.ask>=c.bid order by 1,2,3,4,5) to 'anytime/quotes.parquet' (compression zstd);
copy liq to 'anytime/liq.parquet';
select year(q) y,quarter(q) qr,count(*) stocks,sum((s in (from t25))::int) of_the_25 from liq where q between '2021-01-01' and '2026-06-30' group by 1,2 order by 1,2;
select count(*) from 'anytime/quotes.parquet';
