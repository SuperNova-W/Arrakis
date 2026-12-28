-- development outcomes only
create table raw as select date d,act_symbol s,expiration x,strike k,call_put cp,bid,ask,vol from read_parquet('parquet/chain_*.parquet') where date<'2026-07-01' and act_symbol in (select s from opt);
create table ox as select q.s,q.rep,c.bid cb,c.ask ca,p.bid pb,p.ask pa from opt q join ev using(s,rep) left join raw c on c.d=ev.ex and c.s=q.s and c.x=q.x and c.k=q.k and c.cp='Call' left join raw p on p.d=ev.ex and p.s=q.s and p.x=q.x and p.k=q.k and p.cp='Put' where q.rep<'2026-07-01' and ev.ex<'2026-07-01';
create table near as select q.s,q.rep,arg_min(r.vol,(abs(r.k-q.k)+1000*abs(r.x-q.x),r.cp,r.k,r.x)) nv from opt q join ev using(s,rep) join raw r on r.d=ev.ex and r.s=q.s where q.rep<'2026-07-01' and r.vol>0 group by 1,2;
copy (select b.*, p.r mv_signed from base b left join (from px where d<'2026-07-01') p on p.s=b.s and p.d=b.ex) to 'analysis/base.parquet';
copy (select opt.*,ox.* exclude(s,rep),nv, pe.c*1.0 c_x, coalesce(f,1) spf from opt join ev using(s,rep) left join ox using(s,rep) left join near using(s,rep) left join px pe on pe.s=opt.s and pe.d=ev.ex and ev.ex<'2026-07-01' left join spl on spl.s=opt.s and spl.d=ev.ex) to 'analysis/opt.parquet';
select year(rep) y,count(*),count(distinct s) from base group by 1 order by 1;
select year(rep)*10+quarter(rep) q,count(*) n,count(*) filter(spr_l/m_l<=.1 and spr_d/m_d<=.1) trade,count(*) filter(greatest(spr_l/m_l,spr_d/m_d)<=.25) train,count(cb) exact from opt left join ox using(s,rep) group by 1 order by 1;
