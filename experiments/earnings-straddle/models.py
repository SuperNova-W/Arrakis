import os; os.environ['TABPFN_DISABLE_TELEMETRY']='1'
import numpy as np
from sklearn.pipeline import make_pipeline
from sklearn.impute import SimpleImputer
from sklearn.preprocessing import QuantileTransformer
from sklearn.linear_model import Ridge, ElasticNet, HuberRegressor
from sklearn.ensemble import RandomForestRegressor, ExtraTreesRegressor
from sklearn.neural_network import MLPRegressor
from sklearn.svm import SVR
from sklearn.neighbors import NearestNeighbors
from sklearn.base import BaseEstimator, RegressorMixin
import xgboost as xgb, lightgbm as lgb, catboost as cb
def prep(): return [SimpleImputer(strategy='median'),QuantileTransformer(output_distribution='normal',n_quantiles=200)]
class NN(RegressorMixin,BaseEstimator):  # average of several networks: a single random start is mostly luck
    def __init__(s,seeds=12): s.seeds=seeds
    def fit(s,X,y,sample_weight=None): s.nets_=[MLPRegressor(hidden_layer_sizes=(32,16),alpha=3.,early_stopping=True,max_iter=200,random_state=i).fit(X,y,sample_weight=sample_weight) for i in range(s.seeds)]; return s
    def each(s,X): return np.column_stack([m.predict(X) for m in s.nets_])
    def predict(s,X): return s.each(X).mean(axis=1)
class KNN(RegressorMixin,BaseEstimator):  # scikit-learn's version cannot take training weights
    def __init__(s,k=60): s.k=k
    def fit(s,X,y,sample_weight=None): s.nn_=NearestNeighbors(n_neighbors=s.k).fit(X); s.y_=np.asarray(y,float); s.w_=np.ones(len(s.y_)) if sample_weight is None else np.asarray(sample_weight,float); return s
    def predict(s,X): i=s.nn_.kneighbors(X,return_distance=False); return (s.w_[i]*s.y_[i]).sum(1)/s.w_[i].sum(1)
class W:  # passes sample weights to the last pipeline step; a model that cannot take them fails
    def __init__(s,m): s.p=make_pipeline(*prep(),m); s.k=s.p.steps[-1][0]+'__sample_weight'
    def fit(s,X,y,w=None):
        s.p.fit(X,y,**{s.k:w}); return s
    def predict(s,X): return s.p.predict(X)
    def each(s,X): return s.p[-1].each(s.p[:-1].transform(X))
class T:
    def __init__(s,m): s.m=m
    def fit(s,X,y,w=None): s.m.fit(X,y,sample_weight=w); return s
    def predict(s,X): return s.m.predict(X)
J=int(os.environ.get('JOBS',8))
def make(big=False):
    n=600 if big else 200; lf=100 if big else 30
    m={'ridge':lambda:W(Ridge(alpha=300 if not big else 100)),
     'elastic_net':lambda:W(ElasticNet(alpha=.01,l1_ratio=.5)),
     'xgboost':lambda:T(xgb.XGBRegressor(n_estimators=n,max_depth=3 if not big else 5,learning_rate=.03,subsample=.7,colsample_bytree=.5,min_child_weight=lf,reg_lambda=10,n_jobs=J)),
     'lightgbm':lambda:T(lgb.LGBMRegressor(n_estimators=n,num_leaves=7 if not big else 31,learning_rate=.03,subsample=.7,subsample_freq=1,colsample_bytree=.5,min_child_samples=lf,reg_lambda=10,verbose=-1,n_jobs=J)),
     'catboost':lambda:T(cb.CatBoostRegressor(iterations=n,depth=4 if not big else 6,learning_rate=.04,l2_leaf_reg=10,verbose=0,allow_writing_files=False,thread_count=J,random_seed=0)),
     'random_forest':lambda:W(RandomForestRegressor(150 if big else 300,min_samples_leaf=lf//2,max_features=.33,max_samples=.3 if big else None,bootstrap=True,n_jobs=J,random_state=0)),
     'extra_trees':lambda:W(ExtraTreesRegressor(150 if big else 300,min_samples_leaf=lf//2,max_features=.33,max_samples=.3 if big else None,bootstrap=True,n_jobs=J,random_state=0)),
     'neural_net':lambda:W(NN(5 if big else 12)),
    }
    if not big:
        m['svm']=lambda:W(SVR(C=.1,epsilon=.1)); m['nearest_neighbors']=lambda:W(KNN(60))
        m['tabpfn']=lambda:TP()
    return m
class TP:
    def fit(s,X,y,w=None):
        from tabpfn import TabPFNRegressor
        from tabpfn.constants import ModelVersion
        s.m=TabPFNRegressor.create_default_for_version(ModelVersion.V2,device='mps',random_state=0); s.m.fit(np.asarray(X,float),np.asarray(y,float)); return s
    def predict(s,X): return s.m.predict(np.asarray(X,float))
