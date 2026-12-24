# CPU

## Who sets the clock

The kernel only asks. A helper processor (**SSPM**) has a table in shared memory and sets clock and voltage itself, and it watches that memory:
a changed row takes effect without any kernel change.

* Table: `0x11BC10` + `0x90` per group (little, big, CCI), 16 rows, `voltage index << 16 | MHz`. `mV = 500 + 6.25 × index`. A flag per group makes the firmware read it again.
* Little cores, big cores and the link between them (CCI) share **one** supply (Vproc). The highest request wins.
* The firmware never sets more than 1200 mV Vproc, and the cache supply follows (Vproc + 100 mV, at most 1125 mV).
* When a whole cluster sleeps, the firmware drops it to the lowest row and sets its own speed again on wake. Writing the PLL directly only holds while the cluster is awake.
* The speeds in the kernel's list aren't the real ones. The kernel says 2301 MHz for the second big step, the firmware runs 2288.
  Real big core steps: 2340 2288 2236 2184 2119 2054 1989 1924 1781 1638 1469 1287 1131 962 767 520.
* The stock kernel contains a second, unused table up to 2496 MHz, and a hidden single core turbo that depends on a fuse. This phone uses neither.

## Lowest voltage per speed

Measured on the phone. Every result of the calculations was compared, so a silent error counts as a failure.

| Big cores | One cluster loaded, 5 s | | Little cores | One cluster loaded, 5 s |
|---|---|---|---|---|
| 2496 MHz | 981.25 mV | | 1898 MHz | 993.75 mV |
| 2600 | 1006.25 | | 2002 | 1025 |
| 2704 | 1031.25 | | 2106 | 1062.5 |
| 2808 | 1112.5 | | 2210 | 1100 |
| 2912 | never free of errors, crashes at 1250 | | 2314 | 1143.75 |
| | | | 2418 | crashes |

All eight cores:

| Little + big | Mixed work, 6 s |
|---|---|
| 1794 + 2340 (stock speeds) | 1000 mV (the factory table says 1118.75) |
| 1898 + 2496 | 1006.25 |
| 2002 + 2600 | 1037.5 |
| 2106 + 2704 | 1075 |
| 2210 + 2808 | one wrong result at 1125, clean at 1200 |
| 2314 + 2808 | froze at 1156, the phone went down at 1200 (111 °C) |

## What the kernel uses

| Big | mV | Little | mV |
|---|---|---|---|
| **2808** | 1200 | **2314** | 1200 |
| 2704 | 1087.5 | 2210 | 1137.5 |
| 2600 | 1050 | 2106 | 1087.5 |
| 2496 | 1018.75 | 2002 | 1050 |
| 2340 (stock top, active after a start) | 1118.75, lowered by the chip's own calibration | 1794 (stock top) | same |

All eight cores at 2808 + 2314 are limited by heat, not by the clock: the chip reaches 100 °C within seconds and the heat guard takes steps back.

## Score

Own benchmark, single / multi core, before the RAM overclock:

| Steps | Single | Multi |
|---|---|---|
| stock 2340 + 1794 | 74 | 426 |
| 2600 + 2106 | 81 | 478 |
| 2704 + 2106 | 84 | 469 |
| 2808 + 2314 | 86 | 464 (throttles at 100 °C) |

**2600 to 2704 is the sweet spot for all cores.** 2808 helps single core work.

## Lessons

* When a hot chip must be saved, lower the clock **and** the voltage.
* A test must never continue by itself after a crash.
* Frequencies are multiples of 13 MHz. Give every step a unique frequency, kernel managers look a step up by its number.
* The kernel's energy table must change together with the speed table, or the scheduler places work wrongly.
