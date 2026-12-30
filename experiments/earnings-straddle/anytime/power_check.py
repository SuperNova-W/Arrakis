"""Detection-power checks on development rows (2021Q1-2024Q4).
Usage: python power_check.py [magnitude|dir_quantile|dir_net]

Run each mode in its own process so PyTorch and XGBoost OpenMP runtimes do not collide on macOS.
1. magnitude: plants a cross-sectional move-size signal exp(k * sig) into z and checks whether shrunk/cross recover it.
2. dir_quantile / dir_net: plants a cross-sectional signed shift k * sig into z and checks whether quantile/net (which may lean)
   recover it in quantile loss, predicted lean correlation, and call-vs-put Book valuation; shrunk is a negative control
   (symmetric by construction, so it should gain nothing from pure direction).
"""
import sys,time
args=set(sys.argv[1:] or ['magnitude'])
want_mag='magnitude' in args
want_q='dir_quantile' in args
want_n='dir_net' in args
if want_n:
    import torch  # must load before xgboost, or both hang/segfault
import numpy as np,pandas as pd,xgboost as xgb
from ranges import DEV,TAU,NT,load,loss,compare,shaped,fit_predict
from trade import Book

def make_sig(b,X,col='sk'):
    s=X[col].copy()
    s=s.fillna(s.groupby(b.d).transform('median')).fillna(s.median())
    return ((s.groupby(b.d).rank(pct=True)-.5)*2).values.astype('float32')

def run_magnitude(b,X,sig):
    print('=== MAGNITUDE POWER (shrunk / cross) ===',flush=True)
    T=b.q.isin(DEV).values; bb=b[T].reset_index(drop=True)
    e=(b.nrep.values>0).astype(int); w0=b.wt.values; c=[k for k in X if k not in ('vix','vixch','vixrel','mret','mrv','m60','dow')]
    out={}
    for k in (0.,.10,.20):
        t0=time.time()
        z=b.z.values*np.exp(k*sig); az=np.minimum(np.abs(z),8)+.01
        L={n:np.full(len(b),np.nan) for n in ('market','perfect','cross','shrunk')}; rc=[]
        for q in DEV:
            tr=((b.xd<q.start_time)&(b.x<q.start_time)).values; te=(b.q==q).values
            w=w0[tr]*tr.sum()/w0[tr].sum(); d=b.d.values[tr]
            dm=(pd.Series(az[tr]*w).groupby(d).transform('sum')/pd.Series(w).groupby(d).transform('sum')).values
            y=(az[tr]/dm).clip(max=10)
            g=xgb.train(dict(objective='reg:gamma',eta=.05,max_depth=3,min_child_weight=2000,subsample=.5,colsample_bytree=.5,reg_lambda=50,max_bin=128,nthread=NT,seed=0),xgb.QuantileDMatrix(X.loc[tr,c],y,weight=w,max_bin=128),200)
            a=g.predict(xgb.DMatrix(X.loc[tr,c]),output_margin=True); p=g.predict(xgb.DMatrix(X.loc[te,c]),output_margin=True)
            rc.append(np.corrcoef(p,sig[te])[0,1]); zc=z[te].clip(-6,6)
            for n,u,v in (('market',0*a,0*p),('perfect',k*sig[tr],k*sig[te]),('cross',a,p),('shrunk',a/2,p/2)):
                L[n][te]=loss(zc,shaped(np.exp(u),z[tr],w,e[tr],np.exp(v),e[te]))
        res=compare(bb,{n:v[T] for n,v in L.items()})
        print(f'\nplanted move-size k={k:.0%}, mean corr={np.mean(rc):.2f} ({round(time.time()-t0)}s)\n{res.to_string()}',flush=True)
        out[k]=res
    assert out[0.].loc['shrunk','lo']<=0, f"shrunk falsely beat market under null: {out[0.].loc['shrunk'].to_dict()}"
    assert out[.20].loc['shrunk','lo']>0, 'shrunk failed to detect 20% planted move-size effect'
    print('MAGNITUDE POWER: PASS',flush=True)

