"""Fit the live models on reports through June 2026 and export them for the C++ bot."""
from common import *; from models import make; from svm import mk,cross,wt; import json,hashlib,sys
import xgboost as xgb
out=sys.argv[1]; os.makedirs(out,exist_ok=True)
b=load_base(); lab=b[b.y1.notna()&(b.ex<SEAL)]
m1=make(True)['xgboost']().fit(lab[S1].values,lab.y1.values).m; m1.get_booster().save_model(out+'/stage1.json')
o=pd.read_parquet(D+'stage2_inputs.parquet'); o=o[o.R.notna()&(o.ex<SEAL)]
o['en']=pd.to_datetime(o.en); o=o.sort_values(['en','s']).reset_index(drop=True); m2=mk().fit(o[S2].values,o.yR.values,wt(o))
t=o.trade.values; shift=(o.yR.values-cross(o,S2))[t].mean(); print('level correction',round(shift,4))
im,qt,sv=[s for _,s in m2.p.steps]
sha=lambda f:hashlib.sha256(open(f,'rb').read()).hexdigest()
json.dump(dict(model_id='straddle-svm-2026-12-28-r2',model_validated=False,prediction_status='experimental',trained_through=str(o.ex.max().date()),
  stage1_rows=len(lab),stage2_rows=len(o),stage1_sha256=sha(out+'/stage1.json'),base_sha256=sha(D+'base.parquet'),options_sha256=sha(D+'opt.parquet'),
  target='exit straddle mid / entry straddle mid',stage1_features=S1,stage2_features=S2,medians=im.statistics_.tolist(),
  quantiles=qt.quantiles_.T.tolist(),references=qt.references_.tolist(),stage2_kind='svm_rbf',support_vectors=sv.support_vectors_.tolist(),dual_coefficients=sv.dual_coef_[0].tolist(),gamma=float(sv._gamma),intercept=float(sv.intercept_[0]),level_correction=float(shift)),open(out+'/stage2.json','w'))
# Check rows for the C++ port
s=load_opt(b.merge(pd.DataFrame(dict(s=b.s,rep=b.rep,pm1=m1.predict(b[S1].values))),on=['s','rep'])); s['pm']=s.pm1*s.rv63; s['pm_im']=s.pm/s.iml
for c in S2: s[c]=pd.to_numeric(s[c]).astype(float).replace([np.inf,-np.inf],np.nan)
s=s[s.usable].copy(); s['pred']=m2.predict(s[S2].values)+shift; s[['s','rep','pm1','pred']].to_csv(D+'live_parity.csv',index=False,float_format='%.9g'); print(len(s),s.pred.describe().round(3).to_dict())
