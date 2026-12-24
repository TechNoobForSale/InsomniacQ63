"""Code patches for the Q63i stock ROM: malware hooks and the fake spec engine."""
import os
import struct
import sys

from dexpatch import Dex
from zippatch import Zip

SYS, OUT = sys.argv[1], sys.argv[2]
VOID, RET, RETOBJ, RETW = 0x000e, 0x000f, 0x0011, 0x0010


def const4(reg, v):
    return 0x12 | reg << 8 | (v & 15) << 12


def cstr(d, reg, s):
    i = d.string(s)
    return [0x1a | reg << 8, i] if i < 65536 else [0x1b | reg << 8, i & 0xffff, i >> 16]


def call(op, d, m, *regs):
    r = list(regs) + [0] * (4 - len(regs))
    return [op | len(regs) << 12, d.method(m), r[0] | r[1] << 4 | r[2] << 8 | r[3] << 12]


VIRT, STATIC = 0x6e, 0x71


def framework(z):
    d = Dex(z.read("classes.dex"))
    d.body("Landroid/app/Activity;->ensureFakePkg(Ljava/lang/String;)V", [VOID], VOID)
    z.write("classes.dex", d.finish())

    d = Dex(z.read("classes2.dex"))
    S = "Landroid/os/SystemProperties;->"
    J = "Ljava/lang/String;"
    d.body(S + "get(%s)%s" % (J, J), call(STATIC, d, S + "native_get(%s)%s" % (J, J), 3) + [0x000c, RETOBJ], RETOBJ)
    d.body(S + "get(%s%s)%s" % (J, J, J), call(STATIC, d, S + "native_get(%s%s)%s" % (J, J, J), 3, 4) + [0x000c, RETOBJ], RETOBJ)
    P = "Landroid/os/ProjectManager;->"
    d.rename_string("Helio G99", "Helio P23")
    d.body(P + "getCpuName()" + J, cstr(d, 0, "Helio P23") + [RETOBJ], RETOBJ)
    d.body(P + "getAndroidVersion()" + J, cstr(d, 0, "10") + [RETOBJ], RETOBJ)
    d.body(P + "getRamMode()I", [const4(0, 0), RET], RET)
    d.body(P + "getRomMode()I", [const4(0, 0), RET], RET)
    at = [p for p, op, _ in d.insns(P + "getWifiName()" + J) if op == 0x62]
    assert len(at) == 1
    d.put(P + "getWifiName()" + J, at[0], [0x0062, d.field("Landroid/os/Build;->MODEL:" + J)])
    z.write("classes2.dex", d.finish())

    d = Dex(z.read("classes3.dex"))
    T = "Landroid/widget/TextViewUtils;->"
    n, regs = d.code(T + "onTextSet(Landroid/widget/TextView;Ljava/lang/CharSequence;)Ljava/lang/CharSequence;")[1:]
    d.body(T + "onTextSet(Landroid/widget/TextView;Ljava/lang/CharSequence;)Ljava/lang/CharSequence;", [RETOBJ | (regs - 1) << 8], RETOBJ | (regs - 1) << 8)
    for m in ("onTextViewAttachedToWindow", "onTextViewDraw", "onTextViewMeasure"):
        d.body(T + m + "(Landroid/widget/TextView;)V", [VOID], VOID)
    mah = struct.unpack("<4H", struct.pack("<d", 2946.0))
    d.body("Lcom/android/internal/os/PowerProfile;->getAveragePowerFake()D", [0x0018, *mah, RETW], RETW)
    z.write("classes3.dex", d.finish())


def services(z):
    d = Dex(z.read("classes.dex"))
    H = "Lcom/android/server/am/ActivityManagerServiceHelper;->"
    d.body(H + "setDefaultNvram()V", [VOID], VOID)
    d.body(H + "registerfakeChange()V", [VOID], VOID)
    # '-' can't be part of a package name, so the special rights for the weather app can never match again
    d.rename_string("com.yun.wth.er", "com.yun.wth.--")
    z.write("classes.dex", d.finish())


def systemui(z):
    d = Dex(z.read("classes8.dex"))
    d.body("Lcom/android/systemui/SystemUIApplication;->initLiteHelper()V", [VOID], VOID)
    d.body("Lcom/android/systemui/qs/tiles/CellularTile;->getMobileValue()I", [const4(0, 3), RET], RET)
    d.rename_string("com.yun.wth.er", "com.yun.wth.--")
    z.write("classes8.dex", d.finish())
    d = Dex(z.read("classes6.dex"))
    d.body("Lcom/android/systemui/statusbar/policy/MobileSignalController;->getMobileValue()I", [const4(0, 3), RET], RET)
    z.write("classes6.dex", d.finish())


