"""Part 1: forecast the range of the price at expiry. `ranges.py dev` scores 2021-2024 only. Run from this folder."""
import sys,os,time
if "net" in sys.argv: import torch  # must load before xgboost, or both hang
import numpy as np,pandas as pd,duckdb,xgboost as xgb
H=os.path.dirname(os.path.abspath(__file__)); D=os.environ.get('ANYTIME_DIR') or os.path.join(H,'../../../backend/data/options/anytime/'); TAU=np.arange(1,40)/40; KT=np.array([.025,.05,.1,.2,.3,.4,.5,.6,.7,.8,.9,.95,.975])
NT=int(os.environ.get('THREADS',6)); DEV=pd.period_range(*os.environ.get('QUARTERS','2021Q1 2024Q4').split(),freq='Q'); TAG=os.environ.get('TAG','dev'); TOP=int(os.environ.get('TOP',0))  # TOP: only the n stocks with the smallest price gaps in the quarter before

def load():
    b=pd.read_parquet(D+'rows.parquet').rename(columns={'ne':'nrep'}); b['z']=b.lr/b.sd
    for c in ('d','x','xd'): b[c]=pd.to_datetime(b[c])
    b=b.sort_values(['d','s','x'],kind='stable').reset_index(drop=True); b['az']=b.z.abs().clip(upper=8)
    # how past options turned out, counting only those that had expired before day d
    g=b.groupby('xd').az.agg(['sum','size']).cumsum(); g.index=g.index+pd.Timedelta('1D')
    at=lambda t: g.reindex(g.index.union(t)).ffill().loc[t].fillna(0).values
    u=pd.DatetimeIndex(b.d.unique()); w=at(u)-at(u-pd.Timedelta('60D')); b['m60']=b.d.map(pd.Series(w[:,0]/np.where(w[:,1]>200,w[:,1],np.nan),u))
    h=b.groupby(['s','xd']).az.agg(['sum','size']).groupby(level=0).cumsum().reset_index().sort_values('xd'); q=b[['s','d']].drop_duplicates().sort_values('d')
    for lag,n in ((0,'a'),(365,'b')):
        t=q[['s','d']].assign(t=q.d-pd.Timedelta(days=lag+1)); t['t']=t.t.astype(h.xd.dtype); t=pd.merge_asof(t,h.rename(columns={'xd':'t','sum':'S'+n,'size':'N'+n}),on='t',by='s'); q=q.merge(t.drop(columns='t'),on=['s','d'])
    q=q.fillna({'Sa':0,'Na':0,'Sb':0,'Nb':0}); q['own']=((q.Sa-q.Sb)+.8*20)/((q.Na-q.Nb)+20); b=b.merge(q[['s','d','own']],on=['s','d'],how='left')
    v=b.dv; X=pd.DataFrame(index=b.index); X['iv']=np.log(v)
    for c in ('rv5','rv21','rv63','rv252','pk21','maxr','hm','mrv'): X[c]=np.log((b[c]+1e-5)/v)
    for c,n in (('r1',1),('ret5',5),('ret21',21),('ret63',63),('ret252',252),('dhi',252)): X[c]=b[c]/v/np.sqrt(n)
    X['iv5']=np.log(b.dva/b.dv5); X['iv21']=np.log(b.dva/b.dv21)
    for c in ('dte','ns','t0','t1','ldv','vsurge','nd','lpx','nrep','d2e','hn','vix','vixch','vixrel','mret','sk','cu','gap','m60','own'): X[c]=b[c]
    X['dow']=b.d.dt.day_of_week; X['earn_near']=np.where(b.nrep>0,b.d2e/b.dte,-1)
    X=X.replace([np.inf,-np.inf],np.nan).astype('float32'); b['wt']=(1/b.groupby('d').z.transform('size')).astype('float32'); b['q']=b.d.dt.to_period('Q')
    return b,X
PAST=['iv','rv5','rv21','rv63','rv252','pk21','maxr','hm','dte','ns','nrep','d2e','hn','earn_near','nd']

