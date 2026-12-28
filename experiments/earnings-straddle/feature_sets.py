"""Second feature round: candidate inputs, extra training history, and selectors fitted on training rows only."""
from common import *
from sklearn.impute import SimpleImputer
from sklearn.preprocessing import QuantileTransformer
from sklearn.pipeline import make_pipeline
from sklearn.decomposition import PCA
from sklearn.linear_model import ElasticNet
F=pd.read_parquet(D+'f2_stock.parquet'); F['rep']=pd.to_datetime(F.rep); STOCK=[c for c in F.columns if c not in('s','rep')]
S1N=S1+STOCK
TECH=['ma5','ma10','ma20','ma50','ma200','x5_20','x20_50','x50_200','macd','macd_h','rsi','boll','bollw','stoch','hi52','lo52','rng52','atr_n','atr_r','r1n','r10n','r126','r252','vol_tr','upvol']
OPT=['skew','fly','skew_w','fly_w','pc_iv','slope','slope_r','ern_iv','ern_rv','ern_hist','fwd_iv','rv_iv20','rv_iv252','rv_iv126','ivz','ivrank2','iv3c','iv7c','iv14c','iv30c','vov30','iv_mkt','iv_vix','spr_all','nk','nexp','om_mean_se']
LIT=['ku252','jumps','su_sd','ldv','lpx','an_n','amihud','im_rv','iv_rv','rv_iv252','slope','slope_r','om_mean','om_last','om_win','vov30','idio','ern_iv','ern_hist','hmean_im','hsd_rv','h_kurt','skew','fly','se_om','iv7c','pm_im','spr_all','dte','vix']
ALL=list(dict.fromkeys(S2+S1+STOCK+OPT))
def ivol(S,K,t,m):  # volatility that reproduces a straddle price
    lo,hi=np.full(len(m),.02),np.full(len(m),6.)
    for _ in range(50):
        v=(lo+hi)/2; up=bs(S,K,t,v)<m; lo=np.where(up,v,lo); hi=np.where(up,hi,v)
    return np.where((v<.03)|(v>5.9),np.nan,v)
def after():  # vendor volatilities are often wrong for thin options, so use prices of the at-the-money pair (exit_quotes.sql)
    a=pd.read_parquet(D+'f2_after.parquet')
    for c in ['rep','d','x']: a[c]=pd.to_datetime(a[c])
    t=(a.x-a.d).dt.days/365; a=a[t>0].copy(); a['av']=ivol(a.s2.values,a.k2.values,t[t>0].values,a.m2.values); a=a[a.av.notna()]
    return a.sort_values('d').drop_duplicates(['s','rep'])[['s','rep','av','d']].rename(columns={'d':'ad'})
def stock_rows():
    b=load_base().merge(F,on=['s','rep'],how='left')
    for c in STOCK: b[c]=pd.to_numeric(b[c]).astype(float).replace([np.inf,-np.inf],np.nan)
    return b
