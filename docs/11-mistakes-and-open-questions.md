# Our mistakes, and what is still open

## Mistakes

| What happened | Cause | Lesson |
|---|---|---|
| Phone "randomly" switched off for a day | disabled a persistent system app | read the crash log before blaming hardware |
| GPU froze three times at up to 1200 MHz, we suspected the RAM | our own tool read the cache supply from a register that always reads 0 and "restored" it to 506 mV instead of 906 | never write back a value you haven't checked for sense |
| Blamed slow results at 1872 MT/s on loose timings | mostly the phone was still busy after the start | settle first, best of several runs. The phone's owner saw it before Claude did |
| Built-in speed fell back to stock after a quick reboot | the watchdog status had already been cleared | use the preloader's own copy |
| Overclock features gone during RAM tests | quick reboots triggered the kernel's safe mode | a safety net must be able to say that it is active |
| Phone froze in daily use with "0 wrong in 540 GB" | every long test held the RAM at one speed, Android changes it all the time | test the changes, not only the states |
| Too many small tests | a script per question | one test that answers all and stops by itself |

## Open

* **GPU at 1350 to 1500 MHz on a hot chip.** Needs new voltages. Also whether the fast RAM has a part in the hang.
* **GPU above 1500 MHz.**
* **The lowest RAM voltage per speed.** 1290 mV at 2444 is a choice, not a measurement.
* **2548 MT/s and above.** More Vcore during the training, looser timings or other drive strengths weren't tried.
* **Lower timings at 2444.** tRCD and tRP were kept at the chip's own nanoseconds. Going below them wasn't tried.
* **Long-term behaviour.** All tests are seconds to minutes long. Whether months at 1290 mV and 100 °C age the chip is unknown.
* **Which part of a RAM speed change goes wrong**, and whether stock RAM has the same errors. Holding the top step avoids the question.
* **Longer sleep with the fast RAM.** 20 minutes in 4 naps were clean.
* **CPU limits after a cluster comes back online:** the vendor driver sets the policy limits from the firmware's momentary ones.
* **Real effect on apps.** Benchmarks with the fast RAM are still to come.
* **Other phones with this platform.** If you try it, tell us the RAM name, the stock timings and where it ended.
