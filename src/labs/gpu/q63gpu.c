// SPDX-License-Identifier: GPL-2.0
/*
 * InsomniacQ63 GPU lab, kernel part (MT6763T, Mali-G71 MP2, Linux 4.9.190).
 *
 *  /sys/kernel/q63gpu/fix     write "kHz microvolt ram" to hold the GPU at one clock and voltage (ram: 1 = memory at
 *                             full speed, 0 = the speed the GPU normally asks for), "390000 0 1" for the low supply
 *                             level, "0" for everything back to stock
 *  /sys/kernel/q63gpu/state   what the hardware really does; has to be read at least every 3 seconds while held
 *  /sys/kernel/q63gpu/limit   temperature in degrees Celsius at which the module goes back to stock by itself
 *
 *  /sys/kernel/q63gpu/sram    1 = the cache supply follows the logic supply, 0 = it stays where the factory has it
 *
 * The GPU has no supply of its own. It runs from Vcore, which has two levels. The power controller (SPM) sends the
 * command word of the wanted level to the voltage chip, so the word of the high level is the GPU voltage.
 * The voltage is never written directly. The factory's way: a new table for the power controller while the low level is
 * active, then back to the high level, and the controller raises the supply itself. The lowest level number anybody asks
 * for wins, so the low level is only reached when the GPU driver's own request is taken back as well.
 */
#define pr_fmt(fmt) "q63gpu: " fmt
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kallsyms.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/string.h>
#include <linux/mutex.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/kthread.h>
#include <linux/sched.h>
#include <linux/delay.h>
#include <linux/math64.h>

#define UV(i)		(500000 + (i) * 6250)
#define IDX(uv)		(((uv) - 500000) / 6250)
#define MAX_UV		1125000			/* the CPU cores get 1118750 uV from the factory */
#define STOCK_KHZ	770000
#define SAFE_KHZ	390000			/* fine at the low level */
#define LOW		3
#define IS_LOW(l)	((l) == 2 || (l) == 3)	/* 2 = low supply with faster memory, busy memory asks for that */
#define STOCK_IDX	IDX(793750)		/* this phone's factory voltages: high level, low level, cache cells */
#define LOW_IDX		IDX(725000)
#define STOCK_SRAM	IDX(906250)

/* voltage chip: register, shift, all fields are 7 bits */
#define VCORE_NOW	0xbe0, 0
#define SRAM_SET	0x118e, 8		/* cache cells of everything on Vcore */
#define SRAM_NOW	0x1142, 8
#define SRAM_ON		0x1144
#define GSRAM_SET	0x118a, 0		/* the same for a GPU with its own supply, may be unused here */
#define GSRAM_NOW	0x1160, 8
#define GSRAM_ON	0x1162

#define LINK		0xffffff80084b0e1cULL	/* mt_gpufreq_target() */
#define LEVELS		0xffffff800979e1fcULL	/* supply index of the four levels, level 0 and 1 are the high one */
#define LOCK		0xffffff80095872f0ULL
#define CUR_KHZ		0xffffff8009587318ULL
#define PAUSE		0xffffff800979c0d8ULL

#define VOTES		0xffffff8009514004ULL	/* the level everybody asks for, -1 = nothing */
#define NVOTES		18

#define SLOT		7			/* KIR_USB, a request slot nobody uses on this phone */
#define GPU_SLOT	8			/* the GPU driver's own, it only changes that under its lock */
#define DEBUG_SLOT	16			/* what vcore_debug's KIR_SYSFSX really sets on this phone */

static void __iomem *spm, *pll, *top;
static u32 (*pmic_get)(u32 reg, u32 *val, u32 mask, u32 shift);
static u32 (*pmic_put)(u32 reg, u32 val, u32 mask, u32 shift);
static int (*request)(int slot, int level);
static u32 (*meter)(u32 clock);
static int (*slide)(u32 which, u32 dds);
static int (*level_now)(void);
static u32 (*level_volt)(u32 level);
static int (*send_levels)(void);
static u32 *levels;
static const int *votes;
static int (*ram_rate)(void);
static void (*read_sensors)(void);
static int (*sensor[3])(void);
static struct mutex *driver_lock;
static u32 *driver_khz;
static u8 *driver_pause;

