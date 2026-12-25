// SPDX-License-Identifier: GPL-2.0
/*
 * InsomniacQ63: GPU overclock for the Mali-G71 MP2 of the MT6763T.
 *
 *  /sys/kernel/tegra_gpu/gpu_available_rates   all speed steps in Hz
 *  /sys/kernel/tegra_gpu/gpu_cap_rate          highest speed (starts at the factory's 770 MHz)
 *  /sys/kernel/tegra_gpu/gpu_floor_rate        lowest speed (530 MHz)
 *  /sys/kernel/tegra_gpu/gpu_rate              speed right now
 *  /sys/kernel/insomniac/gpu_<MHz>_mv          voltage of an overclock step in millivolt, 0 = back to the built-in one
 *  /sys/kernel/insomniac/ram_hold              1 = the RAM stays at its top speed (only with overclocked RAM), 0 = it may change
 *
 * The factory driver knows two speeds, and it stays in charge: the governor picks one of two rows, limits from the power
 * manager and the thermal code still count. Here the first row becomes the highest speed the user wants, the second
 * the lowest. Nothing in between is needed: the GPU shares its supply with the memory controller, there is one low and
 * one high voltage, so a medium speed would cost as much energy per frame as the highest one.
 *
 * The voltage of the high level belongs to the power controller. It gets a new table while the low level is active
 * and raises the supply itself at the next change, the same way the factory's own calibration does it. Deep sleep
 * always happens with the factory's voltages.
 *
 * With the RAM at 2444 MT/s every value read at a steady speed was right, but changing between that and the slower factory
 * speeds gave 5 wrong values in 58,715 round trips. So an overclocked RAM is kept at its top speed.
 */
#define pr_fmt(fmt) "insomniac: gpu: " fmt
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kallsyms.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/string.h>
#include <linux/mutex.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/math64.h>
#include <linux/ratelimit.h>
#include <linux/fs.h>
#include <linux/suspend.h>
#include <linux/reboot.h>
#include "gpu.h"
#include "steps.h"				/* measured speeds and voltages, fastest first */

#define UV(i)		(500000 + (i) * 6250)
#define IDX(uv)		(((uv) - 500000 + 3125) / 6250)	/* the nearest step */
#define STOCK_IDX	IDX(793750)		/* the factory's high level, low level and cache supply on this phone */
#define LOW_IDX		IDX(725000)
#define STOCK_SRAM	IDX(906250)
#define MAX_SRAM	IDX(1125000)
#define FOLLOW_IDX	IDX(893750)		/* above this the cache supply goes up as well */
#define STOCK_KHZ	770000
#define LOW_KHZ		530000			/* the fastest one that runs at the low level */
#define SAFE_KHZ	390000
#define CMD_HIGH	0x714			/* power controller: what it sends for the high level, */
#define CMD_SRAM	0x724			/* and for the cache supply when it wakes from an idle state */
#define SLOT		8			/* the GPU's request for a supply level: 0 and 1 high, 2 and 3 low */
#define HOLD_SLOT	13			/* our request for the RAM, the same one as "KIR_SYSFS" in vcore_debug */
#define RAM_PHY		0x10228000		/* first channel: PLL of the top speed, MT/s / 26 in the high byte, */
#define RAM_PLL		0xd94
#define RAM_MODE	0xc18			/* and bit 26 = the clock mode that only the overclock uses */

/* voltage chip: register, shift */
#define VCORE_NOW	0xbe0, 0
#define SRAM_SET	0x118e, 8
#define SRAM_NOW	0x1142, 8

/* factory driver, addresses in this kernel */
#define FN		0xffffff80084b1d60ULL	/* mt_gpufreq_set() */
#define LEVELS		0xffffff800979e1fcULL
#define LOCK		0xffffff80095872f0ULL
#define CUR_KHZ		0xffffff8009587318ULL
#define CUR_VOLT	0xffffff800958731cULL
#define CUR_ROW		0xffffff8009587320ULL
#define POWERED		0xffffff800979c090ULL
#define READY		0xffffff800979c094ULL
#define CALIBRATING	0xffffff800979c0a8ULL
#define ROWS		0xffffff800979c0b0ULL
#define TABLE		0xffffff800979c0c8ULL
#define POWERS		0xffffff800979c138ULL
#define FIXED_WRITE	0xffffff80084b6af8ULL

