/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Fastest first, voltages in uV. Measured on the phone (GPU lab 5): 850 to 1100 MHz are clean at the factory's voltage,
 * the others got 25 mV on top of what carried them for some seconds, then passed 8 s of full load plus 4 s of speed and
 * supply changes, 1500 MHz also 30 s.
 */
static const struct { u32 khz, uv; } steps[] = {
	{ 1500000, 1068750 }, { 1450000, 1018750 }, { 1350000, 937500 }, { 1250000, 881250 }, { 1150000, 818750 },
	{ 1050000, 793750 }, { 950000, 793750 }, { 850000, 793750 },
	{ 770000, 793750 }, { 530000, 725000 }, { 390000, 725000 },
};