static DEFINE_MUTEX(lab);
static u32 want_khz, want_idx;			/* 0 = stock */
static u32 stock_khz, stock_gsram;
static int sram_on, gsram_on, ram_level, is_low, follow, odd, gpu_vote = -1;
static unsigned long last_look;
static int limit = 90, hottest;
static u32 settle_us, moves;
static const char *trip = "none", *fail = "none", *last = "none";
static int last_level;

static u32 field(u32 reg, u32 shift)
{
	u32 v = 0;

	pmic_get(reg, &v, 0x7f, shift);
	return v;
}

static int is_on(u32 reg)
{
	u32 v = 0;

	pmic_get(reg, &v, 1, 0);
	return v;
}

static void set_field(u32 reg, u32 shift, u32 v)
{
	pmic_put(reg, v, 0x7f, shift);
}

/*
 * The cache supplies move 25 mV at a time, from where they really are: SRAM_SET reads 0 on this phone although the
 * supply is at 906 mV. A cache supply below the factory's voltage stops the whole phone, so that is never written.
 */
static int creep(u32 now_reg, u32 now_shift, u32 reg, u32 shift, u32 stock, u32 to)
{
	u32 now = field(now_reg, now_shift);
	int i;

	if (stock < IDX(850000) || stock > IDX(1000000) || now < stock || to < stock || to > IDX(1125000))
		return -ERANGE;
	while (now != to) {
		now = to > now ? min(now + 4, to) : max_t(int, now - 4, to);
		set_field(reg, shift, now);
		for (i = 0; field(now_reg, now_shift) != now; i++) {
			if (i == 20)
				return -EIO;
			usleep_range(50, 100);
		}
		usleep_range(200, 300);
	}
	return 0;
}

/* cache cells: as far above the logic as the factory sets them, at most what the CPU's cache cells get */
static u32 sram_for(u32 idx, u32 stock)
{
	return max(min(idx + STOCK_SRAM - STOCK_IDX, (u32)IDX(1125000)), stock);
}

static int set_sram(u32 idx)
{
	int r = 0;

	if (sram_on)
		r = creep(SRAM_NOW, SRAM_SET, STOCK_SRAM, idx ? sram_for(idx, STOCK_SRAM) : STOCK_SRAM);
	if (gsram_on && !r)
		r = creep(GSRAM_NOW, GSRAM_SET, stock_gsram, idx ? sram_for(idx, stock_gsram) : stock_gsram);
	return r;
}

/* 1 = the controller got there within some milliseconds */
static int reached(int level)
{
	int i;

	for (i = 0; level == LOW ? !IS_LOW(level_now()) : level_now() > level; i++) {
		if (i == 60)
			return 0;
		usleep_range(50, 100);
	}
	return 1;
}

/* a request the controller was too busy for is only sent again when something changes, hence the detour */
static int ask(int level)
{
	int i;

	for (i = 0; i < 4; i++) {
		request(SLOT, level);
		if (reached(level < 0 ? LOW : level))
			return 0;
		request(SLOT, level < 0 ? LOW : -1);
	}
	request(SLOT, level);
	return -EBUSY;
}

/* down to the low level: the GPU driver's request goes too, so the GPU has to run at SAFE_KHZ */
static int go_low(void)
{
	int r;

	if (votes[GPU_SLOT] >= 0) {
		gpu_vote = votes[GPU_SLOT];
		request(GPU_SLOT, -1);
	}
	r = ask(-1);
	is_low = 1;
	if (r) {
		last = fail = "somebody else needs the high level";
		last_level = level_now();
	}
	return r;
}