struct row { u32 khz, volt, vsram, idx; };
struct power { u32 khz, volt, mw; };

static void __iomem *spm, *pll, *top;
static u32 (*pmic_get)(u32 reg, u32 *val, u32 mask, u32 shift);
static u32 (*pmic_put)(u32 reg, u32 val, u32 mask, u32 shift);
static int (*request)(int slot, int level);
static int (*level_now)(void);
static int (*slide)(u32 which, u32 dds);
static int (*send_levels)(void);
static void (*budget)(bool on, u32 mw, int mv);
static struct mutex *lock;
static u32 *levels, *cur_khz, *cur_volt, *cur_row, *powered;
static struct row *table;
static struct power *powers;

static DEFINE_MUTEX(settings);
static int cap, low, held, stock_row;		/* rows of steps[] */
static int asleep;				/* the phone sleeps or restarts: factory speeds and voltages */
static int pending;				/* the settings have to be applied again */
static u32 volts[ARRAY_SIZE(steps)];		/* uV, 0 = the built-in one */
static u32 high_idx = STOCK_IDX;
static u32 real_khz;				/* what the GPU really runs at */

static int top_row(void)
{
	return asleep ? max(cap, stock_row) : cap;
}

static u32 field(u32 reg, u32 shift)
{
	u32 v = 0;

	pmic_get(reg, &v, 0x7f, shift);
	return v;
}

/* ---- the RAM's speed ---- */
static DEFINE_MUTEX(ram_lock);
static int ram_mts;				/* 0 = factory speed, nothing to hold */
static int ram_hold;				/* what the user wants */
static int ram_paused;				/* a new voltage table needs the low level for a moment */
static int ram_done;				/* the kernel took the request */

static void ram_update(void)
{
	int want;

	mutex_lock(&ram_lock);
	want = ram_mts && ram_hold && !ram_paused;
	if (ram_mts && ram_done != want && !request(HOLD_SLOT, want ? 0 : -1))
		ram_done = want;		/* it refuses until the flash storage is set up, the next tick tries again */
	mutex_unlock(&ram_lock);
}

static void ram_pause(int on)
{
	mutex_lock(&ram_lock);
	ram_paused = on;
	mutex_unlock(&ram_lock);
	ram_update();
}

static ssize_t ram_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", ram_done);
}

static ssize_t ram_store(struct kobject *k, struct kobj_attribute *a, const char *buf, size_t len)
{
	bool on;

	if (strtobool(buf, &on))
		return -EINVAL;
	mutex_lock(&ram_lock);
	ram_hold = on;
	mutex_unlock(&ram_lock);
	ram_update();
	return len;
}
static struct kobj_attribute ram_file = __ATTR(ram_hold, 0644, ram_show, ram_store);

static void ram_start(struct kobject *dir)
{
	void __iomem *phy = ioremap(RAM_PHY, 0x1000);
	u32 mode, n;

	request = (void *)kallsyms_lookup_name("vcorefs_request_dvfs_opp");
	if (!phy || !request)
		return;
	mode = readl(phy + RAM_MODE);
	n = readl(phy + RAM_PLL) >> 24;
	iounmap(phy);
	if (!(mode & BIT(26)) || n < 72 || n > 104) {
		pr_info("RAM at factory speeds\n");
		return;
	}
	ram_mts = n * 26;
	ram_hold = 1;
	if (dir && sysfs_create_file(dir, &ram_file.attr))
		pr_warn("no file ram_hold\n");
	ram_update();
	pr_info("RAM at %d MT/s, kept there\n", ram_mts);
}

/* ---- clock: / 4 below 750 MHz like the factory, / 2 above ---- */
static u32 con1_for(u32 khz, u32 order)
{
	return order << 24 | (u32)div_u64(((u64)khz << (order + 14)) + 25999, 26000);
}

