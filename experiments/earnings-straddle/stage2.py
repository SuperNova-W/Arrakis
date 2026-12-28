"""Numbers models against the options price. Each quarter is predicted from earlier reports only."""
from common import *; from models import make; import time
b=load_base(); p1=pd.read_parquet(D+'stage1.parquet'); p1['rep']=pd.to_datetime(p1.rep)
S1BEST=open(D+'stage1_choice.txt').read().strip()
b=b.merge(p1[['s','rep',S1BEST]].rename(columns={S1BEST:'pm1'}),on=['s','rep'],how='left')
o=load_opt(b); o['pm']=o.pm1*o.rv63; o['pm_im']=o.pm/o.iml
for c in S2: o[c]=pd.to_numeric(o[c]).astype(float).replace([np.inf,-np.inf],np.nan)
o=o[o.usable].copy(); o['yR']=o.R.clip(upper=3)
o.to_parquet(D+'stage2_inputs.parquet')
lab=o[o.R.notna()]; Q=[pd.Period(x) for x in ['2025Q1','2025Q2','2025Q3','2025Q4','2026Q1','2026Q2']]
print('usable',len(o),'with outcome',len(lab),'tradeable with outcome',int(lab.trade.sum()),'estimated exits',round(1-lab[lab.trade].exact.mean(),3))
P=lab[lab.q.isin(Q)].copy(); M=make(False); names=[]
def run(name,mk,cols,hl=None,only=None):
    P[name]=np.nan; t=time.time()
    for q in Q:
        tr=lab[lab.ex<q.start_time]; te=P[P.q==q]
        w=1/(1+(tr.sprl/.10)**2)
        if hl: w=w*np.exp(-np.log(2)*(q.start_time-tr.rep).dt.days/hl)
        try: P.loc[te.index,name]=mk().fit(tr[cols].values,tr.yR.values,w.values).predict(te[cols].values)
        except Exception as x: print(name,'failed',repr(x)[:200]); break
    names.append(name); print(name,round(time.time()-t),'s',flush=True)
SK=set(open(D+'skip.txt').read().split()) if os.path.exists(D+'skip.txt') else set()
for k,mk in M.items():
    if k not in SK: run(k,mk,S2)
for hl in(180,365): run(f'ridge_hl{hl}',M['ridge'],S2,hl)
run('ridge_price_only',M['ridge'],S2X)
if os.path.exists(D+'tabpfn.parquet'):
    P=P.merge(pd.read_parquet(D+'tabpfn.parquet'),on=['s','rep'],how='left'); names.append('tabpfn')
P['blend']=P[[n for n in ['ridge','xgboost','lightgbm','catboost','random_forest','extra_trees','svm'] if n in P]].mean(axis=1); names.append('blend')
P['stage1_vs_options']=P.pm_im; P['past_moves_vs_options']=P.hmean_im
P['constant']=np.nan
for q in Q: P.loc[P.q==q,'constant']=lab[lab.ex<q.start_time].yR.mean()
P.to_parquet(D+'stage2.parquet'); T=P[P.trade]; rows=[]
def resid(d,m):  # rank correlation after removing days to expiry, which predicts time decay, not the report
    r=lambda x:x.rank(); z=r(d.dte); g=lambda x:x-np.polyval(np.polyfit(z,x,2),z)
    return np.corrcoef(g(r(d[m])),g(r(d.R)))[0,1]

for nm,U in [('tradeable',T),('top25',T[T.s.isin(TOP25)])]:
    for m in names+['stage1_vs_options','past_moves_vs_options']:
        V=U[U[m].notna()]; f=lambda d:qic(d,m); r=f(V); ci,pv=boot(V,f,400)
        pred=V[m] if m in names else None; row=dict(group=nm,model=m,n=len(V),rank_corr=r,lo=ci[0],hi=ci[1],p=pv,auc_gross=auc(V.R>1,V[m]))
        top=V[V[m]>=V.groupby('q')[m].transform(lambda x:x.quantile(.8))]; row['net_top20']=top.net.mean(); low=V[V[m]<=V.groupby('q')[m].transform(lambda x:x.quantile(.2))]; row['sell_low20']=low.short_net.mean(); row['rank_corr_same_expiry']=resid(V,m); 
        if pred is not None:
            row['r2']=1-((V[m]-V.yR)**2).sum()/((V.constant-V.yR)**2).sum()
            buy=V[V[m]*V.m_d-V.spr_d/2>(V.m_d+V.spr_d/2)*1.02]; row['buys']=len(buy); row['net_buys']=buy.net.mean()
            if len(buy)>=20: c2,_=boot(buy,lambda d:d.net.mean(),400); row['b_lo'],row['b_hi']=c2
        rows.append(row)
    print(nm,'buy everything',len(U),'net',round(U.net.mean(),4),'gross',round(U.R.mean()-1,4),'win',round((U.net>0).mean(),3),'short',round(U.short_net.mean(),4),'short, loss capped for free',round(U.short_net.clip(lower=-1).mean(),4),'worst short',round(U.short_net.min(),2))
R=pd.DataFrame(rows); R.to_csv('results_stage2.csv',index=False,float_format='%.4f'); print(R.round(3).to_string())
