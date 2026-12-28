"""FinBERT, DeBERTa (tone toward the named company) and a financial RoBERTa on every kept story."""
import sys,torch,time; from common import *
from transformers import AutoTokenizer,AutoModelForSequenceClassification as A
r=pd.read_parquet(D+'news_rows.parquet'); e=pd.read_parquet(D+'news_events.parquet').set_index(['s','rep']).name
MODELS={'finbert':'ProsusAI/finbert','deberta':'yangheng/deberta-v3-base-absa-v1.1','roberta':'mrm8488/distilroberta-finetuned-financial-news-sentiment-analysis'}
r['name']=[e[(a,b)] for a,b in zip(r.s,r.rep)]
for k,m in MODELS.items():
    t=time.time(); tok=AutoTokenizer.from_pretrained(m); mod=A.from_pretrained(m).to('mps').eval()
    L={i:l.lower() for i,l in mod.config.id2label.items()}; ip=[i for i,l in L.items() if 'pos' in l][0]; ineg=[i for i,l in L.items() if 'neg' in l][0]
    order=r['head'].str.len().sort_values().index; P=np.zeros((len(r),2)); pos={x:i for i,x in enumerate(r.index)}
    for i in range(0,len(order),64):
        ix=order[i:i+64]; h=r.loc[ix,'head'].tolist()
        b=tok(h,r.loc[ix,'name'].tolist(),padding=True,truncation=True,max_length=96,return_tensors='pt') if k=='deberta' else tok(h,padding=True,truncation=True,max_length=96,return_tensors='pt')
        with torch.no_grad(): p=mod(**b.to('mps')).logits.float().softmax(-1).cpu().numpy()
        P[[pos[x] for x in ix]]=p[:,[ip,ineg]]
    r[k+'_pos']=P[:,0]; r[k+'_neg']=P[:,1]; print(k,m,L,round(time.time()-t),'s',flush=True)
r.to_parquet(D+'news_scored.parquet')
print(r[[c for c in r if c.endswith(('pos','neg'))]].mean().round(3).to_dict())
for k in MODELS: r[k]=r[k+'_pos']-r[k+'_neg']
print(r[list(MODELS)].corr().round(2)); print(r.sample(8,random_state=1)[['name','head']+list(MODELS)].round(2).to_string())
