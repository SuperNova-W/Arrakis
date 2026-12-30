"""Part 3 on old news (FNSPID): does sentiment improve how far (A) or which way (B)? Rules in PROTOCOL.md."""
import numpy as np,pandas as pd,xgboost as xgb
from ranges import D,TAU,NT,load,loss,shaped,wq,day_mean
def news(r,lag,days):
    """Per stock and calendar day, only stories dated at least `lag` days earlier. r: s, nd, score."""
    r=r[r.score.notna()]; g=r.groupby(['nd','s']).score.agg(['size','sum','min','max']); f=lambda c,v: g[c].unstack('s').reindex(days).fillna(v) if v is not None else g[c].unstack('s').reindex(days)
    n,t=f('size',0.),f('sum',0.); R=lambda a,k: a.rolling(k,min_periods=1).sum(); o={}
    for k in (3,30): o[f'n{k}']=np.log1p(R(n,k))
    o['busy']=np.log((R(n,3)+.5)/(R(n,90)/30+.5))
    for k in (3,7,30): o[f'm{k}']=R(t,k)/(R(n,k)+1)
    o['turn']=o['m3']-o['m30']; o['worst']=f('min',None).rolling(7,min_periods=1).min().fillna(0); o['best']=f('max',None).rolling(7,min_periods=1).max().fillna(0)
    i=pd.DataFrame(np.where(n>0,np.arange(len(n))[:,None],np.nan),n.index,n.columns).ffill(); o['since']=(np.arange(len(n))[:,None]-i).fillna(99).clip(upper=99)
    return pd.concat({k:v.shift(lag).stack() for k,v in o.items()},axis=1).astype('float32').rename_axis(['d','s'])
def tree(X,y,w,obj): return xgb.train(dict(objective=obj,eta=.05,max_depth=3,min_child_weight=2000,subsample=.5,colsample_bytree=.5,reg_lambda=50,max_bin=128,nthread=NT,seed=0),xgb.QuantileDMatrix(X,y,weight=w,max_bin=128),200)
def ci(v,mo,reps=4000):
    r=np.random.default_rng(0); u,ix=np.unique(mo,return_inverse=True); s,n=np.bincount(ix,v),np.bincount(ix); J=r.integers(0,len(u),(reps,len(u))); return v.mean(),*np.percentile(s[J].sum(1)/n[J].sum(1),[2.5,97.5])
def rankday(b,p):
    t=pd.DataFrame(dict(d=b.d.values,a=p,z=b.z.values)); t[['a','z']]=t.groupby('d')[['a','z']].rank(); return t.groupby('d').apply(lambda g:g.a.corr(g.z) if g.a.nunique()>2 else 0.,include_groups=False)
def attach(b,F,seed=None):
    k=pd.MultiIndex.from_arrays([b.d,b.s])
    if seed is not None:
        r=np.random.default_rng(seed); u=b[['d','s']].drop_duplicates(); u['o']=u.groupby('d').s.transform(lambda v:r.permutation(v.values)); k=pd.MultiIndex.from_frame(b[['d','s']].merge(u,on=['d','s'],how='left')[['d','o']])
    return F.reindex(k).reset_index(drop=True)
def forecasts(b,X,N,quarters,which):
    P=[c for c in X if c not in ('vix','vixch','vixrel','mret','mrv','m60','dow')]; sets={'price':X[P],'price+news':pd.concat([X[P],N['real']],axis=1),'price+shuffled':pd.concat([X[P],N['shuffled']],axis=1),'news':N['real']}; e=(b.nrep.values>0).astype(int); z=b.z.values; out={k:np.full(len(b),np.nan) for k in sets}; Q={k:np.full((len(b),39),np.nan,'float32') for k in list(sets)+['market']}
    for q in quarters:
        tr=(b.x<q.start_time).values&(b.xd<q.start_time).values; te=(b.q==q).values; w=b.wt.values[tr]; w=w*len(w)/w.sum(); d=b.d.values[tr]
        dm=lambda v: v/ (pd.Series(v*w).groupby(d).transform('sum')/pd.Series(w).groupby(d).transform('sum')).values if which=='far' else v-(pd.Series(v*w).groupby(d).transform('sum')/pd.Series(w).groupby(d).transform('sum')).values
        y=dm(np.abs(z[tr]).clip(max=8)+.01).clip(max=10) if which=='far' else dm(z[tr].clip(-6,6)); Q['market'][te]=shaped(np.ones(tr.sum()),z[tr],w,e[tr],np.ones(te.sum()),e[te])
        for k,F in sets.items():
            m=tree(F[tr],y,w,'reg:gamma' if which=='far' else 'reg:squarederror'); p=m.predict(xgb.DMatrix(F[te]))
            if which=='far': Q[k][te]=shaped(m.predict(xgb.DMatrix(F[tr])),z[tr],w,e[tr],p,e[te])
            else: p=p-pd.Series(p).groupby(b.d.values[te]).transform('mean').values; Q[k][te]=Q['market'][te]+p[:,None]
            out[k][te]=p
    return out,Q
def report(b,te,out,Q,which):
    t=b[te].reset_index(drop=True); mo=lambda s: s.index.to_period('M').astype(str); L={k:day_mean(t,loss(t.z.clip(-6,6).values,v[te])) for k,v in Q.items()}; rows=[]
    R={k:rankday(t,v[te]) for k,v in out.items()} if which=='way' else {}
    for k in Q:
        r=dict(model=k,loss=round(L[k].mean(),5))
        for base in ('market','price','price+shuffled'):
            if k!=base: a,lo,hi=ci(((L[base]-L[k])/L[base].mean()*100).values,mo(L[k])); r['better than '+base+' %']=f'{a:.3f} ({lo:.3f} to {hi:.3f})'
        if k in R: a,lo,hi=ci(R[k].values,mo(R[k])); r['daily rank corr']=f'{a:.4f} ({lo:.4f} to {hi:.4f})'
        rows.append(r)
    if R:
        for x,y in (('price+news','price'),('price+news','price+shuffled')): a,lo,hi=ci((R[x]-R[y]).values,mo(R[x])); print(f'{x} minus {y}: rank corr {a:.4f} ({lo:.4f} to {hi:.4f})')
    r=pd.DataFrame(rows).set_index('model'); r.to_csv(f'results_news_{which}.csv'); print(r.to_string())
if __name__=='__main__':
    b,X=load(); r=pd.read_parquet(D+'fnspid_scores.parquet'); r['nd']=pd.to_datetime(r.nd); m=(b.s.isin(r.s.unique())&(b.d<='2023-09-30')).values; b=b[m].reset_index(drop=True); X=X[m].reset_index(drop=True); b['wt']=1/b.groupby('d').z.transform('size')
    F=news(r,2,pd.date_range('2019-12-01','2023-10-01')); N={'real':attach(b,F),'shuffled':attach(b,F,1)}; print(len(b),'rows',b.s.nunique(),'stocks; share with a story in 30 days',(N['real'].n30>0).mean().round(3))
    qs=pd.period_range('2022Q1','2023Q3',freq='Q'); te=b.q.isin(qs).values
    for which in ('far','way'): print('\n==',{'far':'A how far','way':'B which way'}[which]); report(b,te,*forecasts(b,X,N,qs,which),which)
