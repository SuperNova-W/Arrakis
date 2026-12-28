import os; os.environ['TABPFN_DISABLE_TELEMETRY']='1'
import numpy as np
from sklearn.pipeline import make_pipeline
from sklearn.impute import SimpleImputer
from sklearn.preprocessing import QuantileTransformer
from sklearn.linear_model import Ridge, ElasticNet, HuberRegressor
from sklearn.ensemble import RandomForestRegressor, ExtraTreesRegressor
from sklearn.neural_network import MLPRegressor
from sklearn.svm import SVR
from sklearn.neighbors import KNeighborsRegressor
import xgboost as xgb, lightgbm as lgb, catboost as cb
def prep(): return [SimpleImputer(strategy='median'),QuantileTransformer(output_distribution='normal',n_quantiles=200)]
class W:  # passes sample weights to the last pipeline step
    def __init__(s,m): s.p=make_pipeline(*prep(),m); s.k=s.p.steps[-1][0]+'__sample_weight'
    def fit(s,X,y,w=None):
        try: s.p.fit(X,y,**{s.k:w})
        except TypeError: s.p.fit(X,y)
        return s
    def predict(s,X): return s.p.predict(X)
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
     'neural_net':lambda:W(MLPRegressor(hidden_layer_sizes=(32,16),alpha=3.,early_stopping=True,max_iter=200,random_state=0)),
    }
    if not big:
        m['svm']=lambda:W(SVR(C=.1,epsilon=.1)); m['nearest_neighbors']=lambda:W(KNeighborsRegressor(60))
        m['tabpfn']=lambda:TP()
    return m
class TP:
    def fit(s,X,y,w=None):
        from tabpfn import TabPFNRegressor
        from tabpfn.constants import ModelVersion
        s.m=TabPFNRegressor.create_default_for_version(ModelVersion.V2,device='mps',random_state=0); s.m.fit(np.asarray(X,float),np.asarray(y,float)); return s
    def predict(s,X): return s.m.predict(np.asarray(X,float))
