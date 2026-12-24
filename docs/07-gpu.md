# GPU and the shared supply

Mali-G71 MP2, two factory steps used: 530 and 770 MHz. **Now up to 1500 MHz.**

## The catch: no supply of its own

The GPU runs from Vcore, the supply of the memory controller and the rest of the chip. There are two levels: low (725 mV) and high (793.75 mV after calibration).
The power controller (SPM) switches between them together with the RAM speed.

* Whoever wants the high level votes for it through VcoreFS. The lowest level number wins. The GPU driver has its own vote (slot 8).
* The voltage of the high level is entry 0 and 1 of the kernel's `eem_vcore`. It has to be changed **while the low level is active**. The power controller then raises the supply itself at the next change.
  Writing the voltage chip directly gets overwritten.
* The cache supply (VSRAM) stays at 906 mV up to about 900 mV of logic. Above that it has to follow, at most 1125 mV.
* Below 750 MHz the PLL output is divided by 4, above by 2. Within one divider the clock can slide. For another divider the GPU runs from the 364 MHz main clock for a moment.
* A medium speed saves nothing here: every step above 530 MHz needs the high level.

## Voltage per speed

With 25 mV added to the lowest voltage that carried a speed for a few seconds. Then 8 s of full load and 4 s of changes, 30 s at 1500 MHz. RAM at stock speed, every GPU result compared.

| MHz | mV | In the kernel |
|---|---|---|
| 850, 900, 950, 1000, 1050, 1100 | 793.75 (factory) | 850, 950, 1050 |
| 1150 | 818.75 | yes |
| 1200 | 856.25 | |
| 1250 | 881.25 | yes |
| 1300 | 906.25 | |
| 1350 | 937.5 | yes |
| 1400 | 975 | |
| 1450 | 1018.75 | yes |
| 1500 | 1068.75 | yes |

1500 MHz isn't the end of the chip, it's where we stopped.

Own GPU benchmark (stock RAM): **29 points at 770 MHz, 43 at 1500 MHz (+48 %)**, 74 °C, with tiny picture errors at 1500 in one of the runs.

## Known limit

These voltages were measured on a cool chip (35 to 74 °C). With all CPU cores, the GPU and fast RAM loaded, the chip reached 99 °C and the GPU stopped answering after the 1500 MHz step.
For long sessions use 1350 MHz until the upper steps have been measured hot.

## If the GPU hangs

The stock driver waits without a limit when it switches the GPU off, so a hung GPU can freeze the whole phone at that moment.
Mali's `power_policy` set to `always_on` avoids that during tests.
