"""Part 4 report. First run simulate.py on both sources; this puts them side by side. Reads both data folders; writes totals only."""
import sys,numpy as np,pandas as pd,duckdb; import ranges as R
from ranges import H,DEV,NAMES,load,loss,compare,saved,fair,day_mean; from trade import Book; from simulate import follow,line,one_open
OLD,NEW=sys.argv[1:3]; W=['market','shrunk']; out=[]
b,_=load(); B=b[b.q.isin(DEV)].reset_index(drop=True); cal=np.sort(b[b.s=='AAPL'].d.unique()); have=duckdb.sql(f"select distinct d,s from '{NEW}quotes.parquet'").df(); have['d']=pd.to_datetime(have.d); m=(pd.MultiIndex.from_frame(B[['d','s']]).isin(pd.MultiIndex.from_frame(have))&fair(B)); Q={n:saved(n,B,DEV) for n in W}
G=B[m].reset_index(drop=True); c=compare(G,{n:loss(G.z.clip(-6,6).values,q[m]) for n,q in Q.items()}); print('range forecast on the new prices, fair list:',len(G),'rows',G.s.nunique(),'stocks',G.d.nunique(),'days\n',c.to_string())
def able(T,folder):  # share of the sessions between purchase and expiry on which the option had a bid, an ask and a forecast
    if not len(T): return np.nan
    c=duckdb.connect(); c.execute("set memory_limit='2GB'; set threads=2"); c.register('t',T[['s','x','k','kind','f_d']].assign(id=np.arange(len(T)))); n=c.execute(f"select id,count(distinct q.d) n from t join '{folder}quotes.parquet' q on q.s=t.s and q.x=t.x and abs(q.k-t.k)<.001 and q.d>t.f_d and (t.kind=2 or q.cl=(t.kind=1)) group by 1").df().set_index('id').n.reindex(range(len(T))).fillna(0).values
    s=np.array([((cal>np.datetime64(a))&(cal<np.datetime64(x))).sum() for a,x in zip(T.f_d,T.x)]); return n.sum()/max(s.sum(),1)*100
def row(name,src,T,folder): t=T.assign(dte=(T.x-T.f_d).dt.days); out.append(dict(forecast=name,prices=src,**line(T),can_sell_days=able(T,folder))); [out.append(dict(forecast=name,prices=f'{src}, {k}',**line(g))) for k,g in (('5 to 14 days to expiry',t[t.dte<=14]),('longer',t[t.dte>14]))]
for n in W:
    o=pd.read_parquet(OLD+f't_{n}_fair_list_dev.parquet'); o=o[(o.d>='2023-07-01')&fair(o)]; t=pd.read_parquet(NEW+f't_{n}_fair_list_theta.parquet'); row(n,'old, same stocks and months',o,OLD); row(n,'new',t,NEW)
    i=pd.Series(np.arange(len(B)),pd.MultiIndex.from_frame(B[['d','s','x']])).reindex(pd.MultiIndex.from_frame(o[['d','s','x']])).values; p=o[['d','s','x','k','kind','dl','g']].assign(i=i); print(n,'old trades',len(o),'without a row in the new data',int(np.isnan(i).sum())); p=p[~np.isnan(i)].astype({'i':int}); p['key']=p.index; f=follow(p,B,Book(B,Q[n])); g=o.loc[f.key]; row(n,'old trades that also pass, old prices',g,OLD); row(n,'old trades that also pass, new prices',f,NEW)
    print('   same trades: buying cost new against old, typical',round(np.median(f.f_cost.values/g.f_cost.values-1)*100,2),'%')
o=pd.DataFrame(out).set_index(['forecast','prices']).astype(float).round(1); o.to_csv(f'{H}/results_theta_side_by_side.csv'); print(o.to_string())
