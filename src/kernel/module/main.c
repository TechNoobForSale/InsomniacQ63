// SPDX-License-Identifier: GPL-2.0
/*
 * InsomniacQ63 companion module for the MT6763T (Q63i, Linux 4.9.190).
 *
 *  /sys/devices/system/cpu/cpufreq/vdd_table/vdd_levels
 *      one line per speed step, "kHz: microvolt": 16 big core steps, 16 little core steps, 16 steps of the link
 *      between them (CCI). All three share one supply, the highest request wins.
 *      write "kHz microvolt" for one step, "kHz 0" to give it back to the calibration,
 *      "+microvolt" / "-microvolt" for all steps, "reset" for everything.
 *  /sys/kernel/insomniac/heat_limit     CPU temperature the heat guard holds, in degrees Celsius (default 100)
 *  /sys/kernel/insomniac/heat           temperatures, how many speed steps are held back, for how long in total, what the guard costs
 *  thermal zones "cpu-big", "cpu-little" and "gpu"
 *
 * The power firmware (SSPM) reads its speed and voltage table from shared memory. The kernel fills in the
 * calibrated voltages through cpuhvfs_update_volt(); that function is replaced here, so user values survive
 * every recalibration.
 */
#define pr_fmt(fmt) "insomniac: " fmt
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kallsyms.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/string.h>
#include <linux/spinlock.h>
#include <linux/cpufreq.h>
#include <linux/thermal.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/kthread.h>
#include <linux/sched.h>
#include <linux/delay.h>
#include "gpu.h"
#include "q63.h"			/* where the InsomniacQ63 kernel keeps its speed limit, written by mkimage.py */

#define VERSION_STR	"1.2"
#define ROWS		16
#define STEP_UV		6250		/* one step of the voltage chip */
#define BASE_UV		500000
#define MIN_UV		500000
#define MAX_UV		1200000		/* the firmware never sets more */

enum { LITTLE, BIG, LINK, GROUPS };
static const int order[GROUPS] = { BIG, LITTLE, LINK };

static DEFINE_RAW_SPINLOCK(table_lock);
static u32 __iomem *table;			/* 36 words per group, the first 16: voltage index << 16 | MHz */
static u32 __iomem *changed;			/* one flag per group, tells the firmware to read it again */
static int calibrated[GROUPS][ROWS];		/* uV, last value from the kernel */
static int fixed[GROUPS][ROWS];			/* uV set by the user, 0 = follow the calibration */
static int offset[GROUPS][ROWS];		/* uV on top of the calibration */
static unsigned int khz[GROUPS][ROWS];		/* the name of each step, unique */

static int wanted(int g, int i)
{
	int uv = fixed[g][i] ? fixed[g][i] : calibrated[g][i] + offset[g][i];

	uv = clamp(uv, MIN_UV, MAX_UV);
	return BASE_UV + DIV_ROUND_CLOSEST(uv - BASE_UV, STEP_UV) * STEP_UV;
}

static void apply(int g)
{
	int i;

	for (i = 0; i < ROWS; i++)
		writew_relaxed((wanted(g, i) - BASE_UV) / STEP_UV, (void __iomem *)&table[g * 36 + i] + 2);
	wmb();
	writel_relaxed(1, &changed[g]);
	wmb();
}

/* takes the place of the kernel's cpuhvfs_update_volt() */
static int update_volt(unsigned int g, unsigned int *index, char count)
{
	unsigned long flags;
	int i, n = min_t(int, count, ROWS);

	if (g >= GROUPS)
		return 0;
	for (i = 0; i < n; i++)
		if (!index[i])
			return 0;		/* same rule as the original: calibration isn't finished */

	raw_spin_lock_irqsave(&table_lock, flags);
	for (i = 0; i < n; i++)
		calibrated[g][i] = BASE_UV + (index[i] & 0x7f) * STEP_UV;
	apply(g);
	raw_spin_unlock_irqrestore(&table_lock, flags);
	return 0;
}

static ssize_t vdd_levels_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	unsigned long flags;
	ssize_t n = 0;
	int o, i;

	raw_spin_lock_irqsave(&table_lock, flags);
	for (o = 0; o < GROUPS; o++)
		for (i = 0; i < ROWS; i++)
			n += scnprintf(buf + n, PAGE_SIZE - n, "%u: %d\n", khz[order[o]][i], wanted(order[o], i));
	raw_spin_unlock_irqrestore(&table_lock, flags);
	return n;
}

