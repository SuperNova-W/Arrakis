-- Second feature round. Run in backend/data/options: duckdb analysis/f2.duckdb < features2.sql. Everything stops at the close of `lg`.
-- `+k*1e-9` breaks ties between equally near deltas (four decimals) towards the lower strike.
set preserve_insertion_order=false;
create table b as select s,rep::date rep,en::date en,ex::date ex,lg::date lg,w,rv63 from 'analysis/base.parquet';
create table spl as select act_symbol s, ex_date d, exp(sum(ln(to_factor/for_factor))) f from read_csv('parquet/split.csv',header=true) where to_factor>0 and for_factor>0 group by 1,2;
create table cal as select date d,row_number() over(order by date) i from 'parquet/ohlcv.parquet' where act_symbol='SPY';
create table a as select o.date d,o.act_symbol s,close c,volume::double v,high h,low l,open op,lag(close) over (partition by act_symbol order by date) pc from 'parquet/ohlcv.parquet' o semi join (select s from b union select 'SPY') q on q.s=o.act_symbol semi join cal on cal.d=o.date;
create table px as select a.d,a.s,c,v,ln(c*coalesce(f,1)/pc) r,ln(op*coalesce(f,1)/pc) ov,ln(c/op) intr,ln(h/l) hl,
  ln(h/op)*ln(h/c)+ln(l/op)*ln(l/c) rs from a left join spl on spl.s=a.s and spl.d=a.d where c>0 and pc>0 and l>0 and op>0;
create table mk as select d,r mr from px where s='SPY';
create table p1 as select px.*,mr,exp(sum(r) over (partition by s order by d)) p from px join mk using(d);
create table p2 as select *,
  avg(p) over w5 m5,avg(p) over w10 m10,avg(p) over w12 m12,avg(p) over w20 m20,avg(p) over w26 m26,avg(p) over w50 m50,avg(p) over w200 m200,stddev(p) over w20 sd20,
  max(p) over w252 hi,min(p) over w252 lo,max(p) over w14 hi14,min(p) over w14 lo14,
  avg(greatest(r,0)) over w14 up14,avg(greatest(-r,0)) over w14 dn14,
  sqrt(avg(r*r) over w10) v10,sqrt(avg(r*r) over w20) v20,sqrt(avg(r*r) over w63) v63,sqrt(avg(r*r) over w126) v126,sqrt(avg(r*r) over w252) v252,
  avg(abs(r)) over w63 mad63,median(abs(r)) over w63 med63,skewness(r) over w63 sk63,kurtosis(r) over w252 ku252,kurtosis(r) over w63 ku63,skewness(r) over w252 sk252,
  sqrt(avg(ov*ov) over w63) ov63,sqrt(avg(intr*intr) over w63) in63,sqrt(greatest(avg(rs) over w20,0)) rs20,avg(hl) over w14 atr14,avg(hl) over w63 atr63,
  sqrt(avg(least(r,0)^2) over w63) dv63,max(r) over w20 mx20,min(r) over w20 mn20,
  corr(r,mr) over w126 co126,regr_slope(r,mr) over w126 beta126,sqrt(avg(mr*mr) over w20) mv20,
  sum(r) over w10 r10,sum(r) over w126 r126,sum(r) over w252 r252,sum(r-mr) over w20 ab20,r r1,
  ln(nullif(avg(abs(r)/nullif(c*v,0)) over w63,0)) amihud,avg(v) over w20 va20,avg(v) over w252 va252,stddev(v) over w63/nullif(avg(v) over w63,0) vcv,
  sum((r>0)::int*v) over w20/nullif(sum(v) over w20,0) upvol,corr(v,abs(r)) over w63 vrc
 from p1 window w5 as (partition by s order by d rows 4 preceding),w10 as (partition by s order by d rows 9 preceding),w12 as (partition by s order by d rows 11 preceding),w14 as (partition by s order by d rows 13 preceding),w20 as (partition by s order by d rows 19 preceding),w26 as (partition by s order by d rows 25 preceding),
  w50 as (partition by s order by d rows 49 preceding),w63 as (partition by s order by d rows 62 preceding),w126 as (partition by s order by d rows 125 preceding),w200 as (partition by s order by d rows 199 preceding),w252 as (partition by s order by d rows 251 preceding);
