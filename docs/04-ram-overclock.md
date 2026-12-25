# RAM: 1866 to 2444 MT/s, design and results

**Result: this phone's LPDDR3 runs at 2444 MT/s (+31 % clock, +26 % measured read speed), with all CPU cores and the GPU loaded, up to 99 °C, with 0 wrong values in 540 GB.
2496 passed the shorter test, 2548 trains and then crashes in Android.**

## How it is built

The project adds a small program (2.8 KB) to the phone's own preloader. It lives in code that is only used for LPDDR4 and never runs on this phone.
Both calls of `Init_DRAM` go through it. A normal start runs the stock code with the stock values.

The speed comes from one of two places:

1. **A request from Android** in a watchdog register that survives a reboot (`WDT_NONRST_REG2`, `0x10007024`). Used for one start. This is how all speeds were tried,
   without flashing anything between two tries.
2. **A speed built into the image**, used after power on.

```
bits 27:24  0xA           marks a request
bits 23:22  state         1 request, 2 trying, 3 failed
bits 21:15  N             MT/s = N × 26
bits 14:12  Vcore         800 mV + n × 12.5 mV
bits 11:9   VDRAM         1220 mV + n × 10 mV
bits 8:7    timings       0 loose, 1 looser, 2 tight
bit  6      old clock mode     bit 5  old input settings
bits 4:1    checksum      bits 31:28 and 0 belong to the watchdog driver, never touch them
```

### Why it can't get stuck

* Before anything changes, the state becomes "trying" and the watchdog is set to 8 seconds. If the start hangs, the chip resets, finds "trying" and starts stock.
* After the training the code runs the controller's own test engine (64 rounds, two patterns, both ranks), then the CPU writes and checks 1 MB in each rank. One wrong bit means reset and stock.
* The register loses its content when the power goes off.
* With a built-in speed, Android has to report a good start (a script does that one minute after the start). Two early deliberate reboots are allowed, a watchdog reset or wrong values in the tests mean stock until power off.
* A training step that reports a failure doesn't stop the start by itself (the stock code only notes it too). The memory tests after it are what catches it.
* The boot ROM can always be reached over USB, so even a dead preloader can be replaced. See [access and recovery](02-access-and-recovery.md).

A second register (`0x10007020`) keeps a progress note, so after a failed try Android can say in which training step it ended.

### Checked before the first flash

The preloader ran in an emulator (Unicorn) with a model of the RAM controller. Every register write is logged.

* A normal start writes exactly the same 60,123 values in the same order as stock, sets the same voltages and waits the same times.
* The gate positions come out like on the real phone at 1866 and 1600 (at 1200 a third of a transfer off).
* A start after a try leaves the same registers as a stock start after a stock start.
* All speeds tried from 1872 to 2704 train through, the two lower sets stay as stock.
* One wrong bit at any check leads to a reset, and the next start is stock.

The emulator knows the controller's logic, not the RAM. It answers "is the code right", not "will the chip do it".

## Results

Memory test: 384 MB on all 8 cores for 30 s, five patterns, every value checked, fast copy included. "Read speed" is 8 threads reading one word per cache line, best of five (the first four rows: single run, shortly after boot).

| MT/s | Timings | VDRAM | Read speed | Of the theoretical maximum | Random access | Wrong values |
|---|---|---|---|---|---|---|
| 1866 (stock) | stock | 1220 mV | 6.29 GB/s | 85 % | 361 ns | 0 in 124 GB |
| 1872 | loose | 1220 | 4.98 * | 67 % | 439 ns * | 0 in 165 GB |
| 2028 | loose | 1220 | 5.92 * | 73 % | 356 ns | 0 in 175 GB |
| 2132 | loose | 1220 | 6.25 * | 73 % | 360 ns | 0 in 185 GB |
| 2236 | loose | 1220 | 6.97 | 78 % | 361 ns | 0 in 199 GB |
| 2340 | loose | 1240 | 7.21 | 77 % | 362 ns | 0 in 204 GB |
| 2392 | loose | 1260 | 7.34 | 77 % | 362 ns | 0 in 208 GB |
| 2392 | **tight** | 1260 | 7.78 | 81 % | 360 ns | 0 in 225 GB |
| **2444** | **tight** | **1290** | **7.91** | 81 % | 359 ns | **0 in 228 GB** |
| 2496 | tight | 1290 | 8.10 | 81 % | 359 ns | 0 in 230 GB |
| 2548 | tight | 1290 | | | | trains and passes the preloader's tests, then the phone switches itself off in Android |

\* measured 25 s after boot, Android was still busy. Don't compare these with the others.

The final build (2444 built in, used from power on) measured **8.13 GB/s** in a quiet moment (+29 % over the stock run), 363 ns, 0 wrong in 78 GB.

All speeds trained at the first try. Vcore was 800 mV during every training.