static ssize_t vdd_levels_store(struct kobject *k, struct kobj_attribute *a, const char *buf, size_t len)
{
	unsigned long flags;
	unsigned int f;
	int g, i, uv = 0, all = 0, found = 0;

	if (sysfs_streq(buf, "reset"))
		all = 2;
	else if (buf[0] == '+' || buf[0] == '-') {
		if (kstrtoint(buf, 10, &uv) || abs(uv) > 300000)
			return -EINVAL;
		all = 1;
	} else if (sscanf(buf, "%u %d", &f, &uv) != 2 || (uv && (uv < MIN_UV || uv > 1300000)))
		return -EINVAL;

	raw_spin_lock_irqsave(&table_lock, flags);
	for (g = 0; g < GROUPS; g++) {
		int hit = 0;

		for (i = 0; i < ROWS; i++) {
			if (!all && khz[g][i] != f)
				continue;
			hit = 1;
			if (all == 1) {
				if (fixed[g][i])
					fixed[g][i] = clamp(fixed[g][i] + uv, MIN_UV, MAX_UV);
				else
					offset[g][i] = clamp(offset[g][i] + uv, -400000, 400000);
			} else {
				fixed[g][i] = uv ? min(uv, MAX_UV) : 0;
				offset[g][i] = 0;
			}
		}
		if (hit)
			apply(g);
		found |= hit;
	}
	raw_spin_unlock_irqrestore(&table_lock, flags);
	return found ? len : -EINVAL;
}
static struct kobj_attribute vdd_levels = __ATTR(vdd_levels, 0644, vdd_levels_show, vdd_levels_store);

static ssize_t version_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, VERSION_STR "\n");
}
static struct kobj_attribute version = __ATTR(version, 0444, version_show, NULL);

/* ---- temperatures under names that monitoring apps can show ---- */
static const struct { const char *name, *source; } zones[] = {
	{ "cpu-big", "get_immediate_cpuL_wrap" },
	{ "cpu-little", "get_immediate_cpuLL_wrap" },
	{ "gpu", "get_immediate_gpu_wrap" },
};
static int (*sensor[ARRAY_SIZE(zones)])(void);

static int zone_temp(struct thermal_zone_device *tz, int *temp)
{
	int (**read)(void) = tz->devdata;

	*temp = (*read)();
	return 0;
}
static struct thermal_zone_device_ops zone_ops = { .get_temp = zone_temp };

/*
 * ---- heat guard ----
 * MediaTek's throttling is made for stock speeds. With the overclock steps the chip can gain more than 20 degrees
 * per second, so this looks 100 times a second and holds back steps before the limit is reached: for the CPU both
 * clusters together (they share one supply), counted down from the user's own maximum, and the GPU by its own sensor.
 * It only works on the InsomniacQ63 kernel: there the firmware's speed limit is the slowest of three requests, the
 * power manager's, the user's maximum and this one.
 */
#define COLD	75			/* below this the guard sleeps */
#define SLOWEST	13			/* 962 / 689 MHz, never held back further */
struct guard {
	int before[3];			/* smoothed temperature of the last three looks */
	int at, raw, awake;
	int steps, calm;
	int temp;
	u64 ns;				/* time spent held back since the start of the phone */
};
static struct guard cpu, gpu;
static int heat_limit = 100;
static u32 heat_share, heat_look;	/* the guard's own cost: millionths of one core, nanoseconds per look */
static const u8 *user_cap;		/* per cluster: row of the user's minimum << 4 | row of the maximum */
static u8 *held;			/* one byte per cluster */
static int (*push_limit)(int cluster);
static void (*read_sensors)(void);

/* The sensors jump by some degrees, so the trend comes from smoothed values 30 ms apart. */
static void look(struct guard *g, int t, int limit, int most)
{
	int i, now, ahead;

	g->temp = t;
	if (!g->awake) {
		g->awake = 1;
		g->raw = t;
		for (i = 0; i < 3; i++)
			g->before[i] = t;
	}
	now = (g->raw + t) / 2;
	g->raw = t;
	ahead = now + max(now - g->before[g->at], 0);	/* where it will be in 30 ms */
	g->before[g->at] = now;
	g->at = (g->at + 1) % 3;

	if (ahead >= limit + 4000)
		g->steps += 3;
	else if (ahead >= limit)
		g->steps += 1;
	else if (ahead < limit - 4000) {
		if (++g->calm >= 15 && g->steps) {
			g->steps -= 1;
			g->calm = 0;
		}
		return;
	}
	g->calm = 0;
	g->steps = min(g->steps, most);
}

