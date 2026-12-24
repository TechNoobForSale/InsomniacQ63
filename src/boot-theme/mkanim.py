#!/usr/bin/env python3
# Crop every frame to the area that ever changes and write Android's trim.txt, so the phone
# decodes about 1/20 of the pixels per frame. The picture on screen stays identical.
import os, sys, glob, io, zipfile
from PIL import Image
src, outdir = sys.argv[1:3]
W, H, FPS = 720, 1612, 24
BOX = (180, 720, 544, 880)
def frames(d):
    r = []
    for f in sorted(glob.glob(os.path.join(src, d, '*.png'))):
        im = Image.open(f).convert('RGB'); assert im.size == (W, H)
        c = im.crop(BOX); full = Image.new('RGB', (W, H)); full.paste(c, BOX[:2])
        assert full.tobytes() == im.tobytes(), f            # nothing outside the box
        b = io.BytesIO(); c.save(b, 'PNG', compress_level=9); r.append((os.path.basename(f), b.getvalue()))
    return r
def build(name, desc, parts):
    line = '%dx%d+%d+%d\n' % (BOX[2]-BOX[0], BOX[3]-BOX[1], BOX[0], BOX[1])
    with zipfile.ZipFile(os.path.join(outdir, name), 'w', zipfile.ZIP_STORED) as z:
        def put(n, d):
            i = zipfile.ZipInfo(n, (2026, 12, 23, 0, 0, 0)); i.external_attr = 0o100644 << 16; z.writestr(i, d)
        put('desc.txt', desc)
        for p, fr in parts:
            put(p + '/trim.txt', line * len(fr))
            for n, d in fr: put(p + '/' + n, d)
intro, loop = frames('part0'), frames('part1')
print(len(intro), 'intro +', len(loop), 'loop frames')
build('bootanimation_welcome.zip', '%d %d %d\np 1 0 part0\np 0 0 part1\n' % (W, H, FPS), [('part0', intro), ('part1', loop)])
build('shutanimation_welcome.zip', '%d %d %d\np 0 0 part0\n' % (W, H, FPS), [('part0', loop)])
