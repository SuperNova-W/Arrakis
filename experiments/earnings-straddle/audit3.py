"""Third part of the audit: stale analyst inputs in the saved study tables, and the SVM refitted without them."""
from svm import *; import duckdb
q=duckdb.connect(); k=lab[['s','rep','lg']].copy(); k['lg']=pd.to_datetime(k.lg); q.register('k',k); E=D+'../parquet/'
e=q.execute(f"""with j as (select k.s,k.rep,e.consensus c,e.recent r,e.count n,e.high h,e.low l,e.date d,row_number() over(partition by k.s,k.rep order by e.date desc) z from k join '{E}eps_est.parquet' e on e.act_symbol=k.s and e.date<=k.lg::date and e.date>k.lg::date-60)
 select s,rep,n an_n,(h-l)/greatest(abs(c),.05) an_disp,(r-c)/greatest(abs(c),.05) an_rev from j where z=1""").df(); e['rep']=pd.to_datetime(e.rep)
import svm; m=lab.merge(e,on=['s','rep'],how='left',suffixes=('','_new')); T=m.trade&(m.rep>='2025-01-01')
for c in ['an_n','an_disp','an_rev']:
    d=((m[c]-m[c+'_new']).abs()>1e-6)|(m[c].isna()!=m[c+'_new'].isna()); print(c,'rows changed',int(d.sum()),'of',len(m),'; in test',int((d&T).sum()),'; newer than allowed',int((m[c].isna()&m[c+'_new'].notna()).sum()))
def score(tag):
    P=walk(S2,True); P['fixed']=P.p+P['shift']; P=P[P.trade]; b=P[P.fixed*P.m_d-P.spr_d/2>(P.m_d+P.spr_d/2)*1.02]; print(tag,'score',round(qic(P,'p'),4),'buys',len(b),'net after commission',round((b.net-.026/(b.m_d+b.spr_d/2)).mean(),4))
score('as saved'); n=m.copy()
for c in ['an_n','an_disp','an_rev']: n[c]=n[c+'_new'].astype('float64')
svm.lab=n; score('stale analyst inputs removed')
