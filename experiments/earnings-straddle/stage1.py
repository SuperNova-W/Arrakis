"""Move model on every stock report since 2020: which model, and how much history?"""
from common import *; from models import make
import sys,time,hashlib
TAG=hashlib.sha256(b''.join(open(f,'rb').read() for f in (D+'base.parquet','models.py','common.py','stage1.py'))).hexdigest()[:12]  # new data or code never meets an old cache
b=load_base(); Q=[pd.Period(f'{y}Q{q}') for y in range(2023,2027) for q in range(1,5) if (y,q)<=(2026,4)]
M=make(True); lab=b[b.y1.notna()]
print('reports',len(b),'labelled',len(lab),flush=True)
P=b[['s','rep','en','q','y1','ldv','h_rel','rv63','im'] if 'im' in b else ['s','rep','en','q','y1','ldv','h_rel','rv63']].copy()
one=np.full((len(b),5),np.nan); cfg=[(k,None) for k in M]+[('lightgbm',365),('lightgbm',180),('lightgbm',730)]
for k,hl in cfg:
    name=k+(f'_hl{hl}' if hl else ''); P[name]=np.nan; t=time.time(); cf=D+f'cache_s1_{TAG}_{name}.npy'
    if os.path.exists(cf):
        P[name]=np.load(cf); one=np.load(cf+'.each.npy') if k=='neural_net' else one; continue
    for q in Q:
        st=q.start_time; tr=lab[lab.ex<st]; te=b[b.q==q]
        if k in('random_forest','extra_trees') and len(tr)>40000: tr=tr[tr.rep>=tr.rep.max()-pd.Timedelta(days=1200)]
        w=np.exp(-np.log(2)*(st-tr.rep).dt.days/hl).values if hl else None
        f=M[k]().fit(tr[S1].values,tr.y1.values,w); P.loc[te.index,name]=f.predict(te[S1].values)
        if k=='neural_net': one[(b.q==q).values]=f.each(te[S1].values)
    if k=='neural_net': np.save(cf+'.each.npy',one)
    np.save(cf,P[name].values); print(name,round(time.time()-t),'s',flush=True)
names=[k+(f'_hl{h}' if h else '') for k,h in cfg]
P['blend']=P[['ridge','lightgbm','catboost','xgboost']].mean(axis=1); names.append('blend')
P['past_average']=P.h_rel; P['constant']=np.nan
for q in Q: P.loc[P.q==q,'constant']=lab[lab.ex<q.start_time].y1.mean()
P.to_parquet(D+'stage1.parquet')
T=P[P.y1.notna()&(P.q>='2023Q1')]; rows=[]
for nm,U in [('all',T),('liquid',T[T.ldv>17]),('top25',T[T.s.isin(TOP25)])]:
    U=U[U.past_average.notna()]
    for m in names+['past_average','constant']:
        rows.append((nm,m,len(U),qic(U,m,'y1'),1-((U[m]-U.y1)**2).sum()/((U.constant-U.y1)**2).sum(),(U[m]-U.y1).abs().mean()))
R=pd.DataFrame(rows,columns=['group','model','n','rank_corr','r2_vs_constant','mae']); R.to_csv('results_stage1.csv',index=False,float_format='%.4f')
print(R.round(4).to_string())
U=T[T.past_average.notna()].copy()
for i in range(5): U['z']=one[U.index.map(b.index.get_loc)][:,i]; print('single network, seed',i,'rank corr',round(qic(U,'z','y1'),4))
