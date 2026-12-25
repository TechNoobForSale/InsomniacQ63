# Finding out why it crashed

A phone that just goes dark tells a lot, if you know where to look. On this one `pstore` stays empty and `/proc/last_kmsg` often is too.

| Source | What it has |
|---|---|
| `/proc/pl_lk` | log of the preloader and bootloader of **this** start, including RAM training and the reason for the start |
| partition `expdb`, from 17 MB | the same logs of earlier starts, also of ones that never reached Android |
| `POFFSTS[0xC]` in the preloader log | why the power chip switched off, see below |
| `ro.boot.bootreason`, `sys.boot.reason.last` | Android's view |
| `/proc/clkdbg` | read and write any register: `reg_read 0x…`, `reg_write 0x… 0x…`, and `fmeter`, the chip's own frequency meter |
| `/sys/devices/platform/mt-pmic/pmic_access` | read and write the power chip |
| `/proc/eem/…` | chip calibration, voltages |

| Bit in `POFFSTS[0xC]` | Meaning |
|---|---|
| 0x400 | watchdog |
| 0x80 | normal power off |
| 0x08 | too hot |
| 0x04 | overcurrent |
| 0x02 | a supply failed |

## Addresses

| Address | What |
|---|---|
| `0x10007000` | watchdog. `…20` and `…24` keep their content through a reset, until the power goes off. The driver uses bits 28 to 31 and 0 of the second one |
| `0x1000C200`, `C210`, `C240`, `C290` | PLLs: little, big, GPU, CCI |
| `0x10006714`, `0x10006724` | what the power controller sends for the high level and for the cache supply |
| `0x1022A000`, `0x1022C000`, `0x10228000`, `0x1022E000` | RAM: controller, its status, PHY, its status. Second half at `0x10232000`, `34000`, `30000`, `36000` |
| `0x1022A0E4` bits 2:1 | RAM speed set in use |
| `0x10228D94` | RAM PLL of the top set, bits 31:24 = N |
| PMIC `0xBE0` | Vcore now |
| PMIC `0x1142` bits 8 to 14 | cache supply now. **`0x118E` always reads 0** |
| PMIC `0x129E` bits 3:0 | RAM supply, fine steps of 10 mV |

## Methods that paid off

* **Emulate before flashing.** Kernel functions, the module and the whole RAM start ran in Unicorn first. That found most mistakes at the desk.
* **A test phone's memory:** write the report line by line with `fsync`, so the last line shows what killed it.
* **Compare results, not only survival.** Most of the CPU and GPU limits showed as wrong results before a crash.
* **Prove a new clock by work done.** The frequency meter reads 0 for the RAM clock here, the read speed doesn't lie.
* **RAM that still holds an old log** proves that the power never went away, even if the phone looked off.
* **One change at a time.** First the voltage at the stock clock, then the clock.