static int go_high(u32 idx)
{
	ktime_t t0 = ktime_get();
	int i, r = ask(ram_level);

	is_low = 0;
	if (r) {
		last = fail = "the high level isn't reached";
		last_level = level_now();
	}
	for (i = 0; !r && field(VCORE_NOW) != idx; i++) {
		if (i == 200) {
			last = fail = "the supply doesn't arrive";
			last_level = level_now();
			r = -EIO;
		}
		usleep_range(20, 50);
	}
	settle_us = max_t(u32, settle_us, ktime_us_delta(ktime_get(), t0));
	return r;
}

/* new voltage for the high level, the low one is active */
static int load_table(u32 idx)
{
	int i;

	levels[0] = idx;
	levels[1] = idx;
	send_levels();
	for (i = 0; readl(spm + 0x714) != (0x0be80000 | idx); i++) {
		if (i == 40)
			return -EIO;
		udelay(50);
	}
	return 0;
}

/* The cache supply goes up before the logic can and down after it, so it is never too low. */
static int set_supply(u32 idx, u32 sram)
{
	u32 want = sram ? sram_for(sram, STOCK_SRAM) : STOCK_SRAM;
	int n, r;

	for (n = 0; n < 10; n++) {
		if (n)
			msleep(20);
		r = go_low();
		if (r)
			continue;
		if (want >= field(SRAM_NOW))
			r = set_sram(sram);
		if (!r) {
			r = load_table(idx);
			if (r)
				fail = "the controller doesn't take the voltage";
			else if (want < field(SRAM_NOW))
				r = set_sram(sram);
		} else {
			fail = "the cache supply doesn't move";
		}
		if (r && idx != STOCK_IDX) {		/* the high level must keep a voltage we know */
			load_table(STOCK_IDX);
			break;
		}
		if (!r && IS_LOW(level_now()))		/* else the level went up in the middle: once more */
			r = go_high(idx);
		else if (!r)
			r = -EAGAIN;
		if (!r)
			break;
	}
	if (r && idx == STOCK_IDX)
		load_table(idx);			/* counts from the next level change on */
	moves++;
	return r;
}

static u32 pll_khz(void)
{
	u32 v = readl(pll + 0x244);

	return (u32)(((u64)(v & 0x3fffff) * 26000) >> 14) >> (v >> 24 & 7);
}

/*
 * Output divider: / 4 below 750 MHz like the factory, / 2 above, that keeps the oscillator between 1.5 and 3.8 GHz.
 * Within one divider the PLL slides, the same way the stock driver moves it. For another divider the GPU runs from
 * the 364 MHz main clock for a moment.
 */
static u32 con1_for(u32 khz, u32 order)
{
	return order << 24 | (u32)div_u64(((u64)khz << (order + 14)) + 25999, 26000);
}

static void jump(u32 con1)
{
	unsigned long flags;

	local_irq_save(flags);
	writel(2 << 24, top + 0x54);			/* selector 1 (GPU PLL) -> 3 (main PLL / 3) */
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

	if ((readl(pll + 0x244) >> 24 & 7) != order)
		jump(order == 1 ? con1_for(STOCK_KHZ, order) : con1);
	slide(4, con1 & 0x3fffff);
	if ((readl(pll + 0x244) & 0x3fffff) != (con1 & 0x3fffff))
		jump(con1);				/* the slide needs a running PLL */
}

static void to_stock(void)
{
	if (!want_khz)
		return;
	mutex_lock(driver_lock);
	if (levels[0] != STOCK_IDX || (readl(spm + 0x714) & 0x7f) != STOCK_IDX || field(SRAM_NOW) != STOCK_SRAM) {
		set_clock(SAFE_KHZ);
		ram_level = 1;
		if (set_supply(STOCK_IDX, 0))
			pr_err("the factory voltage isn't back yet: %s\n", fail);
	} else if (is_low) {
		go_high(STOCK_IDX);
	}
	if (gpu_vote >= 0) {				/* the stock driver counts on its request */
		request(GPU_SLOT, gpu_vote);
		gpu_vote = -1;
	}
	set_clock(stock_khz);
	jump(con1_for(stock_khz, 2));			/* and on this divider */
	*driver_khz = stock_khz;
	is_low = 0;
	want_khz = 0;
	want_idx = 0;
	*driver_pause = 0;
	mutex_unlock(driver_lock);
	request(SLOT, -1);
}

