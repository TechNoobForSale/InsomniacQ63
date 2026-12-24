# RAM: how the MT6763 sets up LPDDR3

Everything here was read from the phone's own preloader (disassembled), compared with a public mirror of the MediaTek
preloader source, and checked against registers dumped from the running phone. Addresses are for this phone's preloader
(build of 12 August 2026) and will differ in other builds.

## The hardware

| Item | Value |
|---|---|
| RAM | LPDDR3, one eMCP package (eMMC + RAM), product name `hB8aP`, manufacturer ID 0x90 (SK hynix) |
| Size | 3 GB as 2 GB (rank 0) + 1 GB (rank 1) |
| Bus | 32 bits, driven as **one** channel. The second half of the controller is used for data lines only |
| Stock speeds | 1866 / 1600 / 1200 MT/s, called shuffle 1 / 2 / 3 ("SHU1..3") |
| Real stock top speed | 1859 MT/s: PLL 143 × 26 MHz = 3718 MHz, divided by 4 for the clock, two transfers per clock |

One controller clock is 4 transfers (2 RAM clocks). At 1866 MT/s that is 2.14 ns, at 2444 MT/s 1.64 ns. **All AC timing
registers count controller clocks**, so a register that isn't touched gets shorter in nanoseconds when the speed goes up.

## The training runs at every start

The most useful fact for overclocking: this preloader stores **no** calibration results. At every start it trains all three
speeds from zero, which takes well under a second. So nothing has to be patched into a calibration partition, and the phone
finds its own delays for a new speed, if every speed-dependent setting is right.

`Init_DRAM` is called twice. The first call finds out which RAM is fitted, the second one uses that result.
The order for each speed:

| Step | What is searched |
|---|---|
| 1. Command timing (CA training) | delay of the command/address lines |
| 2. Write leveling | write strobe against the RAM clock |
| 3. Gate timing | when the controller has to open its window for the read strobe |
| 4. Read setup, lanes, window | read strobe against the data, per line |
| 5. Write window | write data against the write strobe, per line |
| 6. Data latency (DATLAT) | how many controller clocks after the command the data can be taken |

After training, the three result sets sit in three banks of registers. Afterwards nobody trains again. The power firmware
(SPM, `spmfw`) only switches between the three banks ("shuffle").

**Consequence: Android can't set a new RAM speed.** Changing the PLL from the kernel moves the clock while all trained
delays stay behind, and the memory bus stops working at once. A new speed has to exist as a trained set first. What can be
done is to replace the *contents* of the top set during the start. The kernel doesn't notice, it still thinks it is asking for 1866.

There are exactly three sets. A fourth speed can't be added, only exchanged.

## Two clock modes

| Mode | PLL | Used by stock for |
|---|---|---|
| Quarter (`MIDPI_CKDIV4_EN` = 1) | runs at 2 × data rate | every LPDDR3 speed |
| Half (`MIDPI_EN` = 1) | runs **at** the data rate | LPDDR4 above a certain speed |

The preloader decides with a compare: data clock above 933 MHz means half mode. At LPDDR3 speeds stock never crosses that
line. Above it the quarter mode would need the PLL beyond about 4 GHz (2132 MT/s would be 4264 MHz), so for anything above 1866
this project uses the half mode. The PLL is then easy to compute:

```
data rate (MT/s) = N × 26        N = PCW value, bits 31:24 of the PLL register
RAM clock (MHz)  = N × 13
2132 = 82 × 26    2392 = 92 × 26    2444 = 94 × 26    2496 = 96 × 26
```

Things that belong to the half mode and are easy to miss:

* `CAP_SEL` and `MIDPI_CAP_SEL` (PHY capacitor selection): 3, the value the LPDDR4 path uses up to 1333 MHz.
* A flag in the digital part (`0x1022AC1C`, bits 5:4) has to say which mode is active: `0x20` quarter, `0x10` half.
  LPDDR3 init sets it fixed to quarter. With the wrong flag, the delays the training finds don't mean what the code thinks.
* The old mode's flag has to be cleared when the phone goes back to stock without losing power.

The first test speed was 1872 (N = 72): stock speed in the new clock mode. That separates "the new mode is broken" from "the RAM can't do the speed".

## Latencies

LPDDR3 ends at read latency 16. The mode registers used:

| Speed | MR2 | Read / write latency | MR1 | Write recovery |
|---|---|---|---|---|
| 1200 | 0x18 | 10 / 6 | 0x83 | 14 |
| 1600 | 0x1A | 12 / 6 | 0x83 | 14 |
| 1866 (and tries up to 1872) | 0x1C | 14 / 8 | 0x83 | 14 |
| **above 1872** | **0x1E** | **16 / 8** | **0xC3** | **16** |

RL16 is specified up to 2133 MT/s. At 2496 MT/s it is only 12.8 ns, the official figure for 2133 is 15 ns. The chips in this phone accept it.

## Timings

The stock code first writes a generic row for 1866, then replaces it with tighter values that belong to the RAM chip it found in its list. The running phone has the second set.

| Value | Generic row | This phone's row | In ns (tight) |
|---|---|---|---|
| tRCD | 10 ½ | **7** | 15.0 |
| tRP | 9 ½ | **6** | 12.9 |
| tRC | 23 ½ | **20** | 42.9 |
| tRAS (register) | 12 | **11** | 23.6 |
| tRFC (all banks, register) | 86 | 86 | 184 |
| tRFC (per bank, register) | 30 | 30 | 64 |
| tFAW | 14 ½ | 14 | 30 |
| tRRD | 3 | 3 | 6.4 |

