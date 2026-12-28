"""Does news improve each numbers model? Residual learners, monthly expanding, April-June 2026, same rows for all."""
from common import *; import json; from sklearn.linear_model import Ridge
P=pd.read_parquet(D+'stage2.parquet'); P['rep']=pd.to_datetime(P.rep)
r=pd.read_parquet(D+'news_scored.parquet'); e=pd.read_parquet(D+'news_events.parquet'); r['rep']=pd.to_datetime(r.rep); e['rep']=pd.to_datetime(e.rep)
r['w']=np.exp(-r.age/4); K=['finbert','deberta','roberta']; feats=[]
for k in K: r[k]=r[k+'_pos']-r[k+'_neg']
def agg(g):
    d={}
    for k in K:
        m=np.average(g[k],weights=g.w); new=g[g.age<=2][k]; old=g[g.age>2][k]
        d.update({k+'_tone':m,k+'_abs':abs(m),k+'_spread':g[k].std(ddof=0),k+'_neg':g[k+'_neg'].mean(),k+'_mix':min(g[k+'_pos'].mean(),g[k+'_neg'].mean()),k+'_shift':(new.mean()-old.mean()) if len(new)>1 and len(old)>1 else 0.})
    return pd.Series(d)
N=r.groupby(['s','rep']).apply(agg).reset_index().merge(e,on=['s','rep']); N=N[N.n_named>=3]
N['v_n']=np.log(N.n_named); N['v_all']=np.log(N.n_all); N['v_last']=N.n_last2/N.n_named; N['v_share']=N.n_named/N.n_all
L=pd.DataFrame([json.loads(x) for x in open(D+'llm.jsonl')]); L['rep']=pd.to_datetime(L.rep); LF=['tone','disagreement','uncertainty','big_event','surprise_risk']; L=L.rename(columns={k:'llm_'+k for k in LF})
N=N.merge(L,on=['s','rep'],how='inner'); V=['v_n','v_all','v_last','v_share']; six=lambda k:[k+x for x in ['_tone','_abs','_spread','_neg','_mix','_shift']]
S={'volume_only':V,**{k:V+six(k) for k in K},'llm':V+['llm_'+k for k in LF],'all_combined':V+sum(map(six,K),[])+['llm_'+k for k in LF]}
A=P.merge(N,on=['s','rep']); print('rows with prices and news',len(A),'by month',A.groupby(A.rep.dt.month).size().to_dict(),'tradeable',int(A.trade.sum()))
quant=[m for m in ['ridge','elastic_net','xgboost','lightgbm','catboost','random_forest','extra_trees','neural_net','svm','nearest_neighbors','tabpfn','blend','constant'] if m in A and A[m].notna().all()]
months=[pd.Timestamp(x) for x in ['2026-04-01','2026-05-01','2026-06-01']]; T=A[A.rep>='2026-04-01'].copy()
for m in quant:
    for k,F in S.items():
        c=f'{m}+{k}'; T[c]=np.nan
        for a in months:
            tr=A[A.ex<a]; te=T[(T.rep>=a)&(T.rep<a+pd.offsets.MonthBegin(1))]
            if not len(te): continue
            mu,sd=tr[F].mean(),tr[F].std()+1e-9
            T.loc[te.index,c]=te[m]+Ridge(alpha=100).fit(((tr[F]-mu)/sd).values,(tr.yR-tr[m]).values).predict(((te[F]-mu)/sd).values)
T.to_parquet(D+'stage3.parquet'); rows=[]
for m in quant:
    for k in [None]+list(S):
        c=m if k is None else f'{m}+{k}'; t=T[T.trade]; f=lambda d:((d[m]-d.yR)**2-(d[c]-d.yR)**2).mean()/((d.constant-d.yR)**2).mean()
        ci,pv=(boot(T,f,400) if k else ((0,0),np.nan))
        rows.append(dict(numbers=m,news=k or 'none',n=len(T),rank_corr=ic(T[c],T.yR),auc=auc(T.R>1,T[c]),r2_vs_constant=1-((T[c]-T.yR)**2).sum()/((T.constant-T.yR)**2).sum(),gain=f(T) if k else 0,lo=ci[0],hi=ci[1],p=pv,n_trade=len(t),rank_corr_trade=ic(t[c],t.yR)))
R=pd.DataFrame(rows); R.to_csv(D+'news-results/results_stage3.csv',index=False,float_format='%.4f')
print(R.pivot(index='numbers',columns='news',values='rank_corr').round(3).to_string()); print(R.pivot(index='numbers',columns='news',values='auc').round(3).to_string()); print(R.pivot(index='numbers',columns='news',values='gain').round(4).to_string()); print(R.sort_values('p').head(6).round(3).to_string(),'\ncombinations tested',int(R.p.notna().sum()))
M=N.merge(pd.read_parquet(D+'stage1.parquet').assign(rep=lambda d:pd.to_datetime(d.rep)),on=['s','rep']); M=M[M.y1.notna()]; c1=open(D+'stage1_choice.txt').read().strip(); M['res']=M.y1-M[c1]
print('\nMove size on',len(M),'reports: correlation of each news input with what the numbers missed')
Z=pd.DataFrame([(f,ic(M[f],M.res),ic(M[f],M.y1)) for f in S['all_combined']],columns=['input','with_error','with_move']); Z['t']=Z.with_error*np.sqrt(len(M)); print(Z.reindex(Z.with_error.abs().sort_values(ascending=False).index).head(14).round(3).to_string()); Z.to_csv(D+'news-results/results_news_inputs.csv',index=False,float_format='%.4f')
