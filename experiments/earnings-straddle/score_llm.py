"""Local LLM reads up to 20 headlines per report and rates the setup. Resumable."""
from common import *; import json,urllib.request,concurrent.futures as cf,os,time
r=pd.read_parquet(D+'news_rows.parquet'); e=pd.read_parquet(D+'news_events.parquet'); out=D+'llm.jsonl'
done={(x['s'],x['rep']) for x in map(json.loads,open(out))} if os.path.exists(out) else set()
F=['tone','disagreement','uncertainty','big_event','surprise_risk']
SCH={'type':'object','properties':{k:{'type':'integer'} for k in F},'required':F}
def ask(ev):
    h=r[(r.s==ev.s)&(r.rep==ev.rep)].sort_values('age').head(20)['head'].tolist()
    p=f"""You are an equity options analyst. {ev['name'].title()} ({ev.s}) reports earnings within a day. Headlines from the last 11 days:
"""+'\n'.join('- '+x[:180] for x in h)+"""
Rate using only these headlines. Use the full range and avoid defaulting to the middle.
tone: -5 very negative to 5 very positive for the company.
disagreement: 0 all stories agree to 10 strongly conflicting views.
uncertainty: 0 outcome looks routine to 10 highly uncertain.
big_event: 0 nothing unusual to 10 a major pending event (lawsuit, merger, CEO change, product, regulation).
surprise_risk: 0 a small price move is likely after earnings to 10 an unusually large move for this company is likely.
Answer as JSON."""
    q=urllib.request.Request('http://127.0.0.1:11434/api/chat',json.dumps({'model':'qwen3:4b','think':False,'stream':False,'format':SCH,'options':{'temperature':0,'seed':1,'num_ctx':2048,'num_predict':80},'messages':[{'role':'user','content':p}]}).encode(),{'Content-Type':'application/json'})
    try: a=json.loads(json.load(urllib.request.urlopen(q,timeout=180))['message']['content']); return dict(s=ev.s,rep=ev.rep,**{k:a[k] for k in F})
    except Exception as x: return dict(s=ev.s,rep=ev.rep,error=str(x))
todo=[ev for _,ev in e[e.n_named>=3].sort_values('rep').iterrows() if (ev.s,ev.rep) not in done]; print('todo',len(todo),flush=True); t=time.time(); bad=0
with cf.ThreadPoolExecutor(4) as ex, open(out,'a') as f:
    for i,a in enumerate(ex.map(ask,todo)):
        if 'error' in a: bad+=1; print(a,flush=True); continue
        f.write(json.dumps(a)+'\n'); f.flush()
        if i%50==0: print(i,round(time.time()-t),'s bad',bad,flush=True)
print('DONE bad',bad)