def run_directional(b,X,sig,target_model):
    print(f'\n=== DIRECTIONAL POWER ({target_model}; shrunk as negative control) ===',flush=True)
    T=b.q.isin(DEV).values; bb=b[T].reset_index(drop=True)
    z0=b.z.values.copy()
    models=(target_model,'shrunk') if target_model!='net' else (target_model,)
    out={}
    for k in (0.,.25,.50):
        t0=time.time()
        z=z0+k*sig
        bp=b.copy(); bp['z']=z; bp['az']=np.minimum(np.abs(z),8)
        L={n:np.full(len(bp),np.nan) for n in ('market','perfect')+models}
        corrs={n:[] for n in models}; book_gaps={target_model:[]}
        for q in DEV:
            tr=((bp.xd<q.start_time)&(bp.x<q.start_time)).values; te=(bp.q==q).values
            zc=z[te].clip(-6,6)
            M=fit_predict('market',bp,X,tr,te)
            M0=fit_predict('market',b,X,tr,te) if k>0 else M
            L['market'][te]=loss(zc,M)
            L['perfect'][te]=loss(zc,M0+k*sig[te,None])
            for n in models:
                Q=fit_predict(n,bp,X,tr,te)
                L[n][te]=loss(zc,Q)
                mid=Q.mean(1)
                corrs[n].append(np.corrcoef(mid,sig[te])[0,1] if mid.std()>1e-8 else 0.)
                if n==target_model and k>0:
                    sub=bp.loc[te].reset_index(drop=True); idx=np.linspace(0,len(sub)-1,min(len(sub),2000),dtype=int)
                    bk=Book(sub,Q,lean=True)
                    k_atm=sub.f.values[idx]
                    c_ev,_,_=bk.value(idx,k_atm,np.ones(len(idx),dtype='int8'))
                    p_ev,_,_=bk.value(idx,k_atm,np.zeros(len(idx),dtype='int8'))
                    diff=(c_ev-p_ev)/sub.f.values[idx]
                    book_gaps[n].append(np.corrcoef(diff,sig[te][idx])[0,1])
        res=compare(bb,{n:v[T] for n,v in L.items()})
        mc={n:round(float(np.mean(corrs[n])),3) for n in models}
        bg={n:round(float(np.mean(book_gaps[n])),3) for n in book_gaps if book_gaps[n]}
        print(f'\nplanted direction k={k:.2f} sigma ({round(time.time()-t0)}s)\n{res.to_string()}\n  corr(pred_mean, sig)={mc}\n  corr((call_ev-put_ev)/F, sig)={bg}',flush=True)
        out[k]=(res,mc,bg)
    res0,mc0,_=out[0.]
    assert abs(mc0[target_model])<0.25, f'{target_model} unexpectedly correlated with sig under null: {mc0[target_model]}'
    assert res0.loc[target_model,'lo']<=0, f'{target_model} falsely beat market under null: {res0.loc[target_model].to_dict()}'
    res,mc,bg=out[.50]
    assert res.loc[target_model,'lo']>0, f'{target_model} failed to beat market on +0.50 sigma directional shift'
    assert mc[target_model]>0.5, f'{target_model} lean correlation too low on +0.50 sigma shift: {mc[target_model]}'
    assert bg[target_model]>0.5, f'{target_model} Book call-put EV correlation too low on +0.50 sigma shift: {bg[target_model]}'
    if 'shrunk' in models:
        assert abs(mc['shrunk'])<0.1, f'shrunk unexpectedly directional: {mc["shrunk"]}'
    print(f'DIRECTIONAL POWER ({target_model}): PASS',flush=True)

if __name__=='__main__':
    b,X=load()
    m=((b.d<'2025-01-01')&(b.x<='2024-12-31')).values
    b=b[m].reset_index(drop=True); X=X[m].reset_index(drop=True)
    b['wt']=(1/b.groupby('d').z.transform('size')).astype('float32')
    sig=make_sig(b,X,'sk')
    if want_mag: run_magnitude(b,X,sig)
    if want_q: run_directional(b,X,sig,'quantile')
    if want_n: run_directional(b,X,sig,'net')
