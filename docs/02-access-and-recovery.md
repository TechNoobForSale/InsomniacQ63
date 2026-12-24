# Access, unlock, root, and the way back

## Why this phone is easy to work on

The chip's boot ROM reports secure boot (SBC), serial link authorisation (SLA) and download agent authorisation (DAA) as **off**. That means:

* the boot ROM accepts any download agent over USB, so every partition can be read and written, even with a dead bootloader,
* the boot ROM starts a preloader with a changed content. The RSA signature in the image isn't checked. The SHA-256 before it was updated anyway, whether it is needed wasn't tested.

Check these three first on your phone (mtkclient prints them when it connects). **With secure boot on, nothing in the RAM part of this project can work**, because a changed preloader won't start.

## Tool: mtkclient

Windows needs the UsbDk driver. For this phone:

1. Phone off, cable unplugged.
2. Start the command on the PC.
3. Hold only **Volume Down** and plug the cable in.

Every command needs a new connection. The first try often fails with a USB error, just repeat it.
The download agent needs the RAM settings of a preloader. What worked here was one from mtkclient's collection, made for another phone with the same chip:

```
--preloader mtkclient\Loader\Preloader\preloader_oppo6763_17101_A83_100519.bin
```

Add it to every command. It only stays in the phone's memory while the tool works.

## Order of work

1. **Back up everything first**, all partitions plus `boot0` and `boot1` (the preloader lives there, a normal partition list doesn't show it).
2. Allow OEM unlocking in Android, then unlock (`seccfg`). The start now shows "Orange State".
3. Switch the verification off in `vbmeta`. Only the top level vbmeta of this phone is used, it is signed with the public AOSP test key.
4. Wipe `metadata` and `userdata`. After changing the lock state the old data can't be decrypted.
5. Patch `boot` with Magisk, write it.

Writing a file shorter than the partition is fine with mtkclient.

## Ways back

| Broken | Fix |
|---|---|
| Kernel or module | the kernel's own safe mode, or write the old `boot` through mtkclient |
| ROM | write the old `super` |
| Preloader | boot ROM as above: `python mtk.py w preloader backup\boot0.bin --parttype boot1 --preloader …` |
| A RAM speed that crashes | hold power until the phone is off: without power the request is gone |

With a dead preloader the phone shows nothing at all, but the boot ROM still answers over USB.
In this project that was never needed: all versions of the changed preloader started.

## Writing the preloader from Android

Once the first modified preloader runs, later ones can be written without a PC:

```
echo 0 > /sys/block/mmcblk0boot0/force_ro      # root
dd ... of=/dev/block/mmcblk0boot0
echo 1 > /sys/block/mmcblk0boot0/force_ro
```

The tool in `src/ram-tool` does that with checks: only images with a known SHA-256, only the 4 KB blocks that differ, everything read back with `O_DIRECT`, and the old
content written again if the comparison fails. The second copy (`boot1`) stays stock.

## Things that look like defects and aren't

* Switched off with the cable in, the phone starts again by itself. That is the charging mode (`kpoc_charger`), it boots the kernel.
* A load average around 24 is cosmetic: 23 MediaTek kernel threads always sleep uninterruptibly.
* After a crash with the cable in, the phone may show the charging screen instead of starting Android. The bootloader does that if `off-mode-charge` is 1. **Leave it at 1**, a flat phone needs it.
