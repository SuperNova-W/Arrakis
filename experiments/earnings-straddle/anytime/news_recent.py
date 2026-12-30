"""Part 3 on recent news with time stamps, by the corrections in PROTOCOL.md Part 5. Steps: score | features | control | luck | test.
The news provider forbids sharing results, so everything this script makes stays in the git-ignored data folder and findings go to docs/handoff.private.md."""
import sys,glob,gzip,json,re,time,numpy as np,pandas as pd
from ranges import D,TAU,load,loss,shaped,day_mean
from news_test import news,tree,ci,rankday
NY='America/New_York'; TRAIN_END='2023-09-30'; START,END='2026-01-09','2026-06-30'; QS=pd.period_range('2026Q1','2026Q2',freq='Q'); SHUFFLES=5
def stories():
    r=[]
    for f in sorted(glob.glob(D+'news/2025-12-29_*.json.gz')+glob.glob(D+'news/2026-0[1-6]-*.json.gz')):
        s=re.search(r'_([A-Z.]+)\.json',f)[1]; r+=[(s,i['id'],i['datetime'],(i['headline'] or '').strip()) for i in json.load(gzip.open(f))]
    r=pd.DataFrame(r,columns=['s','id','t','h']).drop_duplicates(['s','id']); r['t']=pd.to_datetime(r.t,unit='s',utc=True).dt.tz_convert(NY); return r[(r.h.str.len()>10)&(r.t<pd.Timestamp('2026-07-01',tz=NY))]
def usable(t):  # first day whose 9:30 opening comes after the story; days without a session are carried to the next one by the rolling windows
    day=t.dt.tz_localize(None).dt.normalize(); return day+pd.to_timedelta((t.dt.hour*60+t.dt.minute>=570).astype(int),unit='D')
def score():
    import torch; from transformers import AutoTokenizer,AutoModelForSequenceClassification as A
    r=stories(); r['nd']=usable(r.t); r=r.sort_values('t').drop_duplicates(['s','nd','h']); u=r.h.drop_duplicates(); u=u.loc[u.str.len().sort_values().index]; print(len(r),'stories',len(u),'headlines',r.s.nunique(),'stocks',r.t.min(),r.t.max(),flush=True)
    m='ProsusAI/finbert'; tok=AutoTokenizer.from_pretrained(m); mod=A.from_pretrained(m).to('mps').eval(); L={l.lower():i for i,l in mod.config.id2label.items()}; out=[]; t=time.time()
    for i in range(0,len(u),128):
        with torch.no_grad(): p=mod(**tok(u.iloc[i:i+128].tolist(),padding=True,truncation=True,max_length=64,return_tensors='pt').to('mps')).logits.float().softmax(-1).cpu().numpy()
        out.append(p[:,L['positive']]-p[:,L['negative']])
        if i%25600==0: print(i,round(time.time()-t),'s',flush=True)
    r['score']=r.h.map(dict(zip(u,np.concatenate(out)))).astype('float32'); r[['s','t','nd','score']].to_parquet(D+'finnhub_scores.parquet'); print(r.score.describe())
def data():
    b,X=load(); old=pd.read_parquet(D+'fnspid_scores.parquet'); old['nd']=pd.to_datetime(old.nd); new=pd.read_parquet(D+'finnhub_scores.parquet')
    a=b.s.isin(old.s.unique())&(b.d<=TRAIN_END); z=b.s.isin(new.s.unique())&(b.d>=START)&(b.d<=END); m=(a|z).values; b=b[m].reset_index(drop=True); X=X[m].reset_index(drop=True); b['wt']=1/b.groupby('d').z.transform('size'); return b,X,old,new
def inputs(b,old,new,lag=0):
    """News inputs of each (day, stock) in b, raw and as rank among that day's stocks."""
    F=pd.concat([news(old,2,pd.date_range('2019-12-01','2023-10-01')),news(new,lag,pd.date_range('2025-12-29',END))]); u=b[['d','s']].drop_duplicates().reset_index(drop=True); R=F.reindex(pd.MultiIndex.from_frame(u)).reset_index(drop=True).fillna({c:(99. if c=='since' else 0.) for c in F}); return u,R,R.groupby(u.d).rank(pct=True).astype('float32')