### With the GPU overclocked at the same time

The GPU's supply is also the RAM controller's supply, so this is the hard test. 256 MB on all cores plus graphics, compute and memory load on the GPU, 12 s per step.

| GPU step | Vcore | RAM 1866 | RAM 2444 |
|---|---|---|---|
| 850 MHz | 794 mV | 0 wrong | 0 wrong, 71 °C |
| 1150 MHz | 819 mV | 0 wrong | 0 wrong, 70 °C |
| 1250 MHz | 881 mV | 0 wrong | 0 wrong, 81 °C |
| 1350 MHz | 938 mV | 0 wrong | 0 wrong, 91 °C |
| 1450 MHz | 1019 mV | 0 wrong | 0 wrong, 95 °C |
| 1500 MHz | 1069 mV | 0 wrong | 0 wrong, then the **GPU** stopped answering |
| constant changes of GPU speed, supply and RAM set | 725 to 1069 mV | 0 wrong | 0 wrong |
| Memory work done in the same time | | 435 GB | 540 GB (**+24 %**) |
| Hottest | | 86 °C | 99 °C |

The GPU hang came after the 1500 MHz step. Its voltage had been measured on a cool chip, so heat is the likely reason, but the faster RAM isn't ruled out.

## Changing speed corrupts memory

A day after the final build the phone soft-rebooted right after waking up, and later froze with the screen dark. The kernel's log simply stopped: no panic, no heat or supply fault noted by the power chip.
The log was still in the RAM two hours later, so the phone had never been off.

All long tests above had one thing in common: they kept the RAM at its top step. Android doesn't. It drops the RAM to a slower set whenever nothing needs the speed, and jumps back.
The one check with speed changes ran for 12 seconds and passed.

`q63hop test 300` changes the speed as fast as the kernel can, while two threads write and check 256 MB:

| | Result |
|---|---|
| 2444 held at the top step, all runs | 0 wrong in more than 900 GB |
| 58,715 round trips between 2444 and the slower steps, 300 s | **5 wrong values**, the first after 160 s |
| Kernel 1.2 (held), 20 minutes of sleep in 4 naps, 512 MB compared | 0 wrong |

The registers of the two slower sets are the same as in a stock start (compared in the emulator), so it isn't a wrong setting there that we know of. The jump itself has the least margin.

**The fix:** kernel 1.2 asks the power controller for the top step and keeps asking, from 15 s after power on. The switch works on a stock kernel of this phone too:

```
echo "KIR_SYSFS 0"  > /sys/power/vcorefs/vcore_debug     # stay at the top step
echo "KIR_SYSFS -1" > /sys/power/vcorefs/vcore_debug     # free again
```

The price is some battery while the phone is awake, because the shared supply stays at its high level too.

Not shown: that these errors caused the two crashes (likely, not proven), whether a stock phone makes the same errors at the same rate (not tried), and which part of the jump goes wrong.

## What we learned about RAM behaviour

1. **The training is the overclock.** With every speed-dependent setting right, all speeds up to 2548 trained at the first try. Nobody had to tune a delay by hand.
2. **Timings matter as much as the clock.** Going from loose to tight at 2392 gave +6 %, the same as the last 156 MT/s of clock with loose timings (2236 to 2392: +5 %). With loose timings, 2236 (+20 % clock) read only 11 % faster than stock.
3. **Keep the nanoseconds, not the clocks.** The chip's own tRCD/tRP (15.0 / 12.9 ns) still work at 2444 and 2496.
4. **Random access time hardly moves** (356 to 362 ns at every speed). Most of it isn't the RAM: interconnect, page walks and the latencies in ns, which stay the same. Expect gains in bandwidth, not in latency.
5. **Efficiency drops a little**, from 85 % to 81 % of the theoretical speed, because RL16 and the rounding of the timings cost clocks.
6. **The controller's delays survive a supply change of 270 mV.** Trained at 800 mV, no error at 1069 mV.
7. **The limit isn't in the training.** 2548 passes the training, the controller's test and the CPU test of 2 × 1 MB, then dies under Android. A short test in the bootloader can't replace a real one.
8. **Heat up to 99 °C** (chip temperature) didn't cause errors at 2444. The temperature of the RAM itself isn't known.
9. **A speed that is stable when held can still fail while changing.** Test the changes on their own, for minutes. 12 seconds weren't enough.
10. **Boot activity ruins benchmarks.** Wait until the CPU is below 15 % before measuring.

### What this doesn't show

* The voltages 1240, 1260 and 1290 mV were chosen in advance as headroom. Nobody measured the lowest voltage each speed needs.
* 30 seconds per speed and one phone. Another phone with the same parts may end earlier or later.
* The frequency meters of the chip read 0 for the RAM clock here. That the clock is real follows from the PLL register and from the read speed growing with it.
* Whether more Vcore during the training would move the limit wasn't tried.