def wq(v,w,t):
    o=np.argsort(v); c=np.cumsum(w[o]); return np.interp(t,(c-.5*w[o])/c[-1],v[o])
def loss(z,Q,tau=TAU):
    e=z[:,None]-Q; return 2*np.maximum(tau*e,(tau-1)*e).mean(1)
def boost(X,y,w,obj,rounds,mono=None,**k):
    p=dict(objective=obj,eta=k.pop('eta',.05),max_depth=4,min_child_weight=k.pop('mcw',1),subsample=.5,colsample_bytree=.5,reg_lambda=5,tree_method='hist',max_bin=128,nthread=NT,seed=0,**k)
    return xgb.train(p,xgb.QuantileDMatrix(X,y,weight=w,max_bin=128),rounds)
def shaped(s_tr,z,w,e_tr,s_te,e_te):  # shape of the move, learned apart for expiries with and without a report
    Q=np.empty((len(s_te),len(TAU)),'float32')
    for e in (0,1):
        t=e_te==e
        if not t.sum(): continue
        m=e_tr==e
        if not m.sum(): m=np.ones(len(z),dtype=bool)
        Q[t]=s_te[t,None]*wq(z[m]/s_tr[m],w[m],TAU)
    return Q
def causal_oof_shrink(X_tr,y_tr,z_tr,w_tr,e_tr,d_tr,x_tr,xd_tr,fit_fn,n_blocks=4,grid=(0.,.1,.25,.5,.75,1.)):
    """Select shrinkage weight p toward market using strictly causal past-only blocks inside tr (no overlap or m60/own leakage)."""
    ud=np.sort(np.unique(d_tr)); blocks=np.array_split(ud,n_blocks); oof=np.full(len(y_tr),np.nan)
    for B in blocks:
        if not len(B): continue
        v=(d_tr>=B[0])&(d_tr<=B[-1]); f=(x_tr<B[0])&(xd_tr<B[0])
        if f.sum()>5000 and v.sum()>0:
            m=fit_fn(X_tr.iloc[f],y_tr[f],w_tr[f]); oof[v]=m.predict(xgb.DMatrix(X_tr.iloc[v]),output_margin=True)
    k=np.isfinite(oof)
    if k.sum()==0: return 0.,oof,k
    zc=z_tr[k].clip(-6,6); best=None
    for p in grid:
        l=np.average(loss(zc,shaped(np.exp(p*oof[k]),z_tr[k],w_tr[k],e_tr[k],np.exp(p*oof[k]),e_tr[k])),weights=w_tr[k])
        if best is None or l<best[0]: best=(l,p)
    return best[1],oof,k