create table p3 as select p2.*,(count(*) filter(abs(r)>3*med63/0.6745) over (partition by s order by d rows 251 preceding)) jumps,
  stddev(v20) over (partition by s order by d rows 62 preceding)/nullif(v63,0) vov_r, avg(m12-m26) over (partition by s order by d rows 8 preceding) sig from p2;
create table tech as select b.s,b.rep,p/m5-1 ma5,p/m10-1 ma10,p/m20-1 ma20,p/m50-1 ma50,p/m200-1 ma200,m5/m20-1 x5_20,m20/m50-1 x20_50,m50/m200-1 x50_200,
  (m12-m26)/p/v63 macd,(m12-m26-sig)/p/v63 macd_h,up14/nullif(up14+dn14,0) rsi,(p-m20)/nullif(2*sd20,0) boll,4*sd20/m20/v63 bollw,(p-lo14)/nullif(hi14-lo14,0) stoch,
  p/hi-1 hi52,p/lo-1 lo52,(p-lo)/nullif(hi-lo,0) rng52,v10/v63 v10_63,v20/v126 v20_126,v63/v252 v63_252,v126,sk63,ku63,sk252,ku252,mad63/v63 tail,jumps,ov63/v63 ovn,in63/v63 intra,rs20/v20 rs_cc,atr14/v63 atr_n,atr14/atr63 atr_r,
  dv63/v63 down,mx20/v63 mx20,mn20/v63 mn20,co126,beta126,v63*sqrt(greatest(1-co126*co126,0)) idio,v20/nullif(mv20,0) rel_mkt,mv20,vov_r,
  r1/v63 r1n,r10/v63 r10n,r126,r252,ab20/v63 ab20n,abs(r252) r252a,amihud,ln(va20/nullif(va252,0)) vol_tr,vcv,upvol,vrc,dayofweek(b.en) dow
 from b join p3 on p3.s=b.s and p3.d=b.lg;
-- option surface, one row per stock, day and expiry
create table raw as select date d,act_symbol s,expiration x,strike k,call_put cp,bid,ask,vol iv,delta dl from read_parquet('parquet/chain_*.parquet') semi join (select distinct s from b) q on q.s=act_symbol;
create table atm as select * exclude(z) from (select c.d,c.s,c.x,c.k,(c.bid+c.ask+p.bid+p.ask)/2 m,c.ask+p.ask-c.bid-p.bid spr,(c.iv+p.iv)/2 iv,p.iv-c.iv pc_iv,row_number() over(partition by c.d,c.s,c.x order by abs(c.dl-.5),c.k) z
  from raw c join raw p on p.d=c.d and p.s=c.s and p.x=c.x and p.k=c.k and p.cp='Put' where c.cp='Call' and c.dl between .35 and .65 and c.bid>0 and c.ask>=c.bid and p.bid>0 and p.ask>=p.bid) where z=1;
-- one year at a time, to stay within a few GB of memory
create macro wings(y) as table select d,s,x,arg_min(iv,abs(dl-.25)+k*1e-9) filter(cp='Call' and dl between .15 and .35) c25,arg_min(iv,abs(dl+.25)+k*1e-9) filter(cp='Put' and dl between -.35 and -.15) p25,
  arg_min(iv,abs(dl-.08)+k*1e-9) filter(cp='Call' and dl between .03 and .14) c08,arg_min(iv,abs(dl+.08)+k*1e-9) filter(cp='Put' and dl between -.14 and -.03) p08,count(distinct k) nk from raw where iv>0 and year(d)=y group by all;
