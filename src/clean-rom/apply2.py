import os,sys
import os; W=os.environ['WORK']                  # working folder, see README
from apply1 import put, M
O=W+'/n/root/out/odex/'; n=0
for i in ('arm64','arm'):
    for r,_,f in os.walk(O+i):
        for x in f:
            if x.endswith(('.odex','.vdex')):
                ph=r[len(O+i):]; t=('system'+ph if ph.startswith('/system') else ph[1:])+'/oat/%s/%s'%(i,x)
                put(r+'/'+x,t); n+=1
for x in ('services.odex','services.vdex','services.art'): put(W+'/n/root/out/fw64/'+x,'system/system/framework/oat/arm64/'+x); n+=1
print(n,'files')
