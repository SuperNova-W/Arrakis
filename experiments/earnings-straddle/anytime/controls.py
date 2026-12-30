"""Part 4 controls, run before the real result is read. A forecast secretly told part of each outcome must make money; the same forecast handed to other stocks of the day must not."""
import numpy as np,pandas as pd; from ranges import DEV,TAU,load,saved; from trade import Book,screen; from simulate import picks,follow,one_open,fair,line
b,_=load(); B=b[b.q.isin(DEV)].reset_index(drop=True); M=np.array(saved('market',B,DEV)); r=np.random.default_rng(5); z=B.z.abs().clip(.1,4).values
told=np.exp(.5*np.log(z/.8)+r.normal(0,.3,len(B))); told/=told.mean(); swap=pd.Series(told).groupby(B.d).transform(lambda v:r.permutation(v.values)).values; out={}
for n,s in (('told part of the outcome',told),('same forecast, wrong stock',swap)):
    book=Book(B,(M*s[:,None]).astype('float32')); C,_=screen(B,book,DEV,'2024-12-31',min_ret=.10); P=picks(C); P=follow(P[fair(P)],B,book); out[n]=line(one_open(P))
print(pd.DataFrame(out).T.astype(float).round(1).to_string())
