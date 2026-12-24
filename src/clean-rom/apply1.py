import os, sys, shutil
import os; W=os.environ['WORK']                  # working folder, see README
M=W+'/new/m/'
def put(src,dst):
    d=M+dst; assert os.path.isfile(d) and not os.path.islink(d), d
    s=os.stat(d); x=os.getxattr(d,'security.selinux')
    b=open(src,'rb').read()
    with open(d,'r+b') as f: f.write(b); f.truncate(len(b)); f.flush()
    os.utime(d,(s.st_atime,s.st_mtime)); n=os.stat(d)
    assert (n.st_uid,n.st_gid,n.st_mode)==(s.st_uid,s.st_gid,s.st_mode) and os.getxattr(d,'security.selinux')==x
def drop(d):
    p=M+d; assert os.path.isdir(p); shutil.rmtree(p); print('removed',d)
if __name__=='__main__':
    for a in ('system/system/app/Rxd_AD','system/system/app/AiotFota','system/system/app/ExtWeather','system/system/priv-app/ExtInstruction','system/system/priv-app/LMLoopTest'): 
        if os.path.isdir(M+a): drop(a)
    F=W+'/files/'
    for r,d,f in os.walk(F):
        for x in f:
            p=os.path.join(r,x); put(p,p[len(F):]); print('patched',p[len(F):])
    for b in ('lib','lib64'): put(W+'/mod/system/%s/libandroid_runtime.so'%b,'system/system/%s/libandroid_runtime.so'%b); print('clean libandroid_runtime',b)
    N=W+'/r/root/new/'
    for i in ('arm64','arm'):
        for x in sorted(os.listdir(N+i)):
            if x.endswith('.vdex'):
                assert os.path.islink(M+'system/system/framework/%s/%s'%(i,x)); 
                if i=='arm64': put(N+i+'/'+x,'system/system/framework/'+x)
            else: put(N+i+'/'+x,'system/system/framework/%s/%s'%(i,x))
    print('boot image installed')
