"""TabPFN on the new feature sets, in its own process. python tabpfn2.py [cpu|mps]"""
import os,sys; os.environ['TABPFN_DISABLE_TELEMETRY']='1'
from feature_sets import *; import time,types  # must not import stage2b: LightGBM's OpenMP crashes TabPFN
z=types.SimpleNamespace(); z.lab=pd.read_parquet(D+'stage2b_inputs.parquet'); z.lab['q']=z.lab.rep.dt.to_period('Q'); z.QS=[pd.Period(x) for x in ['2024Q2','2024Q3','2024Q4','2025Q1','2025Q2','2025Q3','2025Q4','2026Q1','2026Q2']]; z.TEST=z.QS[3:]
z.N=[c for c in ALL if c not in('pm','pm_im')]+['pm_new','pm_im_new']; z.sw=lambda cs:[{'pm':'pm_new','pm_im':'pm_im_new'}.get(c,c) for c in cs]
from tabpfn import TabPFNRegressor; from tabpfn.constants import ModelVersion
out=[]
for q in z.QS:
    tr=z.lab[z.lab.known<q.start_time]; tr=tr[tr.sprl<=.2].sort_values("known").tail(2500);  # more rows exhaust memory on this Mac
    te=z.lab[(z.lab.q==q)&(z.lab.main if q in z.TEST else True)]; te=te[te.trade]; r=te[['s','rep']].copy(); t=time.time()
    K=pd.read_pickle(D+'stage2b_picks.pkl')[(str(q),True,'tree')]; pc=PC(20).fit(tr[z.N])
    for n,(X,Z) in {'old':(tr[S2].values,te[S2].values),'all':(tr[z.N].values,te[z.N].values),'tree20':(tr[K[:20]].values,te[K[:20]].values),'literature':(tr[z.sw(LIT)].values,te[z.sw(LIT)].values),'pca20':(pc(tr[z.N]),pc(te[z.N]))}.items():
        r[f'tabpfn|{n}|more']=TabPFNRegressor.create_default_for_version(ModelVersion.V2,device=sys.argv[1],random_state=0,ignore_pretraining_limits=True).fit(X,tr.yF.values).predict(Z)
    out.append(r); print(q,len(tr),len(te),round(time.time()-t),'s',flush=True)
pd.concat(out).to_parquet(D+'tabpfn2.parquet')