static int heat_guard(void *unused)
{
	struct sched_param fifo = { .sched_priority = 50 };
	u64 since = ktime_get_ns(), busy = 0, last = since;
	u32 looks = 0;
	int was = 0;

	sched_setscheduler(current, SCHED_FIFO, &fifo);
	while (!kthread_should_stop()) {
		u64 began = ktime_get_ns();
		int limit = READ_ONCE(heat_limit) * 1000, t, c;

		if (looks && began - since >= NSEC_PER_SEC) {
			heat_share = busy * 1000000 / (began - since);
			heat_look = busy / looks;
			since = began;
			busy = 0;
			looks = 0;
		}
		if (cpu.steps)
			cpu.ns += began - last;
		if (gpu.steps)
			gpu.ns += began - last;
		last = began;

		read_sensors();
		look(&cpu, max(sensor[0](), sensor[1]()), limit, SLOWEST);
		if (sensor[2]) {
			look(&gpu, sensor[2](), limit, SLOWEST);
			q63_gpu_heat(gpu.steps);
		}
		if (cpu.steps || was) {		/* repeated while held, the power manager may write at the same moment */
			for (c = 0; c < 2; c++) {
				held[c] = cpu.steps ? min((user_cap[c] & 15) + cpu.steps, SLOWEST) : 0;
				push_limit(c);
			}
			was = cpu.steps;
		}
		busy += ktime_get_ns() - began;
		looks++;
		t = max(cpu.temp, gpu.temp);
		if (cpu.steps || gpu.steps || t >= COLD * 1000)
			usleep_range(9500, 10500);
		else {
			cpu.awake = 0;
			gpu.awake = 0;
			q63_gpu_tick();
			schedule_timeout_interruptible(t >= (COLD - 15) * 1000 ? HZ / 25 : HZ / 5);
		}
	}
	return 0;
}

static ssize_t heat_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	u32 c = (u32)(cpu.ns >> 20) / 95, g = (u32)(gpu.ns >> 20) / 95;	/* tenths of a second */

	return scnprintf(buf, PAGE_SIZE,
			 "CPU %d C, %d steps held back now, %u.%u s in total\nGPU %d C, %d steps held back now, %u.%u s in total\nthe guard takes %u.%03u%% of one core (%u us per look)\n",
			 cpu.temp / 1000, cpu.steps, c / 10, c % 10, gpu.temp / 1000, gpu.steps, g / 10, g % 10,
			 heat_share / 10000, heat_share % 10000 / 10, (heat_look + 500) / 1000);
}
static struct kobj_attribute heat = __ATTR(heat, 0444, heat_show, NULL);

static ssize_t heat_limit_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", heat_limit);
}

static ssize_t heat_limit_store(struct kobject *k, struct kobj_attribute *a, const char *buf, size_t len)
{
	int v;

	if (kstrtoint(buf, 10, &v) || v < 60 || v > 105)
		return -EINVAL;
	WRITE_ONCE(heat_limit, v);
	return len;
}
static struct kobj_attribute heat_limit_file = __ATTR(heat_limit, 0644, heat_limit_show, heat_limit_store);

static void __init start_guard(struct kobject *dir, u8 *fn, u64 link)
{
	static const u32 code[] = Q63_APPLY_CODE;
	struct task_struct *task;

	push_limit = (void *)(fn + (Q63_APPLY - link));
	user_cap = fn + (Q63_DATA - link);
	held = fn + (Q63_DATA - link) + 2;
	read_sensors = (void *)kallsyms_lookup_name("tscpu_update_tempinfo");
	if (memcmp(push_limit, code, sizeof(code)) || !read_sensors || !sensor[0] || !sensor[1]) {
		pr_info("no InsomniacQ63 kernel, the heat guard stays off\n");
		return;
	}
	task = kthread_run(heat_guard, NULL, "q63_heat");
	if (IS_ERR(task)) {
		pr_err("the heat guard didn't start\n");
		return;
	}
	if (sysfs_create_file(dir, &heat.attr) || sysfs_create_file(dir, &heat_limit_file.attr))
		pr_warn("no heat files\n");
}

/* ---- setup ---- */
static const u32 original[] = {			/* cpuhvfs_update_volt() of this kernel, byte for byte */
	0x72001c5f, 0x54000320, 0x2a1f03e8, 0x92401c49, 0xaa0103ea, 0xb840454b, 0x7100017f, 0x1a9f1508,
	0xf1000529, 0x54ffff81, 0x7100051f, 0x540002e0, 0x72001c5f, 0x540001a0, 0x0b000c09, 0x92401c48,
	0x531e7529, 0x9000970a, 0xb840442b, 0xf942ed4c, 0xf1000508, 0x12002d6b, 0x8b29c98c, 0x11000529,
	0x7900058b, 0x54ffff21, 0x90009708, 0xf946d108, 0x531e7409, 0x110c0129, 0x320003ea, 0x8b090108,
	0xb900010a, 0xd5033f9f, 0x2a1f03e0, 0xd65f03c0,
};
#define FN	0xffffff80084bc4d0ULL		/* its link address and the two pointers it uses */
#define TABLE	0xffffff800979c5d8ULL
#define SHARED	0xffffff800979cda0ULL

