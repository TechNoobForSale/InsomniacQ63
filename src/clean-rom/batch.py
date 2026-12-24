import os,sys,subprocess,time
import os; W=os.environ['WORK']                  # working folder, see README
from oat import oat
from concurrent.futures import ThreadPoolExecutor
R=W+'/new/m/'; O=W+'/n/root/out/odex/'; jobs=[]
for base in ('system/system','product','vendor'):
    for r,_,f in os.walk(R+base):
        for x in f:
            if not x.endswith('.odex') or x=='services.odex': continue
            isa=os.path.basename(r); par=os.path.dirname(os.path.dirname(r)); n=x[:-5]
            dex=[par+'/'+n+e for e in('.apk','.jar') if os.path.exists(par+'/'+n+e)]; assert len(dex)==1,(r,x)
            d=oat(r+'/'+x)[2]; ph='/'+dex[0][len(R):].replace('system/system','system',1)
            jobs.append((os.path.getsize(dex[0]),isa,d['compiler-filter'],ph,r+'/'+x,dex[0]))
jobs.sort(reverse=True); print(len(jobs),'jobs',sum(j[0] for j in jobs)>>20,'MB')
def go(j):
    sz,isa,f,ph,ox,dex=j; out='/out/odex/%s%s'%(isa,os.path.dirname(ph)); os.makedirs(W+'/n/root'+out,exist_ok=True)
    n=os.path.basename(ox)[:-5]
    if os.path.exists(W+'/n/root%s/%s.ok'%(out,n)): return
    ex=[] 
    if f!='quicken': ex=['--resolve-startup-const-strings=true']
    if os.path.exists(dex+'.prof'): ex+=['--profile-file='+ph+'.prof']
    t=time.time(); p=subprocess.run(['bash',os.path.join(os.path.dirname(os.path.abspath(__file__)),'odex.sh'),W+'/n/run.sh',isa,f,ph,out,*ex],capture_output=True,text=True)
    if p.returncode: print('FAIL',ph,isa,p.returncode,p.stderr[-300:],flush=True)
    else:
        open(W+'/n/root%s/%s.ok'%(out,n),'w'); 
        if p.stderr.strip() or time.time()-t>20: print(ph,isa,f,round(time.time()-t),'s',p.stderr[-200:],flush=True)
with ThreadPoolExecutor(4) as e: list(e.map(go,jobs))
print('done')
