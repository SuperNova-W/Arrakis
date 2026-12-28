"""Scores the feature grid: which inputs, which model, more history or not, and what an honest nested choice would have earned."""
from feature_sets import *
Z=pd.read_parquet(D+'stage2b.parquet'); L=pd.read_parquet(D+'stage2b_inputs.parquet')
for d in (Z,L): d['rep']=pd.to_datetime(d.rep)
for f in ['tabpfn2','stage2c']: t=pd.read_parquet(D+f+'.parquet'); t['rep']=pd.to_datetime(t.rep); Z=Z.merge(t,on=['s','rep'],how='left')
LV=pd.concat([pd.read_parquet(D+f+'_levels.parquet') for f in ['stage2b','stage2c','tabpfn2']]).pivot(index='q',columns='config',values='level')
A=L[['s','rep','en','q','m_d','spr_d','R','yR','net','trade','main','checked','exact','dte']].merge(Z,on=['s','rep']); A['q']=A.rep.dt.to_period('Q'); A['checked']=A.checked==1; A=A[A.trade].reset_index(drop=True)
cfg=[c for c in Z.columns if c.count('|')==2]; Q=sorted(A.q.unique()); TEST=[q for q in Q if q>=pd.Period('2025Q1')]; T=A[A.q.isin(TEST)&A.main].copy(); print('test rows',len(T),'of the 25',T.s.isin(TOP25).sum(),'configurations',len(cfg))
qs={q:g for q,g in A.groupby('q')}; IC=pd.DataFrame({q:{c:ic(g[c].values,g.R.values) if g[c].notna().all() else np.nan for c in cfg} for q,g in qs.items()}); n=pd.Series({q:len(g) for q,g in qs.items()})
score=lambda cs,ql:IC.loc[cs,ql].mean(axis=1)
base='svm|old|less'; rows=[]
for c in cfg:
    m,f,h=c.split('|'); t=T; top=t[t[c]>=t.groupby('q')[c].transform(lambda x:x.quantile(.9))]
    d=dict(model=m,features=f,history=h,rank_corr=score([c],TEST).iloc[0],without_dte=no_dte(t,c),checked_exits=qic(t[t.checked],c),rank_corr_25=ic(t[t.s.isin(TOP25)][c],t[t.s.isin(TOP25)].R),top10_net=top.net.mean(),quarters_positive=int((IC.loc[c,TEST]>0).sum()))
    p=t[c]+t.q.astype(str).map(LV[c]); assert p.notna().all(),c; T[c+'#']=p; b=buys(T,c+'#'); d.update(buys=len(b),win=(b.net>0).mean(),net=b.net.mean(),net_checked=b[b.checked].net.mean())
    rows.append(d)
T=T.copy()
R=pd.DataFrame(rows); R.to_csv('results_features_stage2.csv',index=False,float_format='%.4f'); M=R[R.history=='more']
print('\nrank corr, more history'); print(M.pivot(index='features',columns='model',values='rank_corr').assign(average=lambda d:d.mean(axis=1)).sort_values('average',ascending=False).round(3).to_string())
print('\nnet of buy rule, more history'); print(M.pivot(index='features',columns='model',values='net').round(3).to_string())
print('\nrank corr, first-study history'); print(R[R.history=='less'].pivot(index='features',columns='model',values='rank_corr').assign(average=lambda d:d.mean(axis=1)).round(3).to_string())
print('\nbest 12'); print(R.sort_values('rank_corr',ascending=False).head(12).round(3).to_string())
r=np.random.default_rng(1); best=[]; X={q:T[T.q==q][cfg].rank() for q in TEST}; X={q:((x-x.mean())/x.std(ddof=0)).fillna(0).values for q,x in X.items()}; Y={q:T[T.q==q].R.rank() for q in TEST}; Y={q:((y-y.mean())/y.std(ddof=0)).values for q,y in Y.items()}
for _ in range(500): best.append(np.mean([X[q].T@r.permutation(Y[q])/len(Y[q]) for q in TEST],axis=0).max())
print('best score by luck alone: median %.3f, 95th percentile %.3f'%(np.median(best),np.quantile(best,.95)))
more=[c for c in cfg if c.endswith('more')]; picks=[]; T['nested']=np.nan; T['nested10']=np.nan; T['nested#']=np.nan; T['nested10#']=np.nan
for q in TEST:
    s=score(more,[x for x in Q if x<q][-3:]).sort_values(ascending=False); i=T.q==q; picks.append((str(q),s.index[0],round(s.iloc[0],3),round(IC.loc[s.index[0],q],3))); T.loc[i,'nested']=T.loc[i,s.index[0]]; T.loc[i,'nested#']=T.loc[i,s.index[0]+'#']
    T.loc[i,'nested10']=T.loc[i,list(s.index[:10])].rank().mean(axis=1); T.loc[i,'nested10#']=T.loc[i,[c+'#' for c in s.index[:10]]].mean(axis=1)
print(pd.DataFrame(picks,columns=['quarter','picked','earlier_score','score']).to_string()); rows=[]
P=pd.read_parquet(D+'svm.parquet'); P['rep']=pd.to_datetime(P.rep); T=T.merge(P[['s','rep','p','fixed']].rename(columns={'p':'live','fixed':'live#'}),on=['s','rep'])
Tw=T; T=T[['s','rep','en','q','m_d','spr_d','R','net','dte','checked']+[a+b for a in('live','nested','nested10') for b in('','#')]].copy()
for g,U in [('all',T),('all, checked exits',T[T.checked]),('25 stocks',T[T.s.isin(TOP25)]),('25 stocks, checked exits',T[T.checked&T.s.isin(TOP25)])]:
    for c in ['live','nested','nested10']:
        f=lambda d:qic(d,c); ci=boot(U,f,500)[0]; df=lambda d:qic(d,c)-qic(d,'live'); dc=boot(U,df,500)[0] if c!='live' else (0,0); b=buys(U,c+'#'); bc=boot(b,lambda d:d.net.mean(),1000)[0] if len(b)>4 else (np.nan,)*2; nd=lambda d:no_dte(d,c); nc=boot(U,nd,500)[0]
        rows.append((g,c,len(U),f(U),*ci,df(U),*dc,len(b),(b.net>0).mean(),b.net.mean(),*bc,nd(U),*nc))
r=pd.DataFrame(rows,columns=['group','choice','n','rank_corr','lo','hi','gain_vs_live','g_lo','g_hi','buys','win','net','n_lo','n_hi','without_dte','w_lo','w_hi']); r.to_csv('results_features_nested.csv',index=False,float_format='%.4f'); print(r.round(3).to_string()); Tw.to_parquet(D+'stage2b_test.parquet')
K=pd.read_pickle(D+'stage2c_picks.pkl'); rows=[]
for sel in ['single','no_twins','tree','stable']:
    for key,v in K.items():
        q,h,nm=key[:3]
        if h and nm==sel and len(key)==3:  # longer keys are the choices made inside cross-fitting blocks
            for j,c in enumerate(v): rows.append((sel,q,c,j+1))
K=pd.DataFrame(rows,columns=['selector','q','input','rank']); W=K.assign(top=K['rank']<=20).pivot_table(index='input',columns='selector',values='top',aggfunc='mean'); W['average']=W.mean(axis=1); W['new']=~W.index.isin(S2); W=W.sort_values('average',ascending=False); W.to_csv('results_features_picks.csv',float_format='%.3f'); print('\nshare of quarters each input makes a selector\'s top 20'); print(W.head(35).round(2).to_string())
