-- Counts usable events and measures liquidity. Computes no trade returns.
create table ch as select * from read_parquet('parquet/chain_*.parquet') where bid>0 and ask>=bid;
create table snap as select distinct date from ch;
create table td as
 select distinct (to_timestamp(timestamp_utc) at time zone 'America/New_York')::date d from read_csv('../history/SPY.csv',header=true)
 union select d::date from range(date '2026-07-28', date '2026-12-31', interval 1 day) t(d) where dayofweek(d) between 1 and 5 and d not in (date '2026-09-07',date '2026-11-26',date '2026-12-25');
create table cal as select d, lead(d) over(order by d) nx, lag(d) over(order by d) pv from td;
create table ev as
 select act_symbol s, e.date rep, e."when" w,
  case when e."when" like 'After%' then c.d else c.pv end en,
  case when e."when" like 'After%' then c.nx else c.d end ex
 from read_csv('parquet/earnings_calendar.csv',header=true) e join cal c on c.d=e.date
 where e."when" is not null and e."when"<>'' and e.date<'2026-12-24';
-- near-the-money straddles on entry date
create table st as
 select c.date,c.act_symbol s,c.expiration x,c.strike k,(c.bid+c.ask)/2 cm,(p.bid+p.ask)/2 pm,c.ask+p.ask-c.bid-p.bid spr,(c.vol+p.vol)/2 iv,
  row_number() over(partition by c.date,c.act_symbol,c.expiration order by abs(c.delta-0.5),c.strike) r
 from ch c join ch p on p.date=c.date and p.act_symbol=c.act_symbol and p.expiration=c.expiration and p.strike=c.strike and p.call_put='Put'
 where c.call_put='Call' and c.delta between 0.35 and 0.65;
delete from st where r>1;
create table us as
 select ev.*, st.x,st.k,st.cm+st.pm m,st.spr,st.iv, row_number() over(partition by ev.s,ev.rep order by st.x) q,
  exists(select 1 from ch a where a.date=ev.ex and a.act_symbol=ev.s and a.expiration=st.x and a.strike=st.k and a.call_put='Call')
  and exists(select 1 from ch a where a.date=ev.ex and a.act_symbol=ev.s and a.expiration=st.x and a.strike=st.k and a.call_put='Put') ok
 from ev join st on st.s=ev.s and st.date=ev.en and st.x>ev.ex;
create table u as select * from us where q=1;