def fit_predict(name,b,X,tr,te):
    z=b.z.values[tr]; w=b.wt.values[tr]*tr.sum()/b.wt.values[tr].sum(); e=(b.nrep.values>0).astype(int); az=b.az.values[tr]+.01
    if name=='market': return shaped(np.ones(tr.sum()),z,w,e[tr],np.ones(te.sum()),e[te])
    if name=='history':  # price history only; the option price is used just to convert units
        P=X[PAST].drop(columns='iv').copy(); P[['rv5','rv21','rv252','pk21','maxr','hm']]=P[['rv5','rv21','rv252','pk21','maxr','hm']].sub(P.rv63,axis=0); u=(b.rv63/b.dv).clip(.05,20).values; P=P.drop(columns='rv63'); ok=np.isfinite(u); uu=np.where(ok,u,1)
        m=boost(P[tr],(az/uu[tr]).clip(max=20),w*ok[tr],'reg:gamma',200,mcw=100); f=lambda k: np.exp(m.predict(xgb.DMatrix(P[k]),output_margin=True))*uu[k]
        return shaped(f(tr),z,w,e[tr],f(te),e[te])
    if name=='scale_raw':
        m=boost(X[tr],az,w,'reg:gamma',200,mcw=100); f=lambda k: np.exp(m.predict(xgb.DMatrix(X[k]),output_margin=True))
        return shaped(f(tr),z,w,e[tr],f(te),e[te])
    if name=='scale':
        fit_fn=lambda Xf,yf,wf: boost(Xf,yf,wf,'reg:gamma',200,mcw=100)
        p,oof,k=causal_oof_shrink(X[tr],az,z,w,e[tr],b.d.values[tr],b.x.values[tr],b.xd.values[tr],fit_fn)
        print(f'  scale trust={p}',flush=True)
        if p==0.: return shaped(np.ones(tr.sum()),z,w,e[tr],np.ones(te.sum()),e[te])
        m=fit_fn(X[tr],az,w); s_te=np.exp(p*m.predict(xgb.DMatrix(X[te]),output_margin=True))
        return shaped(np.exp(p*oof[k]),z[k],w[k],e[tr][k],s_te,e[te])
    if name in ('cross','shrunk'):
        c=[k for k in X if k not in ('vix','vixch','vixrel','mret','mrv','m60','dow')]; dm=(b.az*b.wt)[tr].groupby(b.d[tr]).sum()/b.wt[tr].groupby(b.d[tr]).sum(); y=az/b.d[tr].map(dm).values
        m=xgb.train(dict(objective='reg:gamma',eta=.05,max_depth=3,min_child_weight=2000,subsample=.5,colsample_bytree=.5,reg_lambda=50,max_bin=128,nthread=NT,seed=0),xgb.QuantileDMatrix(X.loc[tr,c],y.clip(max=10),weight=w,max_bin=128),200)
        f=lambda k: np.exp(m.predict(xgb.DMatrix(X.loc[k,c]),output_margin=True)*(1 if name=='cross' else .5)); return shaped(f(tr),z,w,e[tr],f(te),e[te])
    if name=='quantile':
        j=np.random.default_rng(0).permutation(tr.sum())[:250000]; m=boost(X[tr].iloc[j],z[j].clip(-6,6),w[j],'reg:quantileerror',80,mcw=100,quantile_alpha=KT,eta=.12); K=np.sort(m.predict(xgb.DMatrix(X[te])),1); from scipy.stats import norm
        g=norm.ppf(KT); t=norm.ppf(TAU); i=np.clip(np.searchsorted(g,t)-1,0,len(g)-2); a=(t-g[i])/(g[i+1]-g[i]); return (K[:,i]*(1-a)+K[:,i+1]*a).astype('float32')
    if name=='net':
        import torch; torch.set_num_threads(NT); mu=np.nanmedian(X[tr],0); sd=np.nanpercentile(X[tr],[16,84],axis=0); sd=(sd[1]-sd[0])/2; sd[sd<1e-6]=1
        f=lambda k: torch.tensor(np.clip(np.nan_to_num((X[k].values-mu)/sd),-4,4),dtype=torch.float32); A=f(tr); Z=torch.tensor(z.clip(-6,6),dtype=torch.float32); W=torch.tensor(w,dtype=torch.float32); T=f(te); tau=torch.tensor(TAU,dtype=torch.float32); out=0; base=torch.tensor(wq(z,w,TAU),dtype=torch.float32)
        for s in range(5):
            torch.manual_seed(s); n=torch.nn.Sequential(torch.nn.Linear(A.shape[1],64),torch.nn.SiLU(),torch.nn.Dropout(.1),torch.nn.Linear(64,32),torch.nn.SiLU(),torch.nn.Linear(32,3))
            # lean, spread and skew applied to the average shape; starts at the market shape
            torch.nn.init.zeros_(n[-1].weight); torch.nn.init.zeros_(n[-1].bias); o=torch.optim.AdamW(n.parameters(),2e-3,weight_decay=1e-2); B=8192; steps=4*len(A)//B; sch=torch.optim.lr_scheduler.OneCycleLR(o,4e-3,total_steps=steps+1)
            h=lambda a: (lambda r: r[:,:1]*.3+base*torch.exp(r[:,1:2]*.5+torch.tanh(r[:,2:3])*.5*torch.sign(base)))(n(a))
            for _ in range(steps):
                i=torch.randint(len(A),(B,)); er=Z[i,None]-h(A[i]); l=(torch.maximum(tau*er,(tau-1)*er).mean(1)*W[i]).mean(); o.zero_grad(); l.backward(); o.step(); sch.step()
            n.eval()
            with torch.no_grad(): out=out+np.concatenate([h(c).numpy() for c in T.split(200000)])/5
        return np.sort(out,1).astype('float32')
