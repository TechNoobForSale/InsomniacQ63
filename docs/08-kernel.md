# InsomniacQ63, the kernel

Stock 4.9.190 kernel of this phone, changed in place. No source of this firmware was available to us. The closest public tree
([Volla yggdrasilx](https://github.com/HelloVolla/android_kernel_volla_yggdrasilx), same version and board name) helps with reading, but lacks this phone's
panel, touch and charger drivers. Patching keeps every driver and the eight vendor modules, which only load if the checksums of the kernel's functions match.

Name: `4.9.190-InsomniacQ63`.

## Parts

| Part | What it does | Source |
|---|---|---|
| Image patcher | speed tables, energy tables, limits at boot, fake specs out, name. Every place is compared with the stock bytes before it is changed | `src/kernel/mkimage.py` |
| Module `insomniac.ko` | voltage table for SmartPack, GPU steps, heat guard, temperatures | `src/kernel/module/` |
| Start scripts | load the module, throttling profiles, safe mode, report | `src/kernel/start/` |
| Boot image packer | keeps the ramdisk, the device trees and the signature block | `src/kernel/mkboot.py`, `mkramdisk.py` |

## How it behaves

* **It starts at stock clocks.** The faster CPU and GPU steps are in the list, the maximum is set to stock. A kernel manager (SmartPack) raises it. A crash is gone after a reboot.
* **CPU voltages** are editable in SmartPack through `/sys/devices/system/cpu/cpufreq/vdd_table/vdd_levels` (48 lines: big, little, link).
* **GPU** appears in SmartPack because the module offers the files of another vendor's driver that SmartPack knows: `/sys/kernel/tegra_gpu/{gpu_available_rates,gpu_cap_rate,gpu_floor_rate,gpu_rate}`.
  The voltage of a step: `/sys/kernel/insomniac/gpu_<MHz>_mv`.
* **RAM:** the speed itself needs no kernel change, the kernel still talks about 1866. But since 1.2 the module keeps an overclocked RAM at its top step, because
  [changing speed corrupted memory](04-ram-overclock.md#changing-speed-corrupts-memory). `/sys/kernel/insomniac/ram_hold` shows it, 0 switches it off. With stock RAM the module does nothing here and the file is missing.
* **GPU steps above 1050 MHz with the hold:** a new voltage is only taken at the low supply level, so the module lets go of the RAM for some milliseconds. The shared supply then stays at the voltage of the highest allowed GPU step
  while the phone is awake. For battery life keep the GPU maximum at 1050 or lower.

## Tricks worth reusing

* **Room for code:** the fake RAM and storage maths is removed, its space holds the new code.
* **A firmware that overrules the kernel:** the limit the helper processor gets is the slowest of three requests (power manager, the user's maximum, the heat guard). One word in shared memory per cluster.
* **Chip calibration (EEM)** may lower the stock steps, never the overclock steps.
* **Frequency invariant load tracking** relative to the allowed maximum. Otherwise the phone feels slower at stock speed, because the scheduler thinks it runs at 83 % of the possible.
* **Replacing a kernel function from a module:** `aarch64_insn_patch_text` with a jump, after comparing the function byte for byte.
* **MODVERSIONS:** the checksums for the module were read from the stock kernel's own export table.

## Heat

MediaTek's own limit was 58 °C on this phone, stored in `/vendor/etc/.tp/thermal.conf`. The file looks encrypted but every character is only shifted by its column:

```
plain = (c - 0x20 - column % 10) mod 0x5B + 0x20         for characters 0x20 to 0x7A
```

(`src/kernel/mkthermal.py` decodes and rewrites it.) The limit is now 100 °C, the reset at 117 °C and the battery limit of 60 °C stay.

With the overclock the chip can gain more than 20 °C **per second**, too fast for the stock throttling. So the module has a **heat guard**: above 75 °C it looks at the sensors 100 times a second, smooths them,
predicts the temperature 30 ms ahead and takes speed steps back before the limit is reached. Cost, measured by itself: 0.005 % of one core.

## Safe mode

Two starts in a row that end within three minutes without a clean shutdown, and nothing of this is loaded: stock voltages, stock throttling, no GPU section.
The same with the file `/data/adb/insomniac/disable`.

**Several quick reboots look like crashes to it.** If the GPU section is missing after that: `rm -f /data/adb/insomniac/tries` and reboot.
