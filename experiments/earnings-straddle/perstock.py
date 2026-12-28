"""One model per stock against one shared model, on the 25 stocks' own reports."""
from common import *; from models import W; from sklearn.linear_model import Ridge
import xgboost as xgb
b=load_base(); p=pd.read_parquet(D+'stage1.parquet'); p['rep']=pd.to_datetime(p.rep); c=open(D+'stage1_choice.txt').read().strip()
b=b.merge(p[['s','rep',c]].rename(columns={c:'shared'}),on=['s','rep']); b=b[b.s.isin(TOP25)&b.y1.notna()&b.h_rel.notna()]
F=['hm_rv','hlast_rv','r21_63','r63_252','vix','amc','ret21']; out=[]
for (s),g in b.groupby('s'):
    g=g.sort_values('rep')
    for i in range(len(g)):
        r=g.iloc[i]; tr=g[g.ex<r.lg]
        if r.q<pd.Period('2024Q1') or len(tr)<8: continue
        x=tr[F].fillna(tr[F].median()).fillna(0); mu,sd=x.mean(),x.std()+1e-9; te=((r[F].astype(float).fillna(mu)-mu)/sd).values[None]
        own=Ridge(alpha=5).fit(((x-mu)/sd).values,tr.y1).predict(te)[0]
        tree=xgb.XGBRegressor(n_estimators=50,max_depth=2,learning_rate=.1,min_child_weight=3,n_jobs=1).fit(x.values,tr.y1).predict(r[F].astype(float).values[None])[0]
        t2=tr[tr.shared.notna()]; adj=(t2.y1-t2.shared).sum()/(len(t2)+10)
        out.append((s,r.rep,r.en,r.q,r.y1,len(tr),own,tree,tr.y1.mean(),r.shared,r.shared+adj))
o=pd.DataFrame(out,columns=['s','rep','en','q','y1','n','own_linear','own_xgboost','own_average','shared','shared_adjusted']); rows=[]
for m in ['own_linear','own_xgboost','own_average','shared','shared_adjusted']:
    ci,_=boot(o,lambda d:((d.own_average-d.y1)**2-(d[m]-d.y1)**2).mean(),500)
    rows.append((m,len(o),o.n.median(),ic(o[m],o.y1),((o[m]-o.y1)**2).mean()**.5,(o[m]-o.y1).abs().mean(),ci[0],ci[1]))
R=pd.DataFrame(rows,columns=['model','n','median_train','rank_corr','rmse','mae','mse_gain_vs_own_avg_lo','hi']); R.to_csv('results_perstock.csv',index=False,float_format='%.4f'); print(R.round(3).to_string())
