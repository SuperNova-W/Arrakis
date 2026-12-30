"""The 25 separate models again, on the new inputs: each stock learns only from its own past reports. Same 245 test reports as perstock.py."""
from feature_sets import *; from sklearn.linear_model import Ridge; from sklearn.svm import SVR; from sklearn.decomposition import PCA; import xgboost as xgb
b=stock_rows(); p=pd.read_parquet(D+'stage1.parquet'); p2=pd.read_parquet(D+'stage1b.parquet')
for d in (p,p2): d['rep']=pd.to_datetime(d.rep)
b=b.merge(p[['s','rep','xgboost']].rename(columns={'xgboost':'shared_old'}),on=['s','rep']).merge(p2[['s','rep','xgboost|all']].rename(columns={'xgboost|all':'shared_new'}),on=['s','rep'],how='left')
O=['hm_rv','hlast_rv','r21_63','r63_252','vix','amc','ret21']; picks=pd.read_pickle(D+'stage1b_picks.pkl')
A=b[b.s.isin(TOP25)&b.y1.notna()&b.h_rel.notna()]; ref=b[b.y1.notna()]; out=[]
for q in sorted(A.q.unique()):
    if q<pd.Period('2024Q1'): continue
    big=ref[ref.ex<q.start_time].sample(20000,random_state=0,replace=False); sc=PC(8).fit(big[S1N].astype(float)); top=picks[(str(q),'tree')][:8]  # inputs and PCA learned from all stocks, model from one
    for s,g in A.groupby('s'):
        for _,r in g[g.q==q].iterrows():
            tr=g[g.ex<r.lg]
            if len(tr)<8: continue
            d=dict(s=s,rep=r.rep,en=r.en,q=q,y1=r.y1,n=len(tr),own_average=tr.y1.mean(),shared_old=r.shared_old,shared_new=r.shared_new); te=r.to_frame().T
            for nm,c in {'old':O,'top8':top}.items():
                x=tr[c].astype(float); md=x.median(); x=x.fillna(md).fillna(0); z=te[c].astype(float).fillna(md).fillna(0); mu,sd=x.mean(),x.std()+1e-9; X,Z=((x-mu)/sd).values,((z-mu)/sd).clip(-3,3).values
                d['ridge|'+nm]=Ridge(alpha=5).fit(X,tr.y1).predict(Z)[0]; d['svm|'+nm]=SVR(C=.5).fit(X,tr.y1).predict(Z)[0]; d['xgboost|'+nm]=xgb.XGBRegressor(n_estimators=50,max_depth=2,learning_rate=.1,min_child_weight=3,n_jobs=1).fit(X,tr.y1).predict(Z)[0]
            X,Z=sc(tr[S1N].astype(float)),sc(te[S1N].astype(float)); mu,sd=X.mean(0),X.std(0)+1e-9; X,Z=(X-mu)/sd,((Z-mu)/sd).clip(-3,3)
            d['ridge|pca8']=Ridge(alpha=5).fit(X,tr.y1).predict(Z)[0]; d['svm|pca8']=SVR(C=.5).fit(X,tr.y1).predict(Z)[0]; d['xgboost|pca8']=xgb.XGBRegressor(n_estimators=50,max_depth=2,learning_rate=.1,min_child_weight=3,n_jobs=1).fit(X,tr.y1).predict(Z)[0]; out.append(d)
o=pd.DataFrame(out); o.to_parquet(D+'perstock2.parquet'); ms=[c for c in o.columns if c not in('s','rep','en','q','y1','n')]
R=pd.DataFrame([(m,len(o),ic(o[m],o.y1),((o[m]-o.y1)**2).mean()**.5,(o[m]-o.y1).abs().mean()) for m in ms],columns=['model','n','rank_corr','rmse','mae']).sort_values('rank_corr',ascending=False); print(R.round(3).to_string()); R.to_csv('results_features_perstock.csv',index=False,float_format='%.4f')
g=o.groupby('s').apply(lambda d:pd.Series({'n':len(d),**{m:(d[m]-d.y1).abs().mean() for m in ms}})); own=[m for m in ms if '|' in m]; g['best_own']=g[own].min(axis=1); g['which']=g[own].idxmin(axis=1)
print(g[['n','own_average','best_own','which','shared_old','shared_new']].round(2).to_string()); print('stocks where shared_new has the lower error than own average',int((g.shared_new<g.own_average).sum()),'; than each own model:',{m:int((g.shared_new<g[m]).sum()) for m in own}); g.to_csv('results_features_perstock_by_stock.csv',float_format='%.4f')
