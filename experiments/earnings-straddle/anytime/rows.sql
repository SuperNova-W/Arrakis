-- Inputs and outcome for every stock, day and expiry. Inputs stop at the close of day d. Run after build.sql, same database and folder.
set memory_limit='5GB'; set threads=4; set temp_directory='anytime/tmp'; set preserve_insertion_order=false;
create or replace table cal as select d,row_number() over(order by d) i from (select date d from 'parquet/ohlcv.parquet' where date<'2026-07-01' group by date having count(*)>=1000);
create or replace table etf as select act_symbol s from read_csv('parquet/symbol.csv',header=true,quote='"') where is_etf=1 or is_test_issue=1;
-- prices up to 2026-06-30 only: nothing sealed is read
create or replace table a as select o.date d,o.act_symbol s,close c,volume::double v,high h,low l,open op,lag(close) over (partition by act_symbol order by date) pc from 'parquet/ohlcv.parquet' o semi join (select distinct s from atm) q on q.s=o.act_symbol semi join cal on cal.d=o.date where date<'2026-07-01' and close>0 and low>0;
-- The split file has wrong dates (28 of 173 splits of these stocks), so a split counts on the day the price really jumps. No such jump: ignored.
create or replace table jump as select s,d,ln(c/pc) j from a where pc>0 and abs(ln(c/pc))>.15;
create or replace table spx as select s,d,exp(max(lf)) f from (select spl.s,ln(spl.f) lf,case when abs(ln(spl.f))<=.25 then spl.d else (select arg_min(j.d,abs(j.j+ln(spl.f))) from jump j where j.s=spl.s and abs(j.d-spl.d)<=45 and abs(j.j+ln(spl.f))<.25) end d from spl) where d is not null group by 1,2
 union all values ('TECH',date '2022-11-30',4),('EW',date '2020-06-01',3),('NOG',date '2020-09-21',.1); -- missing from the file
-- Spin-offs, mergers and bad ticks found by listing every unexplained jump above 0.75: options were adjusted, so the price alone gives a false payoff.
create or replace table odd as from (values ('AAN',date '2020-11-30'),('AIV',date '2020-12-16'),('IR',date '2020-03-02'),('IAC',date '2020-07-02'),('GRUB',date '2021-06-15'),('CZR',date '2020-07-21'),('ARNC',date '2020-04-01'),('SAFE',date '2022-08-15'),('SAFE',date '2022-08-16'),('ELME',date '2026-01-08')) t(s,d);
-- A gap above 30 sessions means another company now uses the ticker (META was a fund until 2022), so history starts again.
create or replace table g as select a.*,cal.i-lag(cal.i) over(partition by s order by a.d)-1 g from a join cal using(d);
create or replace table px as select g.d,g.s||'#'||sum((coalesce(g,0)>30)::int) over(partition by g.s order by g.d) sk,g.s,c,v,h,l,coalesce(f,1) f,case when g.g>30 or odd.s is not null then null else ln(c*coalesce(f,1)/pc) end r,ln(h/l)^2/(4*ln(2)) pk from g left join spx on spx.s=g.s and spx.d=g.d left join odd on odd.s=g.s and odd.d=g.d;
create or replace table pf as select *, exp(sum(ln(f)) over(partition by sk order by d)) cf, coalesce(sum(r) over(partition by sk order by d),0) lp from px;
create or replace table ft as select d,s,sk,c,cf,
  sqrt(avg(r*r) over w5) rv5,sqrt(avg(r*r) over w21) rv21,sqrt(avg(r*r) over w63) rv63,sqrt(avg(r*r) over w252) rv252,sqrt(avg(pk) over w21) pk21,abs(r) r1a,r r1,
  sum(r) over w5 ret5,sum(r) over w21 ret21,sum(r) over w63 ret63,sum(r) over w252 ret252,lp-max(lp) over w252 dhi,ln(avg(c*v) over w21+1) ldv,avg(v) over w5/nullif(avg(v) over w63,0) vsurge,max(abs(r)) over w252 maxr,count(*) over w252 nd
 from pf window w5 as (partition by sk order by d rows 4 preceding),w21 as (partition by sk order by d rows 20 preceding),w63 as (partition by sk order by d rows 62 preceding),w252 as (partition by sk order by d rows 251 preceding);
-- the session in which each report first moves the price; missing timing falls back causally to the stock's prior known timing (within 400 days)
create or replace table eraw as select e.act_symbol s,e.date ed,e."when" w,
  case when e.date-last_value(case when e."when" is not null then e.date end ignore nulls) over(partition by e.act_symbol order by e.date rows between unbounded preceding and 1 preceding)<=400
       then last_value(e."when" ignore nulls) over(partition by e.act_symbol order by e.date rows between unbounded preceding and 1 preceding) end prev_w
 from read_csv('parquet/earnings_calendar.csv',header=true) e semi join (select distinct s from atm) q on q.s=e.act_symbol where e.date<'2026-10-01';
