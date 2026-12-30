"""Follow the picks: buy at the next quote, sell when the bid beats keeping it, else hold to expiry. Then run the shared pot."""
import sys,numpy as np,pandas as pd,duckdb
from ranges import D,H,DEV,TAG,load,saved,fair
from trade import FEE,Book,LEAN
POT=250000.; RISK=.01; OPEN=.20; MU=.10; PW=.25; KELLY=.25
def follow(P,B,book,sell=True):
    """P: picks d,s,x,k,kind. Adds fill day and price, exit day, money back per share."""
    P=P.sort_values('d',kind='stable').reset_index(drop=True); P['id']=np.arange(len(P)); c=duckdb.connect(); c.execute("set memory_limit='3GB'; set threads=4"); c.register('b',B[['d','s','x','cf']].assign(i=np.arange(len(B),dtype='int32'))); P['cf0']=B.cf.values[P.i]; c.register('p',P[['id','d','s','x','k','kind','cf0']])
    # sp: splits since the signal. The same option then has strike k/sp and sp times as many shares; everything below is per share of the day of the signal
    # a straddle needs both legs quoted; days whose forecast is missing cannot be used to buy or sell
    Z=[]  # one quarter of picks at a time, to fit in memory
    for _,ids in P.groupby(P.d.dt.to_period('Q')).id:
        z=c.execute(f"""with w as (select p.id,p.kind,p.s,p.x,b.d,b.i,b.cf/p.cf0 sp,(round(p.k*p.cf0/b.cf*100))::bigint kc from p join b on b.s=p.s and b.x=p.x and b.d>p.d where p.id between {ids.min()} and {ids.max()}),
          q as (select d,s,x,(round(k*100))::bigint kc,cl,bid,ask from '{D}quotes.parquet' where d between '{P.d[ids].min().date()}' and '{P.x[ids].max().date()}')
          select w.id,w.d,any_value(w.i) i,any_value(w.sp) sp,sum(q.bid) bid,sum(q.ask) ask from w join q on q.d=w.d and q.s=w.s and q.x=w.x and q.kc=w.kc and (w.kind=2 or q.cl=(w.kind=1)) group by w.id,w.d,w.kind having count(*)=case when w.kind=2 then 2 else 1 end order by 1,2""").df(); Z.append(z.astype({'id':'int32','i':'int32','bid':'float32','ask':'float32'}))
    Z=pd.concat(Z,ignore_index=True); Z['d']=pd.to_datetime(Z.d); Z=Z.merge(P[['id','k','kind','x']].assign(d0=P.d),on='id')
    legs=np.where(Z.kind==2,2,1); Z['cost']=Z.ask+FEE*legs; Z['ev'],Z['pw'],Z['r2']=book.value(Z.i.values,(Z.k/Z.sp).values,Z.kind.values,Z.cost.values); Z['mu']=Z.ev/Z.cost-1; Z['net']=(Z.bid-FEE*legs)*Z.sp; Z['ev']*=Z.sp
    first=Z.groupby('id').head(1).set_index('id'); ok=(first.d-first.d0<=pd.Timedelta('4D'))&(first.mu>=MU)&(first.pw>=PW)&(first.ask>=.10)&(first.ask-first.bid<=.25*(first.ask+first.bid)/2); F=first[ok].copy(); F['cost']*=F.sp
    P=P.join(F[['d','cost','bid','mu','pw','r2','i','sp']].rename(columns=lambda c:'f_'+c),on='id'); P=P[P.f_cost.notna()].copy()
    H=Z[Z.id.isin(P.id)].merge(P[['id','f_d']],on='id'); H=H[H.d>H.f_d]; S=H[H.net>H.ev].groupby('id').head(1).set_index('id') if sell else H.iloc[:0].set_index('id')
    i=P.f_i.astype(int).values; ST=B.f.values[i]*np.exp(B.lr.values[i])*P.f_sp.values; e=ST-P.k.values; pay=np.where(P.kind==1,np.maximum(e,0),np.where(P.kind==0,np.maximum(-e,0),np.abs(e))); pay=np.maximum(pay-FEE*(pay>0),0)
    P['sold']=P.id.isin(S.index); P['out_d']=np.where(P.sold,P.id.map(S.d),B.xd.values[i]); P['out_d']=pd.to_datetime(P.out_d); P['back']=np.where(P.sold,P.id.map(S.net),pay); P['ret']=P.back/P.f_cost-1; P['nrep']=B.nrep.values[i]; P['hold_ret']=pay/P.f_cost-1
    return P