static void jump(u32 con1)
{
	unsigned long flags;

	local_irq_save(flags);
	writel(2 << 24, top + 0x54);		/* GPU PLL -> 364 MHz from the main PLL */
	writel(1 << 7, top + 0x04);
	udelay(5);
	writel(con1 | BIT(31), pll + 0x244);
	udelay(30);
	writel(2 << 24, top + 0x58);
	writel(1 << 7, top + 0x04);
	udelay(5);
	local_irq_restore(flags);
}

static void set_clock(u32 khz)
{
	u32 order = khz >= 750000 ? 1 : 2, con1 = con1_for(khz, order);

	if (khz == real_khz)
		return;
	if ((readl(pll + 0x244) >> 24 & 7) != order)
		jump(order == 1 ? con1_for(STOCK_KHZ, order) : con1);
	slide(4, con1 & 0x3fffff);
	if ((readl(pll + 0x244) & 0x3fffff) != (con1 & 0x3fffff))
		jump(con1);			/* the slide needs a running PLL */
	real_khz = khz;
}

/* ---- supply ---- */
static int level_for(u32 khz)
{
	return khz <= LOW_KHZ ? -1 : khz <= STOCK_KHZ ? 1 : 0;	/* 0 = with the memory at 1866 */
}

static int reached(int level)
{
	int i, l;

	for (i = 0; ; i++) {
		l = level_now();
		if (level < 0 ? l == 2 || l == 3 : l <= level)
			return 1;
		if (i == 60)
			return 0;
		usleep_range(50, 100);
	}
}

static u32 sram_for(u32 idx)
{
	return idx > FOLLOW_IDX ? min_t(u32, idx + STOCK_SRAM - STOCK_IDX, MAX_SRAM) : STOCK_SRAM;
}

static int set_sram(u32 to)
{
	u32 now = field(SRAM_NOW);
	int i;

	if (now < STOCK_SRAM - 1 || to < STOCK_SRAM || to > MAX_SRAM)
		return -ERANGE;			/* 900 mV, one step less, is what an idle state leaves behind */
	while (now != to) {
		now = to > now ? min(now + 4, to) : max_t(int, now - 4, to);
		pmic_put(0x118e, now, 0x7f, 8);
		for (i = 0; field(SRAM_NOW) != now; i++) {
			if (i == 20)
				return -EIO;
			usleep_range(50, 100);
		}
	}
	/* an idle state must not bring the old voltage back; the factory's word says 900 mV */
	writel(0x118e0000 | (to == STOCK_SRAM ? IDX(900000) : to) << 8, spm + CMD_SRAM);
	return 0;
}

static int load_table(u32 idx)
{
	int i;

	levels[0] = idx;
	levels[1] = idx;
	send_levels();
	for (i = 0; readl(spm + CMD_HIGH) != (0x0be80000 | idx); i++) {
		if (i == 40)
			return -EIO;
		udelay(50);
	}
	return 0;
}

/* 0 = the supply is up at the voltage of the table */
static int go_high(int level)
{
	int i, n;

	if (high_idx != STOCK_IDX && (readl(spm + CMD_HIGH) != (0x0be80000 | high_idx) || field(SRAM_NOW) < sram_for(high_idx))) {
		pr_info_ratelimited("the voltages were reset, setting them again\n");
		set_clock(LOW_KHZ);
		request(SLOT, -1);
		ram_pause(1);
		n = !reached(-1) || set_sram(sram_for(high_idx)) || load_table(high_idx);
		ram_pause(0);
		if (n)
			return -EIO;
	}
	for (n = 0; n < 3; n++) {
		request(SLOT, level);
		if (reached(level))
			for (i = 0; i < 100; i++) {
				if (field(VCORE_NOW) >= high_idx)
					return 0;
				usleep_range(20, 50);
			}
		request(SLOT, -1);		/* an unchanged request isn't sent again */
	}
	return -EIO;
}

