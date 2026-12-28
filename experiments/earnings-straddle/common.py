import os, numpy as np, pandas as pd, warnings
from scipy.stats import norm, spearmanr, rankdata
from sklearn.metrics import roc_auc_score
warnings.filterwarnings('ignore')
D='/Users/supernova/Documents/Arrakis/backend/data/options/analysis/'
import os; D=os.environ.get('STRADDLE_DATA',D)
TOP25='NFLX UNH TSLA META INTC PLTR DIS AMD UBER AMZN NVDA MSFT GOOGL AVGO MU ORCL CRM NOW DELL HOOD COIN WMT NKE CVNA BA'.split()
SEAL=pd.Timestamp('2026-07-01')
def bs(S,K,t,v):
    a=np.log(S/K)/(v*np.sqrt(t))+.5*v*np.sqrt(t); b=a-v*np.sqrt(t)
    return S*norm.cdf(a)-K*norm.cdf(b)+K*norm.cdf(-b)-S*norm.cdf(-a)
S1=['amc','lpx','rv5','rv21','rv63','rv252','pk21','r5_63','r21_63','r63_252','ret5','ret21','ret63','ldv','vsurge','maxr','h_n','h_rel','hm_rv','hmed_rv','hmax_rv','hlast_rv','hsd_rv','h_days','se_rel','vix','vixch','mon','an_n','an_disp','an_rev','an_grow','an_yld','sdisp','su_abs','su_beat','su_sd']
def load_base():
    b=pd.read_parquet(D+'base.parquet')
    for c in ['rep','en','ex','lg']: b[c]=pd.to_datetime(b[c])
    b=b[(b.nd>=60)&(b.rv63>0.003)].copy()
    b['r5_63']=b.rv5/b.rv63; b['r21_63']=b.rv21/b.rv63; b['r63_252']=b.rv63/b.rv252
    for a,c in [('hm_rv','h_mean'),('hmed_rv','h_med'),('hmax_rv','h_max'),('hlast_rv','h_last'),('hsd_rv','h_sd')]: b[a]=b[c]/b.rv63
    b['y1']=(np.expm1(b.mv_signed).abs()/b.rv63).clip(upper=20)
    for c in S1: b[c]=pd.to_numeric(b[c]).astype(float).replace([np.inf,-np.inf],np.nan)
    b['q']=b.rep.dt.to_period('Q')
    return b
S2X=['iml','im_rv','iv_l','iv_rv','term','ivrank','iv_wk','iv_mo','iv_hv','dte','sprl','pm_im','pm','hmean_im','hmed_im','hlast_im','hmax_im']
S2=S2X+['rv21','rv63','r5_63','r21_63','ret5','ret21','ldv','vsurge','h_n','h_rel','hsd_rv','se_rel','vix','vixch','amc','an_n','an_disp','an_rev','su_abs','su_beat','lpx']
def load_opt(b):
    o=pd.read_parquet(D+'opt.parquet')
    o['rep']=pd.to_datetime(o.rep); o['x']=pd.to_datetime(o.x)
    o=o.drop(columns=[c for c in o.columns if c in b.columns and c not in('s','rep')]).merge(b,on=['s','rep'])
    dt=(o.x-o.ex).dt.days/365
    obs=(o.cb+o.ca+o.pb+o.pa)/2; est=bs(o.c_x,o.k,dt,o.nv)
    o['exact']=obs.notna(); xm=obs.where(o.exact,est)
    ok=(o.spf==1)&(o.rep<SEAL)&(o.ex<SEAL)
    o['R']=(xm/o.m_d).where(ok)
    xb=(o.cb+o.pb).where(o.exact,est-o.spr_d/2).clip(lower=0)
    o['net']=(xb/(o.m_d+o.spr_d/2)-1).where(ok)
    o['short_net']=((o.m_d-o.spr_d/2)-(o.ca+o.pa).where(o.exact,est+o.spr_d/2)).div(o.m_d).where(ok)
    o['iml']=o.m_l/o.px_l; o['im_rv']=o.iml/o.rv63; o['iv_rv']=o.iv_l/(o.rv63*252**.5); o['term']=o.iv_near-o.iv_far
    o['ivrank']=(o.iv_current-o.iv_year_low)/(o.iv_year_high-o.iv_year_low); o['iv_wk']=o.iv_current/o.iv_week_ago; o['iv_mo']=o.iv_current/o.iv_month_ago; o['iv_hv']=o.iv_current/o.hv_current
    o['dte']=(o.x-o.ex).dt.days; o['sprl']=o.spr_l/o.m_l; o['sprd']=o.spr_d/o.m_d
    for a,c in [('hmean_im','h_mean'),('hmed_im','h_med'),('hlast_im','h_last'),('hmax_im','h_max')]: o[a]=o[c]/o.iml
    o['trade']=(o.sprl<=.10)&(o.sprd<=.10); o['usable']=(o.sprl<=.25)&(o.sprd<=.25)
    return o
def ic(p,y): return spearmanr(p,y)[0] if len(p)>5 and np.std(p)>0 else np.nan
def qic(d,p,y='R'):
    v=[(ic(g[p],g[y]),len(g)) for _,g in d.groupby('q') if len(g)>=10]
    v=[(a,n) for a,n in v if a==a]
    return np.average([a for a,_ in v]) if v else np.nan
def boot(d,f,n=1000,seed=7):
    r=np.random.default_rng(seed); g=[x for _,x in d.groupby('en')]; out=[]
    for _ in range(n):
        out.append(f(pd.concat([g[i] for i in r.integers(0,len(g),len(g))])))
    out=np.array(out,float); return np.nanpercentile(out,[2.5,97.5]), np.nanmean(out<=0)
def auc(y,p):
    return roc_auc_score(y,p) if len(set(y))>1 else np.nan
