"""Part 4: put the complete prices in the format of the old source, so the same scripts run on both. Output stays local (theta/work) and is deleted after the tests.
Per stock and day one source: Theta where it was downloaded, the old one otherwise. Theta has no deltas; they are computed from its own prices."""
import os,glob,duckdb,numpy as np,pandas as pd
from scipy.stats import norm
O=os.path.join(os.path.dirname(os.path.abspath(__file__)),'../../../backend/data/options/'); W=O+'theta/work/'; LAST='2025-03-31'; RATE=.05
def black(F,K,t,v,call,df):  # price of an option on a forward price
    s=v*np.sqrt(t); a=np.log(F/K)/s+s/2; c=F*norm.cdf(a)-K*norm.cdf(a-s); return df*np.where(call,c,c-F+K),a
def implied(F,K,t,m,call):
    df=np.exp(-RATE*t); lo,hi=np.full(len(m),.01),np.full(len(m),6.)
    for _ in range(40): v=(lo+hi)/2; up=black(F,K,t,v,call,df)[0]<m; lo=np.where(up,v,lo); hi=np.where(up,hi,v)
    a=black(F,K,t,v,call,df)[1]; none=(v<.0101)|(v>5.99); dl=norm.cdf(a)-np.where(call,0,1)
    itm=np.where(call,K<F,K>F); return np.where(none,0,v),np.where(none,np.where(itm,np.where(call,1.,-1.),0.),dl)  # no time value left: counts as fully in or fully out of the money
if __name__=='__main__':
    os.makedirs(W+'parquet',exist_ok=True); os.makedirs(W+'anytime/tmp',exist_ok=True); os.makedirs(W+'new',exist_ok=True); c=duckdb.connect(); c.execute("set memory_limit='3GB'; set threads=3")
    for m in pd.period_range('2023-06',LAST[:7],freq='M'):
        if os.path.exists(W+f'new/{m}.parquet'): continue
        # the file name gives the stock, because the source writes BRK.B as BRKB
        q=c.execute(f"""with q as (select t.d,case s0 when 'GAP' then 'GPS' else s0 end s,t.x,t.k,t.cl,t.bid::double bid,t.ask::double ask from (select *,parse_filename(filename)[9:-9] s0 from read_parquet('{O}theta/eod/{m}_*.parquet',filename=true)) t where t.bid>0 and t.ask>=t.bid and t.x-t.d between 5 and 75),
          p as (select c.d,c.s,c.x,c.k+(c.bid+c.ask-p.bid-p.ask)/2 f,(round(abs(c.bid+c.ask-p.bid-p.ask),4),c.k) o from q c join q p using(d,s,x,k) join '{W}parquet/ohlcv.parquet' h on h.date=c.d and h.act_symbol=c.s where c.cl and not p.cl and abs(ln(c.k/h.close))<.15)
          select q.*,f from q left join (select d,s,x,arg_min(f,o) f from p group by 1,2,3) using(d,s,x)""").df()
        n=len(q); q=q[q.f>0]; t=(pd.to_datetime(q.x)-pd.to_datetime(q.d)).dt.days.values/365; q['vol'],q['delta']=implied(q.f.values,q.k.values,t,((q.bid+q.ask)/2).values,q.cl.values); u=q.groupby(['d','s','x','k','cl']).size().max()
        c.register('q',q); c.execute(f"""copy (select d::date date,s act_symbol,x::date expiration,k::double strike,case when cl then 'Call' else 'Put' end call_put,round(bid,2) bid,round(ask,2) ask,vol,delta from q order by 1,2,3,4,5) to '{W}new/{m}.parquet' (compression zstd)"""); print(m,n,'quotes, without forward price',n-len(q),', most copies of one option',u,flush=True); assert u==1
    for y in range(2019,2027):
        new=f"union all by name select * from read_parquet('{W}new/{y}-*.parquet')" if glob.glob(W+f'new/{y}-*.parquet') else ''; skip=f"anti join (select distinct date,act_symbol from read_parquet('{W}new/{y}-*.parquet')) z on z.date=c.date and z.act_symbol=c.act_symbol" if new else ''
        c.execute(f"""copy (select c.* replace(case c.act_symbol when 'GAP' then 'GPS' else c.act_symbol end as act_symbol) from (select * replace(case act_symbol when 'GAP' then 'GPS' else act_symbol end as act_symbol) from '{O}parquet/chain_{y}.parquet') c {skip} {new}) to '{W}parquet/chain_{y}.parquet' (compression zstd)"""); print(y,c.execute(f"select count(*) from '{W}parquet/chain_{y}.parquet'").fetchone(),flush=True)