/* The lock is held. One of the two rows, or slower while the chip is too hot. */
static void run(u32 khz)
{
	int i;

	i = min_t(int, top_row() + held, ARRAY_SIZE(steps) - 1);
	if (held && khz > LOW_KHZ)
		khz = clamp(steps[i].khz, (u32)LOW_KHZ, khz);
	if (khz > LOW_KHZ) {
		if (level_for(khz) != level_for(real_khz) || field(VCORE_NOW) < high_idx) {
			if (go_high(level_for(khz))) {
				pr_warn_ratelimited("the supply doesn't go up, the GPU stays slow\n");
				khz = LOW_KHZ;
			}
		}
		set_clock(khz);
	}
	if (khz <= LOW_KHZ) {
		set_clock(khz);
		request(SLOT, -1);
	}
}

/* like the factory: 1018 mW at 950 MHz and 900 mV, plus leakage */
static u32 milliwatt(u32 khz)
{
	u64 mv = khz > LOW_KHZ ? UV(high_idx) / 1000 : UV(LOW_IDX) / 1000;

	return (u32)div_u64(1018ULL * khz * mv * mv, 950000 * 900) / 900 + 71;
}

/* takes the place of mt_gpufreq_set(), its lock is held */
static void new_set(u32 old_khz, u32 khz, u32 old_volt, u32 volt)
{
	run(khz);
	*cur_khz = real_khz == khz || held ? khz : real_khz;	/* a refused speed is tried again */
	*cur_volt = volt;
	budget(true, milliwatt(real_khz), (real_khz > LOW_KHZ ? UV(high_idx) : UV(LOW_IDX)) / 1000);
}

/* takes the place of mt_gpufreq_voltage_lpm_set(): the GPU's power goes off (1) or on (0) */
static u32 new_lpm(u32 off)
{
	mutex_lock(lock);
	if (off) {
		*powered = 0;
		request(SLOT, -1);
	} else if (real_khz > LOW_KHZ && go_high(level_for(real_khz))) {
		set_clock(LOW_KHZ);
		*cur_khz = LOW_KHZ;
	}
	*powered = !off;
	mutex_unlock(lock);
	return 0;
}

static u32 new_update_volt(u32 *volt, u32 n)	/* the calibration only knows the two factory rows */
{
	return 0;
}

static ssize_t new_fixed_write(struct file *f, const char __user *buf, size_t n, loff_t *pos)
{
	return -EPERM;				/* it would set speeds behind our back */
}

static u32 uv_of(int i)
{
	return volts[i] ? volts[i] : steps[i].uv;
}

static u32 idx_for_cap(void)			/* enough for every step the heat guard may fall back to */
{
	u32 idx = STOCK_IDX;
	int i;

	for (i = top_row(); steps[i].khz > STOCK_KHZ; i++)
		idx = max_t(u32, idx, IDX(uv_of(i)));
	return idx;
}

/* new voltage for the high level: the GPU slows down and everybody waits for the low level, some milliseconds */
static int load_voltage(u32 idx)
{
	u32 sram = sram_for(idx);
	int r;

	if (idx == high_idx)
		return 0;
	set_clock(SAFE_KHZ);
	request(SLOT, -1);
	if (!reached(-1))
		return -EBUSY;			/* the screen or the camera needs the high level right now */
	r = sram > field(SRAM_NOW) ? set_sram(sram) : 0;
	if (!r)
		r = load_table(idx);
	if (r) {
		load_table(high_idx);
		return r;
	}
	if (sram < field(SRAM_NOW))
		set_sram(sram);
	high_idx = idx;
	return 0;
}

static void write_rows(void)
{
	table[0].khz = steps[top_row()].khz;
	table[1].khz = steps[max(low, top_row())].khz;
	powers[0].khz = table[0].khz;
	powers[1].khz = table[1].khz;
}

/* The settings mutex is held. A higher voltage comes before the speed, a lower one after it. */
static int change(int new_cap, int new_low, int tries)
{
	int n, r = 0, old_cap = cap, old_low = low, pause;

	cap = new_cap;
	low = new_low;
	pause = idx_for_cap() != high_idx;
	if (pause)
		ram_pause(1);
	for (n = 0; n < tries; n++) {
		if (n)
			msleep(25);
		mutex_lock(lock);
		r = load_voltage(idx_for_cap());
		if (!r)
			write_rows();
		else if (n == tries - 1) {
			cap = old_cap;
			low = old_low;
		}
		if (*powered)			/* else the next power on takes care of it */
			run(table[*cur_row ? 1 : 0].khz);
		else if (real_khz > LOW_KHZ)
			set_clock(LOW_KHZ);
		*cur_khz = *powered && !r ? table[*cur_row ? 1 : 0].khz : real_khz;
		mutex_unlock(lock);
		if (!r)
			break;
	}
	if (pause)
		ram_pause(0);
	return r;
}