def spread(b,u,V,seed=None):  # to the rows of b; with a seed, each stock gets the news of a random stock of the same day
    if seed is not None: r=np.random.default_rng(seed); V=V.iloc[pd.Series(np.arange(len(u))).groupby(u.d).transform(lambda v:r.permutation(v.values)).values].reset_index(drop=True)
    i=b[['d','s']].merge(u.assign(j=np.arange(len(u))),on=['d','s'],how='left').j.values; return V.iloc[i].reset_index(drop=True)
def forecasts(b,X,sets,which,z=None):
    """One model per set of inputs, learned on 2020 to September 2023 and used on January to June 2026."""
    z=b.z.values if z is None else z; tr=((b.d<=TRAIN_END)&(b.xd<=TRAIN_END)&(b.x<=TRAIN_END)).values; te=(b.d>=START).values; e=(b.nrep.values>0).astype(int); w=b.wt.values[tr]; w=w*len(w)/w.sum(); d=b.d.values[tr]; avg=lambda v:(pd.Series(v*w).groupby(d).transform('sum')/pd.Series(w).groupby(d).transform('sum')).values
    import xgboost as xgb
    y=np.abs(z[tr]).clip(max=8)+.01 if which=='far' else z[tr].clip(-6,6); y=(y/avg(y)).clip(max=10) if which=='far' else y-avg(y); M=shaped(np.ones(tr.sum()),z[tr],w,e[tr],np.ones(te.sum()),e[te]); P,Q={},{'market':M}
    for k,F in sets.items():
        m=tree(F[tr],y,w,'reg:gamma' if which=='far' else 'reg:squarederror'); p=m.predict(xgb.DMatrix(F[te])); P[k]=p
        if which=='far': Q[k]=shaped(m.predict(xgb.DMatrix(F[tr])),z[tr],w,e[tr],p,e[te])
        else: P[k]=p-pd.Series(p).groupby(b.d.values[te]).transform('mean').values; Q[k]=M+P[k][:,None]
    return te,P,Q
def compare(b,X,u,R,K,which,z=None,reals=('ranked','raw')):
    c=[k for k in X if k not in ('vix','vixch','vixrel','mret','mrv','m60','dow')]; sets={'price':X[c]}
    for n in reals:
        V=K if n=='ranked' else R; sets[f'price+news {n}']=pd.concat([X[c],spread(b,u,V)],axis=1); sets[f'news {n}']=spread(b,u,V)
        for j in range(SHUFFLES): sets[f'swap {n} {j}']=pd.concat([X[c],spread(b,u,V,j+1)],axis=1)
    te,P,Q=forecasts(b,X,sets,which,z); t=b[te].reset_index(drop=True); t['z']=t.z if z is None else z[te]; L={k:day_mean(t,loss(t.z.clip(-6,6).values,v)) for k,v in Q.items()}; C={k:rankday(t,v) for k,v in P.items()} if which=='way' else {}
    mean=lambda S,n: sum(S[f'swap {n} {j}'] for j in range(SHUFFLES))/SHUFFLES; mo=t.d.drop_duplicates().dt.to_period('M').astype(str).values; f=lambda v,p: '{:.{p}f} ({:.{p}f} to {:.{p}f})'.format(*ci(v,mo),p=p); out=[]
    for n in reals:
        L[f'price+swapped {n}']=mean(L,n); base=L['market'].mean(); k=f'price+news {n}'; r=dict(question='A how far' if which=='far' else 'B which way',version=n); pc=lambda a,g: f(((L[a]-L[g])/base*100).values,3)
        r['news alone against market %']=pc('market',f'news {n}'); r['price against market %']=pc('market','price'); r['with news against without %']=pc('price',k); r['with news against swapped news %']=pc(f'price+swapped {n}',k)
        if C: r['rank corr: news alone']=f(C[f'news {n}'].values,4); r['rank corr: price']=f(C['price'].values,4); r['rank corr gain: with news minus without']=f((C[k]-C['price']).values,4); r['rank corr gain: minus swapped']=f((C[k]-mean(C,n)).values,4)
        out.append(r)
    return out,len(t),t.s.nunique(),t.d.nunique()