def load2(new_s1):
    """Rows for stage 2. `main` marks rows of the first study; their outcome and old inputs are unchanged."""
    b=stock_rows(); g=pd.read_parquet(D+'f2_opt.parquet').drop(columns=['av','ad'])
    for c in ['rep','en','ex','lg','sn','x']: g[c]=pd.to_datetime(g[c])
    g=g.merge(after(),on=['s','rep'],how='left')
    o=g.merge(b.drop(columns=['en','ex','lg']),on=['s','rep']).merge(new_s1,on=['s','rep'],how='left')
    main=pd.read_parquet(D+'stage2_inputs.parquet'); main['rep']=pd.to_datetime(main.rep)
    o['iml']=o.m_l/o.px_sn; o['im_rv']=o.iml/o.rv63; yr=252**.5; o['iv_rv']=o.iv_l/(o.rv63*yr); o['term']=o.i1-o.i2
    o['ivrank']=(o.iv_now-o.ivmin)/(o.ivmax-o.ivmin); o['iv_wk']=o.iv_now/o.iv7; o['iv_mo']=o.iv_now/o.iv30; o['iv_hv']=o.iv_now/(o.rv21*yr)
    o['dte']=(o.x-o.ex).dt.days; o['sprl']=o.spr_l/o.m_l; o['sprd']=o.spr_d/o.m_d
    for a,c in [('hmean_im','h_mean'),('hmed_im','h_med'),('hlast_im','h_last'),('hmax_im','h_max')]: o[a]=o[c]/o.iml
    o['pm']=o.pm1n*o.rv63; o['pm_im']=o.pm/o.iml
    obs=o.xm; est=np.maximum(bs(o.c_x,o.k,(o.x-o.ex).dt.days/365,o.av),(o.c_x-o.k).abs()).where(o.av.notna()); ok=~o.split&(o.rep<SEAL)&(o.ex<SEAL)
    o['R']=(obs.where(obs.notna(),est)/o.m_d).where(ok); o['known']=o.ex.where(obs.notna(),o.ad); o['R_fix']=o.R
    k=['s','rep']; keep=['R','net','short_net','trade','exact','yR']+S2; m=main.set_index(k); m=m[m.R.notna()]; o=o.set_index(k); i=m.index.intersection(o.index); o['main']=False; o.loc[i,'main']=True
    for c in ['net','short_net','exact']: o[c]=np.nan
    o['pm_new'],o['pm_im_new']=o.pm,o.pm_im
    for c in ['R','net','short_net','exact']+S2: o.loc[i,c]=m.loc[i,c].astype(float)
    o['known']=o.known.fillna(o.ex); o['pm'],o['pm_im']=o.pm.where(o.main,o.pm_new),o.pm_im.where(o.main,o.pm_im_new); o=o.reset_index()
    o['yR']=o.R.clip(upper=3); o['yF']=o.R_fix.where(o.R_fix.notna(),o.R).clip(upper=3); o['trade']=(o.sprl<=.1)&(o.sprd<=.1); o=o[(o.sprl<=.25)&(o.sprd<=.25)].copy()
    # new option inputs; ern_* removes ordinary daily volatility to leave the move priced for the report itself
    t1,t2=o.t1/365,o.t2/365; o['slope']=o.i2-o.i1; o['slope_r']=o.i2/o.i1; jv=(o.i1**2-o.i2**2)/(1/t1-1/t2); o['ern_iv']=np.sqrt(jv.clip(lower=0)); o['fwd_iv']=np.sqrt(((o.i2**2*t2-o.i1**2*t1)/(t2-t1)).clip(lower=0))/(o.rv63*yr)
    o['ern_rv']=o.ern_iv/o.rv63; o['ern_hist']=o.ern_iv/(o.h_mean*1.2533)
    o['rv_iv20']=o.rv21*yr/o.iv_l; o['rv_iv126']=o.v126*yr/o.iv_l; o['rv_iv252']=o.rv252*yr/o.iv_l; o['ivz']=(o.iv_now-o.iva)/o.ivs; o['ivrank2']=(o.iv_now-o.ivmin)/(o.ivmax-o.ivmin)
    for n in (3,7,14,30): o[f'iv{n}c']=np.log(o.iv_now/o[f'iv{n}'])
    o['iv_mkt']=o.iv_now/o.miv; o['iv_vix']=o.iv_now*100/o.vix; o['om_mean_se']=o.om_mean/o.se_om
    for c in ALL: o[c]=pd.to_numeric(o[c]).astype(float).replace([np.inf,-np.inf],np.nan)
    o['q']=o.rep.dt.to_period('Q'); return o.sort_values(['en','s']).reset_index(drop=True)
def scaler(): return make_pipeline(SimpleImputer(strategy='median',keep_empty_features=True),QuantileTransformer(output_distribution='normal',n_quantiles=200))
wt=lambda d:(1/(1+(d.sprl/.10)**2)).values
def rankings(tr,cols,y,w,seed=0):
    """Four orderings of the inputs, best first. Uses training rows only."""
    import catboost as cb
    X=pd.DataFrame(scaler().fit_transform(tr[cols].astype(float)),columns=cols,index=tr.index); Y=tr[y]; out={}
    ics=[]
    for _,g in tr.groupby('q'):
        if len(g)>=60: ics.append(X.loc[g.index].corrwith(Y.loc[g.index].rank())*np.sqrt(len(g)))
    s=(pd.concat(ics,axis=1).sum(axis=1)/np.sqrt(len(tr))).abs().fillna(0).sort_values(ascending=False); out['single']=list(s.index)
    C=X.corr().abs(); keep=[]
    for c in s.index:
        if all(C.loc[c,k]<.7 for k in keep): keep.append(c)
    out['no_twins']=keep+[c for c in s.index if c not in keep]
    m=cb.CatBoostRegressor(iterations=300,depth=4,learning_rate=.04,l2_leaf_reg=10,verbose=0,allow_writing_files=False,thread_count=int(os.environ.get('JOBS',8)),random_seed=seed).fit(tr[cols].astype(float),Y,sample_weight=w)
    out['tree']=[cols[i] for i in np.argsort(-m.feature_importances_)]
    r=np.random.default_rng(seed); days=tr.en.unique(); n=np.zeros(len(cols)); a=np.zeros(len(cols)); sd=Y.std(); Z=X.values
    for _ in range(40):
        i=tr.en.isin(r.choice(days,len(days)//2,replace=False)).values; c=np.abs(ElasticNet(alpha=.04*sd,l1_ratio=.7,max_iter=3000).fit(Z[i],Y.values[i]-Y.values[i].mean(),sample_weight=w[i]).coef_); n+=c>1e-9; a+=c
    out['stable']=[cols[i] for i in np.lexsort((-a,-n))]; return out
class PC:
    def __init__(s,k): s.p=make_pipeline(scaler(),PCA(k,random_state=0))
    def fit(s,X): s.p.fit(X); return s
    def __call__(s,X): return s.p.transform(X)