void q63_gpu_heat(int n)
{
	if (!table || n == held)
		return;
	mutex_lock(lock);
	held = n;
	if (*powered)
		run(table[*cur_row ? 1 : 0].khz);
	mutex_unlock(lock);
}

/* ---- files ---- */
static int find(const char *buf)			/* the fastest step that isn't above the wish, in Hz */
{
	unsigned long hz;
	int i;

	if (kstrtoul(buf, 10, &hz))
		return -EINVAL;
	for (i = 0; i < ARRAY_SIZE(steps) - 1 && steps[i].khz > hz / 1000; i++)
		;
	return i;
}

static ssize_t rate_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%u000\n", real_khz);
}

static ssize_t rates_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	ssize_t n = 0;
	int i;

	for (i = ARRAY_SIZE(steps) - 1; i >= 0; i--)
		n += scnprintf(buf + n, PAGE_SIZE - n, "%u000%s", steps[i].khz, i ? " " : "\n");
	return n;
}

static ssize_t cap_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%u000\n", steps[cap].khz);
}

static ssize_t cap_store(struct kobject *k, struct kobj_attribute *a, const char *buf, size_t len)
{
	int r, i = find(buf);

	if (i < 0)
		return i;
	mutex_lock(&settings);
	r = change(i, max(i, low), 40);
	mutex_unlock(&settings);
	return r ? r : len;
}

static ssize_t floor_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%u000\n", steps[low].khz);
}

static ssize_t floor_store(struct kobject *k, struct kobj_attribute *a, const char *buf, size_t len)
{
	int r, i = find(buf);

	if (i < 0)
		return i;
	mutex_lock(&settings);
	r = change(cap, max(i, cap), 40);
	mutex_unlock(&settings);
	return r ? r : len;
}

static struct kobj_attribute rate = __ATTR(gpu_rate, 0444, rate_show, NULL);
static struct kobj_attribute rates = __ATTR(gpu_available_rates, 0444, rates_show, NULL);
static struct kobj_attribute cap_file = __ATTR(gpu_cap_rate, 0644, cap_show, cap_store);
static struct kobj_attribute floor_file = __ATTR(gpu_floor_rate, 0644, floor_show, floor_store);
static struct attribute *files[] = { &rate.attr, &rates.attr, &cap_file.attr, &floor_file.attr, NULL };
static const struct attribute_group group = { .attrs = files };

static struct kobj_attribute volt_file[ARRAY_SIZE(steps)];
static char volt_name[ARRAY_SIZE(steps)][16];

static ssize_t volt_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%u\n", (uv_of(a - volt_file) + 500) / 1000);
}

static ssize_t volt_store(struct kobject *k, struct kobj_attribute *a, const char *buf, size_t len)
{
	int i = a - volt_file, r;
	u32 mv, old;

	if (kstrtouint(buf, 10, &mv) || (mv && (mv < 793 || mv > 1100)))
		return -EINVAL;
	mutex_lock(&settings);
	old = volts[i];
	volts[i] = mv ? max_t(u32, UV(IDX(mv * 1000)), UV(STOCK_IDX)) : 0;
	r = change(cap, low, 40);
	if (r)
		volts[i] = old;
	mutex_unlock(&settings);
	return r ? r : len;
}