create table wing as from wings(2019);
insert into wing from wings(2020); insert into wing from wings(2021); insert into wing from wings(2022);
insert into wing from wings(2023); insert into wing from wings(2024); insert into wing from wings(2025); insert into wing from wings(2026);
create table iv30 as select d,s,arg_min(iv,abs(x-d-30)*1000+(x-d)) iv30 from atm where iv>0 and x-d between 14 and 60 group by all;
create table mktiv as select d,median(iv30) miv from iv30 group by 1;
create table snapd as select b.s,b.rep,max(a.d) sn from b join (select distinct s,d from atm) a on a.s=b.s and a.d<=b.lg and a.d>=b.lg-5 group by all;
create table pick as select * exclude(z) from (select b.*,sn,a.x,a.m m_l,a.spr spr_l,a.iv iv_l,a.pc_iv,row_number() over(partition by b.s,b.rep order by a.spr/a.m,a.x) z from b join snapd using(s,rep) join atm a on a.s=b.s and a.d=sn and a.x>b.ex and a.x-b.ex<=45) where z=1;
create table terms as select p.s,p.rep,arg_min(a.iv,a.x) i1,min(a.x-p.sn)::double t1,arg_min(a.iv,(abs(a.x-p.sn-60),a.x)) filter(a.x-p.sn>35) i2,arg_min((a.x-p.sn)::double,(abs(a.x-p.sn-60),a.x)) filter(a.x-p.sn>35) t2,count(*) nexp,avg(a.spr/a.m) spr_all from pick p join atm a on a.s=p.s and a.d=p.sn and a.x>p.ex and a.iv>0 group by all;
create table ivh as select p.s,p.rep,arg_max(h.iv30,h.d) iv_now,arg_max(h.iv30,h.d) filter(h.d<=p.lg-3) iv3,arg_max(h.iv30,h.d) filter(h.d<=p.lg-7) iv7,arg_max(h.iv30,h.d) filter(h.d<=p.lg-14) iv14,arg_max(h.iv30,h.d) filter(h.d<=p.lg-30) iv30,
   avg(h.iv30) iva,stddev(h.iv30) ivs,min(h.iv30) ivmin,max(h.iv30) ivmax,count(*) ivn,stddev(ln(h.iv30)) filter(h.d>=p.lg-30) vov30 from pick p join iv30 h on h.s=p.s and h.d<=p.lg and h.d>p.lg-365 where h.iv30>0 group by all;
create table entry as select p.s,p.rep,e.k,e.m m_d,e.spr spr_d from pick p join atm e on e.s=p.s and e.d=p.en and e.x=p.x;
create table exits as select e.s,e.rep,(c.bid+c.ask+q.bid+q.ask)/2 xm,c.bid+q.bid xb from entry e join pick p using(s,rep) join raw c on c.d=p.ex and c.s=p.s and c.x=p.x and c.k=e.k and c.cp='Call' join raw q on q.d=p.ex and q.s=p.s and q.x=p.x and q.k=e.k and q.cp='Put' where p.ex<'2026-07-01';
create table after as select e.s,e.rep,arg_min(a.iv,(a.d,a.cp,a.k)) av,min(a.d) ad from entry e join pick p using(s,rep) join raw a on a.s=p.s and a.x=p.x and a.d>=p.ex and a.d<=p.ex+4 and a.iv>0 and a.dl between -.75 and .75 and abs(a.dl)>.25 where p.ex<'2026-07-01' and a.d<'2026-07-01' group by all;
-- past reports: real move against the move options implied, known by `lg`
create table done as select p.s,p.rep,p.ex,abs(exp(x.r)-1) mv,exp(x.r)-1 smv,abs(exp(x.ov)-1) gap,p.m_l/c.c im,p.sn from pick p join px x on x.s=p.s and x.d=p.ex join px c on c.s=p.s and c.d=p.sn;
create table mvall as select b.s,b.rep,b.ex,b.rv63,exp(x.r)-1 smv,exp(x.ov)-1 gap from b join px x on x.s=b.s and x.d=b.ex;
create table past as select b.s,b.rep,avg(q.mv/q.im) om_mean,arg_max(q.mv/q.im,q.rep) om_last,count(*) om_n,avg((q.mv>q.im)::int) om_win from b join done q on q.s=b.s and q.ex<=b.lg and q.rep>=b.rep-1100 group by all;
create table past2 as select b.s,b.rep,avg(q.smv) h_sign,avg((q.smv>0)::int) h_up,avg(abs(q.gap))/nullif(avg(abs(q.smv)),0) h_gap,kurtosis(q.smv) h_kurt,avg(abs(q.smv)/q.rv63) filter(q.rep>=b.rep-200) h_recent,avg(abs(q.smv)/q.rv63) filter(q.rep<b.rep-200) h_older,
   arg_min(abs(q.smv)/q.rv63,(abs(b.rep-q.rep-364),q.rep)) filter(b.rep-q.rep between 330 and 400) h_yago,stddev(abs(q.smv)/q.rv63) h_vol from b join mvall q on q.s=b.s and q.ex<=b.lg and q.rep>=b.rep-1100 where q.rv63>0.003 group by all;
