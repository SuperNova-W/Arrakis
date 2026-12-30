"""Move size again with the new stock inputs. Same 2023Q1-2026Q2 test rows as stage1.py."""
from feature_sets import *; from models import make; import time,sys; from joblib import Parallel,delayed
b=stock_rows(); lab=b[b.y1.notna()]; QS=[pd.Period(f'{y}Q{q}') for y in range(2021,2027) for q in range(1,5)]
def one(q):
    st=q.start_time; tr=lab[lab.ex<st]; te=b[b.q==q]; out=te[['s','rep']].copy(); M=make(True); t=time.time()
    w=np.ones(len(tr)); sub=tr.sample(min(len(tr),20000),random_state=0); R=rankings(sub,S1N,'y1',np.ones(len(sub)))
    sets={'all':S1N,'tree40':R['tree'][:40],'stable40':R['stable'][:40]}
    pc=PC(20).fit(tr[S1N].astype(float)); A,B=pc(tr[S1N].astype(float)),pc(te[S1N].astype(float)); i=(tr.rep>=tr.rep.max()-pd.Timedelta(days=1200)).values
    for k in M:
        if q.year<2023 and k!='xgboost': continue
        for n,c in list(sets.items())+[('pca20',None)]:
            X,Z=(A,B) if c is None else (tr[c].values,te[c].values); y=tr.y1.values
            if k in('random_forest','extra_trees'): X,y=X[i],y[i]
            out[f'{k}|{n}']=M[k]().fit(X,y,None).predict(Z)
    print(q,len(tr),round(time.time()-t),'s',flush=True); return out,{(str(q),n):R[n][:40] for n in R}
if __name__=='__main__':
    r=Parallel(n_jobs=int(os.environ.get('WORKERS',4)))(delayed(one)(q) for q in QS[::-1]); P=pd.concat([x[0] for x in r]); pd.to_pickle({k:v for x in r for k,v in x[1].items()},D+'stage1b_picks.pkl'); P.to_parquet(D+'stage1b.parquet')
    old=pd.read_parquet(D+'stage1.parquet'); old['rep']=pd.to_datetime(old.rep); U=old.merge(P,on=['s','rep']).merge(b[['s','rep','ex']],on=['s','rep']); U['q']=U.rep.dt.to_period('Q'); U=U[U.y1.notna()&(U.q>='2023Q1')&U.past_average.notna()]; rows=[]
    for g,V in [('all',U),('liquid',U[U.ldv>17]),('top25',U[U.s.isin(TOP25)])]:
        for m in ['ridge','elastic_net','xgboost','lightgbm','catboost','random_forest','extra_trees','neural_net']:
            for n in ['old','all','tree40','stable40','pca20']:
                c=m if n=='old' else f'{m}|{n}'; f=lambda d:qic(d,c,'y1')-qic(d,m,'y1'); ci=boot(V,f,200)[0] if n=='all' and g!='all' else (np.nan,np.nan)
                rows.append((g,m,n,len(V),qic(V,c,'y1'),1-((V[c]-V.y1)**2).sum()/((V.constant-V.y1)**2).sum(),ci[0],ci[1]))
    R=pd.DataFrame(rows,columns=['group','model','features','n','rank_corr','r2_vs_constant','gain_lo','gain_hi']); R.to_csv('results_features_stage1.csv',index=False,float_format='%.4f')
    for g in ['all','liquid','top25']: print(g); print(R[R.group==g].pivot(index='model',columns='features',values='rank_corr').round(4).to_string()); print(R[R.group==g].pivot(index='model',columns='features',values='r2_vs_constant').round(4).to_string())
