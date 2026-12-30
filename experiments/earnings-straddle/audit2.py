"""Second part of the audit: like-for-like comparisons and estimated exits. `net` already includes commission."""
from feature_sets import *
P=pd.read_parquet(D+'svm.parquet'); P=P[P.trade].copy(); P['rep']=pd.to_datetime(P.rep); T=pd.read_parquet(D+'stage2b_test.parquet'); T['rep']=pd.to_datetime(T.rep)
P=P.merge(T[['s','rep','nested','nested#','svm|old|more#','svm|all|more#','svm|pca20|more#']],on=['s','rep']); P['nf']=P.net; P['q']=P.rep.dt.to_period('Q').astype(str)
buy=buys
print('A after commission'); r=[]
for k in ['fixed','nested#','svm|old|more#','svm|all|more#','svm|pca20|more#']: b=buy(P,k); ci=boot(b,lambda d:d.nf.mean(),1000)[0]; r.append((k,len(b),(b.nf>0).mean(),b.nf.mean(),*ci))
print(pd.DataFrame(r,columns=['rule','buys','win','net','lo','hi']).round(3).to_string())
g=lambda d:buy(d,'fixed').nf.mean()-d.nf.mean(); print('B svm buys minus buying everything',round(g(P),4),boot(P,g,1000)[0].round(4)); g2=lambda d:buy(d,'nested#').nf.mean()-buy(d,'fixed').nf.mean(); print('  nested minus svm',round(g2(P),4),boot(P,g2,1000)[0].round(4))
b=buy(P,'fixed'); r=np.random.default_rng(0); print('  days to expiry: svm buys',b.dte.median(),'all',P.dte.median()); m=[]
for _ in range(1000):  # random picks with the same mix of days to expiry
    P['bin']=pd.cut(P.dte,[-1,7,14,21,30,60]); m.append(np.mean([P[P.bin==k].nf.sample(n,random_state=int(r.integers(1e9)),replace=True).mean()*n for k,n in b.assign(bin=pd.cut(b.dte,[-1,7,14,21,30,60])).bin.value_counts().items() if n>0])/len(b)*sum(b.assign(bin=pd.cut(b.dte,[-1,7,14,21,30,60])).bin.value_counts()>0))
print('  random picks with the same expiry mix',round(np.mean(m),4),'share at least as good as svm',np.mean(np.array(m)>=b.nf.mean()))
E1=P[P.checked]; print('C without the',int((~P.checked).sum()),'unchecked exits: n',len(E1),'svm score',round(qic(E1,'p'),3),boot(E1,lambda d:qic(d,'p'),300)[0].round(3),'buys',len(buys(E1,'fixed')),round(buys(E1,'fixed').net.mean(),4),'all',round(E1.net.mean(),4),'; the unchecked ones: mean',round(P[~P.checked].net.mean(),4)); E2=P[P.exact.astype(bool)]; print('  real exits only: n',len(E2),'svm score',round(qic(E2,'p'),3),'buys',len(buys(E2,'fixed')),round(buys(E2,'fixed').net.mean(),4),'all',round(E2.net.mean(),4))
print('D neural net over 12 random starts: see results_neural_net_seeds.csv. Tree models over 8 starts (ridge, SVM and nearest neighbours have none):')
from models import make; I=pd.read_parquet(D+'stage2_inputs.parquet'); lab=I[I.R.notna()].copy(); lab['q']=pd.to_datetime(lab.rep).dt.to_period('Q'); QS=[pd.Period(x) for x in ['2025Q1','2025Q2','2025Q3','2025Q4','2026Q1','2026Q2']]
for k in ['xgboost','lightgbm','catboost','random_forest','extra_trees']:
    v=[]
    for seed in range(8):
        o=[]
        for q in QS:
            tr=lab[lab.ex<q.start_time]; te=lab[(lab.q==q)&lab.trade].copy(); m=make(False)[k](); (m.p[-1] if hasattr(m,'p') else m.m).set_params(**({'random_seed':seed} if k=='catboost' else {'random_state':seed})); te['z']=m.fit(tr[S2].values,tr.yR.values,wt(tr)).predict(te[S2].values); o.append(te)
        v.append(qic(pd.concat(o),'z'))
    print('  ',k,'mean',round(np.mean(v),3),'range',round(min(v),3),round(max(v),3),flush=True)
a=pd.read_parquet(D+'stage1.parquet'); n=pd.read_parquet(D+'stage1b.parquet')
for d in(a,n): d['rep']=pd.to_datetime(d.rep)
U=a.merge(n[['s','rep','xgboost|all','lightgbm|all']],on=['s','rep']); U['q']=U.rep.dt.to_period('Q'); U=U[U.y1.notna()&(U.q>='2023Q1')&U.past_average.notna()][['s','rep','en','q','y1','xgboost','xgboost|all']]
f=lambda d:qic(d,'xgboost|all','y1')-qic(d,'xgboost','y1'); print('E step 1 gain, all stocks',round(f(U),4),boot(U,f,200)[0].round(4)); V=U[U.s.isin(TOP25)]; print('  the 25',len(V),round(f(V),4),boot(V,f,300)[0].round(4))
Z=pd.read_csv('results_features_stage2.csv'); Z=Z[(Z.history=='more')&Z.features.isin(['old','all'])].pivot(index='model',columns='features',values='rank_corr'); cs=[]
for m_ in Z.index:
    x=T[['s','rep','en','q','R']+[f'{m_}|old|more',f'{m_}|all|more']]; h=lambda d:qic(d,f'{m_}|all|more')-qic(d,f'{m_}|old|more'); ci=boot(x,h,200)[0]; cs.append((m_,h(x),*ci))
print('F step 2 gain from new inputs'); print(pd.DataFrame(cs,columns=['model','gain','lo','hi']).round(3).to_string())
