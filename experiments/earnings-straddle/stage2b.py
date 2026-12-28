"""Every model on every feature set, with and without the recovered 2020-2024 history. Same test rows as stage2.py."""
from feature_sets import *; from models import make; import time; from joblib import Parallel,delayed
p=pd.read_parquet(D+'stage1b.parquet'); p['rep']=pd.to_datetime(p.rep); c1=open(D+'stage1b_choice.txt').read().strip()
o=load2(p[['s','rep',c1]].rename(columns={c1:'pm1n'})); lab=o[o.R.notna()].copy()
# With the new sets every row uses the new move forecast; `old` keeps the first study's.
N=[c for c in ALL if c not in('pm','pm_im')]+['pm_new','pm_im_new']; sw=lambda cs:[{'pm':'pm_new','pm_im':'pm_im_new'}.get(c,c) for c in cs]
QS=[pd.Period(x) for x in ['2024Q2','2024Q3','2024Q4','2025Q1','2025Q2','2025Q3','2025Q4','2026Q1','2026Q2']]; TEST=QS[3:]
TAB=['old','all','pca20','tree20','literature']
def fit_sets(tr,te,small,y):
    R=rankings(tr,N,y,wt(tr)); S={'old':S2,'all':N}
    for k in ([20] if small else [10,20,40]):
        for n in (['tree'] if small else R): S[f'{n}{k}']=R[n][:k]
    if not small: S.update(literature=sw(LIT),technical=TECH)
    out={n:(tr[c].values,te[c].values) for n,c in S.items()}
    for k in ([20] if small else [5,10,20,40]):
        z=PC(k).fit(tr[N]); out[f'pca{k}']=(z(tr[N]),z(te[N]))
    return out,R
def one(q,hist):
    h=lab if hist else lab[lab.main]; tr=h[h.known<q.start_time]; te=lab[(lab.q==q)&(lab.main if q in TEST else True)]; t=time.time()
    if len(tr)<300: return None
    lb='yF' if hist else 'yR'; X,R=fit_sets(tr,te,not hist,lb); out=te[['s','rep']].copy(); w=wt(tr); y=tr[lb].values; M=make(False); M.pop('tabpfn')
    for n,(A,B) in X.items():
        for k,mk in M.items(): out[f'{k}|{n}|{"more" if hist else "less"}']=mk().fit(A,y,w).predict(B)
    out['train_mean|'+('more' if hist else 'less')]=np.average(y,weights=w); print(q,hist,len(tr),len(te),round(time.time()-t),'s',flush=True)
    return out,{(str(q),hist,n):R[n] for n in R}
if __name__=='__main__':
    print('labelled rows',len(lab),'first study',int(lab.main.sum())); r=Parallel(n_jobs=4)(delayed(one)(q,h) for h in (True,False) for q in (QS if h else TEST))
    r=[x for x in r if x]; A=pd.concat([x[0] for x in r if 'train_mean|more' in x[0]]); B=pd.concat([x[0] for x in r if 'train_mean|less' in x[0]])
    A.merge(B,on=['s','rep'],how='left').to_parquet(D+'stage2b.parquet'); pd.to_pickle({k:v for x in r for k,v in x[1].items()},D+'stage2b_picks.pkl'); lab.to_parquet(D+'stage2b_inputs.parquet')
