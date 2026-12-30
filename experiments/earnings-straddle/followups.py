"""Exploratory follow-ups, chosen after the main grid was seen."""
from common import *; import json,duckdb; from sklearn.linear_model import Ridge
import re
src=open('stage3.py').read(); ns={}; exec(src[:src.index("A=P.merge(N")],ns); N,S=ns['N'],ns['S']
c1=open(D+'stage1_choice.txt').read().strip(); M=N.merge(pd.read_parquet(D+'stage1.parquet').assign(rep=lambda d:pd.to_datetime(d.rep)),on=['s','rep']); M=M[M.y1.notna()].copy(); b=load_base()[['s','rep','ex']]; M=M.merge(b,on=['s','rep'])
print('1. Move size: does news lower the error of the numbers model? April-June 2026'); T=M[M.rep>='2026-04-01'].copy(); rows=[]
for k,F in {**S}.items():
    T[k]=np.nan
    for a in map(pd.Timestamp,['2026-04-01','2026-05-01','2026-06-01']):
        tr=M[M.ex<a]; te=T[(T.rep>=a)&(T.rep<a+pd.offsets.MonthBegin(1))]; mu,sd=tr[F].mean(),tr[F].std()+1e-9
        T.loc[te.index,k]=te[c1]+Ridge(alpha=100).fit(((tr[F]-mu)/sd).values,(tr.y1-tr[c1]).values).predict(((te[F]-mu)/sd).values)
T['level_fix']=np.nan
for a in map(pd.Timestamp,['2026-04-01','2026-05-01','2026-06-01']):
    tr=M[M.ex<a]; i=T[(T.rep>=a)&(T.rep<a+pd.offsets.MonthBegin(1))].index; T.loc[i,'level_fix']=T.loc[i,c1]+(tr.y1-tr[c1]).mean()
for k in list(S)+['level_fix']:
    f=lambda d:1-((d[k]-d.y1)**2).sum()/((d.level_fix-d.y1)**2).sum(); ci,p=boot(T,f,500); rows.append((k,len(T),ic(T[k],T.y1),f(T),ci[0],ci[1],p))
R=pd.DataFrame(rows,columns=['news','n','rank_corr','error_cut_vs_numbers','lo','hi','p']); print('numbers alone rank corr',round(ic(T[c1],T.y1),3)); print(R.round(4).to_string()); R.to_csv(D+'news-results/results_news_move.csv',index=False,float_format='%.4f')
P=pd.read_parquet(D+'stage2.parquet'); V=P[P.trade]; print('\n2. Best fifth by each model, with free trading'); rows=[]
for m in ['svm','neural_net','extra_trees','blend','xgboost','tabpfn','nearest_neighbors']:
    t=V[V[m]>=V.groupby('q')[m].transform(lambda x:x.quantile(.8))]; ci,_=boot(t,lambda d:d.R.mean()-1,500); rows.append((m,len(t),t.R.mean()-1,ci[0],ci[1],t.net.mean(),t.sprd.mean()))
R=pd.DataFrame(rows,columns=['model','n','gross','lo','hi','net','avg_spread']); print(R.round(3).to_string()); R.to_csv('results_free_trading.csv',index=False,float_format='%.4f')
print('\n3. Buy n sessions before the entry day, sell before the report'); c=duckdb.connect(D+'s.duckdb',read_only=True); c.execute(f"attach '{D}o.duckdb' as o (read_only)"); rows=[]
c.execute("create temp table dd as select d,row_number() over(order by d) i from cal"); c.execute("create temp table chd as select date d,act_symbol s,expiration x,strike k,call_put cp,bid,ask from o.ch where date>='2024-09-01' and date<'2026-07-01'")
for n in range(1,6):
    q=c.execute(f"""with e as (select ev.s,ev.rep,ev.en,ev.ex,a.d e0 from ev join dd z on z.d=ev.en join dd a on a.i=z.i-{n} where ev.rep between '2024-10-01' and '2026-06-30'),
     b as (select e.*,t.x,t.k,t.m,t.spr,row_number() over(partition by e.s,e.rep order by t.spr/t.m,t.x) z from e join st1 t on t.s=e.s and t.d=e.e0 and t.x>e.ex and t.x-e.ex<=45)
     select b.s,b.rep,b.en,b.m,b.spr,p.bid+l.bid xb,(p.bid+l.bid+p.ask+l.ask)/2 xm from b left join chd l on l.d=b.en and l.s=b.s and l.x=b.x and l.k=b.k and l.cp='Call' left join chd p on p.d=b.en and p.s=b.s and p.x=b.x and p.k=b.k and p.cp='Put' where z=1 and b.spr/b.m<=.10""").df()
    miss=q.xm.isna().mean(); g=q[q.xm.notna()].copy(); g['gross']=g.xm/g.m-1; g['net']=(g.xb-ROUND_TRIP)/(g.m+g.spr/2)-1; ci,_=boot(g,lambda d:d.gross.mean(),500); t=g[g.s.isin(TOP25)]
    rows.append((n,len(g),miss,g.gross.mean(),ci[0],ci[1],g.net.mean(),(g.net>0).mean(),len(t),t.gross.mean(),t.net.mean()))
R=pd.DataFrame(rows,columns=['sessions_before','n','missing','gross','lo','hi','net','win','n25','gross25','net25']); print(R.round(3).to_string()); R.to_csv('results_early_entry.csv',index=False,float_format='%.4f')
