-- At-the-money pair prices on the first two snapshots from the exit day on, for valuing exits whose own strike is missing. Outcomes, development period only.
copy (with e as (select s,rep::date rep,ex::date ex,x::date x,k from 'analysis/f2_opt.parquet' where ex<'2026-07-01' and k is not null),
 c as (select e.s,e.rep,e.ex,q.date d,q.expiration x,q.strike k2,q.call_put cp,q.bid,q.ask,q.delta dl from read_parquet('parquet/chain_*.parquet') q join e on e.s=q.act_symbol and e.x=q.expiration and q.date>=e.ex and q.date<=e.ex+4 where q.date<'2026-07-01' and q.bid>0 and q.ask>=q.bid),
 p as (select a.s,a.rep,a.ex,a.d,a.x,a.k2,(a.bid+a.ask+b.bid+b.ask)/2 m2,a.ask+b.ask-a.bid-b.bid spr2,row_number() over(partition by a.s,a.rep,a.d order by abs(a.dl-.5),a.k2) z from c a join c b using(s,rep,d,k2) where a.cp='Call' and b.cp='Put' and a.dl between .3 and .7),
 r as (select p.*,o.close s2,row_number() over(partition by p.s,p.rep order by p.d) n from p join 'parquet/ohlcv.parquet' o on o.act_symbol=p.s and o.date=p.d where z=1)
 select s,rep,d,x,k2,m2,spr2,s2,n,d=ex same_day from r where n<=2) to 'analysis/f2_after.parquet';
