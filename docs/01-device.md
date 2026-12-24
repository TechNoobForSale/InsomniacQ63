# The phone

A phone sold as "S26 Ultra" for about 30 $. It claims to be a Samsung with 16 GB of RAM, 1 TB of storage, a faster chip and a newer Android. It is none of that.

| | Claimed | Real |
|---|---|---|
| Maker | Samsung | unknown, firmware brand `alps`, model `Q63i`, board `k63v2_64_bsp` |
| Chip | a faster one | MediaTek Helio P23, **MT6763T** (8 × Cortex-A53, 4 at 1794 MHz + 4 at 2340 MHz) |
| GPU | | Mali-G71 MP2, 530 and 770 MHz |
| RAM | 16 GB | 3 GB LPDDR3-1866, 32 bits (2 GB + 1 GB) |
| Storage | 1 TB | 32 GB eMMC |
| Android | newer | 10 (QP1A.190711.020), kernel 4.9.190, 64 bit |
| Screen | | 720 × 1612 |
| Battery | | the fuel gauge says 2946 mAh |

Build: `Q63i-4M-lyx63-S1-197-en-v07-20260812`. The kernel was compiled on 12 August 2026 from a 2017 platform. Its security patch level claims April 2025.

## Parts

| Part | Fitted |
|---|---|
| Panel | Focaltech FT8057M, made by Huaxing |
| Touch | Focaltech FT8009 family, 5 fingers |
| Rear camera | Samsung S5K3P3SX, 16 MP |
| Second camera | GalaxyCore GC2385, 2 MP |
| Motion sensor | Silan SC7A20 |
| Charger chip | PSC5425E |
| Power chip | MediaTek MT6356 |
| Speaker amplifier | driver for Richtek RT5509 present, chip not confirmed |

The kernel has no driver for a light, proximity, gyroscope, compass or fingerprint sensor.

## Partitions

Not A/B. System, vendor and product live in `super`.

| Partition | What it does | Used here |
|---|---|---|
| preloader (`mmcblk0boot0`, copy in `boot1`) | first program from storage, **trains the RAM** | RAM overclock |
| lk, lk2 | bootloader: logo, screen, starts the kernel | untouched |
| logo | boot splash and charging pictures (160 zlib images, 32 bit BGRA) | own splash |
| boot | kernel and ramdisk (header v2) | kernel, Magisk |
| dtbo | device tree overlay | untouched |
| tee1, tee2 | ARM Trusted Firmware only, there is no separate secure system | untouched |
| spmfw | power controller firmware: sleep, RAM speed switching | untouched |
| sspm_1, sspm_2 | firmware of the helper CPU that sets CPU clock and voltage | untouched, its table in shared memory is changed |
| md1img, md1dsp | modem | untouched, never examined |
| super | Android | clean ROM |
| vbmeta | verification | checks switched off |
| para | bootloader settings (`ENV_v1` block at 128 KB, byte sum at the end) | read, `off-mode-charge` |
| expdb | logs of boots, also of failed ones | diagnosis |
| **nvram, nvdata, nvcfg, protect1/2, proinfo** | **IMEI, serial number, radio calibration** | **never share these, never flash another phone's** |