static int __init insomniac_init(void)
{
	int (*patch)(void *addrs[], u32 insns[], int cnt) = (void *)kallsyms_lookup_name("aarch64_insn_patch_text");
	u8 *fn = (u8 *)kallsyms_lookup_name("cpuhvfs_update_volt");
	u64 to = (u64)update_volt;
	u32 jump[4] = { 0x58000050 /* ldr x16, .+8 */, 0xd61f0200 /* br x16 */, lower_32_bits(to), upper_32_bits(to) };
	void *at[4];
	struct kobject *dir;
	unsigned long flags;
	int g, i, h, j, err;

	if (!fn || !patch || memcmp(fn, original, sizeof(original))) {
		pr_err("this isn't the Q63i kernel, nothing changed\n");
		return -ENODEV;
	}
	table = *(u32 __iomem **)(fn + (TABLE - FN));
	changed = *(u32 __iomem **)(fn + (SHARED - FN));
	if (!table || !changed) {
		pr_err("the speed table isn't there yet\n");
		return -EAGAIN;
	}
	changed += 0x300 / 4;

	for (g = 0; g < GROUPS; g++)
		for (i = 0; i < ROWS; i++) {
			u32 v = readl_relaxed(&table[g * 36 + i]);

			calibrated[g][i] = BASE_UV + (v >> 16 & 0x7f) * STEP_UV;
			khz[g][i] = (v & 0xffff) * 1000;
			if (!khz[g][i] || !(v >> 16 & 0x7f)) {
				pr_err("unexpected speed table, nothing changed\n");
				return -ENODEV;
			}
		}
	/* a step that exists twice gets 1 kHz more, so every name is unique */
	for (g = 0; g < GROUPS; g++)
		for (i = 0; i < ROWS; i++)
			for (h = 0; h < g; h++)
				for (j = 0; j < ROWS; j++)
					if (khz[order[g]][i] == khz[order[h]][j]) {
						khz[order[g]][i]++;
						h = -1;
						break;
					}

	dir = kobject_create_and_add("vdd_table", cpufreq_global_kobject);
	if (!dir)
		return -ENOMEM;
	err = sysfs_create_file(dir, &vdd_levels.attr);
	if (err) {
		kobject_put(dir);
		return err;
	}

	for (i = 0; i < 4; i++)
		at[i] = fn + 4 * i;
	err = patch(at, jump, 4);
	if (err) {
		kobject_put(dir);
		return err;
	}
	/* the calibration may have written between the copy above and now: read it once more */
	raw_spin_lock_irqsave(&table_lock, flags);
	for (g = 0; g < GROUPS; g++)
		for (i = 0; i < ROWS; i++)
			if (!fixed[g][i] && !offset[g][i])
				calibrated[g][i] = BASE_UV + (readl_relaxed(&table[g * 36 + i]) >> 16 & 0x7f) * STEP_UV;
	raw_spin_unlock_irqrestore(&table_lock, flags);

	dir = kobject_create_and_add("insomniac", kernel_kobj);
	if (dir && sysfs_create_file(dir, &version.attr))
		pr_warn("no version file\n");

	for (i = 0; i < ARRAY_SIZE(zones); i++) {
		sensor[i] = (void *)kallsyms_lookup_name(zones[i].source);
		if (sensor[i] && IS_ERR(thermal_zone_device_register(zones[i].name, 0, 0, &sensor[i], &zone_ops, NULL, 0, 0)))
			pr_warn("no thermal zone %s\n", zones[i].name);
	}
	if (dir)
		start_guard(dir, fn, FN);
	err = q63_gpu_start(dir);
	if (err)
		pr_err("the GPU stays at its factory speeds (%d)\n", err);
	pr_info("InsomniacQ63 module " VERSION_STR " ready\n");
	return 0;
}
module_init(insomniac_init);		/* no exit on purpose: the kernel keeps calling update_volt() */

MODULE_LICENSE("GPL");
MODULE_AUTHOR("InsomniacQ63");
MODULE_DESCRIPTION("InsomniacQ63: CPU and GPU steps, voltages and temperatures");
MODULE_VERSION(VERSION_STR);
