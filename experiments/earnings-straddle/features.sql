-- Builds model inputs. Shared by the study and the nightly run. Run from a folder holding parquet/, macro/ and analysis/.
attach 'analysis/o.duckdb' as o (read_only);
create table cal as select * from o.cal;
create table spl as select act_symbol s, ex_date d, exp(sum(ln(to_factor/for_factor))) f from read_csv('parquet/split.csv',header=true) where to_factor>0 and for_factor>0 group by 1,2;
create table sym as select act_symbol s, security_name nm from read_csv('parquet/symbol.csv',header=true,quote='"') where is_etf=0 and is_test_issue=0 and act_symbol not in ('GOOG','FOX','NWS','BRK.A','UA','LBRDK','LBTYK','DISCK','HEI.A','LEN.B','BF.A');
create table ev as select e.s,e.rep,e.w,e.en,e.ex,c.pv lg from o.ev e join cal c on c.d=e.en join sym using(s);
create table px as
 with a as (select o.date d,o.act_symbol s,close c,volume v,high h,low l,open op,lag(close) over w pc from read_parquet('parquet/ohlcv.parquet') o join sym on sym.s=o.act_symbol join cal on cal.d=o.date window w as (partition by o.act_symbol order by o.date))
 select a.d,a.s,c,v,ln(c*coalesce(f,1)/pc) r, ln(h/l)^2/(4*ln(2)) pk from a left join spl on spl.s=a.s and spl.d=a.d where c>0 and pc>0 and l>0;
create table pf as select d,s,c,r,
  sqrt(avg(r*r) over w5) rv5, sqrt(avg(r*r) over w21) rv21, sqrt(avg(r*r) over w63) rv63, sqrt(avg(r*r) over w252) rv252, sqrt(avg(pk) over w21) pk21,
  sum(r) over w5 ret5, sum(r) over w21 ret21, sum(r) over w63 ret63, ln(avg(c*v) over w21+1) ldv, avg(v) over w5/nullif(avg(v) over w63,0) vsurge, max(abs(r)) over w252 maxr, count(*) over w252 nd
 from px window w5 as (partition by s order by d rows 4 preceding), w21 as (partition by s order by d rows 20 preceding), w63 as (partition by s order by d rows 62 preceding), w252 as (partition by s order by d rows 251 preceding);
-- every report's move (reports from 2026-07-01 kept only as history for later reports)
create table mv as select ev.*, abs(exp(p.r)-1) mvabs from ev join px p on p.s=ev.s and p.d=ev.ex;
create table hist as select a.s,a.rep, count(b.rep) h_n, avg(b.mvabs) h_mean, median(b.mvabs) h_med, max(b.mvabs) h_max, stddev(b.mvabs) h_sd, arg_max(b.mvabs,b.rep) h_last, avg(b.mvabs/nullif(q.rv63,0)) h_rel, min(a.rep-b.rep) h_days
 from ev a left join mv b on b.s=a.s and b.ex<=a.lg and b.rep>=a.rep-800 left join pf q on q.s=b.s and q.d=b.lg group by 1,2;
create table season as select a.lg, avg(b.mvabs/nullif(q.rv63,0)) se_rel, count(*) se_n from (select distinct lg from ev) a join mv b on b.ex<=a.lg and b.ex>a.lg-30 join pf q on q.s=b.s and q.d=b.lg where q.ldv>17 group by 1;
create table vix as select "DATE"::date d, "CLOSE" vix, ln("CLOSE"/lag("CLOSE",5) over(order by "DATE")) vixch from read_csv('macro/VIX.csv',header=true);
create table ee as select act_symbol s,date d,consensus,"recent",count n,high,low,year_ago from read_parquet('parquet/eps_est.parquet');
create table es as select act_symbol s,date d,(high-low)/nullif(consensus,0) sdisp from read_parquet('parquet/sales_est.parquet');
create table eh as select act_symbol s,period_end_date pe,reported,estimate from read_csv('parquet/eps_hist.csv',header=true);
create table sur as select a.s,a.rep,avg(abs(reported-estimate)/greatest(abs(estimate),0.05)) su_abs, avg((reported>estimate)::int) su_beat, stddev((reported-estimate)/greatest(abs(estimate),0.05)) su_sd from ev a join eh on eh.s=a.s and eh.pe<a.rep-100 and eh.pe>a.rep-900 where reported is not null and estimate is not null group by 1,2;
create table eej as select ev.s,ev.rep,arg_max(ee,ee.d) q from ev join ee on ee.s=ev.s and ee.d<=ev.lg and ee.d>ev.lg-60 group by 1,2;
create table esj as select ev.s,ev.rep,arg_max(es.sdisp,es.d) sdisp from ev join es on es.s=ev.s and es.d<=ev.lg and es.d>ev.lg-60 group by 1,2;
create table base as select ev.s,ev.rep,ev.w,ev.en,ev.ex,ev.lg,(ev.w like 'After%')::int amc, p.c px_l, ln(p.c) lpx,rv5,rv21,rv63,rv252,pk21,ret5,ret21,ret63,ldv,vsurge,maxr,nd,hist.* exclude(s,rep),se_rel,se_n,vix,vixch,month(ev.rep) mon,
  eej.q.n an_n,(eej.q.high-eej.q.low)/greatest(abs(eej.q.consensus),0.05) an_disp,(eej.q."recent"-eej.q.consensus)/greatest(abs(eej.q.consensus),0.05) an_rev,(eej.q.consensus-eej.q.year_ago)/greatest(abs(eej.q.year_ago),0.05) an_grow, eej.q.consensus/p.c an_yld, esj.sdisp, su_abs,su_beat,su_sd
 from ev join pf p on p.s=ev.s and p.d=ev.lg join hist on hist.s=ev.s and hist.rep=ev.rep left join season on season.lg=ev.lg left join vix on vix.d=ev.lg
 left join eej on eej.s=ev.s and eej.rep=ev.rep left join esj on esj.s=ev.s and esj.rep=ev.rep left join sur on sur.s=ev.s and sur.rep=ev.rep;
create table st1 as select t.date d,s,x,k,cm+pm m,spr,iv,row_number() over(partition by date,s order by spr/(cm+pm),x) z from o.st t;
create table c1 as select * from (select ev.s,ev.rep,l.x,l.m m_l,l.spr spr_l,l.iv iv_l,row_number() over(partition by ev.s,ev.rep order by l.spr/l.m,l.x) z from ev join st1 l on l.s=ev.s and l.d=ev.lg and l.x>ev.ex and l.x-ev.ex<=45) where z=1;
create table opt as select c1.* exclude(z),e.k,e.m m_d,e.spr spr_d,e.iv iv_d,
   (select iv from st1 t where t.s=c1.s and t.d=ev.lg and t.x>ev.ex order by t.x limit 1) iv_near,(select iv from st1 t where t.s=c1.s and t.d=ev.lg and t.x>ev.ex+25 order by t.x limit 1) iv_far,
   v.hv_current,v.iv_current,v.iv_week_ago,v.iv_month_ago,v.iv_year_high,v.iv_year_low, h1.c c_d
 from c1 join ev using(s,rep) left join st1 e on e.s=c1.s and e.d=ev.en and e.x=c1.x left join (select date,act_symbol,hv_current,iv_current,iv_week_ago,iv_month_ago,iv_year_high,iv_year_low from read_parquet('parquet/volhist.parquet')) v on v.act_symbol=c1.s and v.date=ev.lg left join px h1 on h1.s=c1.s and h1.d=ev.en;
