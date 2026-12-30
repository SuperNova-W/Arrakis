"""Cut news at 19:00 UTC on the entry day, drop duplicates, keep stories naming the company."""
from common import *; import json,glob,re
nm=pd.read_csv(D+'../parquet/symbol.csv').set_index('act_symbol').security_name.to_dict()
ALIAS={'GOOGL':['google','alphabet'],'META':['meta','facebook','instagram'],'DIS':['disney'],'BA':['boeing'],'AAPL':['apple'],'HOOD':['robinhood'],'CRM':['salesforce'],'WMT':['walmart'],'JPM':['jpmorgan'],'GM':['general motors','gm'],'GE':['ge aerospace','general electric'],'MS':['morgan stanley'],'BAC':['bank of america'],'GS':['goldman'],'C':['citigroup','citi'],'F':['ford'],'T':['at&t'],'UPS':['ups','united parcel'],'HD':['home depot'],'PG':['procter']}
STOP={'the','inc','inc.','corp','corp.','corporation','company','co.','holdings','group','ltd','plc','class','common','american','united','first','new','general','global','international','international,'}
def keys(s):
    if s in ALIAS: return ALIAS[s]
    w=[x.strip(',.').lower() for x in str(nm.get(s,s)).split(' - ')[0].split()]
    k=[]
    for x in w:
        k.append(x)
        if x not in STOP: break
    return [' '.join(k)]
rows=[];ev=[]
for f in sorted(glob.glob(D+'../news/*.json')):
    j=json.load(open(f)); s=j['s']; cut=pd.Timestamp(j['en']+' 19:00',tz='UTC').timestamp(); ks=keys(s)
    rx=re.compile(r'(?<![\w])('+'|'.join(map(re.escape,ks))+r')(?![\w])',re.I); tk=re.compile(r'(?<![\w])'+re.escape(s)+r'(?![\w])')
    seen=set(); tot=0; keep=[]
    for a in sorted(j['news'],key=lambda a:-a['datetime']):
        if a['datetime']>cut or a['datetime']%86400==0: continue
        h=re.sub(r'\s+',' ',a['headline']).strip(); key=re.sub(r'\W','',h.lower())
        if not h or key in seen: continue
        seen.add(key); tot+=1
        if rx.search(h) or (len(s)>1 and tk.search(h)): keep.append((s,j['rep'],(cut-a['datetime'])/86400,a['source'],h,re.sub(r'\s+',' ',a['summary'])[:300]))
    ages=np.array([k[2] for k in keep])
    ev.append((s,j['rep'],ks[0],tot,len(keep),int((ages<=2).sum()) if len(ages) else 0))
    rows+=keep[:40]
pd.DataFrame(ev,columns=['s','rep','name','n_all','n_named','n_last2']).to_parquet(D+'news_events.parquet')
r=pd.DataFrame(rows,columns=['s','rep','age','source','head','summ']); r.to_parquet(D+'news_rows.parquet'); e=pd.DataFrame(ev,columns=['s','rep','name','n_all','n_named','n_last2'])
print(len(e),'events',len(r),'stories; events with <3 named',(e.n_named<3).sum(),'median named',e.n_named.median()); print(e[e.n_named<3].name.value_counts().head(25).to_dict())