static int to(u32 khz, u32 idx, int fast_ram)
{
	int r = 0, level = fast_ram ? 0 : 1;
	u32 sram = follow && idx > STOCK_IDX ? idx : 0;

	if (!want_khz) {
		stock_khz = *driver_khz < 650000 ? 530000 : 770000;
		if ((readl(top + 0x50) >> 24 & 3) != 1 || abs((int)(*driver_khz - stock_khz)) > 1000) {
			fail = "the GPU isn't at a stock speed";
			return -ENXIO;
		}
		sram_on = is_on(SRAM_ON);
		gsram_on = is_on(GSRAM_ON);
		stock_gsram = field(GSRAM_NOW);
	}

	mutex_lock(driver_lock);
	if (!want_khz) {
		*driver_pause = 1;
		want_khz = stock_khz;
		want_idx = levels[0];			/* may be left over from a test that was cut off */
		is_low = 1;				/* whatever it is, bring it up on our own request */
	}
	if (!idx) {					/* rest at the low level, the table stays */
		set_clock(khz);
		if (!is_low || !IS_LOW(level_now()))
			go_low();		/* a high supply that stays for somebody else does no harm */
	} else {
		if (idx != want_idx || field(SRAM_NOW) != (sram ? sram_for(sram, STOCK_SRAM) : STOCK_SRAM)) {
			set_clock(SAFE_KHZ);
			ram_level = level;
			r = set_supply(idx, sram);
			want_idx = idx;
		} else if (is_low || level != ram_level) {
			if (is_low)
				set_clock(SAFE_KHZ);
			ram_level = level;
			r = go_high(idx);
		}
		if (!r)
			set_clock(khz);
	}
	*driver_khz = pll_khz();
	want_khz = khz;
	odd = 0;
	mutex_unlock(driver_lock);
	if (r) {
		pr_err("%u kHz at %u uV: %s (%d)\n", khz, idx ? UV(idx) : 0, fail, r);
		to_stock();
	}
	return r;
}

static int temperature(void)
{
	int i, t = 0;

	read_sensors();
	for (i = 0; i < 3; i++)
		t = max(t, sensor[i]());
	return t;
}

/* 100 looks per second while a test runs: heat, a test program that died, a supply that moved */
static int guard(void *unused)
{
	struct sched_param fifo = { .sched_priority = 40 };

	sched_setscheduler(current, SCHED_FIFO, &fifo);
	while (!kthread_should_stop()) {
		if (!READ_ONCE(want_khz)) {
			schedule_timeout_interruptible(HZ / 5);
			continue;
		}
		mutex_lock(&lab);
		if (want_khz) {
			int t = temperature();

			hottest = max(hottest, t);
			if (t >= limit * 1000) {
				trip = "heat";
				to_stock();
			} else if (time_after(jiffies, last_look + 3 * HZ)) {
				trip = "nobody is watching";
				to_stock();
			} else if (!is_low && field(VCORE_NOW) != want_idx) {
				if (++odd == 3) {
					trip = "supply";
					to_stock();
				}
			} else {
				odd = 0;
			}
		}
		mutex_unlock(&lab);
		usleep_range(9000, 11000);
	}
	return 0;
}

static ssize_t fix_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%u %u %d\n", want_khz, want_khz && !is_low ? UV(want_idx) : 0, !ram_level);
}