def brute(b,u,R,new,n=400):
    """Recount inputs for random stock-days straight from the stories, using only the opening time of that session."""
    r=np.random.default_rng(3); i=r.choice(np.flatnonzero(u.d>=START),n,replace=False); bad=0
    for j in i:
        d,s=u.d[j],u.s[j]; g=new[new.s==s]; open_=pd.Timestamp(d.date(),tz=NY)+pd.Timedelta(hours=9.5); g=g[g.t<open_]; age=lambda k: g[g.nd>d-pd.Timedelta(days=k)]
        want=[np.log1p(len(age(3))),np.log1p(len(age(30))),age(7).score.sum()/(len(age(7))+1),age(7).score.min() if len(age(7)) else 0]; got=R.loc[j,['n3','n30','m7','worst']].values; bad+=not np.allclose(want,got.astype(float),atol=2e-3)
    return bad
if __name__=='__main__':
    step=sys.argv[1]
    if step=='score': score(); raise SystemExit
    b,X,old,new=data(); u,R,K=inputs(b,old,new); te=(b.d>=START).values; print(len(b),'rows;',te.sum(),'test rows,',b.s[te].nunique(),'stocks,',b.d[te].nunique(),'days; expiries to',b.x[te].max().date())
    if step=='features':
        print('stock-days whose inputs differ from a recount:',brute(b,u,R,new),'of 400'); a=u.d<=TRAIN_END; print(pd.concat({'raw train':R[a].median(),'raw test':R[~a].median(),'test above 95% of train':(R[~a]>R[a].quantile(.95)).mean(),'ranked train':K[a].median(),'ranked test':K[~a].median()},axis=1).round(3).to_string())
    if step=='control':  # no real result is printed here: every outcome is made up or shuffled
        r=np.random.default_rng(11); g=pd.Series(np.arange(len(b))).groupby([b.d,b.nrep>0]).transform(lambda v:r.permutation(v.values)).values; fake=b.z.values[g]
        m=(spread(b,u,K).m7.values-.5)*np.sqrt(12)  # average score over 7 days, as a rank with spread 1; a typical outcome also has a spread near 1
        for name,z in (('shuffled outcomes',fake),('shuffled outcomes, 0.10 of the score planted',fake+.10*m),('shuffled outcomes, 0.03 of the score planted',fake+.03*m)):
            o,*_=compare(b,X,u,R,K,'way',z,('ranked',)); print('\n',name,'\n',pd.Series(o[0]).to_string())
    if step=='luck':  # how often does pure chance pass the rule? Outcomes shuffled between stocks of the same day, ten times
        good=lambda r:[float(r[k].split('(')[1].split(' ')[0])>0 for k in ('with news against without %','with news against swapped news %')]; T=[]
        for j in range(10):
            g=pd.Series(np.arange(len(b))).groupby([b.d,b.nrep>0]).transform(lambda v,r=np.random.default_rng(100+j):r.permutation(v.values)).values
            for w in ('far','way'): o,*_=compare(b,X,u,R,K,w,b.z.values[g],('ranked',)); T.append((w,*good(o[0]))); print(j,T[-1],flush=True)
        T=pd.DataFrame(T,columns=['question','beats no news','beats swapped news']); T['passes both']=T['beats no news']&T['beats swapped news']; print(T.groupby('question').sum().to_string())
    if step=='test':
        O=[]
        for lag in (0,1):
            if lag: u,R,K=inputs(b,old,new,1)
            for w in ('far','way'): o,*n=compare(b,X,u,R,K,w,None,('ranked','raw') if not lag else ('ranked',)); O+=[{**x,'news used':'next session' if not lag else 'one day later'} for x in o]
        O=pd.DataFrame(O); O.to_csv(D+'results_news_recent_PRIVATE.csv',index=False); print(n)
        for _,r in O.iterrows(): print('\n'+r.dropna().to_string())
