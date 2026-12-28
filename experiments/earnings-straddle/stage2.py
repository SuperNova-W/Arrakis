"""Numbers models against the options price. Each quarter is predicted from earlier reports only."""
from common import *; from models import make; import time,sys
b=load_base(); p1=pd.read_parquet(D+'stage1.parquet'); p1['rep']=pd.to_datetime(p1.rep)
S1BEST=open(D+'stage1_choice.txt').read().strip()
b=b.merge(p1[['s','rep',S1BEST]].rename(columns={S1BEST:'pm1'}),on=['s','rep'],how='left')
o=load_opt(b); o['pm']=o.pm1*o.rv63; o['pm_im']=o.pm/o.iml
for c in S2: o[c]=pd.to_numeric(o[c]).astype(float).replace([np.inf,-np.inf],np.nan)
o=o[o.usable].copy(); o['yR']=o.R.clip(upper=3)
o.to_parquet(D+'stage2_inputs.parquet')
lab=o[o.R.notna()]; Q=[pd.Period(x) for x in ['2025Q1','2025Q2','2025Q3','2025Q4','2026Q1','2026Q2']]
if 'inputs' in sys.argv: raise SystemExit  # TabPFN needs this file before the models run
print('usable',len(o),'with outcome',len(lab),'tradeable with outcome',int(lab.trade.sum()),'estimated exits',round(1-lab[lab.trade].exact.mean(),3))
P=lab[lab.q.isin(Q)].copy(); M=make(False); names=[]; one=pd.DataFrame(index=P.index,columns=range(12),dtype=float)
W8=lambda tr,q,hl:(1/(1+(tr.sprl/.10)**2)*(np.exp(-np.log(2)*(q.start_time-tr.rep).dt.days/hl) if hl else 1)).values
def run(name,mk,cols,hl=None,only=None):
    P[name]=np.nan; P[name+'#']=np.nan; t=time.time()  # '#' marks the level-corrected forecast
    for q in Q:
        tr=lab[lab.ex<q.start_time]; te=P[P.q==q]
        fp=lambda a,b:mk().fit(a[cols].values,a.yR.values,W8(a,q,hl)).predict(b[cols].values)
        f=mk().fit(tr[cols].values,tr.yR.values,W8(tr,q,hl)); z=f.predict(te[cols].values); P.loc[te.index,name]=z; P.loc[te.index,name+'#']=z+level(tr,'yR',fp)[0]
        if name=='neural_net': one.loc[te.index]=f.each(te[cols].values)
    names.append(name); print(name,round(time.time()-t),'s',flush=True)
SK=set(open(D+'skip.txt').read().split()) if os.path.exists(D+'skip.txt') else set()
for k,mk in M.items():
    if k not in SK: run(k,mk,S2)
for hl in(180,365): run(f'ridge_hl{hl}',M['ridge'],S2,hl)
run('ridge_price_only',M['ridge'],S2X)
P[[f'net_{i}' for i in range(12)]]=one
if os.path.exists(D+'tabpfn.parquet'):
    P=P.merge(pd.read_parquet(D+'tabpfn.parquet'),on=['s','rep'],how='left'); names.append('tabpfn')
B=['ridge','xgboost','lightgbm','catboost','random_forest','extra_trees','svm']; P['blend']=P[B].mean(axis=1); P['blend#']=P[[n+'#' for n in B]].mean(axis=1); names.append('blend')
P['stage1_vs_options']=P.pm_im; P['past_moves_vs_options']=P.hmean_im
P['constant']=np.nan
for q in Q: P.loc[P.q==q,'constant']=lab[lab.ex<q.start_time].yR.mean()
P.to_parquet(D+'stage2.parquet'); T=P[P.trade]; rows=[]
for nm,U in [('tradeable',T),('tradeable, checked exits',T[T.checked]),('top25',T[T.s.isin(TOP25)]),('top25, checked exits',T[T.checked&T.s.isin(TOP25)])]:
    for m in names+['stage1_vs_options','past_moves_vs_options']:
        V=U[U[m].notna()]; f=lambda d:qic(d,m); g=lambda d:no_dte(d,m); slim=V[list(dict.fromkeys(['en','q','R','dte',m]))]; ci,pv=boot(slim,f,1000); c0,_=boot(slim,g,1000)
        row=dict(group=nm,model=m,n=len(V),rank_corr=f(V),lo=ci[0],hi=ci[1],p=pv,without_dte=g(V),wd_lo=c0[0],wd_hi=c0[1],auc_gross=auc(V.R>1,V[m]))
        top=V[V[m]>=V.groupby('q')[m].transform(lambda x:x.quantile(.8))]; row['net_top20']=top.net.mean(); low=V[V[m]<=V.groupby('q')[m].transform(lambda x:x.quantile(.2))]; row['sell_low20']=low.short_net.mean()
        if m in names:
            row['r2']=1-((V[m]-V.yR)**2).sum()/((V.constant-V.yR)**2).sum(); raw=buys(V,m); row['raw_buys']=len(raw); row['raw_net']=raw.net.mean()
            b=buys(V,m+'#'); row['buys']=len(b); row['win']=(b.net>0).mean(); row['net_buys']=b.net.mean()
            if len(b)>=5: c2,_=boot(b[['en','net']],lambda d:d.net.mean(),1000); row['b_lo'],row['b_hi']=c2
        rows.append(row)
    c=boot(U,lambda d:d.net.mean(),1000)[0]; print(nm,'buy everything',len(U),'net',round(U.net.mean(),4),c.round(4),'gross',round(U.R.mean()-1,4),'win',round((U.net>0).mean(),3),'short',round(U.short_net.mean(),4),'short, loss capped for free',round(U.short_net.clip(lower=-1).mean(),4),'worst short',round(U.short_net.min(),2))
R=pd.DataFrame(rows); R.to_csv('results_stage2.csv',index=False,float_format='%.4f'); print(R.round(3).to_string())
k=[]
for i in range(12): c=f'net_{i}'; b=buys(T,c); k.append((i,qic(T,c),no_dte(T,c),len(b),b.net.mean()))
k=pd.DataFrame(k,columns=['seed','rank_corr','without_dte','raw_buys','raw_net']); k.to_csv('results_neural_net_seeds.csv',index=False,float_format='%.4f'); print('single networks'); print(k.round(3).to_string()); print('mean of single scores',round(k.rank_corr.mean(),4),'; score of the average forecast',round(qic(T,'neural_net'),4))
