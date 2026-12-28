"""Part 2: value every quoted call, put and straddle with a range forecast, pick, buy at the next session's ask, sell or hold to expiry."""
import sys,numpy as np,pandas as pd,duckdb
from ranges import D,TAU,DEV,CON
from scipy.stats import t as T4
FEE=.0065; G=(np.arange(200)+.5)/200  # commission a share, one side; 200 equally likely prices

def grid(Q,sd,lean=False):  # 39 forecast quantiles -> 200 equally likely values of price/forward, tails by a t(4) curve, average moved to the forward price unless the model may lean
    lo,hi=TAU[0],TAU[-1]; out=np.empty((len(Q),200),'float32'); m=(G>=lo)&(G<=hi); i=np.clip(np.searchsorted(TAU,G[m])-1,0,37); a=(G[m]-TAU[i])/(TAU[i+1]-TAU[i])
    out[:,m]=Q[:,i]*(1-a)+Q[:,i+1]*a; l,h=G<lo,G>hi; out[:,l]=Q[:,:1]*(T4.ppf(G[l],4)/T4.ppf(lo,4)); out[:,h]=Q[:,-1:]*(T4.ppf(G[h],4)/T4.ppf(hi,4))
    s=np.exp(np.clip(out*sd[:,None],-5,2)); return s if lean else s/s.mean(1,keepdims=True)
LEAN=('quantile','net')
class Book:
    """Forecasts for a set of rows, looked up by position."""
    def __init__(self,B,Q,lean=False): self.lean=lean; self.f=B.f.values.astype('float32'); self.sd=B.sd.values.astype('float32'); self.Q=Q
    def value(self,i,k,kind,cost=None,chunk=100000):  # kind 1 call, 0 put, 2 straddle -> average payoff after the exit fee, chance of profit, mean squared return
        n=len(i); ev=np.empty(n,'float32'); pw=np.full(n,np.nan,'float32'); r2=pw.copy()
        for a in range(0,n,chunk):
            z=slice(a,a+chunk); j=i[z]; u,inv=np.unique(j,return_inverse=True); S=grid(self.Q[u],self.sd[u],self.lean)[inv]*self.f[j][:,None]; e=S-k[z][:,None].astype('float32'); kd=kind[z][:,None]
            p=np.where(kd==1,np.maximum(e,0),np.where(kd==0,np.maximum(-e,0),np.abs(e))); p=np.maximum(p-FEE*(p>0),0); ev[z]=p.mean(1)
            if cost is not None: c=cost[z][:,None].astype('float32'); r=p/c-1; pw[z]=(r>0).mean(1); r2[z]=(r*r).mean(1)
        return ev,pw,r2
def quotes(B,quarter=None,where='true'):
    c=duckdb.connect(); c.execute("set memory_limit='3GB'; set threads=4"); c.register('b',B[['d','s','x']].assign(i=np.arange(len(B),dtype='int32')))
    if quarter is not None: where+=f" and q.d between '{quarter.start_time.date()}' and '{quarter.end_time.date()}'"
    q=c.execute(f"""with q as (select q.*,b.i from '{D}quotes.parquet' q join b on b.d=q.d and b.s=q.s and b.x=q.x where {where}),
      st as (select a.d,a.s,a.x,a.k,2::tinyint kind,a.bid+p.bid bid,a.ask+p.ask ask,a.dl+p.dl dl,a.i from q a join q p on p.i=a.i and p.k=a.k and a.cl and not p.cl)
      select d,s,x,k,cl::tinyint kind,bid,ask,dl,i from q union all select * from st""").df(); q['d']=pd.to_datetime(q.d); q['x']=pd.to_datetime(q.x); return q
def screen(B,book,quarters,last,min_ret=.05):
    """Every contract whose expected return after the ask and fees is at least `min_ret`. Entry expiries end by `last`."""
    out=[]; cal=[]
    for q in quarters:
        a=quotes(B,q,f"q.x<='{last}'"); a=a[(a.ask>=.10)&((a.ask-a.bid)<=.25*(a.ask+a.bid)/2)].reset_index(drop=True); cost=(a.ask+FEE*np.where(a.kind==2,2,1)).values
        ev,pw,r2=book.value(a.i.values,a.k.values,a.kind.values,cost); a['cost']=cost; a['ev']=ev; a['mu']=ev/cost-1; a['pw']=pw; a['r2']=r2
        lr=B.lr.values[a.i.values]; S=B.f.values[a.i.values]*np.exp(lr); e=S-a.k; pay=np.where(a.kind==1,e.clip(lower=0),np.where(a.kind==0,(-e).clip(lower=0),e.abs())); a['pay']=np.maximum(pay-FEE*(pay>0),0); a['mid']=(a.bid+a.ask)/2
        a['b']=pd.cut(np.where(a.kind==2,9,a.dl.abs()),[0,.1,.25,.4,.6,.8,1,10],labels=['<.1','.1-.25','.25-.4','.4-.6','.6-.8','>.8','pair'])
        a['w']=1/a.groupby(['d','kind']).mid.transform('size'); cal.append(a.assign(m=a.d.dt.to_period('M'),fv=a.ev/a.mid,rv=a.pay/a.mid,rc=a.pay/a.cost-1).groupby(['m','kind','b'],observed=True).agg(n=('w','size'),fv=('fv','mean'),rv=('rv','mean'),rc=('rc','mean')).reset_index()); out.append(a[a.mu>=min_ret].drop(columns=['w','b']))
    return pd.concat(out,ignore_index=True),pd.concat(cal,ignore_index=True)
if __name__=='__main__':
    from ranges import load
    name=sys.argv[1]; b,_=load(); B=b[b.q.isin(DEV)].reset_index(drop=True); book=Book(B,np.load(D+f'q_{name}_{DEV[0]}_{DEV[-1]}.npy',mmap_mode='r'),name in LEAN); C,cal=screen(B,book,DEV,'2024-12-31')
    C.to_parquet(D+f'c_{name}_dev.parquet'); cal.to_parquet(D+f'cal_{name}_dev.parquet'); print(len(C)); print(cal.groupby(['kind','b'],observed=True).agg(n=('n','sum'),forecast=('fv','mean'),actual=('rv','mean'),after_costs=('rc','mean')).round(3).to_string())