/* ---- setup ---- */
static int sleeping(struct notifier_block *nb, unsigned long what, void *unused)
{
	int r = 0;

	if (what == PM_SUSPEND_PREPARE || what == PM_HIBERNATION_PREPARE) {
		mutex_lock(&settings);
		if (high_idx != STOCK_IDX) {
			asleep = 1;
			r = change(cap, low, 10);
			if (r)
				asleep = 0;		/* no sleep this time, the phone tries again by itself */
		}
		mutex_unlock(&settings);
	} else if ((what == PM_POST_SUSPEND || what == PM_POST_HIBERNATION) && asleep) {
		asleep = 0;
		pending = 1;				/* the heat guard's thread does it */
	}
	return notifier_from_errno(r);
}
static struct notifier_block sleep_call = { .notifier_call = sleeping };

static int restarting(struct notifier_block *nb, unsigned long what, void *unused)
{
	mutex_lock(&settings);
	asleep = 1;
	pending = 0;
	change(cap, low, 10);
	ram_pause(1);
	mutex_unlock(&settings);
	return NOTIFY_DONE;
}
static struct notifier_block restart_call = { .notifier_call = restarting };

static struct kobject *volt_dir;
static int waiting, looks;				/* the factory driver wasn't ready yet */
static int start(void);

/* some times per second from the heat guard's thread */
void q63_gpu_tick(void)
{
	int r;

	ram_update();
	if (waiting && ++looks % 5 == 0) {
		r = start();
		waiting = r == -EAGAIN && looks < 300;
		if (!waiting && r)
			pr_err("the GPU stays at its factory speeds (%d)\n", r);
	}
	if (READ_ONCE(pending) && mutex_trylock(&settings)) {
		if (pending && !asleep && !change(cap, low, 1))
			pending = 0;
		mutex_unlock(&settings);
	}
}

int q63_gpu_start(struct kobject *insomniac)
{
	int r;

	volt_dir = insomniac;
	ram_start(insomniac);
	r = start();
	waiting = r == -EAGAIN;
	return waiting ? 0 : r;
}

static const struct { const char *name; u64 at; void *to; u32 code[4]; } swap[] = {
	{ "mt_gpufreq_set", FN, new_set, { 0xf81c0ff7, 0xa90157f6, 0xa9024ff4, 0xa9037bfd } },
	{ "mt_gpufreq_voltage_lpm_set", 0xffffff80084b0948ULL, new_lpm, { 0xf81d0ff5, 0xa9014ff4, 0xa9027bfd, 0x910083fd } },
	{ "mt_gpufreq_update_volt", 0xffffff80084b17d8ULL, new_update_volt, { 0xf0009748, 0x39425108, 0x7100051f, 0x54000321 } },
	{ "mt_gpufreq_fixed_freq_volt_proc_write", FIXED_WRITE, new_fixed_write, { 0xd10183ff, 0xf9001bf5, 0xa9044ff4, 0xa9057bfd } },
};

