"""Scale-sensitive models again, with every input given equal weight. See the scaling repair in PROTOCOL.md."""
import feature_sets as fs; from sklearn.preprocessing import FunctionTransformer,StandardScaler
def cap(X): return np.clip(X,-3,3)
from feature_sets import *
def fair(): return make_pipeline(SimpleImputer(strategy='median',keep_empty_features=True),QuantileTransformer(output_distribution='normal',n_quantiles=200),FunctionTransformer(cap),StandardScaler())
import stage2b as z; from sklearn.linear_model import Ridge; from sklearn.svm import SVR; from sklearn.neural_network import MLPRegressor; from sklearn.neighbors import KNeighborsRegressor; from joblib import Parallel,delayed; import time
MK={'ridge':lambda:Ridge(alpha=300),'elastic_net':lambda:ElasticNet(alpha=.01,l1_ratio=.5),'svm':lambda:SVR(C=.1,epsilon=.1),'neural_net':lambda:MLPRegressor(hidden_layer_sizes=(32,16),alpha=3.,early_stopping=True,max_iter=200,random_state=0),'nearest_neighbors':lambda:KNeighborsRegressor(60)}
def one(q):
    fs.scaler=fair  # set here: worker processes import the module afresh
    t=time.time(); tr=z.lab[z.lab.known<q.start_time]; te=z.lab[(z.lab.q==q)&(z.lab.main if q in z.TEST else True)]; w=wt(tr); y=tr.yF.values; R=fs.rankings(tr,z.N,'yF',w); out=te[['s','rep']].copy()
    S={'old':S2,'all':z.N,'literature':z.sw(LIT),'technical':TECH,**{f'{n}{k}':R[n][:k] for n in R for k in(10,20,40)}}; X={}
    for n,c in S.items(): f=fs.scaler().fit(tr[c].values); X[n]=(f.transform(tr[c].values),f.transform(te[c].values))
    for k in(5,10,20,40):
        f=make_pipeline(fs.scaler(),PCA(k,random_state=0)).fit(tr[z.N].values); P=f.transform(tr[z.N].values); X[f'pca{k}']=(P/P.std(0),f.transform(te[z.N].values)/P.std(0)); s=P[:,0].std(); X[f'pcaraw{k}']=(P/s,f.transform(te[z.N].values)/s)
    for n,(a,b) in X.items():
        for m,mk in MK.items():
            try: g=mk().fit(a,y,sample_weight=w)
            except TypeError: g=mk().fit(a,y)
            out[f'{m}|{n}-fair|more']=g.predict(b)
    print(q,round(time.time()-t),'s',flush=True); return out,{(str(q),True,n):R[n] for n in R}
if __name__=='__main__':
    r=Parallel(n_jobs=4)(delayed(one)(q) for q in z.QS); pd.concat([x[0] for x in r]).to_parquet(D+'stage2c.parquet'); pd.to_pickle({k:v for x in r for k,v in x[1].items()},D+'stage2c_picks.pkl')
