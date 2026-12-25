# Taking the RAM overclock to another phone

The method isn't tied to this phone: **let the preloader train a speed it wasn't told about, with every speed-dependent setting corrected.**
The addresses are tied to this one build. This page is the order of work we would follow on the next phone.

## Is the phone a candidate?

| Question | Needed |
|---|---|
| Does the first bootloader stage start after a change? | yes: secure boot off, or a boot ROM exploit that runs unsigned code at every start |
| Can the chip be recovered without any working bootloader? | yes: a USB boot ROM mode. Test it **before** the first write |
| Does the training run at every start? | easiest case. If results are stored (many LPDDR4X/LPDDR5 phones keep them in a partition), delete or bypass the stored set for the new speed |
| Is the training code in the image you can change? | on MediaTek of this age yes. On Qualcomm (XBL) and Samsung (BL2) that stage is signed |
| Is there source for a similar platform? | not required, saves days |

Same chip or its relatives (MT6763, and platforms of the same generation with LPDDR3): most of the addresses in [03](03-ram-how-it-works.md) exist as the same code in another place. Search for the compare with 933 (`0x3A5`).

## Order of work

1. **Read out what the phone trained.** Dump the DRAMC and PHY registers from the running system for all speed sets (`src/ramread`, [data](../data/)). Decode PLL, clock mode, latencies, timings, gate, data latency.
2. **Disassemble the DRAM init** and find: the entry point and who calls it, the speed table, the PLL function, the mode register writes, the AC timing table, the training functions, and the unused code of other RAM types. That unused code is free room for your own.
3. **List every compare with the top speed.** Search for the constant. On this phone there were ten places. A forgotten one gives the new speed the settings of the slowest one, and it may still train and then fail under load.
4. **Emulate the original first**, with a small model of the controller, until the result matches the registers of step 1. Then you can trust it for the changed one.
5. **Fit the gate line** `position = 2 × RL + a + b × f` from the stock speeds and predict the new one. If the prediction is outside the search window of the code, move the window.
6. **Build the safety net before the overclock**: one-time request, watchdog, automatic return to stock, a note of the last step.
7. **First start: the stock speed through your new path.** Proves the hook.
8. **Second: the stock speed in the new clock mode, with loose timings.** Proves the mode.
9. Then up in steps of about 5 %, loose timings first. Add tight timings when you know where the clock ends.
10. **Test in the full system**, with the CPU, the GPU and their own overclocks. The bootloader's test is only a filter.
11. Build the speed in, two steps below the first one that failed.

## Formulas that should carry over

```
clocks(new) = ceil(ns / tCK(new))            keep nanoseconds, round up, watch the width of the field
refresh interval: never longer than stock in time
gate: fixed round trip (here 3.5 to 4 ns) + latency in clocks + constant
read latency: ns = RL / (data rate / 2)      the specification's limit per RL is a guide, not a wall
```

## Pitfalls, all met here

* **Hidden defaults.** Tables end with an "else" for the slowest speed. No error, only wrong values.
* **A watchdog register may be cleared before you look.** Ask the preloader's own copy of the reset reason.
* **Code changed at run time needs a cache flush** (data synchronisation, instruction cache and branch predictor invalidation), also with caches off.
* **`.bss` isn't cleared** for code that is added to a finished image. Put variables in `.data` with a value.
* **The going-back path.** A warm reboot keeps controller registers. A bit that stock never writes stays as your try left it. Compare "stock after a try" with "stock from cold".
* **Speed changes.** Hold the RAM at the overclocked step, or test the jumps between the sets for at least five minutes. Here the held speed was clean and the jumps weren't.
* **The controller's test engine needs its registers put back** after your own runs.
* **Shared supplies.** Find out what else hangs on the controller's supply and move it during the test.
* **Benchmarks shortly after the start** measure the start.
* **Fuse based protection** (rollback counters, secure boot) can't be undone. Never write fuses.

## What to expect

| | Here |
|---|---|
| Clock at the end | +34 % (2496), +31 % for daily use |
| Read speed | +26 to 29 % |
| Random access | no change |
| CPU benchmark | not measured with the fast RAM yet |
| Extra RAM voltage | at most +70 mV, inside the LPDDR3 limits (1.14 to 1.30 V) |

LPDDR3 officially ends at 2133 MT/s. That a cheap 1866 part does 2444 suggests a lot of unused headroom, at least at the temperatures of a phone. One phone isn't a statistic.
