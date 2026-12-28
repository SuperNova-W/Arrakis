"""Closer look at the SVM: level, selective buying, stability, features and news. Exploratory; see PROTOCOL.md."""
from common import *; from models import W; from sklearn.svm import SVR; import json
o=pd.read_parquet(D+'stage2_inputs.parquet'); o['rep']=pd.to_datetime(o.rep); lab=o[o.R.notna()].sort_values(['en','s']).reset_index(drop=True)
lab['q']=lab.rep.dt.to_period('Q'); Q=[pd.Period(x) for x in ['2025Q1','2025Q2','2025Q3','2025Q4','2026Q1','2026Q2']]
wt=lambda d:(1/(1+(d.sprl/.10)**2)).values
G={'options price':['iml','im_rv','iv_l','iv_rv','iv_hv'],'option price trend':['term','ivrank','iv_wk','iv_mo'],'expiry and spread':['dte','sprl'],
 'our move forecast':['pm_im','pm'],'past earnings moves':['hmean_im','hmed_im','hlast_im','hmax_im','h_n','h_rel','hsd_rv'],
 'recent price action':['rv21','rv63','r5_63','r21_63','ret5','ret21'],'size and volume':['ldv','vsurge','lpx'],'market mood':['vix','vixch','se_rel','amc'],
 'analysts and surprises':['an_n','an_disp','an_rev','su_abs','su_beat']}
assert sorted(sum(G.values(),[]))==sorted(S2)
def mk(C=.1,gamma='scale',kernel='rbf'): return W(SVR(C=C,gamma=gamma,kernel=kernel,epsilon=.1))
def cross(tr,cols,**k):
    f=blocks(tr.en); z=np.full(len(tr),np.nan)
    for i in range(5): z[f==i]=mk(**k).fit(tr[cols].values[f!=i],tr.yR.values[f!=i],wt(tr[f!=i])).predict(tr[cols].values[f==i])
    return z
def walk(cols,full=False,**k):
    out=[]
    for q in Q:
        tr=lab[lab.ex<q.start_time]; te=lab[lab.q==q].copy(); te['p']=mk(**k).fit(tr[cols].values,tr.yR.values,wt(tr)).predict(te[cols].values)
        if full:
            z=cross(tr,cols,**k); t=tr.trade.values; te['shift']=(tr.yR.values-z)[t].mean()
            for a in (20,10,5,2.5): te[f'cut{a}']=np.quantile(z[t],1-a/100)
        out.append(te)
    return pd.concat(out)
if __name__=='__main__':
    P=walk(S2,True); old=pd.read_parquet(D+'stage2.parquet'); old['rep']=pd.to_datetime(old.rep); chk=P.merge(old[['s','rep','svm']],on=['s','rep']); gap=(chk.p-chk.svm).abs().max(); print('same as main study, max gap',gap); assert len(chk)==len(P) and gap<1e-9
    P['fixed']=P.p+P['shift']; chk=P.merge(old[['s','rep','svm#']],on=['s','rep']); assert (chk.fixed-chk['svm#']).abs().max()<1e-9  # one level correction, two code paths
    P.to_parquet(D+'svm.parquet'); rows=[]
    rule=lambda c:P[c]*P.m_d-P.spr_d/2>(P.m_d+P.spr_d/2)*1.02
    R={'as first run':rule('p'),'level corrected':rule('fixed'),**{f'top {a}%':P.p>P[f'cut{a}'] for a in (20,10,5,2.5)},'buy everything':P.p>-9}
    for grp,U in [('all',P.trade),('all, checked exits',P.trade&P.checked),('25 stocks',P.trade&P.s.isin(TOP25)),('25 stocks, checked exits',P.trade&P.checked&P.s.isin(TOP25))]:
        for n,m in R.items():
            v=P[m&U]; x=v.net.sort_values(); ci=boot(v,lambda d:d.net.mean(),1000)[0] if len(v)>=5 else (np.nan,np.nan)
            rows.append(dict(group=grp,rule=n,trades=len(v),days=v.en.nunique(),win=(v.net>0).mean(),gain_when_right=v.net[v.net>0].mean(),loss_when_wrong=v.net[v.net<=0].mean(),net=v.net.mean(),lo=ci[0],hi=ci[1],net_without_best=x.iloc[:-1].mean() if len(x)>1 else np.nan,gross=v.R.mean()-1,estimated=1-v.exact.mean()))
    r=pd.DataFrame(rows); r.to_csv('results_svm_rules.csv',index=False,float_format='%.4f'); print(r.round(3).to_string()); print(P.groupby('q')[['shift','cut10']].first())
    v=P[P.trade&(P.p>P.cut10)]; print(v.groupby('q').net.agg(['size','mean']).round(3).to_string())
    T=lambda d:d[d.trade]; rows=[]
    def add(kind,name,d):
        t=T(d); ci,_=boot(t[['en','q','R','p']],lambda x:qic(x,'p'),1000); hi=t[t.p>=t.groupby('q').p.transform(lambda x:x.quantile(.9))]; rows.append((kind,name,qic(t,'p'),ci[0],ci[1],no_dte(t,'p'),qic(t[t.checked],'p'),len(hi),hi.net.mean()))
    add('settings','C=0.1 rbf (used)',P); w,_=boot(T(P)[['en','q','R','p','dte']],lambda x:no_dte(x,'p'),1000); w2,_=boot(T(P[P.checked])[['en','q','R','p','dte']],lambda x:no_dte(x,'p'),1000); print('without days to expiry',round(no_dte(T(P),'p'),4),w.round(4),'checked exits',round(no_dte(T(P[P.checked]),'p'),4),w2.round(4))
    for C in (.01,.03,.3,1,3): add('settings',f'C={C} rbf',walk(S2,C=C))
    for g in (.003,.01,.1): add('settings',f'C=0.1 gamma={g}',walk(S2,gamma=g))
    add('settings','C=0.01 linear',walk(S2,C=.01,kernel='linear'))
    for g,c in G.items(): add('without',g,walk([x for x in S2 if x not in c]))
    for g,c in G.items(): add('only',g,walk(c))
    r=pd.DataFrame(rows,columns=['test','name','rank_corr','lo','hi','without_dte','checked_exits','top10_n','top10_net']); r.to_csv('results_svm_features.csv',index=False,float_format='%.4f'); print(r.round(3).to_string())
