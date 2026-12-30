"""TabPFN v2 in its own process: its OpenMP runtime clashes with LightGBM's."""
import os; os.environ['TABPFN_DISABLE_TELEMETRY']='1'
from common import *; from tabpfn import TabPFNRegressor; from tabpfn.constants import ModelVersion; import sys
o=pd.read_parquet(D+'stage2_inputs.parquet'); lab=o[o.R.notna()]; out=[]
for x in ['2025Q1','2025Q2','2025Q3','2025Q4','2026Q1','2026Q2']:
    q=pd.Period(x); tr=lab[lab.ex<q.start_time]; te=lab[lab.q==q]; tr=tr[(tr.sprl<=.15)|(len(tr)<800)]
    fp=lambda a,b:TabPFNRegressor.create_default_for_version(ModelVersion.V2,device=sys.argv[1] if len(sys.argv)>1 else 'mps',random_state=0,ignore_pretraining_limits=True).fit(a[S2].values,a.yR.values).predict(b[S2].values)
    p=fp(tr,te); out.append(te[['s','rep']].assign(tabpfn=p,**{'tabpfn#':p+level(tr,'yR',fp)[0]})); print(x,len(tr),len(te),flush=True)
pd.concat(out).to_parquet(D+'tabpfn.parquet')
