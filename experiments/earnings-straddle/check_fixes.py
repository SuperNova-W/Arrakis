"""Proves the corrections of 2026-12-28 are really in the saved results, by recomputing them another way. Fails loudly. Run after everything else."""
import hashlib,json,re; from feature_sets import *; from models import make,NN,KNN,W; from sklearn.neural_network import MLPRegressor; from sklearn.svm import SVR
def ok(name,cond,note=''): print('ok  ' if cond else 'FAIL',name,note); assert cond,name
rd=lambda f:pd.read_parquet(D+f+'.parquet').assign(rep=lambda d:pd.to_datetime(d.rep))
I,P,S,Z,T=rd('stage2_inputs'),rd('svm'),rd('stage2'),rd('stage2b'),rd('stage2b_test'); G=pd.read_parquet(D+'stage2b_inputs.parquet'); H=P[P.trade]
# 1 commission: dollars for one contract, worked out as the C++ bot does
cpp=open('../../backend/services/straddle_bot/include/arrakis/straddle/bot.hpp').read(); fee=float(re.search(r'fee_per_leg = ([\d.]+)',cpp)[1]); e=H[H.exact]; ask=e.m_d+e.spr_d/2
usd=(e.cb+e.pb)*100-2*fee-ask*100-2*fee; ok('commission is in net',np.allclose(usd/(ask*100),e.net),f'{len(e)} real exits, ${4*fee:.2f} a straddle'); ok('same net in the grid',np.allclose(T.merge(H[['s','rep','net']],on=['s','rep'],suffixes=('','_p')).eval('net-net_p'),0))
# 2 neural net: the saved forecast is the average of 12 separately trained networks, in both rounds
q=pd.Period('2025Q1'); I['q']=I.rep.dt.to_period('Q'); lab=I[I.R.notna()]; tr,te=lab[lab.ex<q.start_time],lab[lab.q==q]; ok('step 2 average',np.allclose(S[[f'net_{i}' for i in range(12)]].mean(axis=1),S.neural_net))
m=W(MLPRegressor(hidden_layer_sizes=(32,16),alpha=3.,early_stopping=True,max_iter=200,random_state=3)).fit(tr[S2].values,tr.yR.values,wt(tr)).predict(te[S2].values); s=S.merge(te[['s','rep']].assign(m=m),on=['s','rep']); ok('network 3 matches a fresh fit',np.allclose(s.m,s.net_3),f'{len(s)} rows')
G['q']=G.rep.dt.to_period('Q'); a=G[G.known<q.start_time]; b=G[(G.q==q)&G.main]; f=scaler().fit(a[S2].values); X,Y=f.transform(a[S2].values),f.transform(b[S2].values); nets=np.column_stack([MLPRegressor(hidden_layer_sizes=(32,16),alpha=3.,early_stopping=True,max_iter=200,random_state=i).fit(X,a.yF.values,sample_weight=wt(a)).predict(Y) for i in range(12)])
z=b[['s','rep']].assign(avg=nets.mean(1),first=nets[:,0]).merge(Z[['s','rep','neural_net|old|more']],on=['s','rep']); ok('feature round uses the average',np.allclose(z.avg,z['neural_net|old|more']) and not np.allclose(z['first'],z['neural_net|old|more']))
import stage2c; fs2=stage2c.fair(); X,Y=fs2.fit_transform(a[S2].values),fs2.transform(b[S2].values); z=b[['s','rep']].assign(avg=NN(12).fit(X,a.yF.values,sample_weight=wt(a)).predict(Y),svm=SVR(C=.1,epsilon=.1).fit(X,a.yF.values,sample_weight=wt(a)).predict(Y)).merge(rd('stage2c'),on=['s','rep']); ok('scaling round uses the average and the repaired scaling',np.allclose(z.avg,z['neural_net|old-fair|more']) and np.allclose(z.svm,z['svm|old-fair|more']))
# 3 nearest neighbours: weights matter and are applied
k=make(False)['nearest_neighbors']; u=k().fit(tr[S2].values,tr.yR.values,np.ones(len(tr))).predict(te[S2].values); v=k().fit(tr[S2].values,tr.yR.values,wt(tr)).predict(te[S2].values); s=S.merge(te[['s','rep']].assign(u=u,v=v),on=['s','rep']); ok('neighbours weighted',np.allclose(s.v,s.nearest_neighbors) and not np.allclose(s.u,s.nearest_neighbors))
# 4 analyst inputs come from the last 60 days
import duckdb; c=duckdb.connect(); keys=I[['s','rep','lg']].assign(lg=lambda d:pd.to_datetime(d.lg)); c.register('k',keys); est=c.execute(f"with j as (select k.s,k.rep,e.count n,row_number() over(partition by k.s,k.rep order by e.date desc) z from k join '{D}../parquet/eps_est.parquet' e on e.act_symbol=k.s and e.date<=k.lg::date and e.date>k.lg::date-60) select s,rep,n from j where z=1").df(); est['rep']=pd.to_datetime(est.rep)
def stale(d): x=d[['s','rep','an_n']].merge(est,on=['s','rep'],how='left'); return int(((x.an_n-x.n).abs()>1e-6).sum()+(x.an_n.isna()!=x.n.isna()).sum())
ok('no stale analyst estimates',stale(I)==0,f'{stale(I)} of {len(I)}'+(f"; before the fix {stale(pd.read_parquet(D+'before-fix/stage2_inputs.parquet').assign(rep=lambda d:pd.to_datetime(d.rep)))}" if os.path.exists(D+'before-fix/stage2_inputs.parquet') else ''))
# 5 both rounds chose the same contract
F=rd('f2_opt'); w=H.merge(F,on=['s','rep'],suffixes=('','_2')); ok('same contract in both rounds',len(w)==len(H) and (pd.to_datetime(w.x)==pd.to_datetime(w.x_2)).all() and np.allclose(w.k,w.k_2) and np.allclose(w.m_d,w.m_d_2),f'{len(w)} test reports')
# 6 level: one method everywhere
LV=pd.concat([pd.read_parquet(D+f+'_levels.parquet') for f in ('stage2b','stage2c','tabpfn2')]).set_index(['q','config']).level
l=level(a,'yF',lambda x,y:W(SVR(C=.1,epsilon=.1)).fit(x[S2].values,x.yF.values,wt(x)).predict(y[S2].values))[0]; ok('grid level is the cross-fitted one',np.isclose(l,LV[(str(q),'svm|old|more')]),f'{l:.4f}')
g=H.groupby(H.rep.dt.to_period('Q').astype(str))['shift'].first(); d=(g-pd.Series({x:LV[(x,'svm|old|less')] for x in g.index})).abs().max(); ok('live SVM and its copy in the grid agree',d<.005,f'largest gap {d:.4f}')
d=T['nested#']-T.nested; n=d.groupby(T.q.astype(str)).agg(['min','max']); ok('nested rows use one of those levels each quarter',(n['max']-n['min']).max()<1e-9 and all(np.isclose(LV[x],n.loc[x,'min']).any() for x in n.index),n['min'].round(3).to_dict())
# 7 seal
for n,d in [('svm',P),('stage2',S),('grid',G)]: ok('no sealed outcome in '+n,(pd.to_datetime(d.ex)<SEAL).all() and (d.rep<SEAL).all())
ok('no sealed exit prices',F[pd.to_datetime(F.ex)>=SEAL][['xm','xb','c_x','av']].notna().sum().sum()==0 and I[pd.to_datetime(I.ex)>=SEAL].R.isna().all())
# 8 deployed files belong to these tables
sha=lambda f:hashlib.sha256(open(f,'rb').read()).hexdigest(); M='../../backend/deploy/straddle_models/'; J=json.load(open(M+'stage2.json')); ok('deployed model was trained on the rebuilt tables',J['base_sha256']==sha(D+'base.parquet') and J['options_sha256']==sha(D+'opt.parquet') and J['stage1_sha256']==sha(M+'stage1.json'),J['model_id'])
