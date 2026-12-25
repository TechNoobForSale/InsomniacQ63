# InsomniacQ63

**RAM, CPU and GPU overclock, clean ROM and full research notes for a fake "S26 Ultra" (MediaTek Helio P23, MT6763T).**

A 30 $ phone that lies about everything it is, used as a guinea pig. The part that may help on other phones: **the LPDDR3 runs at 2444 MT/s instead of 1866**,
trained by the phone's own preloader, tried from Android without flashing between two speeds, and with an automatic way back.

| | Stock | Now | |
|---|---|---|---|
| RAM | 1866 MT/s, 6.29 GB/s | **2444 MT/s, 7.91 to 8.13 GB/s** | +31 % clock, +26 to 29 % read speed, 0 wrong in 540 GB under full CPU + GPU load |
| RAM speed changes | between three speeds, all the time | **kept at 2444** while awake | changing speed corrupted memory, [details](docs/04-ram-overclock.md#changing-speed-corrupts-memory) |
| RAM, highest clean test | | 2496 MT/s, 8.10 GB/s | 2548 trains, then the phone goes down |
| CPU, big cores | 2340 MHz | **2808 MHz** | +20 % |
| CPU, little cores | 1794 MHz | **2314 MHz** | +29 % |
| GPU | 770 MHz | **1500 MHz** | +95 %, for short loads. 1350 for long ones |
| Heat limit | 58 °C | 100 °C | own heat guard |
| Firmware | adware, a remote shell and Triada | removed | invented specs switched off as well |

## Read this first

* **This can kill a phone.** The RAM part changes the first program the phone runs. Only try it if the boot ROM of your phone accepts writes over USB and you have a tested backup of `boot0`.
* **The addresses fit one firmware only:** `Q63i-4M-lyx63-S1-197-en-v07-20260812`. The scripts compare the stock bytes and stop if anything differs. Don't remove these checks, port the change instead.
* **Never share backups of `nvram`, `nvdata`, `nvcfg`, `protect1`, `protect2` or `proinfo`.** They contain the IMEI, the serial number and the radio calibration.
* **Don't run the RAM overclock with kernel 1.1 or a stock kernel.** They let the RAM change speed. Use 1.2, or `q63hop install`.
* No warranty of any kind.

## Contents

| | |
|---|---|
| [01 The phone](docs/01-device.md) | real hardware, partitions |
| [02 Access and recovery](docs/02-access-and-recovery.md) | boot ROM, unlock, root, ways back |
| [**03 How the RAM is set up**](docs/03-ram-how-it-works.md) | training, clock modes, latencies, timings, gate, every speed-dependent place, supplies |
| [**04 RAM overclock**](docs/04-ram-overclock.md) | design, safety, all results, what we learned about RAM behaviour |
| [**05 Porting to other phones**](docs/05-ram-porting.md) | candidate check, order of work, formulas, pitfalls |
| [06 CPU](docs/06-cpu.md) | power firmware, voltage per speed |
| [07 GPU](docs/07-gpu.md) | shared supply, voltage per speed |
| [08 Kernel](docs/08-kernel.md) | patching without source, SmartPack, heat guard, safe mode |
| [09 Malware and fake specs](docs/09-malware-and-fake-specs.md) | what was inside, how the lies work, clean ROM |
| [10 Diagnostics](docs/10-diagnostics.md) | why it crashed, registers, methods |
| [11 Mistakes and open questions](docs/11-mistakes-and-open-questions.md) | |
| [data](data/) | results as CSV, the phone's trained RAM registers |
| [src](src/) | own source code |

## The short version of the RAM part

1. The preloader trains the RAM at every start and stores nothing. So a new speed only needs the right settings **before** the training, not hand-made delays.
2. There are three trained sets. Android can only switch between them, it can't add one. The project replaces the top one.
3. About ten places in the preloader pick values by comparing the clock with a list. All of them have to know the new speed.
4. Above 1866 the PHY needs its other clock mode (PLL at the data rate) and RL16.
5. Timings in clocks must grow with the clock. Keeping the chip's own nanoseconds gave 6 % more speed than the generic values.
6. The read gate moves almost on a straight line (a fixed delay of 3.5 to 4 ns), so its place at a new speed can be estimated from the stock speeds.
7. The training passing means little. Test with the CPU, the GPU and their supplies moving.
8. **Keep the RAM at its top speed.** 2444 is clean when held. Jumping between 2444 and the slower factory speeds gave wrong values and, most likely, the freezes of daily use. Kernel 1.2 holds it.

## What isn't here

No firmware, no preloader or kernel images from MediaTek or the phone's maker, and no copied source from them. The scripts change **your own** backup. Where MediaTek's design is described, it comes from
disassembling this phone's firmware, reading its registers, and comparing with public trees.

Thanks to the authors of [mtkclient](https://github.com/bkerler/mtkclient), [Magisk](https://github.com/topjohnwu/Magisk), [SmartPack](https://github.com/SmartPack/SmartPack-Kernel-Manager),
[Unicorn](https://github.com/unicorn-engine/unicorn) and [Capstone](https://github.com/capstone-engine/capstone), to [HelloVolla](https://github.com/HelloVolla/android_kernel_volla_yggdrasilx) for a kernel tree of the same platform,
and to [svoboda18](https://github.com/svoboda18/preloader) for a public preloader tree to compare with.

Research and testing on the phone: TechNoobForSale. Analysis, code and write-up: made together with Claude.