create table peers as select l.lg,avg(least(q.mv/q.im,4)) se_om,median(q.mv/q.im) se_om_med,count(*) se_om_n from (select distinct lg from b) l join done q on q.ex<=l.lg and q.ex>l.lg-30 group by 1;
create table crowd as select en,count(*) busy from b group by 1;
create table est as select b.s,b.rep,arg_max(e.consensus,e.date) c0,arg_max(e.consensus,e.date) filter(e.date<=b.lg-30) c30,arg_max(e.high-e.low,e.date) d0,arg_max(e.high-e.low,e.date) filter(e.date<=b.lg-30) d30,arg_max(e.count,e.date) n0,arg_max(e.count,e.date) filter(e.date<=b.lg-60) n60
  from b join 'parquet/eps_est.parquet' e on e.act_symbol=b.s and e.date<=b.lg and e.date>b.lg-75 group by all;
create table sest as select b.s,b.rep,arg_max(e.consensus,e.date)::double s0,(arg_max(e.consensus,e.date) filter(e.date<=b.lg-30))::double s30,arg_max(e.year_ago,e.date)::double sy from b join 'parquet/sales_est.parquet' e on e.act_symbol=b.s and e.date<=b.lg and e.date>b.lg-75 group by all;
create table vix as select "DATE"::date d,"CLOSE" v,avg("CLOSE") over w20 v20,min("CLOSE") over w252 vmin,max("CLOSE") over w252 vmax,lag("CLOSE",1) over(order by "DATE") v1,lag("CLOSE",21) over(order by "DATE") v21 from read_csv('macro/VIX.csv',header=true) window w20 as (order by "DATE" rows 19 preceding),w252 as (order by "DATE" rows 251 preceding);
create table spy as select d,p/m50-1 spy50,p/m200-1 spy200,r10 spy10 from p3 where s='SPY';
copy (select t.*,past.* exclude(s,rep),past2.* exclude(s,rep),h_recent/nullif(h_older,0) h_trend,se_om,se_om_med,ln(busy) busy,
   (c0-c30)/greatest(abs(c30),.05) eps_rev30,d0/greatest(abs(c0),.05)-d30/greatest(abs(c30),.05) eps_disp_ch,n0-n60 an_ch,s0/nullif(s30,0)-1 sal_rev30,s0/nullif(sy,0)-1 sal_grow,v.v/v20 vix_ma,(v.v-vmin)/nullif(vmax-vmin,0) vix_rank,ln(v.v/v1) vix1,ln(v.v/v21) vix21,spy50,spy200,spy10
  from tech t join b using(s,rep) left join past using(s,rep) left join past2 using(s,rep) left join peers p on p.lg=b.lg left join crowd c on c.en=b.en left join est using(s,rep) left join sest using(s,rep) left join vix v on v.d=b.lg left join spy on spy.d=b.lg) to 'analysis/f2_stock.parquet';
copy (select p.s,p.rep,p.en,p.ex,p.lg,p.sn,p.x,m_l,spr_l,iv_l,pc_iv,px.c px_sn,e.* exclude(s,rep),xm,xb,av,ad,pe.c c_x,p25-c25 skew,(p25+c25)/2-iv_l fly,p08-c08 skew_w,(p08+c08)/2-iv_l fly_w,nk,i1,t1,i2,t2,nexp,spr_all,ivh.* exclude(s,rep),miv,
   exists(select 1 from spl where spl.s=p.s and spl.d>p.sn and spl.d<=p.ex+4) split
  from pick p left join entry e using(s,rep) left join exits using(s,rep) left join after using(s,rep) left join terms using(s,rep) left join ivh using(s,rep)
   join px on px.s=p.s and px.d=p.sn left join px pe on pe.s=p.s and pe.d=p.ex and p.ex<'2026-07-01' left join wing w on w.d=p.sn and w.s=p.s and w.x=p.x left join mktiv on mktiv.d=p.sn) to 'analysis/f2_opt.parquet';
select year(rep) yy,count(*) n,count(m_d) entry,count(xm) exact,count(av) after_iv,count(*) filter(greatest(spr_l/m_l,spr_d/m_d)<=.25 and coalesce(xm,av) is not null) usable,count(*) filter(greatest(spr_l/m_l,spr_d/m_d)<=.10 and coalesce(xm,av) is not null) tight from 'analysis/f2_opt.parquet' group by 1 order by 1;