create or replace table er as select s,d,bool_or(w is not null) w_known from (
  select e.s,e.w,(select min(d) from cal where case when coalesce(e.w,e.prev_w) like 'After%' then d>e.ed else d>=e.ed end) d from eraw e
 ) where d is not null group by 1,2;
-- historical earnings moves use reports with known timing only, so unknown-timing reports do not mix ordinary days into hm
create or replace table em as select er.s,er.d,abs(px.r) mv from er join px using(s,d) where er.w_known;
-- market's expected move at the forward price; f = forward, sd = expected standard deviation of the log move to expiry
create or replace table m as
 with q as (select d,s,x,k+cp f,pr,gap/pr gap,k,cp,n from atm anti join etf using(s) where pr>0 and gap/pr<=.25 and d>='2020-02-18'),
 z as (select *,least((cp/(pr/.7979))^2,1) z2 from q)
 select d,s,x,f,gap,n,(pr/(1+.5*z2))/.7979/f sd,x-d dte,(select count(*) from cal where cal.d>z.d and cal.d<=z.x) ns from z;
create or replace table m2 as select m.*,sd/sqrt(ns) dv,avg(sd/sqrt(ns)) over(partition by s,d) dva,first(sd/sqrt(ns)) over(partition by s,d order by x) dv0,last(sd/sqrt(ns)) over(partition by s,d order by x rows between unbounded preceding and unbounded following) dv1 from m where ns>0;
create or replace table dv as select s,d,avg(sd/sqrt(ns)) dva from m2 group by 1,2;
create or replace table spy as select a.d,sqrt(avg(r*r) over(order by a.d rows 20 preceding)) mrv,sum(r) over(order by a.d rows 20 preceding) mret from px a where s='SPY';
create or replace table vix as select "DATE"::date d,"CLOSE" vix,ln("CLOSE"/lag("CLOSE",5) over(order by "DATE")) vixch,"CLOSE"/avg("CLOSE") over(order by "DATE" rows 251 preceding) vixrel from read_csv('macro/VIX.csv',header=true) where "DATE"::date<'2026-07-01';
create or replace table skew as select date d,act_symbol s,expiration x,median(vol) filter(where call_put='Call' and delta between .15 and .35) cv,median(vol) filter(where call_put='Put' and delta between -.35 and -.15) pv,median(vol) filter(where abs(delta) between .4 and .6) av from read_parquet('parquet/chain_20*.parquet') where date<'2026-07-01' and expiration<'2026-07-01' and expiration-date between 5 and 75 and vol>0 group by 1,2,3;
create or replace table r0 as select m2.* exclude(dv0,dv1),dv0/dva t0,dv1/dva t1,ft.* exclude(d,s,sk,cf),ft.cf,ft.sk,
  ln(q.lp_c) lpx,(select count(*) from er where er.s=m2.s and er.d>m2.d and er.d<=m2.x) ne,(select min(er.d) from er where er.s=m2.s and er.d>m2.d) nx
 from m2 join ft using(d,s) join (select d,s,c lp_c from ft) q using(d,s);
create or replace table rows as select r0.* exclude(c,nx,sk),r0.c px,least(nx-r0.d,100) d2e,
  o.d xd,o.d<r0.x-4 ended,ln(o.c*o.cf/r0.cf/r0.f) lr, -- outcome: log move from the forward price to the close on expiry day, split adjusted
  h.hm,h.hn,b1.dva dv5,b2.dva dv21,vix,vixch,vixrel,mrv,mret,(cv-pv)/nullif(av,0) sk,(cv+pv-2*av)/nullif(av,0) cu
 from r0 asof join (select d,s,sk,c,cf from ft) o on o.sk=r0.sk and o.d<=r0.x
 left join lateral (select avg(mv) hm,count(*) hn from em where em.s=r0.s and em.d<=r0.d and em.d>r0.d-800) h on true
 asof left join dv b1 on b1.s=r0.s and b1.d<=r0.d-6 asof left join dv b2 on b2.s=r0.s and b2.d<=r0.d-27
 left join vix on vix.d=r0.d asof left join spy on spy.d<=r0.d left join skew on skew.d=r0.d and skew.s=r0.s and skew.x=r0.x
 -- a merged or delisted stock keeps its last price
 where o.d>r0.d and (o.d>=r0.x-4 or not exists(select 1 from ft z where z.sk=r0.sk and z.d>o.d)) and not exists(select 1 from odd where odd.s=r0.s and odd.d>r0.d and odd.d<=r0.x) and abs(ln(r0.f/r0.c))<=.03 and r0.sd>.003;
copy rows to 'anytime/rows.parquet';
