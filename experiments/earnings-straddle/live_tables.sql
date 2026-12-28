-- Nightly versions of the base tables. Writes analysis/o.duckdb for features.sql.
create table names as select column0 s from read_csv('symbols.txt',header=false,columns={'column0':'VARCHAR'});
create table ch as select * from read_parquet('parquet/chain.parquet') where bid>0 and ask>=bid;
-- New York Stock Exchange full-day holidays; extend each year
create table holiday(d date); insert into holiday values ('2027-01-01'),('2027-01-18'),('2027-02-15'),('2027-03-26'),('2027-05-31'),('2027-06-18'),('2027-07-05'),('2027-09-06'),('2027-11-25'),('2027-12-24');
create table past as select date d from read_parquet('parquet/ohlcv.parquet') group by 1 having count(*)>1000;
create table cal as select d, lead(d) over(order by d) nx, lag(d) over(order by d) pv from (select d from past union select d::date from range((select max(d) from past)+1, date '2027-12-31', interval 1 day) t(d) where dayofweek(d) between 1 and 5 and d::date not in (from holiday));
create table dc as select act_symbol s,date rep,"when" w from read_csv('parquet/earnings_calendar.csv',header=true,columns={'act_symbol':'VARCHAR','date':'DATE','when':'VARCHAR'});
create table fc as select symbol s,date::date rep,case hour when 'amc' then 'After market close' when 'bmo' then 'Before market open' end w from read_json('finnhub/*.json',columns={'earningsCalendar':'STRUCT(symbol VARCHAR,date VARCHAR,hour VARCHAR)[]'}), unnest(earningsCalendar) t(e), lateral (select e.symbol,e.date,e.hour);
-- A stock's usual time, when its last four reports agree
create table usual as select s,any_value(w) w from (select *,row_number() over(partition by s order by rep desc) r from dc where w<>'' and rep<=(select max(d) from past)) where r<=4 group by s having count(distinct w)=1 and count(*)=4;
create table upcoming as select n.s,d.rep,f.rep finnhub_date,coalesce(nullif(d.w,''),f.w,u.w) w, coalesce(d.rep=f.rep,false) and coalesce(nullif(d.w,''),f.w,u.w) is not null and coalesce(nullif(d.w,'')=f.w,true) confirmed
 from names n left join (select s,min(rep) rep,arg_min(w,rep) w from dc where rep>(select max(d) from past) group by 1) d using(s) left join (select s,min(rep) rep,arg_min(w,rep) w from fc where rep>(select max(d) from past) group by 1) f using(s) left join usual u using(s);
create table ev as select t.s,t.rep,t.w,case when w like 'After%' then c.d else c.pv end en,case when w like 'After%' then c.nx else c.d end ex
 from (select s,rep,w from dc where w<>'' and rep<=(select max(d) from past) union all select s,rep,w from upcoming where confirmed) t join cal c on c.d=t.rep;
create table st as select * exclude(r) from (select c.date,c.act_symbol s,c.expiration x,c.strike k,(c.bid+c.ask)/2 cm,(p.bid+p.ask)/2 pm,c.ask+p.ask-c.bid-p.bid spr,(c.vol+p.vol)/2 iv,row_number() over(partition by c.date,c.act_symbol,c.expiration order by abs(c.delta-0.5),c.strike) r
 from ch c join ch p on p.date=c.date and p.act_symbol=c.act_symbol and p.expiration=c.expiration and p.strike=c.strike and p.call_put='Put' where c.call_put='Call' and c.delta between 0.35 and 0.65) where r=1;
copy (select c.date,c.act_symbol symbol,c.expiration expiry,c.strike,coalesce(c.delta,0) call_delta,coalesce(c.bid,0) call_bid,coalesce(c.ask,0) call_ask,coalesce(p.bid,0) put_bid,coalesce(p.ask,0) put_ask
 from read_parquet('parquet/chain.parquet') c join read_parquet('parquet/chain.parquet') p on p.date=c.date and p.act_symbol=c.act_symbol and p.expiration=c.expiration and p.strike=c.strike and p.call_put='Put' and c.call_put='Call' join past on past.d=c.date order by all) to 'quotes.csv' (header);
copy (from upcoming order by rep nulls last,s) to 'upcoming.csv' (header);