NAMES=['market','history','scale','quantile','net','cross','shrunk']

def mark(B): return str(int(pd.util.hash_pandas_object(B[['d','s','x','f','sd','lr']].round({'f':9,'sd':9,'lr':9}),index=False).sum()))  # saved forecasts are matched by position, so they carry a fingerprint of their rows
def path(n,quarters): return D+f'q_{n}_{quarters[0]}_{quarters[-1]}.npy'
def saved(n,B,quarters,**k):
    f=path(n,quarters); assert open(f+'.key').read()==mark(B),f'{f} belongs to other rows'; return np.load(f,**k)
def fair(P):  # may this stock be traded in this quarter?
    L=pd.read_parquet(D+'liq.parquet').sort_values(['q','mg','s']); L=L.groupby('q').head(TOP) if TOP else L; L['q']=pd.to_datetime(L.q).dt.to_period('Q')
    return pd.MultiIndex.from_frame(P[['s']].assign(q=P.d.dt.to_period('Q'))).isin(pd.MultiIndex.from_frame(L[['s','q']]))
def run(b,X,names,quarters):
    k=mark(b[b.q.isin(quarters)])
    for n in names:
        f=path(n,quarters)
        if os.path.exists(f+'.key') and open(f+'.key').read()==k: continue
        t=time.time(); te_all=b.q.isin(quarters).values; Q=np.empty((te_all.sum(),len(TAU)),'float32'); pos=np.cumsum(te_all)-1
        for q in quarters:
            tr=(b.xd<q.start_time).values&(b.x<q.start_time).values; te=(b.q==q).values; Q[pos[te]]=fit_predict(n,b,X,tr,te); print(n,q,round(time.time()-t),'s',flush=True)
        np.save(f,Q); open(f+'.key','w').write(k); print(n,round(time.time()-t),'s',flush=True)
def day_mean(b,v): return pd.Series(v,b.index).groupby(b.d).mean()
def compare(b,L,base='market',reps=2000):
    r=np.random.default_rng(0); out=[]
    dm={n:day_mean(b,l) for n,l in L.items()}; mo=dm[base].index.to_period('M'); um,ix=np.unique(mo,return_inverse=True); J=r.integers(0,len(um),(reps,len(um))); cnt=np.bincount(ix)
    for n,v in dm.items():
        d=(dm[base]-v).values; S=np.bincount(ix,d); bo=S[J].sum(1)/cnt[J].sum(1); m=v.mean(); out.append((n,m,d.mean()/dm[base].mean()*100,*(np.percentile(bo,[2.5,97.5])/dm[base].mean()*100)))
    return pd.DataFrame(out,columns=['model','loss','better_pct','lo','hi']).set_index('model').round(4)

if __name__=='__main__':
    assert sys.argv[1]=='dev'; b,X=load(); print(len(b),X.shape,flush=True); run(b,X,sys.argv[2:] or NAMES,DEV); m=b.q.isin(DEV).values; B=b[m].reset_index(drop=True)
    L={n:loss(B.z.clip(-6,6).values,saved(n,B,DEV)) for n in NAMES if os.path.exists(path(n,DEV)+'.key')}
    c=compare(B,L); y=B.d.dt.year
    e=(pd.DataFrame({n:[(1-day_mean(B[y==k],l[y==k]).mean()/day_mean(B[y==k],L['market'][y==k]).mean())*100 for k in sorted(set(y))] for n,l in L.items()},index=sorted(set(y))).round(2)); c=c.join(e.T); c.to_csv(f'{H}/results_ranges_{TAG}.csv') if len(c)==len(NAMES) or TAG!='dev' else None; print(c.to_string())
