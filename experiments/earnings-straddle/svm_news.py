"""News inside the SVM. Exploratory; see PROTOCOL.md. Tables stay private because they derive from Finnhub news."""
from svm import *
src=open('stage3.py').read(); ns={}; exec(src[:src.index("A=P.merge(N")],ns); N,S=ns['N'],ns['S']
P=pd.read_parquet(D+'svm.parquet'); A=lab.merge(N,on=['s','rep']); A['ym']=A.rep.dt.to_period('M'); print('rows',len(A),A.groupby('ym').size().to_dict(),'tradeable',int(A.trade.sum()))
Ms=[pd.Timestamp(x) for x in ['2026-04-01','2026-05-01','2026-06-01']]; T=A[A.rep>='2026-04-01'].copy().reset_index(drop=True); news=S['all_combined']
rng=np.random.default_rng(3); B=lab.merge(N[['s','rep']+news],on=['s','rep'],how='left')
def direct(F,src):  # every earlier report trains; reports without news get the average news value (0 after scaling)
    out=np.full(len(T),np.nan)
    for a in Ms:
        i=((T.rep>=a)&(T.rep<a+pd.offsets.MonthBegin(1))).values
        if not i.any(): continue
        tr=src[src.ex<a]; te=T[i][['s','rep']].merge(src,on=['s','rep'],how='left')
        out[i]=mk().fit(tr[S2+F].values,tr.yR.values,wt(tr)).predict(te[S2+F].values)
    return out
def newsrows(F):  # trains only on reports that have news
    out=np.full(len(T),np.nan)
    for a in Ms:
        i=((T.rep>=a)&(T.rep<a+pd.offsets.MonthBegin(1))).values; tr=A[A.ex<a]
        if i.any(): out[i]=mk().fit(tr[S2+F].values,tr.yR.values,wt(tr)).predict(T[i][S2+F].values)
    return out
for how,fn in [('all rows',lambda F:direct(F,B)),('news rows only',newsrows)]:
    T['none']=fn([]); rows=[]
    for k,F in {'none':[],**S}.items():
        if k!='none': T[k]=fn(F)
        t=T[T.trade]; g=lambda d:ic(d[k],d.R)-ic(d.none,d.R); ci,p=(boot(t,g,500) if k!='none' else ((0,0),np.nan))
        top=t[t[k]>=t[k].quantile(.8)]; rows.append((how,k,len(t),ic(t[k],t.R),0 if k=='none' else g(t),ci[0],ci[1],p,len(top),(top.net>0).mean(),top.net.mean()))
    r=pd.DataFrame(rows,columns=['training','news','n','rank_corr','change','lo','hi','p','top20_n','top20_win','top20_net']); print(r.round(3).to_string()); r.to_csv(D+f"news-results/results_svm_news_{how.split()[0]}.csv",index=False,float_format='%.4f')
pl=[]
for j in range(30):
    Z=B.copy(); h=Z[news[0]].notna(); Z.loc[h,news]=Z.loc[h,news].values[rng.permutation(h.sum())]; z=direct(S['llm'],Z); m=T.trade.values; pl.append(ic(z[m],T.R[m]))
print('shuffled llm news, rank corr: mean %.3f, 5%%-95%% %.3f to %.3f'%(np.mean(pl),*np.percentile(pl,[5,95])))
E1=P.merge(N,on=['s','rep']); E1=E1[E1.trade].copy(); E1['miss']=E1.yR-E1.p; rows=[]
for f in news:
    ci,p=boot(E1,lambda d:ic(d[f],d.miss),400); c=ic(E1[f],E1.miss); a=E1[E1.rep<'2026-04-01']; b=E1[E1.rep>='2026-04-01']; rows.append((f,c,ci[0],ci[1],2*min(p,1-p),ic(a[f],a.miss),ic(b[f],b.miss)))
r=pd.DataFrame(rows,columns=['input','corr_with_miss','lo','hi','p','jan_mar','apr_jun']).sort_values('p'); r['holm']=np.minimum(1,np.maximum.accumulate(r.p*np.arange(len(r),0,-1))); print(len(E1),'reports'); print(r.head(12).round(3).to_string()); r.to_csv(D+'news-results/results_svm_news_inputs.csv',index=False,float_format='%.4f')
print('\nAfter seeing the above: DeBERTa against shuffled DeBERTa, and against story counts, on tradeable and on all usable pairs')
F=S['deberta']; V=S['volume_only']; tone=[f for f in F if f not in V]
for how,fn,src in [('all rows',direct,B),('news rows only',None,A)]:
    def go(F,src):
        if how=='all rows': return direct(F,src)
        global A; keep=A; A=src
        try: return newsrows_from(F,src)
        finally: A=keep
    def newsrows_from(F,src):
        out=np.full(len(T),np.nan)
        for a in Ms:
            i=((T.rep>=a)&(T.rep<a+pd.offsets.MonthBegin(1))).values; tr=src[src.ex<a]; te=T[i][['s','rep']].merge(src,on=['s','rep'],how='left')
            if i.any(): out[i]=mk().fit(tr[S2+F].values,tr.yR.values,wt(tr)).predict(te[S2+F].values)
        return out
    base,vol,real=go([],src),go(V,src),go(F,src); sh=[]
    for j in range(100):
        Z=src.copy(); h=Z[tone[0]].notna(); Z.loc[h,tone]=Z.loc[h,tone].values[rng.permutation(h.sum())]; sh.append(go(F,Z))
    for nm,m in [('tradeable',T.trade.values),('usable',np.ones(len(T),bool))]:
        r=lambda z:ic(z[m],T.R.values[m]); s=np.array([r(z) for z in sh]); print(f'{how:15s} {nm:10s} n={m.sum()} numbers {r(base):.3f} counts {r(vol):.3f} deberta {r(real):.3f} shuffled tone mean {s.mean():.3f} 95th {np.quantile(s,.95):.3f} share of shuffles at least as good {(s>=r(real)).mean():.2f}')
