import os, numpy as np, pandas as pd, warnings
from scipy.stats import norm, spearmanr, rankdata
from sklearn.metrics import roc_auc_score
warnings.filterwarnings('ignore')
D='/Users/supernova/Documents/Arrakis/backend/data/options/analysis/'
import os; D=os.environ.get('STRADDLE_DATA',D)
TOP25='NFLX UNH TSLA META INTC PLTR DIS AMD UBER AMZN NVDA MSFT GOOGL AVGO MU ORCL CRM NOW DELL HOOD COIN WMT NKE CVNA BA'.split()
SEAL=pd.Timestamp('2026-07-01')
FEE=.65; ROUND_TRIP=4*FEE/100  # a call and a put, bought and sold, in dollars a share; same as Settings::fee_per_leg in the C++ bot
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
def ivol(S,K,t,m):  # volatility that reproduces a straddle price
    lo,hi=np.full(len(m),.02),np.full(len(m),6.)
    for _ in range(50):
        v=(lo+hi)/2; up=bs(S,K,t,v)<m; lo=np.where(up,v,lo); hi=np.where(up,hi,v)
    return np.where((v<.03)|(v>5.9),np.nan,v)
def after():  # vendor volatilities are often wrong for thin options, so use prices of the at-the-money pair (exit_quotes.sql)
    a=pd.read_parquet(D+'f2_after.parquet')
    for c in ['rep','d','x']: a[c]=pd.to_datetime(a[c])
    t=(a.x-a.d).dt.days/365; a=a[t>0].copy(); a['av']=ivol(a.s2.values,a.k2.values,t[t>0].values,a.m2.values); a=a[a.av.notna()]
    return a.sort_values('d').drop_duplicates(['s','rep'])[['s','rep','x','av','d']].rename(columns={'d':'ad','x':'ax'})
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
    ask=o.m_d+o.spr_d/2; o['net']=((xb-ROUND_TRIP)/ask-1).where(ok)  # after spread and commission
    o['short_net']=((o.m_d-o.spr_d/2)-(o.ca+o.pa).where(o.exact,est+o.spr_d/2)-ROUND_TRIP).div(o.m_d).where(ok)
    # a second estimate of missing exits, from pair quotes of the same expiry; `checked` is false when there is none
    o=o.merge(after(),on=['s','rep'],how='left'); same=o.ax==o.x; o['R_pair']=(np.maximum(bs(o.c_x,o.k,dt.values,o.av),(o.c_x-o.k).abs())/o.m_d).where(ok.values&same)
    o['checked']=o.exact|o.R_pair.notna(); o=o.drop(columns=['ax','av','ad'])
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
def no_dte(d,p,y='R'):  # rank correlation inside each quarter after removing days to expiry, which predicts time decay, not the report
    def one(g):
        r=lambda x:x.rank().values; t=r(g.dte)/len(g); Z=np.column_stack([np.ones(len(g)),t,t**2]); h=lambda v:v-Z@np.linalg.lstsq(Z,v,rcond=None)[0]
        a,b=h(r(g[p])),h(r(g[y])); return np.corrcoef(a,b)[0,1] if a.std()>1e-9 and b.std()>1e-9 else np.nan
    v=[one(g) for _,g in d.groupby('q') if len(g)>=10]; v=[x for x in v if x==x]; return np.mean(v) if v else np.nan
def blocks(en,n=5):  # consecutive groups of entry days for cross-fitting
    days=np.sort(en.unique()); return en.map(pd.Series(np.minimum(np.arange(len(days))*n//len(days),n-1),index=days)).values
def level(tr,y,fit_predict):  # mean cross-fitted error on tradeable training rows: the correction the live bot uses
    f=blocks(tr.en); t=tr.trade.values.astype(bool); err=[]
    for i in np.unique(f):
        k=(f==i)&t
        if k.any(): err.append(tr[y].values[k][:,None]-np.asarray(fit_predict(tr[f!=i],tr[k])).reshape(k.sum(),-1))
    return np.concatenate(err).mean(0)
def buys(d,p): return d[d[p]*d.m_d-d.spr_d/2>(d.m_d+d.spr_d/2)*1.02]  # same rule as decide() in the C++ bot
def boot(d,f,n=1000,seed=7):
    r=np.random.default_rng(seed); k=d.groupby('en').ngroup().values; g=[np.flatnonzero(k==i) for i in range(k.max()+1)]; out=[]
    for _ in range(n): out.append(f(d.iloc[np.concatenate([g[i] for i in r.integers(0,len(g),len(g))])]))
    out=np.array(out,float); return np.nanpercentile(out,[2.5,97.5]), np.nanmean(out<=0)
def auc(y,p):
    return roc_auc_score(y,p) if len(set(y))>1 else np.nan
