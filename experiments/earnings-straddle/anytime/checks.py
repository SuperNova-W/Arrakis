"""Are the picks better than random options of the same kind? Earnings against ordinary days, and results without the best trade, stock and month."""
import os,numpy as np,pandas as pd; from ranges import D,H,DEV,TAG,NAMES,load,fair; from trade import quotes,FEE; from simulate import boot
b,_=load(); B=b[b.q.isin(DEV)].reset_index(drop=True); NAMES=[n for n in NAMES if os.path.exists(D+f't_{n}_fair_list_{TAG}.parquet')]; T={n:pd.read_parquet(D+f't_{n}_fair_list_{TAG}.parquet') for n in NAMES}; r=np.random.default_rng(0)
S={n:t if len(t)<=1500 else t.iloc[np.sort(r.choice(len(t),1500,replace=False))] for n,t in T.items()}; R={n:[] for n in NAMES}
for q in DEV:
    a=quotes(B,q,"q.x<='2024-12-31'"); a=a[fair(a)&(a.ask>=.10)&((a.ask-a.bid)<=.25*(a.ask+a.bid)/2)]; e=B.f.values[a.i]*np.exp(B.lr.values[a.i])-a.k.values; pay=np.where(a.kind==1,e.clip(min=0),np.where(a.kind==0,(-e).clip(min=0),np.abs(e))); pay=np.maximum(pay-FEE*(pay>0),0); a=a.assign(ret=pay/(a.ask+FEE*np.where(a.kind==2,2,1))-1,dte=(a.x-a.d).dt.days,ad=np.abs(a.dl))
    G={k:v for k,v in a.groupby(['d','kind'])}
    for n,t in S.items():
        for x in t[t.f_d.dt.to_period('Q')==q].itertuples():
            g=G.get((x.f_d,x.kind)); 
            if g is None: continue
            m=(np.abs(g.dte.values-(x.x-x.f_d).days)<=7)&(np.abs(g.ad.values-abs(x.dl))<=.1); v=g.ret.values[m]
            if len(v): R[n].append((x.Index,v.mean()))  # the average of all of them is what a random pick earns
out=[]
for n,t in T.items():
    z=S[n].join(pd.DataFrame(R[n],columns=['ix','rand']).set_index('ix'),how='inner'); mo=lambda f:f.f_d.dt.to_period('M').astype(str); d=(z.hold_ret-z.rand).values; lo,hi=boot(d,mo(z)); m=mo(t); w=lambda f:round(f.ret.mean()*100,1) if len(f) else np.nan
    bs=t.groupby('s').ret.sum().idxmax(); bm=t.groupby(m).ret.sum().idxmax()
    out.append(dict(model=n,trades=len(t),avg=w(t),held=round(z.hold_ret.mean()*100,1),random_same_kind=round(z.rand.mean()*100,1),better_than_random=f'{d.mean()*100:.1f} ({lo*100:.1f} to {hi*100:.1f})',report_before_expiry=w(t[t.nrep>0]),no_report=w(t[t.nrep==0]),n_report=int((t.nrep>0).sum()),no_best_trade=w(t.drop(t.ret.idxmax())),no_best_stock=w(t[t.s!=bs]),no_best_month=w(t[m!=bm])))
o=pd.DataFrame(out).set_index('model'); o.to_csv(f'{H}/results_checks_{TAG}.csv'); print(o.to_string())