static ssize_t fix_store(struct kobject *k, struct kobj_attribute *a, const char *buf, size_t len)
{
	u32 khz = 0, uv = 0, ram = 0;
	int n = sscanf(buf, "%u %u %u", &khz, &uv, &ram), r = 0;

	if (n < 1 || (khz && (n < 2 || khz < 390000 || khz > 1600000 || uv > MAX_UV || ram > 1)) || (khz > 530000 && !uv))
		return -EINVAL;
	mutex_lock(&lab);
	if (!khz)
		to_stock();
	else if (temperature() >= limit * 1000)
		r = -EBUSY;
	else if (uv && IDX(uv) < STOCK_IDX)
		r = -EINVAL;				/* never below the calibrated supply */
	else {
		trip = "none";
		fail = "none";
		hottest = 0;
		last_look = jiffies;
		r = to(khz, uv ? IDX(uv) : 0, ram);
	}
	mutex_unlock(&lab);
	return r ? r : len;
}
static struct kobj_attribute fix = __ATTR(fix, 0600, fix_show, fix_store);

static ssize_t state_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	ssize_t n;
	int i, t[3];

	last_look = jiffies;
	mutex_lock(&lab);
	read_sensors();
	for (i = 0; i < 3; i++)
		t[i] = sensor[i]() / 1000;
	n = scnprintf(buf, PAGE_SIZE,
		      "want %u at %u\nclock %u pll %u\nvcore %u sram %u %d gsram %u %d\nram %d level %d\ntemp %d %d %d max %d\ntrip %s\nsettle %u moves %u cmd %08x low %08x sram %08x %08x\nfail %s\nlast %s, level %d\nvotes",
		      want_khz, want_khz && !is_low ? UV(want_idx) : 0, meter(7), pll_khz(), UV(field(VCORE_NOW)),
		      UV(field(SRAM_NOW)), is_on(SRAM_ON), UV(field(GSRAM_NOW)), is_on(GSRAM_ON), ram_rate ? ram_rate() : 0, level_now(),
		      t[0], t[1], t[2], hottest / 1000, trip, settle_us, moves, readl(spm + 0x714),
		      readl(spm + 0x710), readl(spm + 0x720), readl(spm + 0x724), fail, last, last_level);
	for (i = 0; i < NVOTES; i++)
		n += scnprintf(buf + n, PAGE_SIZE - n, " %d", votes[i]);
	n += scnprintf(buf + n, PAGE_SIZE - n, "\n");
	mutex_unlock(&lab);
	return n;
}
static struct kobj_attribute state = __ATTR(state, 0400, state_show, NULL);

static ssize_t limit_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", limit);
}

static ssize_t limit_store(struct kobject *k, struct kobj_attribute *a, const char *buf, size_t len)
{
	int v;

	if (kstrtoint(buf, 10, &v) || v < 40 || v > 100)
		return -EINVAL;
	limit = v;
	return len;
}
static struct kobj_attribute limit_file = __ATTR(limit, 0600, limit_show, limit_store);

static ssize_t sram_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", follow);
}

static ssize_t sram_store(struct kobject *k, struct kobj_attribute *a, const char *buf, size_t len)
{
	follow = buf[0] == '1';				/* from the next step on */
	return len;
}
static struct kobj_attribute sram_file = __ATTR(sram, 0600, sram_show, sram_store);

static struct attribute *files[] = { &fix.attr, &state.attr, &limit_file.attr, &sram_file.attr, NULL };
static const struct attribute_group group = { .attrs = files };
static struct kobject *dir;
static struct task_struct *task;

static const u32 original[] = {			/* the start of mt_gpufreq_target() in this kernel */
	0xa9bb67fa, 0xa9015ff8, 0xa90257f6, 0xa9034ff4, 0xa9047bfd, 0x910103fd, 0x2a0003f5, 0xf00086a0,
	0x910bc000, 0x9421c492, 0x90009768, 0x39436108, 0x7100051f, 0x54000121, 0xf0008ea8, 0x394e4908,
	0x36100468, 0xf0008ea0, 0xb0005541, 0x910dc000, 0x913af021, 0x140000f0, 0x90009768, 0x39425108,
};