def settings(z):
    d = Dex(z.read("classes.dex"))
    F = "Lcom/android/settings/deviceinfo/firmwareversion/"
    for c in ("FirmwareVersionPreferenceController", "FirmwareVersionDetailPreferenceController"):
        d.body(F + c + ";->getSummary()Ljava/lang/CharSequence;", cstr(d, 0, "10") + [RETOBJ], RETOBJ)
    # Software information: keep super.onCreate, hide the five invented Samsung rows (0 and 7 to 10)
    m = "Lcom/android/settings/deviceinfo/SoftwareInformationFragment;->onCreate(Landroid/os/Bundle;)V"
    keep = d.insns(m)[0][2]
    screen = "Landroidx/preference/PreferenceFragmentCompat;->getPreferenceScreen()Landroidx/preference/PreferenceScreen;"
    get = "Landroidx/preference/PreferenceGroup;->getPreference(I)Landroidx/preference/Preference;"
    vis = "Landroidx/preference/Preference;->setVisible(Z)V"
    c = call(VIRT, d, screen, 3) + [0x000c, const4(1, 0), const4(2, 0)]
    hide = call(VIRT, d, get, 0, 2) + [0x040c] + call(VIRT, d, vis, 4, 1)
    c += hide + [const4(2, 7)]
    loop = len(c)
    c += hide + [0x02d8, 0x0102, 0x0413, 11]
    c += [0x34 | 2 << 8 | 4 << 12, (loop - len(c)) & 0xffff, VOID]
    n = d.code(m)[1]
    d.put(m, keep, c + [0] * (n - keep - len(c) - 1) + [VOID])
    N = "Lcom/android/settings/network/telephony/"
    d.body(N + "EnabledNetworkModeFakePreferenceController;->getAvailabilityStatus(I)I", [const4(0, 2), RET], RET)
    # the real "Preferred network type" row was wired to be always unavailable
    m = N + "EnabledNetworkModePreferenceController;->getAvailabilityStatus(I)I"
    ins = d.insns(m)
    p, op, _ = ins[-4]
    o = d.code(m)[0]
    w = d.u16(o + 2 * p)
    reg = w >> 8
    assert op == 0x38 and [i[1] for i in ins[-4:]] == [0x38, 0x1a, 0x71, 0x0f]
    d.put(m, p, [0x39 | reg << 8, d.u16(o + 2 * p + 2), const4(reg, 0), RET | reg << 8, 0, 0, 0])
    # the invented "RAM Plus" page is not reachable from a menu; keep it out of the settings search as well
    m = "Lcom/android/settingslib/search/SearchIndexableResourcesBase;-><init>()V"
    t = d.types.index("Lcom/android/settings/system/ExternalRamFragment;")
    o = d.code(m)[0]
    at = [p for p, op, _ in d.insns(m) if op == 0x1c and d.u16(o + 2 * p + 2) == t]
    assert len(at) == 1
    d.put(m, at[0], [0] * 5)
    z.write("classes.dex", d.finish())


def camera(z):
    d = Dex(z.read("classes.dex"))
    for m in ("FakeBackCamera", "FakeFrontCamera"):
        n = "Lcom/mediatek/camera/feature/setting/picturesize/PictureSizeHelper;->%s(Ljava/lang/String;I)Ljava/lang/String;" % m
        r = RETOBJ | (d.code(n)[2] - 2) << 8
        d.body(n, [r], r)
    z.write("classes.dex", d.finish())


for path, fn in (("system/system/framework/framework.jar", framework), ("system/system/framework/services.jar", services),
                 ("product/priv-app/MtkSystemUI/MtkSystemUI.apk", systemui), ("product/priv-app/MtkSettings/MtkSettings.apk", settings),
                 ("product/app/Camera/Camera.apk", camera)):
    z = Zip(os.path.join(SYS, path))
    fn(z)
    o = os.path.join(OUT, path)
    os.makedirs(os.path.dirname(o), exist_ok=True)
    z.save(o)
    print(path, sum(a != b for a, b in zip(z.d, z.orig)) if len(z.d) < 5e6 else "written")