static int start(void)
{
	int (*patch)(void *addrs[], u32 insns[], int cnt) = (void *)kallsyms_lookup_name("aarch64_insn_patch_text");
	u8 *fn = (u8 *)kallsyms_lookup_name("mt_gpufreq_set");
	void *at[4 * ARRAY_SIZE(swap)];
	u32 code[4 * ARRAY_SIZE(swap)];
	struct kobject *dir;
	struct row *rows;
	int i, j, r;

	pmic_get = (void *)kallsyms_lookup_name("pmic_read_interface");
	pmic_put = (void *)kallsyms_lookup_name("pmic_config_interface");
	request = (void *)kallsyms_lookup_name("vcorefs_request_dvfs_opp");
	level_now = (void *)kallsyms_lookup_name("spm_vcorefs_get_opp");
	slide = (void *)kallsyms_lookup_name("mt_dfs_general_pll");
	send_levels = (void *)kallsyms_lookup_name("mt_eem_vcorefs_set_volt");
	budget = (void *)kallsyms_lookup_name("kicker_pbm_by_gpu");
	if (!fn || !patch || !pmic_get || !pmic_put || !request || !level_now || !slide || !send_levels || !budget)
		return -ENODEV;
	for (i = 0; i < ARRAY_SIZE(swap); i++) {
		u8 *f = (u8 *)kallsyms_lookup_name(swap[i].name);

		if (f != fn + (swap[i].at - FN) || memcmp(f, swap[i].code, sizeof(swap[i].code)))
			return -ENODEV;
		for (j = 0; j < 4; j++)
			at[4 * i + j] = f + 4 * j;
		code[4 * i] = 0x58000050;		/* ldr x16, .+8; br x16 */
		code[4 * i + 1] = 0xd61f0200;
		code[4 * i + 2] = lower_32_bits((u64)swap[i].to);
		code[4 * i + 3] = upper_32_bits((u64)swap[i].to);
	}
	levels = (void *)(fn + (LEVELS - FN));
	lock = (void *)(fn + (LOCK - FN));
	cur_khz = (void *)(fn + (CUR_KHZ - FN));
	cur_volt = (void *)(fn + (CUR_VOLT - FN));
	cur_row = (void *)(fn + (CUR_ROW - FN));
	powered = (void *)(fn + (POWERED - FN));
	if (!*(u8 *)(fn + (READY - FN)) || *(u8 *)(fn + (CALIBRATING - FN)))
		return -EAGAIN;
	rows = *(struct row **)(fn + (TABLE - FN));
	powers = *(struct power **)(fn + (POWERS - FN));
	if (*(u32 *)(fn + (ROWS - FN)) != 2 || !rows || !powers || rows[0].khz != STOCK_KHZ || rows[1].khz != LOW_KHZ ||
	    powers[0].khz != STOCK_KHZ || powers[1].khz != LOW_KHZ ||
	    levels[0] != STOCK_IDX || levels[1] != STOCK_IDX || levels[2] != LOW_IDX || levels[3] != LOW_IDX) {
		pr_err("unknown tables: %d rows, levels %u %u %u %u\n", *(u32 *)(fn + (ROWS - FN)), levels[0], levels[1], levels[2], levels[3]);
		return -ENODEV;
	}

	if (!spm) {
		spm = ioremap(0x10006000, 0x1000);
		pll = ioremap(0x1000c000, 0x1000);
		top = ioremap(0x10000000, 0x1000);
	}
	if (!spm || !pll || !top)
		return -ENOMEM;
	if (readl(spm + CMD_HIGH) != (0x0be80000 | STOCK_IDX) || field(SRAM_NOW) < STOCK_SRAM - 1 || (readl(top + 0x50) >> 24 & 3) != 1) {
		if (looks % 50 == 0)
			pr_info("waiting: supply word %08x, cache supply %u uV, clock source %08x\n", readl(spm + CMD_HIGH), UV(field(SRAM_NOW)), readl(top + 0x50));
		return -EAGAIN;
	}

	for (i = 0; steps[i].khz != STOCK_KHZ; i++)
		;
	cap = i;
	stock_row = i;
	for (; steps[i].khz != LOW_KHZ; i++)
		;
	low = i;

	mutex_lock(lock);
	r = patch(at, code, ARRAY_SIZE(code));
	if (!r) {
		u32 v = readl(pll + 0x244);

		table = rows;
		real_khz = (u32)(((u64)(v & 0x3fffff) * 26000) >> 14) >> (v >> 24 & 7) > 650000 ? STOCK_KHZ : LOW_KHZ;
	}
	mutex_unlock(lock);
	if (r)
		return r;

	dir = kobject_create_and_add("tegra_gpu", kernel_kobj);		/* the name SmartPack looks for */
	if (!dir || sysfs_create_group(dir, &group))
		pr_warn("no control files\n");
	for (i = 0; volt_dir && steps[i].khz > STOCK_KHZ; i++) {
		scnprintf(volt_name[i], sizeof(volt_name[i]), "gpu_%u_mv", steps[i].khz / 1000);
		volt_file[i].attr.name = volt_name[i];
		volt_file[i].attr.mode = 0644;
		volt_file[i].show = volt_show;
		volt_file[i].store = volt_store;
		sysfs_attr_init(&volt_file[i].attr);
		if (sysfs_create_file(volt_dir, &volt_file[i].attr))
			pr_warn("no file %s\n", volt_name[i]);
	}
	register_pm_notifier(&sleep_call);
	register_reboot_notifier(&restart_call);
	pr_info("speeds up to %u MHz, starts at %u MHz\n", steps[0].khz / 1000, steps[cap].khz / 1000);
	return 0;
}