static int __init q63gpu_init(void)
{
	static const char * const names[] = { "get_immediate_cpuL_wrap", "get_immediate_cpuLL_wrap", "get_immediate_gpu_wrap" };
	u8 *fn = (u8 *)kallsyms_lookup_name("mt_gpufreq_target");
	int i, err;

	pmic_get = (void *)kallsyms_lookup_name("pmic_read_interface");
	pmic_put = (void *)kallsyms_lookup_name("pmic_config_interface");
	request = (void *)kallsyms_lookup_name("vcorefs_request_dvfs_opp");
	level_now = (void *)kallsyms_lookup_name("spm_vcorefs_get_opp");
	level_volt = (void *)kallsyms_lookup_name("get_vcore_ptp_volt");
	send_levels = (void *)kallsyms_lookup_name("mt_eem_vcorefs_set_volt");
	meter = (void *)kallsyms_lookup_name("mt_get_ckgen_freq");
	slide = (void *)kallsyms_lookup_name("mt_dfs_general_pll");
	ram_rate = (void *)kallsyms_lookup_name("get_dram_data_rate");
	read_sensors = (void *)kallsyms_lookup_name("tscpu_update_tempinfo");
	for (i = 0; i < 3; i++)
		sensor[i] = (void *)kallsyms_lookup_name(names[i]);
	if (!fn || memcmp(fn, original, sizeof(original)) || !pmic_get || !pmic_put || !request || !level_now || !level_volt || !send_levels || !meter || !slide ||
	    !read_sensors || !sensor[0] || !sensor[1] || !sensor[2]) {
		pr_err("this isn't the Q63i kernel, nothing changed\n");
		return -ENODEV;
	}
	levels = (void *)(fn + (LEVELS - LINK));
	for (i = 0; i < 4; i++)
		if (levels[i] != level_volt(i) || levels[i] < IDX(600000) || levels[i] > IDX(i < 2 ? MAX_UV : 850000)) {
			pr_err("the supply table isn't where it should be, nothing changed\n");
			return -ENODEV;
		}
	votes = (void *)(fn + (VOTES - LINK));
	for (i = 0; i < NVOTES; i++)
		if (votes[i] < -1 || votes[i] > LOW) {
			pr_err("the level requests aren't where they should be, nothing changed\n");
			return -ENODEV;
		}
	if (levels[0] < STOCK_IDX || levels[0] != levels[1] || levels[2] != LOW_IDX || levels[3] != LOW_IDX) {
		pr_err("unknown supply table %u %u %u %u, nothing changed\n", levels[0], levels[1], levels[2], levels[3]);
		return -ENODEV;
	}
	driver_lock = (void *)(fn + (LOCK - LINK));
	driver_khz = (void *)(fn + (CUR_KHZ - LINK));
	driver_pause = fn + (PAUSE - LINK);

	spm = ioremap(0x10006000, 0x1000);
	pll = ioremap(0x1000c000, 0x1000);
	top = ioremap(0x10000000, 0x1000);
	if (!spm || !pll || !top)
		return -ENOMEM;
	if (readl(spm + 0x714) >> 16 != 0x0be8) {
		pr_err("unexpected supply command %08x\n", readl(spm + 0x714));
		return -ENODEV;
	}
	dir = kobject_create_and_add("q63gpu", kernel_kobj);
	if (!dir)
		return -ENOMEM;
	err = sysfs_create_group(dir, &group);
	if (err) {
		kobject_put(dir);
		return err;
	}
	task = kthread_run(guard, NULL, "q63_gpulab");
	if (IS_ERR(task)) {
		kobject_put(dir);
		return PTR_ERR(task);
	}
	if (votes[DEBUG_SLOT] >= 0)			/* left over from a test by hand */
		request(DEBUG_SLOT, -1);
	pr_info("GPU lab ready, high level at %u uV\n", UV(levels[0]));
	return 0;
}

static void __exit q63gpu_exit(void)
{
	kobject_put(dir);				/* no more writers */
	mutex_lock(&lab);
	to_stock();
	mutex_unlock(&lab);
	kthread_stop(task);
	iounmap(spm);
	iounmap(pll);
	iounmap(top);
}
module_init(q63gpu_init);
module_exit(q63gpu_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("InsomniacQ63");
MODULE_DESCRIPTION("InsomniacQ63 GPU lab: live clock and voltage");
