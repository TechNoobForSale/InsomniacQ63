# Source code

Written for one phone, during the work, often in a hurry. It's here to be read and adapted. Nothing in here contains firmware: every script takes **your own** backup.

| Folder | What | How |
|---|---|---|
| `ram-preloader/` | the code added to the preloader (`q63ram.c`), and the patcher | `./build.sh`, then `mkpl.py boot0.bin out.bin` or `mkpl.py boot0.bin out.bin 2444 1290` |
| `ram-emulator/` | the preloader's RAM start in Unicorn, with a model of controller and RAM | `PRELOADER=boot0.bin python3 check.py out.bin`, `starts.py` for an image with a built-in speed |
| `ram-tool/` | `q63ram`, the phone side: ask for a speed, test it, flash, start script | `NDK=… ./build.sh`, commands below |
| `ramread/` | writes all RAM controller registers of the running phone to a file, read only | `NDK=… ./build.sh` |
| `kernel/` | image patcher, module (GPL-2.0), start scripts, boot image packer, throttling profiles | below |
| `labs/` | the CPU and GPU voltage and speed finders | `NDK=… ./build.sh`. **They push the chip until it fails** |
| `clean-rom/` | dex editing in place and the changes that make the clean ROM | below |
| `phone/` | shell scripts: hardware map, malware check, malware removal by Magisk module, shutdown recorder | `adb shell sh /data/local/tmp/…` |
| `boot-theme/` | writes a picture into the logo partition image, builds a boot animation with `trim.txt` | `mklogo.py logo.bin picture.png out.bin` |

## q63ram

Needs root and a kernel with `/proc/clkdbg` (MediaTek's debug file for register access).

```
q63ram try 2132 [vdram=1240] [vcore=800] [timing=loose|looser|tight] [mode=old|new] [input=old|new] [force]
q63ram test 30          what runs now, read speed, memory test on all cores
q63ram gpu 12           the same with GPU load at every supply level (needs the InsomniacQ63 kernel)
q63ram keep             the running speed again after the next reboot
q63ram off              stock from the next reboot until the power goes off
q63ram flash file       writes the preloader from Android, only images listed in images.h
q63ram install          start script that reports a good start

q63hop test 300         changes the RAM speed as fast as possible and checks memory
q63hop sleep 15         fills memory and checks it after every sleep (without a cable)
q63hop on | off         keeps the RAM at the top step, or frees it (kernel 1.2 does it by itself)
q63hop install          the same at every start, for other kernels
```

On wrong values the tool restarts the phone into stock at once, without writing caches back.

`images.h` lists the SHA-256 of the images that `mkpl.py` makes from this phone's preloader. For another preloader it has to be filled with your own.

## kernel

```
mkimage.py  Image Image.new [q63.h]        stock kernel (unpacked) to InsomniacQ63, needs aarch64 binutils
module/                                    build against a 4.9.190 tree with this phone's configuration and symbol checksums
mkthermal.py /vendor/etc/.tp out/          throttling profiles for 100 °C
mkramdisk.py ramdisk.cpio.gz new.gz name=file[:mode] …
mkboot.py   boot.img Image.new out.img [ramdisk]
```

Not included: the emulator tests for kernel and module, they need tables made from the stock kernel.

## clean-rom

`WORK` is a folder with this layout: `sup/super.bin` and `sup/m` (stock images mounted), `new/m` (copies to change, mounted), `r/root` and `n/root` (chroots with the phone's own runtime,
run by qemu), `files` (output of `patches.py`), `mod` (repaired `libandroid_runtime.so`, not included).
Order: `lp.py` splits super, `patches.py` edits the dex files, `prof.py` and `bootimg.sh` rebuild the boot image, `batch.py` with `odex.sh` recompiles the apps,
`apply1.py`, `props.py` and `apply2.py` put everything in place, `cmpfs.py` compares the result with the original.