def one_open(P):  # earliest signal first; next trade in a stock only after the last one closed
    keep=[]; free={}
    for r in P.sort_values(['d','g'],ascending=[True,False]).itertuples():
        if r.d>=free.get(r.s,pd.Timestamp(0)): keep.append(r.Index); free[r.s]=r.out_d
    return P.loc[keep]
def pot(P):
    cash=POT; live=[]; led=[]; free={}
    for day,g in P.sort_values(['f_d','g'],ascending=[True,False]).groupby('f_d'):
        for t in [t for t in live if t[0]<=day]: cash+=t[2]; live.remove(t)
        eq=cash+sum(t[1] for t in live)
        for r in g.itertuples():
            if r.d<free.get(r.s,pd.Timestamp(0)): continue
            share=min(KELLY*r.f_mu/r.f_r2,RISK); n=int(min(share*POT,RISK*POT)//(r.f_cost*100)); c=n*r.f_cost*100
            if n<1 or sum(t[1] for t in live)+c>OPEN*POT or c>cash: continue
            live.append((r.out_d,c,n*r.back*100)); cash-=c; free[r.s]=r.out_d; led.append((r.Index,n,c,n*r.back*100-c))
    return pd.DataFrame(led,columns=['ix','lots','stake','profit']).set_index('ix').join(P)
def boot(v,mo,reps=4000):
    r=np.random.default_rng(0); u,ix=np.unique(mo,return_inverse=True); s=np.bincount(ix,v); n=np.bincount(ix); J=r.integers(0,len(u),(reps,len(u))); return np.percentile(s[J].sum(1)/n[J].sum(1),[2.5,97.5]) if len(u)>1 else (np.nan,np.nan)
def line(T): 
    if not len(T): return dict(trades=0)
    lo,hi=boot(T.ret.values,T.f_d.dt.to_period('M').astype(str)); return dict(trades=len(T),win=(T.ret>0).mean()*100,avg=T.ret.mean()*100,lo=lo*100,hi=hi*100,expected=T.f_mu.mean()*100,if_held=T.hold_ret.mean()*100,sold=T.sold.mean()*100,calls=(T.kind==1).mean()*100,puts=(T.kind==0).mean()*100)
def picks(C): 
    C=C[(C.mu>=MU)&(C.pw>=PW)].copy(); C['g']=C.mu**2/C.r2; return C.sort_values('g',ascending=False,kind='stable').drop_duplicates(['s','d'])
def study(name,B,book,C,groups,sell=True):
    rows={}; P=picks(C); P=follow(P[fair(P)|P.s.isin(T25)],B,book,sell); ok=fair(P); t25=P.s.isin(T25); out={}
    for g,m in (('fair list',ok),('the 25',t25)):
        T=one_open(P[m]); K=pot(P[m]); out[g]=(T,K); rows[(name,g)]={**line(T),'pot_trades':len(K),'pot_wins':int((K.profit>0).sum()) if len(K) else 0,'pot_profit':K.profit.sum() if len(K) else 0.,'pot_best':K.profit.max() if len(K) else 0.}
    return pd.DataFrame(rows).T,out
T25='NFLX UNH TSLA META INTC PLTR DIS AMD UBER AMZN NVDA MSFT GOOGL AVGO MU ORCL CRM NOW DELL HOOD COIN WMT NKE CVNA BA'.split()
if __name__=='__main__':
    b,_=load(); B=b[b.q.isin(DEV)].reset_index(drop=True); pd.set_option('display.width',250); R=[]
    for name in sys.argv[1:]:
        book=Book(B,saved(name,B,DEV,mmap_mode='r'),name in LEAN); r,out=study(name,B,book,pd.read_parquet(D+f'c_{name}_{TAG}.parquet'),None); R.append(r)
        for g,(T,K) in out.items(): T.to_parquet(D+f't_{name}_{g.replace(" ","_")}_{TAG}.parquet'); K.to_parquet(D+f'k_{name}_{g.replace(" ","_")}_{TAG}.parquet')
    R=pd.concat(R).astype(float).round(1).rename_axis(['model','stocks']); R.to_csv(f'{H}/results_trades_{TAG}.csv') if len(R)>=14 or TAG!='dev' else None; print(R.to_string())
    if TAG=='dev': pd.read_parquet(D+f'cal_market_{TAG}.parquet').groupby(['kind','b'],observed=True).agg(n=('n','sum'),paid_back_of_mid=('rv','mean'),after_costs=('rc','mean')).round(3).to_csv(f'{H}/results_option_prices_{TAG}.csv')
