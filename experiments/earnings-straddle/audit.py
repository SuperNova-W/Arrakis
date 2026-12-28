"""Looks for mistakes in the testing procedure. Prints findings only."""
from feature_sets import *
L=pd.read_parquet(D+'stage2b_inputs.parquet'); L['q']=L.rep.dt.to_period('Q'); T=pd.read_parquet(D+'stage2b_test.parquet'); T['rep']=pd.to_datetime(T.rep); I=pd.read_parquet(D+'stage2_inputs.parquet'); P=pd.read_parquet(D+'svm.parquet')
for d in(I,P): d['rep']=pd.to_datetime(d.rep)
P=P[P.trade].copy(); P['en']=pd.to_datetime(P.en); print('1 SEAL rows with outcome after seal:',int((L.ex>=SEAL).sum()), 'svm rows',int((P.rep>=SEAL).sum()))
o=pd.read_parquet(D+'f2_opt.parquet'); o['ex']=pd.to_datetime(o.ex); print('   sealed exits or prices in f2_opt:',int(o[o.ex>=SEAL][['xm','xb','c_x','av']].notna().sum().sum()))
print('2 ORDER sn<=lg<en<ex<x:',bool(((L.sn<=L.lg)&(L.lg<L.en)&(L.en<L.ex)&(L.ex<L.x)).all()),'known>=ex',bool((L.known>=L.ex).all()))
# 3 commissions
f=4*.65/100; P['cost']=P.m_d+P.spr_d/2; P['net_fee']=(P.net+1)-1-f/P.cost; b=P[P.fixed*P.m_d-P.spr_d/2>P.cost*1.02]
print('3 COMMISSION 4x$0.65 per straddle: all',round(P.net.mean(),4),'->',round(P.net_fee.mean(),4),'| svm buys',len(b),round(b.net.mean(),4),'->',round(b.net_fee.mean(),4),'| median straddle price $',round(P.m_d.median(),2)); u=P[P.s.isin(TOP25)]; print('   25 stocks',round(u.net.mean(),4),'->',round(u.net_fee.mean(),4))
# 4 same report listed twice
def twins(d):
    d=d.sort_values(['s','rep']); g=d.groupby('s').rep.diff().dt.days; return int((g<45).sum()),d[(g<45)|(d.groupby('s').rep.diff(-1).dt.days.abs()<45)][['s','rep']]
b0=load_base(); b0=b0[b0.rep<SEAL]; print('4 TWIN REPORTS <45 days apart: all',twins(b0)[0],'of',len(b0),'; training',twins(L)[0],'; test',twins(P)[0]); print(twins(P)[1].head(12).to_string(header=False)); print('   test rows with a twin in the full calendar:',end=' '); a=b0.sort_values(['s','rep']); a['tw']=(a.groupby('s').rep.diff().dt.days<45)|(a.groupby('s').rep.diff(-1).dt.days.abs()<45); m=P.merge(a[['s','rep','tw']],on=['s','rep']); print(int(m.tw.sum()),'share with small move',round((m[m.tw].mv_signed.abs()<.01).mean(),2),'vs',round((m[~m.tw].mv_signed.abs()<.01).mean(),2))
# 5 estimated test exits
a=after(); x=pd.read_parquet(D+'f2_after.parquet'); e=P[~P.exact.astype(bool)].copy(); print('5 ESTIMATED EXITS',len(e),'mean ratio',round(e.R.mean(),3),'exact mean',round(P[P.exact.astype(bool)].R.mean(),3)); v=e.merge(a[['s','rep','av','ad']],on=['s','rep'],how='left'); T1=(pd.to_datetime(v.x)-pd.to_datetime(v.ex)).dt.days/365; v['R2']=np.maximum(bs(v.c_x,v.k,T1,v.av),(v.c_x-v.k).abs())/v.m_d; w=v[v.R2.notna()]; print('   priced from pair quotes',len(w),'old',round(w.R.mean(),3),'new',round(w.R2.mean(),3),'gap>.1:',int(((w.R-w.R2).abs()>.1).sum()),'; no pair quote',int(v.R2.isna().sum()),'; below exercise value',int((v.R*v.m_d<(v.c_x-v.k).abs()-.01).sum()))
fix=P.merge(v[['s','rep','R2']],on=['s','rep'],how='left'); fix['Rn']=fix.R2.where(fix.R2.notna(),fix.R); fix['netn']=np.where(fix.R2.notna(),(np.maximum(fix.R2*fix.m_d-fix.spr_d/2,0)/fix.cost-1),fix.net); print('   buy everything',round(fix.net.mean(),4),'->',round(fix.netn.mean(),4),'; svm score',round(qic(fix,'p'),3),'->',round(qic(fix,'p','Rn'),3),'; svm buys ->',round(fix[fix.fixed*fix.m_d-fix.spr_d/2>fix.cost*1.02].netn.mean(),4))
# 6 vendor volatility used as an input
for nm,d in [('first-study rows',I[I.sprl<=.25]),('tradeable test',P)]:
    tt=(pd.to_datetime(d.x)-pd.to_datetime(d.lg)).dt.days/365; iv=ivol(d.px_l.values,d.px_l.values,tt.values,d.m_l.values); r=d.iv_l/iv; print('6 VENDOR IV input',nm,'off by >10%',round(((r-1).abs()>.1).mean(),3),'>25%',round(((r-1).abs()>.25).mean(),3),'median ratio',round(np.nanmedian(r),3))
