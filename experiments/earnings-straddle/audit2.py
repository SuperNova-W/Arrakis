"""Second part of the audit: like-for-like comparisons, seeds, commission and estimated exits."""
from feature_sets import *; from models import W
from sklearn.neural_network import MLPRegressor
fee=.026; P=pd.read_parquet(D+'svm.parquet'); P=P[P.trade].copy(); P['rep']=pd.to_datetime(P.rep); T=pd.read_parquet(D+'stage2b_test.parquet'); T['rep']=pd.to_datetime(T.rep)
P=P.merge(T[['s','rep','nested','nested#','svm|old|more#','svm|all|more#','svm|pca20|more#']],on=['s','rep']); c=P.m_d+P.spr_d/2; P['nf']=P.net-fee/c; P['q']=P.rep.dt.to_period('Q').astype(str)
buy=lambda d,k:d[d[k]*d.m_d-d.spr_d/2>(d.m_d+d.spr_d/2)*1.02]
print('A after commission'); r=[]
for k in ['fixed','nested#','svm|old|more#','svm|all|more#','svm|pca20|more#']: b=buy(P,k); ci=boot(b,lambda d:d.nf.mean(),1000)[0]; r.append((k,len(b),(b.nf>0).mean(),b.nf.mean(),*ci))
print(pd.DataFrame(r,columns=['rule','buys','win','net','lo','hi']).round(3).to_string())
g=lambda d:buy(d,'fixed').nf.mean()-d.nf.mean(); print('B svm buys minus buying everything',round(g(P),4),boot(P,g,1000)[0].round(4)); g2=lambda d:buy(d,'nested#').nf.mean()-buy(d,'fixed').nf.mean(); print('  nested minus svm',round(g2(P),4),boot(P,g2,1000)[0].round(4))
b=buy(P,'fixed'); r=np.random.default_rng(0); print('  days to expiry: svm buys',b.dte.median(),'all',P.dte.median()); m=[]
for _ in range(1000):  # random picks with the same mix of days to expiry
    P['bin']=pd.cut(P.dte,[-1,7,14,21,30,60]); m.append(np.mean([P[P.bin==k].nf.sample(n,random_state=int(r.integers(1e9)),replace=True).mean()*n for k,n in b.assign(bin=pd.cut(b.dte,[-1,7,14,21,30,60])).bin.value_counts().items() if n>0])/len(b)*sum(b.assign(bin=pd.cut(b.dte,[-1,7,14,21,30,60])).bin.value_counts()>0))
print('  random picks with the same expiry mix',round(np.mean(m),4),'share at least as good as svm',np.mean(np.array(m)>=b.nf.mean()))
E1=P[P.exact.astype(bool)]; print('C real exits only: n',len(E1),'svm score',round(qic(E1,'p'),3),boot(E1,lambda d:qic(d,'p'),300)[0].round(3),'buys',len(buy(E1,'fixed')),round(buy(E1,'fixed').nf.mean(),4),'all',round(E1.nf.mean(),4),'estimated exits: mean',round(P[~P.exact.astype(bool)].nf.mean(),4))
I=pd.read_parquet(D+'stage2_inputs.parquet'); I['rep']=pd.to_datetime(I.rep); lab=I[I.R.notna()].copy(); lab['q']=lab.rep.dt.to_period('Q'); QS=[pd.Period(x) for x in ['2025Q1','2025Q2','2025Q3','2025Q4','2026Q1','2026Q2']]; s=[]
for seed in range(12):
    o=[]
    for q in QS: tr=lab[lab.ex<q.start_time]; te=lab[(lab.q==q)&lab.trade].copy(); te['z']=W(MLPRegressor(hidden_layer_sizes=(32,16),alpha=3.,early_stopping=True,max_iter=200,random_state=seed)).fit(tr[S2].values,tr.yR.values,wt(tr)).predict(te[S2].values); o.append(te)
    o=pd.concat(o); k=o[o.z*o.m_d-o.spr_d/2>(o.m_d+o.spr_d/2)*1.02]; s.append((qic(o,'z'),len(k),k.net.mean()))
s=np.array(s); print('D neural net over 12 random starts: score mean',s[:,0].mean().round(3),'range',s[:,0].min().round(3),s[:,0].max().round(3),'net',s[:,2].min().round(3),s[:,2].max().round(3))
a=pd.read_parquet(D+'stage1.parquet'); n=pd.read_parquet(D+'stage1b.parquet')
for d in(a,n): d['rep']=pd.to_datetime(d.rep)
U=a.merge(n[['s','rep','xgboost|all','lightgbm|all']],on=['s','rep']); U['q']=U.rep.dt.to_period('Q'); U=U[U.y1.notna()&(U.q>='2023Q1')&U.past_average.notna()][['s','rep','en','q','y1','xgboost','xgboost|all']]
f=lambda d:qic(d,'xgboost|all','y1')-qic(d,'xgboost','y1'); print('E step 1 gain, all stocks',round(f(U),4),boot(U,f,200)[0].round(4)); V=U[U.s.isin(TOP25)]; print('  the 25',len(V),round(f(V),4),boot(V,f,300)[0].round(4))
Z=pd.read_csv('results_features_stage2.csv'); Z=Z[(Z.history=='more')&Z.features.isin(['old','all'])].pivot(index='model',columns='features',values='rank_corr'); cs=[]
for m_ in Z.index:
    x=T[['s','rep','en','q','R']+[f'{m_}|old|more',f'{m_}|all|more']]; h=lambda d:qic(d,f'{m_}|all|more')-qic(d,f'{m_}|old|more'); ci=boot(x,h,200)[0]; cs.append((m_,h(x),*ci))
print('F step 2 gain from new inputs'); print(pd.DataFrame(cs,columns=['model','gain','lo','hi']).round(3).to_string())