(controller clocks; some registers have a hidden offset inside the controller, so compare them with stock, not with a data sheet)

For a new speed the project scales a row: `clocks = ceil(row_in_half_clocks × f / 1866)`, f = RAM clock in MHz
(933 at stock, so half clocks become whole ones). Two rows can be chosen, "loose" (generic) and "tight" (this phone's own). See the results for what that is worth.

Fields run out of bits. At 2392 and above tRAS (4 bits) stops at 15 and tRC (5 bits, loose) at 31. For tight timings up to
2600 MT/s that costs less than 1 ns of tRAS.

Scale these too, they are easy to forget: refresh interval, exit-self-refresh time, ZQ calibration time, tFAW, tRTP, tWTR.
The refresh interval must never get longer than stock.

## The gate, or: why the training still finds everything at 2444

The read gate is the most speed-sensitive search. The stock search window is placed by a table, and if the new position lies outside it,
training fails. So we needed to know in advance where the gate would be.

Its position in transfers can be read from the registers (offsets in the DRAMC block, `+0x600` per speed set):

```
position = 4 × DQSINCTL (0xA00 bits 3:0) + 8 × coarse (0xA24) + half (0xA28) + fine (0xA04) / 32
```

What the phone trained at its stock speeds, rank 0, first byte lane:

| MT/s | RAM clock f | RL | DQSINCTL / coarse / half / fine | Position | minus 2 × RL |
|---|---|---|---|---|---|
| 1866 | 933 | 14 | 6 / 1 / 0 / 24 | 32.75 | 4.75 |
| 1600 | 800 | 12 | 4 / 1 / 3 / 27 | 27.84 | 3.84 |
| 1200 | 600 | 10 | 3 / 1 / 2 / 3 | 22.09 | 2.09 |

After taking off the read latency, the rest grows with the clock. Through the two faster points:

```
position = 2 × RL + 4.78 + 0.00707 × (f − 933)
```

At 1200 this line is 0.34 of a transfer too high, so it's a good approximation, not a law. The slope is a fixed time: 0.00707 transfers per MHz is **3.5 ns**
(4.0 ns if all three points are used). That fits LPDDR3, which allows 2.5 to 5.5 ns between the clock and the read strobe (tDQSCK).
So with the stock speeds of any phone you can estimate where the gate will be at a new one:

| MT/s | RL | Expected | What the training found with it in the emulator: DQSINCTL / coarse / half / fine |
|---|---|---|---|
| 2028 | 16 | 37.35 | 7 / 1 / 1 / 12 |
| 2132 | 16 | 37.72 | 7 / 1 / 1 / 24 |
| 2236 | 16 | 38.09 | 7 / 1 / 2 / 3 |
| 2392 | 16 | 38.64 | 7 / 1 / 2 / 22 |
| 2444 | 16 | 38.82 | 7 / 1 / 2 / 27 |
| 2496 | 16 | 39.01 | 7 / 1 / 3 / 2 |

All of these lie inside the stock search window, and the phone trained every one of them at the first try. The values the phone itself found at the new speeds were not read back,
that would be a good check of the line.

## Every place that depends on the speed

A new speed isn't one constant. These are all the places in this preloader where a value is picked by comparing the clock with a fixed list
(933 / 800 / 600 …). A speed that isn't in the list silently gets the values of the *slowest* or the default entry.

| Address | What | What the project does |
|---|---|---|
| `0x2042B2` | table: speed of shuffle 1 | new clock |
| `0x20869E` | "highest speed", used for limits in the training | new clock |
| `0x203BE8` | DLL idle count | new clock counts as "933" |
| `0x207D16` | `DMSTBLAT`, strobe latency | new clock counts as "933" |
| `0x203E16` / `0x203E4C` | PLL: compare and PCW value | new clock, new PCW |
| `0x203F36` | clock mode compare | only changed to force the old mode |
| `0x203C40` | capacitor selection | 3 and 3 in the new mode |
| `0x205D34` | MR2 (latency) | RL16/WL8 above 1872 |
| `0x205D10` | MR1 (write recovery) | 16 above 1872 |
| `0x23900C` | row of AC timings | computed for the speed |
| `0x205E60`, `0x205E7C` | clock mode flag | new flag for the new speed only |
| after init | input hysteresis and cross point | hysteresis off, cross point 3 above 1872, as for LPDDR4 |
| `0x218B0C`, `0x21AF68` | Vcore during and after the training | 800 mV, can be raised |

## Supplies

| Rail | What it feeds | Stock | Range |
|---|---|---|---|
| VDRAM (MT6356 linear regulator) | the RAM chips | 1220 mV (1.2 V + 2 fine steps) | 1.1 or 1.2 V + 0…100 mV in 10 mV steps, so **1300 mV** at most. That is also the LPDDR3 maximum |
| Vcore (MT6356 buck) | memory controller and PHY, **and the GPU** | 800 mV during training, 793.75 mV at the top step in Android | up to 1293.75 mV by hardware |

The controller's supply is shared with the GPU. Overclocking the GPU raises the voltage of the RAM controller after the training
has finished, which shifts its delays. That has to be tested, see the results (it works, up to 1068.75 mV).

## Who decides which speed is active in Android

Levels are requested through "VcoreFS": a table of votes, the lowest level number wins. Level 0 is RAM 1866 + high Vcore, 1 is RAM 1600, 3 is low.
Voters are the screen, camera, GPU, USB, and a CPU memory manager (`cm_mgr`) that watches memory traffic. That is why a memory test holds the top step by itself.
Bits 2:1 of `0x1022A0E4` show the set in use: 0 = top.
