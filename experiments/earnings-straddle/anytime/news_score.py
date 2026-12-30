"""FinBERT score for every distinct FNSPID headline from 2019-12 on. Output stays local."""
import time,torch,numpy as np,pandas as pd; from transformers import AutoTokenizer,AutoModelForSequenceClassification as A; from ranges import D
r=pd.concat(c[c.source_calendar_date>='2019-12-01'] for c in pd.read_csv(D+'../../fnspid/normalized/sector_articles_fresh_2026-11-08.csv',usecols=['symbol','source_calendar_date','title'],dtype=str,chunksize=50000))
r=r.rename(columns={'symbol':'s','source_calendar_date':'nd','title':'h'}); r['h']=r.h.str.strip(); r=r[r.h.str.len()>10].drop_duplicates(); r['nd']=pd.to_datetime(r.nd)
u=r.h.drop_duplicates(); u=u.loc[u.str.len().sort_values().index]; print(len(r),'stories',len(u),'headlines',r.s.nunique(),'stocks',r.nd.min(),r.nd.max(),flush=True)
m='ProsusAI/finbert'; tok=AutoTokenizer.from_pretrained(m); mod=A.from_pretrained(m).to('mps').eval(); L={l.lower():i for i,l in mod.config.id2label.items()}; out=[]; t=time.time()
for i in range(0,len(u),128):
    with torch.no_grad(): p=mod(**tok(u.iloc[i:i+128].tolist(),padding=True,truncation=True,max_length=64,return_tensors='pt').to('mps')).logits.float().softmax(-1).cpu().numpy()
    out.append(p[:,L['positive']]-p[:,L['negative']])
    if i%25600==0: print(i,round(time.time()-t),flush=True)
r['score']=r.h.map(dict(zip(u,np.concatenate(out)))).astype('float32'); r.drop(columns='h').to_parquet(D+'fnspid_scores.parquet'); print(r.score.describe())
