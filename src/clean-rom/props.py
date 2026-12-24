import os,sys
import os; W=os.environ['WORK']                  # working folder, see README
from apply1 import put, M
FP_OLD='samsung/samsung/samsung:10/QP1A.190711.020/mp1V9402:user/release-keys'
FP_NEW='alps/full_k63v2_64_bsp/k63v2_64_bsp:10/QP1A.190711.020/mp1V9402:user/release-keys'
E={'system/system/build.prop':{'ro.system.build.fingerprint='+FP_OLD:'ro.system.build.fingerprint='+FP_NEW,'ro.product.model=S26 Ultra':'ro.product.model=Q63i','ro.product.brand=samsung':'ro.product.brand=alps','ro.product.name=S22':'ro.product.name=full_k63v2_64_bsp','ro.product.device=SM-S9080':'ro.product.device=k63v2_64_bsp','ro.product.manufacturer=samsung':'ro.product.manufacturer=alps','ro.build.product=SM-S9080':'ro.build.product=k63v2_64_bsp','ro.build.description=samsung-user 10 QP1A.190711.020 mp1V9402 release-keys':'ro.build.description=full_k63v2_64_bsp-user 10 QP1A.190711.020 mp1V9402 release-keys','ro.build.display.id=Q63i-4M-lyx63-S1-197-en-v07-20260812':'ro.build.display.id=Q63i-4M-lyx63-S1-197-en-v07-20260812-clean1'},
 'product/build.prop':{'ro.product.build.fingerprint='+FP_OLD:'ro.product.build.fingerprint='+FP_NEW},
 'vendor/build.prop':{'ro.vendor.build.fingerprint='+FP_OLD:'ro.vendor.build.fingerprint='+FP_NEW,'ro.bootimage.build.fingerprint='+FP_OLD:'ro.bootimage.build.fingerprint='+FP_NEW}}
for f,m in E.items():
    L=open(W+'/sup/m/'+f,encoding='latin1').read().split('\n')
    for a,b in m.items():
        assert L.count(a)==1,(f,a); L[L.index(a)]=b
    open(W+'/t.prop','w',encoding='latin1').write('\n'.join(L)); put(W+'/t.prop',f)