# 7 luck check with whole days shuffled together, and with days to expiry removed
cfg=[c for c in T.columns if c.count('|')==2 and not c.endswith('#')]; rg=np.random.default_rng(1); QS=sorted(T.q.astype(str).unique()); T['qq']=T.q.astype(str); g={q:T[T.qq==q].reset_index(drop=True) for q in QS}
z=lambda x:((x-x.mean(0))/x.std(0)); X={q:np.nan_to_num(z(g[q][cfg].rank().values)) for q in QS}; days={q:[i.values for i in g[q].groupby('en').groups.values()] for q in QS}; Y={q:z(g[q].R.rank().values) for q in QS}
def block(q):  # random day order, outcomes laid end to end: neighbours keep their shared-day outcomes
    k=rg.permutation(len(days[q])); src=np.concatenate([days[q][i] for i in k]); dst=np.concatenate([days[q][i] for i in rg.permutation(len(days[q]))]); r=np.empty(len(src)); r[dst]=Y[q][src]; return r
best=[]; one=[]; j=cfg.index('svm|old|less')
for _ in range(1000): s=np.mean([X[q].T@block(q)/len(Y[q]) for q in QS],axis=0); best.append(s.max()); one.append(s[j])
print('7 LUCK by day blocks: best of grid 95th',round(np.quantile(best,.95),3),'median',round(np.median(best),3),'| svm alone 95th',round(np.quantile(one,.95),3),'p',np.mean(np.array(one)>=ic(0,0) if False else np.array(one)>=np.mean([X[q][:,j]@Y[q]/len(Y[q]) for q in QS])))
def part(d,c,ctl):
    r=lambda x:x.rank().values; Z=np.column_stack([np.ones(len(d))]+[f(r(d[k])/len(d)) for k in ctl for f in (lambda v:v,lambda v:v**2)]); h=lambda v:v-Z@np.linalg.lstsq(Z,v,rcond=None)[0]; return np.corrcoef(h(r(d[c])),h(r(d.R)))[0,1]
W=P.copy(); W['q']=W.rep.dt.to_period('Q')
for ctl in (['dte'],['dte','amc'],['dte','iml']):
    f=lambda d:np.mean([part(h,'p',ctl) for _,h in d.groupby('q') if len(h)>25]); print('   svm score after removing',ctl,round(f(W),3),'interval',boot(W,f,300)[0].round(3))
# 8 rows without an outcome
n=I[I.trade&(I.rep>='2025-01-01')&(I.rep<SEAL)]; print('8 TRADEABLE WITHOUT OUTCOME',int(n.R.isna().sum()),'of',len(n),'; on a split day',int((n.R.isna()&(n.spf!=1)).sum()),'; ex on or after seal',int((n.R.isna()&(pd.to_datetime(n.ex)>=SEAL)).sum())); print(n[n.R.isna()][['s','rep','ex','nv','cb','c_x','spf']].head(12).to_string())
# 9 sample weights silently dropped
import inspect; from sklearn.neural_network import MLPRegressor; from sklearn.neighbors import KNeighborsRegressor; print('9 WEIGHTS accepted by neural net',('sample_weight' in inspect.signature(MLPRegressor.fit).parameters),'nearest neighbours',('sample_weight' in inspect.signature(KNeighborsRegressor.fit).parameters))
