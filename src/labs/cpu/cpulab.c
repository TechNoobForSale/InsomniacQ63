// Insomniac lab: finds out how fast the CPU clusters of the Q63i (MT6763T) really run, and at which voltage.
// Runs on the stock kernel as root. Nothing is written to storage except the report and the resume state;
// every clock or voltage change lives in chip registers and is gone after a reboot.
#define _GNU_SOURCE
#include <arm_neon.h>
#include <arm_acle.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/auxv.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define REPORT "/data/local/tmp/insomniac_lab4.txt"
#define HOME   "/data/adb/insomniac"
#define STATE  HOME "/lab4.state"
#define SELF   HOME "/lab"
#define BOOTSH "/data/adb/service.d/insomniac_lab.sh"
#define RESCUE "[ -f " HOME "/rescue.old ] && { o=$(cat " HOME "/rescue.old); [ \"$o\" = true ] || setprop persist.sys.disable_rescue \"${o:-false}\"; rm -f " HOME "/rescue.old; }"

static int mock;                       // test mode for the build machine
static struct shared {                 // survives a crash of the test process
	uint32_t tbl[3][16], pll[2];
	int vp, held, cluster;
	uint32_t row0[2];              // stock top rows in the firmware table
	atomic_int quit;
	_Atomic double beat;
} *sh;
static FILE *rep;

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static void ms(int n) { struct timespec t = { n / 1000, (n % 1000) * 1000000L }; nanosleep(&t, NULL); }

static void say(const char *f, ...)
{
	va_list a;
	atomic_store(&sh->beat, now());
	va_start(a, f); vprintf(f, a); va_end(a); fflush(stdout);
	if (!rep) return;
	va_start(a, f); vfprintf(rep, f, a); va_end(a);
	fflush(rep); fsync(fileno(rep));
}

static int put(const char *p, const char *s)
{
	int fd = open(p, O_WRONLY), r;
	if (fd < 0) return -1;
	r = write(fd, s, strlen(s));
	close(fd);
	return r < 0 ? -1 : 0;
}

static int get(const char *p, char *b, int n)
{
	int fd = open(p, O_RDONLY), r, k = 0;
	if (fd < 0) { b[0] = 0; return -1; }
	while (k < n - 1 && (r = read(fd, b + k, n - 1 - k)) > 0) k += r;
	close(fd);
	b[k] = 0;
	return k;
}

/* ---------- registers ---------- */
#define SRAM     0x0011bc00u
#define TBL(c)   (SRAM + 0x10 + (c) * 36 * 4)      // 16 rows: voltage index << 16 | MHz
#define EEMFLAG(c) (SRAM + 0x300 + (c) * 4)
#define PLL(c)   ((c) ? 0x1000c214u : 0x1000c204u) // ARMPLL_L / ARMPLL_LL CON1
enum { VPROC_RG = 0xba8, VPROC_DA = 0xba0, VSRAM_RG = 0x1188, VSRAM_DA = 0x1124, BUCK_LIMIT = 0xb4c, LDO_LIMIT = 0x118c,
       VCORE_RG = 0xbe8, VCORE_DA = 0xbe0 };

static uint32_t m_sram[0x1400 / 4], m_pll[2] = { 0x80114000, 0x80168000 }, m_pmic[0x2000];
static char pmic_path[256];

static uint32_t rd(uint32_t a)
{
	char c[64], b[512], *p;
	if (mock) return a >= SRAM && a < SRAM + 0x1400 ? m_sram[(a - SRAM) / 4] : a == PLL(1) ? m_pll[1] : m_pll[0];
	snprintf(c, sizeof c, "reg_read 0x%08x", a);
	put("/proc/clkdbg", c);
	get("/proc/clkdbg", b, sizeof b);
	p = strstr(b, "): ");
	return p ? strtoul(p + 3, NULL, 16) : 0xdeadbeef;
}

static uint32_t wr(uint32_t a, uint32_t v)
{
	char c[64], b[512];
	if (mock) { if (a >= SRAM && a < SRAM + 0x1400) m_sram[(a - SRAM) / 4] = v; else m_pll[a == PLL(1)] = v; return v; }
	snprintf(c, sizeof c, "reg_write 0x%08x 0x%08x", a, v);
	put("/proc/clkdbg", c);
	get("/proc/clkdbg", b, sizeof b);          // the read runs the command
	return 0;
}

static uint32_t prd(int r)
{
	char c[32], b[64];
	if (mock) return m_pmic[r];
	snprintf(c, sizeof c, "%x", r);
	put(pmic_path, c);
	get(pmic_path, b, sizeof b);
	return strtoul(b, NULL, 0);
}

static void pwr(int r, uint32_t v)
{
	char c[32];
	if (mock) { m_pmic[r] = v; if (r == VPROC_RG) m_pmic[VPROC_DA] = v & 0x7f; if (r == VSRAM_RG) m_pmic[VSRAM_DA] = (v & 0x7f) << 8; return; }
	snprintf(c, sizeof c, "%x %x", r, v);
	put(pmic_path, c);
}

#define MV(i)  (500.0 + 6.25 * (i))
static int vproc(void) { return prd(VPROC_DA) & 0x7f; }
static int vsram(void) { return (prd(VSRAM_DA) >> 8) & 0x7f; }
static int idx(double mv) { int i = (int)((mv - 500.0) / 6.25 + 0.999); return i < 0 ? 0 : i > 127 ? 127 : i; }
static void rg(int r, int i) { pwr(r, (prd(r) & ~0x7fu) | i); }

/* move Vproc and Vsram together, small steps, Vsram never below Vproc on the way */
static int sram_for(int p)
{
	int s = p + 16;                            // stock rule: +100 mV
	if (s > 99) s = p + 4 > 99 ? p + 4 : 99;   // above 1118.75 mV only +25 mV
	return s > 127 ? 127 : s;
}

static void volts(int p)
{
	for (int k = 0; k < 60; k++) {
		int cp = prd(VPROC_RG) & 0x7f, cs = prd(VSRAM_RG) & 0x7f, np, ns;
		if (cp == p && cs == sram_for(p)) break;
		np = p > cp ? (cp + 4 > p ? p : cp + 4) : (cp - 4 < p ? p : cp - 4);
		ns = sram_for(np);
		if (np >= cp) { rg(VSRAM_RG, ns); ms(1); rg(VPROC_RG, np); }
		else          { rg(VPROC_RG, np); ms(1); rg(VSRAM_RG, ns); }
		ms(1);
	}
	ms(2);
}

static double pllmhz(uint32_t v)
{
	return (v & 0x3fffff) * 26.0 / 16384 / (1 << ((v >> 24) & 7));
}

/* slide the PLL in 26 MHz steps */
static void pll(int c, double mhz)
{
	uint32_t want = (uint32_t)(mhz * 16384 / 26 + 0.5), v, p;
	for (int k = 0; k < 300; k++) {
		v = rd(PLL(c)); p = v & 0x3fffff;
		if (p == want || v == 0xdeadbeef) break;
		if (p < want) p = p + 16384 > want ? want : p + 16384;
		else          p = p < want + 16384 ? want : p - 16384;
		wr(PLL(c), (v & ~0x3fffffu) | 0x80000000u | p);
		usleep(200);
	}
	ms(1);
}

/* ---------- workloads: every chunk ends in a checksum that must always be the same ---------- */
#define CTR() ({ uint64_t t; asm volatile("isb; mrs %0, cntvct_el0" : "=r"(t)); t; })
static uint64_t ctrfrq;

static __attribute__((noinline)) uint64_t w_fma(uint64_t s)
{
	float32x4_t r[12]; float64x2_t d[6]; uint64_t h = s; int i, k;
	const float32x4_t a = vdupq_n_f32(0.9987f), b = vdupq_n_f32(0.00137f);
	const float64x2_t da = vdupq_n_f64(0.99973), db = vdupq_n_f64(0.000313);
	for (k = 0; k < 12; k++) r[k] = vdupq_n_f32(1.0f + 0.01f * (float)((s >> k) & 15) + k);
	for (k = 0; k < 6; k++) d[k] = vdupq_n_f64(1.0 + 0.003 * (double)((s >> (k + 8)) & 31) + k);
	for (i = 0; i < 24000; i++) {
#define F(n) r[n] = vfmaq_f32(b, r[n], a)
		F(0); F(1); F(2); F(3); F(4); F(5); F(6); F(7); F(8); F(9); F(10); F(11);
#define D(n) d[n] = vfmaq_f64(db, d[n], da)
		D(0); D(1); D(2); D(3); D(4); D(5);
	}
	for (k = 0; k < 12; k++) { uint64x2_t q = vreinterpretq_u64_f32(r[k]); h = h * 0x100000001b3ull ^ vgetq_lane_u64(q, 0) ^ (vgetq_lane_u64(q, 1) << 1); }
	for (k = 0; k < 6; k++) { uint64x2_t q = vreinterpretq_u64_f64(d[k]); h = h * 0x100000001b3ull ^ vgetq_lane_u64(q, 0) ^ (vgetq_lane_u64(q, 1) << 1); }
	return h;
}

static __attribute__((noinline)) uint64_t w_pow(const float *p, int n)
{
	float32x4_t r[16]; uint64_t h = n; int i, k;
	const float32x4_t a = vdupq_n_f32(0.4987f);
	for (k = 0; k < 16; k++) r[k] = vdupq_n_f32(1.0f + 0.1f * k);
	for (i = 0; i < n; i++) {
		const float *q = p + (i & 63) * 64;
#define P(n) r[n] = vfmaq_f32(vld1q_f32(q + 4 * n), r[n], a)
		P(0); P(1); P(2); P(3); P(4); P(5); P(6); P(7); P(8); P(9); P(10); P(11); P(12); P(13); P(14); P(15);
	}
	for (k = 0; k < 16; k++) { uint64x2_t q = vreinterpretq_u64_f32(r[k]); h = h * 0x100000001b3ull ^ vgetq_lane_u64(q, 0) ^ (vgetq_lane_u64(q, 1) << 1); }
	return h;
}

static uint64_t w_burst(const float *p)          // all cores go from waiting to full power at the same moment
{
	uint64_t h = 0; int i;
	for (i = 0; i < 40; i++) {
		uint64_t c = CTR(), next = (c / 5200 + 1) * 5200;
		while (CTR() < next) asm volatile("yield");
		h = h * 31 + w_pow(p, 12000);
	}
	return h;
}

static __attribute__((noinline, target("+crc"))) uint64_t w_int(uint64_t s)
{
	uint64_t x = s | 1, y = s ^ 0x9e3779b97f4a7c15ull, h = 0; uint32_t c = 0; int i;
	for (i = 0; i < 90000; i++) {
		x = x * 0xd1342543de82ef95ull + y;
		y = ((y << 13) | (y >> 51)) + (x ^ (x >> 29));
		c = __crc32cd(c, x);
		h += (uint64_t)(((unsigned __int128)x * y) >> 64);
		if ((i & 63) == 0) h ^= y / ((x >> 40) | 1);
	}
	return h ^ x ^ y ^ c;
}

static __attribute__((noinline, target("+crypto"))) uint64_t w_aes(uint64_t s)
{
	uint8x16_t a = vreinterpretq_u8_u64(vdupq_n_u64(s)), k = vdupq_n_u8(0x5a), b = veorq_u8(a, k); int i;
	uint32x4_t h = vreinterpretq_u32_u8(a), w = vreinterpretq_u32_u8(b); uint32_t e = (uint32_t)s; uint64x2_t q;
	for (i = 0; i < 60000; i++) {
		a = vaesmcq_u8(vaeseq_u8(a, k)); b = vaesmcq_u8(vaeseq_u8(b, a));
		h = vsha1cq_u32(h, e, w); e = vsha1h_u32(vgetq_lane_u32(h, 0));
		w = veorq_u32(vreinterpretq_u32_u8(b), h);
	}
	q = vreinterpretq_u64_u32(veorq_u32(h, vreinterpretq_u32_u8(veorq_u8(a, b))));
	return vgetq_lane_u64(q, 0) ^ vgetq_lane_u64(q, 1) ^ e;
}

static __attribute__((noinline)) uint64_t w_mem(uint64_t s, uint64_t *b, int n, int rounds)
{
	uint64_t h = 0, x; int r, i;
	for (r = 0; r < rounds; r++) {
		x = s + r;
		for (i = 0; i < n; i++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; b[i] = x; }
		for (i = 0; i < n; i++) h = (h ^ b[(i * 2654435761u) % (unsigned)n]) * 0x100000001b3ull;
	}
	return h;
}

static __attribute__((noinline)) uint64_t w_sort(uint64_t s, uint32_t *v, int n)
{
	uint64_t h = 0; uint32_t x = (uint32_t)s | 1; int i, st[64], sp = 0, l, r;
	for (i = 0; i < n; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; v[i] = x; }
	st[sp++] = 0; st[sp++] = n - 1;
	while (sp) {
		r = st[--sp]; l = st[--sp];
		while (l < r) {
			uint32_t p = v[(l + r) / 2], t; int a = l, b = r;
			while (a <= b) { while (v[a] < p) a++; while (v[b] > p) b--; if (a <= b) { t = v[a]; v[a] = v[b]; v[b] = t; a++; b--; } }
			if (b - l < r - a) { if (a < r && sp < 62) { st[sp++] = a; st[sp++] = r; } r = b; }
			else               { if (l < b && sp < 62) { st[sp++] = l; st[sp++] = b; } l = a; }
		}
	}
	for (i = 0; i < n; i++) h = (h ^ v[i]) * 0x100000001b3ull;
	return h;
}

#define KINDS 8
#define HAS_CRYPTO ((getauxval(AT_HWCAP) & 0x28) == 0x28)   // AES and SHA1
#define HAS_CRC (getauxval(AT_HWCAP) & 0x80)
static uint64_t chunk(int k, uint64_t *buf)
{
	switch (k) {
	case 0: return w_fma(0x1234567);
	case 1: return HAS_CRC ? w_int(0xfeedbeef) : w_sort(21, (uint32_t *)buf, 7000);
	case 2: return HAS_CRYPTO ? w_aes(0x42) : w_sort(31, (uint32_t *)buf, 5000);
	case 3: return w_mem(7, buf, 3000, 16);         // 24 KB, level 1 cache
	case 4: return w_mem(9, buf, 30000, 2);         // 240 KB, level 2 cache
	case 5: return w_sort(11, (uint32_t *)buf, 6000);
	default: {
		float *p = (float *)buf; int i;
		for (i = 0; i < 4096; i++) p[i] = 0.5f + 0.0001f * i;
		return k == 6 ? w_pow(p, 60000) : w_burst(p); }
	}
}

/* one add per cycle, so adds per second = real clock */
static double cycles(double secs)
{
	uint64_t t0 = CTR(), t1, best = ~0ull, n = 0; (void)n;
	double end = secs * ctrfrq;
	do {
		uint64_t a = CTR(), x = 1; long l = 2000;
		asm volatile("1:\n.rept 128\nadd %0, %0, %0\n.endr\nsubs %1, %1, #1\nb.ne 1b" : "+r"(x), "+r"(l) :: "cc");
		t1 = CTR();
		if (t1 - a < best) best = t1 - a;
	} while (t1 - t0 < end);
	return 2000.0 * 128 * ctrfrq / best / 1e6;
}

static uint64_t ref[KINDS];
struct job { int cpu, bad, badkind; double sum, lo; long n, chunks; pthread_t t; };
static atomic_int phase;                         // 0 keep the core awake, 1 mixed work, 2 everything at full power, 3 leave

static void pin(int cpu)
{
	cpu_set_t s; CPU_ZERO(&s); CPU_SET(cpu, &s);
	if (!mock) sched_setaffinity(0, sizeof s, &s);
}

static void pin_cluster(int c)
{
	cpu_set_t s; int i; CPU_ZERO(&s);
	for (i = 0; i < 4; i++) CPU_SET(c * 4 + i, &s);
	if (!mock) sched_setaffinity(0, sizeof s, &s);
}

static void *work(void *p)
{
	struct job *j = p; uint64_t *buf = NULL; int k = j->cpu, ph; double f;
	pin(j->cpu);
	if (posix_memalign((void **)&buf, 64, 256 * 1024)) return NULL;
	memset(buf, 1, 256 * 1024);
	while ((ph = atomic_load(&phase)) != 3) {
		if (ph == 0) { for (int i = 0; i < 2000; i++) asm volatile("yield"); continue; }
		k = (k + 1) % KINDS;
		if (ph == 1 && k >= 6) k = 0;                    // the two power hogs only run in phase 2
		if (ph == 2) k = 6 + (j->chunks & 1);
		if (chunk(k, buf) != ref[k]) { j->bad++; j->badkind |= 1 << k; }
		if ((j->chunks++ & 15) == 0) {
			f = cycles(0.0004);
			j->sum += f; j->n++; if (f < j->lo) j->lo = f;
			syscall(SYS_getppid);
		}
	}
	free(buf);
	return NULL;
}

/* ---------- sensors ---------- */
static char tpath[128];
static int temp(void)
{
	char b[64];
	if (mock) return 45000;
	return get(tpath, b, sizeof b) > 0 ? atoi(b) : -1;
}

static int batt(const char *n)
{
	char p[128], b[64];
	if (mock) return 80;
	snprintf(p, sizeof p, "/sys/class/power_supply/battery/%s", n);
	return get(p, b, sizeof b) > 0 ? atoi(b) : -1;
}

/* ---------- test environment ---------- */
static const char *det[3] = { "EEM_DET_2L", "EEM_DET_L", "EEM_DET_CCI" };

static void ppm(const char *f, const char *v) { char p[128]; snprintf(p, sizeof p, "/proc/ppm/%s", f); if (!mock) put(p, v); }

static void hold(int ll, int l)                    // keep both clusters on one row each
{
	char b[32]; snprintf(b, sizeof b, "%d %d", ll, l);
	ppm("policy/ut_fix_freq_idx", b); ms(60);
}

static void freeze(void)
{
	char p[96]; int c, i;
	if (sh->held) return;
	sh->held = 1;
	if (!mock) put("/sys/power/wake_lock", "insomniac_lab");
	ppm("policy_status", "3 0"); ppm("policy_status", "4 0"); ppm("policy_status", "5 0"); ppm("policy_status", "8 0");
	ppm("policy/ut_fix_core_num", "4 4"); ms(300);
	for (c = 0; c < 3; c++) for (i = 0; i < 16; i++) sh->tbl[c][i] = rd(TBL(c) + i * 4);
	for (c = 0; c < 3; c++) { snprintf(p, sizeof p, "/proc/eem/%s/eem_debug", det[c]); if (!mock) put(p, "1"); }
	ms(200);
	// calibration is paused now: keep its last voltages, plus 18.75 mV because they won't follow the temperature any more
	for (c = 0; c < 3; c++) {
		for (i = 0; i < 16; i++) {
			int v = (sh->tbl[c][i] >> 16) & 0xfff; v = v + 3 > 99 ? 99 : v + 3;
			wr(TBL(c) + i * 4, (uint32_t)v << 16 | (sh->tbl[c][i] & 0xffff));
		}
		wr(EEMFLAG(c), 1);
	}
	ms(50);
}

static void thaw(void)
{
	char p[96]; int c, i;
	if (!sh->held) return;
	sh->held = 0;
	for (c = 0; c < 3; c++) { for (i = 0; i < 16; i++) wr(TBL(c) + i * 4, sh->tbl[c][i]); wr(EEMFLAG(c), 1); }
	for (c = 0; c < 3; c++) { snprintf(p, sizeof p, "/proc/eem/%s/eem_debug", det[c]); if (!mock) put(p, "0"); }
	ms(100);
	ppm("policy/ut_fix_freq_idx", "-1 -1"); ppm("policy/ut_fix_core_num", "-1 -1");
	ppm("policy_status", "3 1"); ppm("policy_status", "4 1"); ppm("policy_status", "5 1"); ppm("policy_status", "8 1");
	if (!mock) put("/sys/power/wake_unlock", "insomniac_lab");
}

static void to_stock(void)                         // PLL first, then voltage, then hand control back to the firmware
{
	if (sh->cluster < 0) return;
	pll(sh->cluster, pllmhz(sh->pll[sh->cluster]));
	volts(sh->vp);
	sh->cluster = -1;
}

static void bye(int s) { (void)s; atomic_store(&sh->quit, 1); }

static void cool(int below)
{
	double t = now() + 40;
	while (!mock && temp() > below && now() < t && !atomic_load(&sh->quit)) { ms(500); atomic_store(&sh->beat, now()); }
}

/* ---------- one test ---------- */
static const char *kindstr(const char *w) { static char b[128]; snprintf(b, sizeof b, ",%s)", w); return b; }
enum { PASS, FAIL, HOT, QUIT, LOST };
static double m_need[2][2] = { { 1794, 940 }, { 2340, 900 } };
static struct job J[8];
static int crewn;

static void crew(int first, int n)              // threads that keep these cores awake
{
	int i;
	atomic_store(&phase, 0); crewn = n;
	for (i = 0; i < n; i++) { memset(&J[i], 0, sizeof J[i]); J[i].cpu = first + i; J[i].lo = 1e9; pthread_create(&J[i].t, NULL, work, &J[i]); }
	ms(200);
}

static void dismiss(void)
{
	struct timespec t; int i;
	atomic_store(&phase, 3);
	clock_gettime(CLOCK_REALTIME, &t); t.tv_sec += 8;
	for (i = 0; i < crewn; i++) if (pthread_timedjoin_np(J[i].t, NULL, &t)) { say("   cpu%d never came back\n", J[i].cpu); kill(getpid(), SIGKILL); }
}

static void setrow(int c, int v, int mhz) { wr(TBL(c), (uint32_t)v << 16 | mhz); wr(EEMFLAG(c), 1); ms(20); }

static void row0(int c, int v, int mhz)          // rewrite the top row and make the firmware use it
{
	setrow(c, v, mhz);
	hold(c ? 5 : 3, c ? 3 : 5); hold(c ? 5 : 0, c ? 0 : 5);
}

static void vsram_to(int s)                       // 25 mV steps
{
	int c, k;
	for (k = 0; k < 40 && (c = prd(VSRAM_RG) & 0x7f) != s; k++) { rg(VSRAM_RG, s > c ? (c + 4 > s ? s : c + 4) : (c - 4 < s ? s : c - 4)); ms(1); }
}

/* the measuring part: the cores are already at the wanted clock and kept awake */
static int measure(double secs, int kind, int c2, const double *want, double *real, int *tmax)
{
	int i, bad = 0, kinds = 0, hot = 0, vmin = 9999, smin = 9999, t, vb, minb = 99999999, maxcur = 0, lost = 0, c, g, pauses = 0; double t0, took, p; char who[96] = "";
	double sum[2] = { 0, 0 }, lo[2] = { 1e9, 1e9 }; long n[2] = { 0, 0 };
	if (mock) secs = 0.4;
	for (c = 0; c < 2; c++) if (c2 & (1 << c)) { p = pllmhz(rd(PLL(c))); if (!mock && (p < want[c] - 2 || p > want[c] + 2)) lost = 1; }
	*tmax = 0; t0 = now();
	if (!lost) atomic_store(&phase, kind);
	while (!lost && now() < t0 + secs) {
		ms(50); atomic_store(&sh->beat, now());
		t = temp(); if (t > *tmax) *tmax = t;
		if (t > 106000 || atomic_load(&sh->quit)) { hot = t > 106000 ? 1 : 2; break; }
		if (t > 96000) {
			double w = now(); atomic_store(&phase, 0);
			while (temp() > 90000 && now() < w + 12 && !atomic_load(&sh->quit)) ms(20);
			atomic_store(&phase, kind); t0 += now() - w; pauses++;
			continue;
		}
		vb = vproc(); if (vb < vmin) vmin = vb;
		vb = vsram(); if (vb < smin) smin = vb;
		vb = batt("voltage_now"); if (vb > 0 && vb < minb) minb = vb;
		vb = batt("current_now"); if (abs(vb) > maxcur) maxcur = abs(vb);
		for (i = 0, bad = 0; i < crewn; i++) bad += *(volatile int *)&J[i].bad;
		if (bad && now() > t0 + 0.5) break;              // no need to insist, it could only damage something
	}
	took = now() - t0; atomic_store(&phase, 0); ms(60);
	for (c = 0; c < 2; c++) if (!lost && (c2 & (1 << c))) { p = pllmhz(rd(PLL(c))); if (!mock && (p < want[c] - 2 || p > want[c] + 2)) lost = 1; }
	for (i = 0, bad = 0; i < crewn; i++) {
		g = J[i].cpu / 4; bad += J[i].bad; kinds |= J[i].badkind; sum[g] += J[i].sum; n[g] += J[i].n; if (J[i].lo < lo[g]) lo[g] = J[i].lo;
		if (J[i].bad) snprintf(who + strlen(who), sizeof who - strlen(who), " cpu%d:%d", J[i].cpu, J[i].bad);
	}
	for (c = 0, *real = 0; c < 2; c++) if (n[c]) { say("   %s real %.0f MHz (lowest %.0f)", c ? "fast" : "efficiency", sum[c] / n[c], lo[c]); *real = sum[c] / n[c]; }
	say("\n   %.1f s, Vproc %.2f, Vsram %.2f mV, max %d C, battery min %d mV, peak %d mA, wrong results %d", took, vmin == 9999 ? 0 : MV(vmin), smin == 9999 ? 0 : MV(smin), *tmax / 1000, minb / 1000, maxcur / 1000, bad);
	if (bad) say(" (kinds %02x%s", kinds, kindstr(who));
	if (pauses) say(", held at 90 to 96 C");
	say("\n");
	if (hot == 1) say("   106 C reached\n");
	if (hot == 2) return QUIT;
	if (lost) { say("   the firmware moved the clock\n"); return LOST; }
	return bad ? FAIL : hot && took < 1.0 ? HOT : PASS;
}

/* one cluster; vs = 0 leaves the cache voltage to the firmware */
static int run(int c, double mhz, int v, int vs, double secs, int kind, double *real, int *tmax)
{
	int r, i, fvs = 0; double want[2] = { mhz, mhz };
	pin_cluster(!c);
	crew(c * 4, 4);
	hold(c ? 5 : 0, c ? 0 : 5);
	for (i = 0; i < 20 && !mock && pllmhz(rd(PLL(c))) < (c ? 2300 : 1750); i++) ms(50);
	sh->pll[c] = rd(PLL(c)); sh->vp = prd(VPROC_RG) & 0x7f; sh->cluster = c;
	if (!vs) row0(c, v, (int)mhz);
	else {                                        // voltage first, then the cache voltage by hand, then the clock
		row0(c, v, sh->row0[c] & 0xffff);
		fvs = prd(VSRAM_RG) & 0x7f;
		vsram_to(vs); pll(c, mhz);
	}
	ms(80);
	r = measure(secs, kind, 1 << c, want, real, tmax);
	pll(c, sh->row0[c] & 0xffff);                 // clock down first, voltage after it
	if (vs) vsram_to(fvs);
	row0(c, sh->row0[c] >> 16, sh->row0[c] & 0xffff); sh->cluster = -1;
	dismiss();
	if (mock) r = MV(v) < m_need[c][1] + (mhz - m_need[c][0]) * 0.35 ? FAIL : r;
	return r;
}

static int both(double ml, int vl, double mb, int vb, double secs, int kind, double *real, int *tmax)
{
	int r; double want[2] = { ml, mb };
	pin_cluster(0);
	crew(0, 8); hold(0, 0);
	sh->pll[1] = rd(PLL(1)); sh->vp = prd(VPROC_RG) & 0x7f;
	setrow(0, vl, (int)ml); setrow(1, vb, (int)mb); hold(3, 3); hold(0, 0); ms(80);
	r = measure(secs, kind, 3, want, real, tmax);
	pll(0, sh->row0[0] & 0xffff); pll(1, sh->row0[1] & 0xffff);
	setrow(0, sh->row0[0] >> 16, sh->row0[0] & 0xffff); setrow(1, sh->row0[1] >> 16, sh->row0[1] & 0xffff); hold(3, 3); hold(5, 5);
	dismiss();
	if (mock && getenv("LAB_NEED")) { double need = atof(getenv("LAB_NEED")) + (ml > 2300 ? 30 : ml > 2200 ? 0 : -60) + (kind == 2 ? 10 : 0); if (MV(vl) < need) { if (getenv("LAB_DIE")) kill(getpid(), SIGKILL); return FAIL; } }
	return r;
}

/* ---------- resume state ---------- */
#define MAXT 200
struct res { int c; double mhz; int v; char r; } R[MAXT];   // r: ? started, P pass, F wrong results, H too hot, C crashed
static int nr, crashes, reach_done;

static void note(const char *f, ...)
{
	va_list a; int fd = open(STATE, O_WRONLY | O_CREAT | O_APPEND, 0600); char b[128]; int n;
	va_start(a, f); n = vsnprintf(b, sizeof b, f, a); va_end(a);
	if (fd >= 0) { if (write(fd, b, n) < 0) {} fsync(fd); close(fd); }
	sync();
}

static void load(void)
{
	FILE *f = fopen(STATE, "r"); char l[128]; struct res x;
	nr = crashes = reach_done = 0;
	if (!f) return;
	while (fgets(l, sizeof l, f)) {
		if (!strncmp(l, "REACH", 5)) { reach_done = l[5] != 'O' ? 1 : l[8] == '1' ? 2 : 3; continue; }
		if (sscanf(l, "T %d %lf %d %c", &x.c, &x.mhz, &x.v, &x.r) != 4) continue;
		if (x.r == '?') { if (nr < MAXT) R[nr++] = x; }
		else if (nr) R[nr - 1].r = x.r;
	}
	fclose(f);
	for (int i = 0; i < nr; i++) if (R[i].r == '?') { R[i].r = 'C'; crashes++; }
}


static int seen(int c, double mhz, int v, int *crash)     // result of an earlier try, 0 if there is none
{
	int k, r = 0;
	for (k = 0; k < nr; k++) if (R[k].c == c && R[k].mhz == mhz) { if (R[k].r == 'C') ++*crash; if (R[k].v == v) r = R[k].r; }
	return r;
}

/* ---------- last round: the top speeds on all eight cores, both clusters on one voltage, from high to low ---------- */
static char step(int ml, int mb, int v, int kind, double secs, int id)
{
	int cr = 0, r, tm, n; double real; char o = seen(id, ml * 10000.0 + mb, v, &cr);
	if (o) { say("%d + %d MHz at %.2f mV, %s: %s\n", ml, mb, MV(v), kind == 1 ? "mixed work" : "full power", o == 'P' ? "already passed" : o == 'C' ? "the phone went down" : "already failed"); return o; }
	for (n = 0; n < 4; n++) {
		cool(46000);
		if (atomic_load(&sh->quit)) return 'Q';
		say("%d + %d MHz at %.2f mV, %s\n", ml, mb, MV(v), kind == 1 ? "mixed work" : "full power");
		if (!n) note("T %d %d %d ?\n", id, ml * 10000 + mb, v);
		r = both(ml, v, mb, v, secs, kind, &real, &tm);
		if (r == QUIT) return 'Q';
		if (r != LOST) break;
	}
	o = r == PASS ? 'P' : 'F';
	note("T %d %d %d %c\n", id, ml * 10000 + mb, v, o);
	return o;
}

static int topdown(int ml, int mb, int from, int to)      // lowest voltage that passes both kinds of load, 0 = none, -1 = stopped
{
	int v, ok = 0; char o;
	say("\n## %d + %d MHz, from %.0f mV down\n", ml, mb, MV(from));
	for (v = from; v >= to; v -= 4) {
		if ((o = step(ml, mb, v, 1, 8, 50)) == 'P') o = step(ml, mb, v, 2, 4, 60);
		if (o == 'Q') return -1;
		if (o != 'P') break;
		ok = v;
	}
	if (ok) say("=> %d + %d MHz passes down to %.2f mV\n", ml, mb, MV(ok)); else say("=> %d + %d MHz doesn't pass at %.2f mV\n", ml, mb, MV(from));
	return ok;
}

static struct { int ml, mb, v; char r; } fin[8] = { { 1898, 2496, 84, 0 }, { 2002, 2600, 89, 0 }, { 2106, 2704, 95, 0 } };
static int nfin = 3;
static void add(int ml, int mb, int v) { fin[nfin].ml = ml; fin[nfin].mb = mb; fin[nfin++].v = v + 3 > 112 ? 112 : v + 3; }

static void last_round(void)
{
	int a, b, i; char o;
	if ((a = topdown(2210, 2808, 112, 104)) < 0) return;   // 1125 mV already failed in round 3
	if (a) {
		add(2210, 2808, a);
		if ((b = topdown(2314, 2808, 112, a)) < 0) return;
		if (b) add(2314, 2808, b);
		else { if ((b = topdown(2314, 2704, 112, 100)) < 0) return; if (b) add(2314, 2704, b); else { if ((b = topdown(2314, 2340, 112, 104)) < 0) return; if (b) add(2314, 2340, b); } }
	} else {
		if ((a = topdown(2106, 2808, 112, 100)) < 0) return;
		if (a) add(2106, 2808, a); else { if ((a = topdown(1794, 2808, 112, 100)) < 0) return; if (a) add(1794, 2808, a); }
		if ((b = topdown(2210, 2704, 112, 96)) < 0) return;
		if (b) add(2210, 2704, b);
	}
	say("\n## Final voltages, 20 seconds each, hot on purpose\n");
	for (i = 0; i < nfin; i++) {
		o = step(fin[i].ml, fin[i].mb, fin[i].v, 1, 20, 70);
		if (o == 'Q') return;
		fin[i].r = o;
	}
}

static void refresh(void)                          // the kernel writes its calibrated voltages into the table again
{
	char p[96]; int i;
	if (mock) return;
	for (i = 0; i < 3; i++) {
		snprintf(p, sizeof p, "/proc/eem/%s/eem_debug", det[i]); put(p, "0");
		snprintf(p, sizeof p, "/proc/eem/%s/eem_offset", det[i]); put(p, "0");
	}
	ms(100);
}

static int lab(int resumed)
{
	char b[4096]; int i, tm, r; double real; struct stat st;
	asm volatile("mrs %0, cntfrq_el0" : "=r"(ctrfrq));
	if (!mock) {
		for (i = 0; i < 40; i++) {
			snprintf(tpath, sizeof tpath, "/sys/class/thermal/thermal_zone%d/type", i);
			if (get(tpath, b, sizeof b) > 0 && !strncmp(b, "mtktscpu", 8)) { snprintf(tpath, sizeof tpath, "/sys/class/thermal/thermal_zone%d/temp", i); break; }
		}
		strcpy(pmic_path, "/sys/devices/platform/mt-pmic/pmic_access");
		if (stat(pmic_path, &st) || stat("/proc/clkdbg", &st) || stat("/proc/ppm/policy/ut_fix_freq_idx", &st) || stat("/proc/eem/EEM_DET_L/eem_debug", &st)) { say("This isn't the stock Q63i kernel, nothing was changed.\n"); return 1; }
	} else {
		m_pmic[VPROC_RG] = m_pmic[VPROC_DA] = 74; m_pmic[VSRAM_RG] = 90; m_pmic[VSRAM_DA] = 90 << 8;
		for (i = 0; i < 48; i++) m_sram[(TBL(i / 16) - SRAM) / 4 + i % 16] = 80 << 16 | (mock == 2 && i == 16 ? 2912 : 1000);
	}
	refresh();
	if (mock != 1 && ((rd(TBL(1)) & 0xffff) != 2340 || (rd(TBL(0)) & 0xffff) != 1794)) {
		say("An older run left %u and %u MHz behind (%08x %08x), cleaning up.\n", rd(TBL(0)) & 0xffff, rd(TBL(1)) & 0xffff, rd(TBL(0)), rd(TBL(1)));
		ppm("policy/ut_fix_freq_idx", "3 3"); ms(200);      // away from the changed row first
		wr(TBL(1), (rd(TBL(1)) & 0xffff0000u) | 2340); wr(TBL(0), (rd(TBL(0)) & 0xffff0000u) | 1794);
		refresh();
		ppm("policy/ut_fix_freq_idx", "-1 -1"); ppm("policy/ut_fix_core_num", "-1 -1");
		ppm("policy_status", "3 1"); ppm("policy_status", "4 1"); ppm("policy_status", "5 1"); ppm("policy_status", "8 1"); ms(500);
		if ((rd(TBL(1)) & 0xffff) != 2340 || (rd(TBL(0)) & 0xffff) != 1794) { say("It's still there (%08x %08x). Restart the phone with adb reboot, then start again: nothing was changed.\n", rd(TBL(0)), rd(TBL(1))); return 1; }
	}
	i = batt("capacity");
	if (i >= 0 && i < 30) { say("The battery is at %d%%, charge it to 30%% or more first.\n", i); return 1; }
	load();
	if (resumed) say("\n%s (%d so far), going on. Last test: %d + %d MHz at %.2f mV\n", resumed == 2 ? "Test program restarted" : "The phone restarted", crashes, nr ? (int)(R[nr - 1].mhz / 10000) : 0, nr ? (int)R[nr - 1].mhz % 10000 : 0, nr ? MV(R[nr - 1].v) : 0);
	else say("Insomniac lab 4, battery %d%%, CPU %d C\n", i, temp() / 1000);
	if (!mock) {                                    // the voltage chip's own note about the last power-off
		FILE *f = fopen(HOME "/why", "r"); char l[256];
		while (f && fgets(l, sizeof l, f)) { char *q = strstr(l, "MT6356_"); if (!q) q = strstr(l, "LAST"); if (q) say("   %s", q); }
		if (f) fclose(f);
	}
	freeze();
	if (!resumed) for (r = 0; r < 3; r++) {
		say("%s:", r == 0 ? "Calibrated steps, efficiency" : r == 1 ? "Fast" : "Cache link");
		for (i = 0; i < 16; i++) say(" %u@%.2f", sh->tbl[r][i] & 0xffff, MV(sh->tbl[r][i] >> 16 & 0xfff));
		say("\n");
	}
	{ uint64_t *buf = NULL; int k, n, bad = 0; if (posix_memalign((void **)&buf, 64, 262144)) return 1;
	  pin_cluster(0); hold(8, 8);
	  for (k = 0; k < KINDS; k++) { ref[k] = chunk(k, buf); for (n = 0; n < 3; n++) bad += chunk(k, buf) != ref[k]; }
	  free(buf); if (bad) { say("The reference run isn't stable, stopping.\n"); thaw(); return 1; } }
	if (!resumed) {
		say("\n## Stock speed\n");
		sh->row0[1] = rd(TBL(1));
		r = run(1, 2340, idx(975), 0, 3, 1, &real, &tm);
		if (r != PASS) { say("Stock speed doesn't pass, stopping.\n"); thaw(); return 1; }
	}
	sh->row0[0] = rd(TBL(0)); sh->row0[1] = rd(TBL(1));
	last_round();
	to_stock();
	thaw();
	say("\n## Result\n");
	for (i = 0; i < nfin; i++) if (fin[i].r) say("%d + %d MHz at %.2f mV: %s\n", fin[i].ml, fin[i].mb, MV(fin[i].v), fin[i].r == 'P' ? "OK" : "not stable");
	if (atomic_load(&sh->quit)) say("Stopped by hand, everything is back to stock.\n");
	else say("DONE\n");
	return 0;
}

static void cmd(const char *c)
{
	pid_t p; int st;
	if (mock) return;
	p = fork();
	if (!p) { setenv("PATH", "/sbin:/system/bin:/system/xbin:/vendor/bin", 1); execl("/system/bin/sh", "sh", "-c", c, (char *)NULL); _exit(127); }
	if (p > 0) waitpid(p, &st, 0);
}

static void supervise(int resumed)
{
	int n, st; pid_t p; char b[16];
	signal(SIGINT, bye); signal(SIGTERM, bye); signal(SIGHUP, SIG_IGN); signal(SIGPIPE, SIG_IGN);
	snprintf(b, sizeof b, "%d", getpid());
	if (!mock) { put("/dev/cpuset/tasks", b); setpriority(PRIO_PROCESS, 0, -10); }
	for (n = 0; n < 20; n++) {
		p = fork();
		if (!p) { st = lab(resumed); exit(st); }
		atomic_store(&sh->beat, now());
		for (;;) {
			pid_t q = waitpid(p, &st, WNOHANG);
			if (q == p || (q < 0 && errno != EINTR)) break;
			if (now() - atomic_load(&sh->beat) > 45) { say("A test got stuck.\n"); kill(p, SIGKILL); }
			ms(200);
		}
		if (!WIFSIGNALED(st)) return;
		say("The test program itself crashed (signal %d), back to stock speed and going on.\n", WTERMSIG(st));
		to_stock();
		if (sh->row0[1]) { setrow(1, sh->row0[1] >> 16, sh->row0[1] & 0xffff); setrow(0, sh->row0[0] >> 16, sh->row0[0] & 0xffff); }
		thaw(); ms(1000);
		if (atomic_load(&sh->quit)) { say("Stopped by hand, everything is back to stock.\n"); return; }
		resumed = 2;
	}
}

static void watch(void)
{
	char b[4096]; int fd, n, idle = 0;
	while ((fd = open(REPORT, O_RDONLY)) < 0) ms(200);
	for (;;) {
		n = read(fd, b, sizeof b - 1);
		if (n > 0) { b[n] = 0; fputs(b, stdout); fflush(stdout); idle = 0; if (strstr(b, "DONE\n") || strstr(b, "nothing was changed") || strstr(b, "back to stock.\n") || strstr(b, "or more first")) break; }
		else { ms(300); if (++idle > 1200) break; }
	}
	close(fd);
}

int main(int argc, char **argv)
{
	const char *what = argc > 1 ? argv[1] : "start"; char b[256];
	mock = getenv("LAB_MOCK") ? atoi(getenv("LAB_MOCK")) : 0;
	setvbuf(stdout, NULL, _IONBF, 0);
	sh = mmap(NULL, sizeof *sh, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (sh == MAP_FAILED) return 1;
	sh->cluster = -1;
	if (!mock && geteuid()) { puts("Run me with su."); return 1; }
	if (!strcmp(what, "watch")) { watch(); return 0; }
	if (!strcmp(what, "stop")) {
		cmd("touch " HOME "/stop; rm -f " BOOTSH "; p=$(cat " HOME "/lab.pid 2>/dev/null); [ \"$p\" ] && kill $p 2>/dev/null; i=0; while [ \"$p\" ] && [ -d /proc/$p ] && [ $i -lt 40 ]; do sleep 0.5; i=$((i+1)); done; " RESCUE);
		puts("Stopped, everything is back to stock."); return 0;
	}
	if (!strcmp(what, "resume") && !mock && !access(HOME "/stop", F_OK)) return 0;
	if (!mock) {
		FILE *f = fopen(HOME "/lab.pid", "r"); int pid = 0; char l[64] = "";
		if (f) { if (fscanf(f, "%d", &pid) != 1) pid = 0; fclose(f); }
		if (pid > 0) { snprintf(b, sizeof b, "/proc/%d/cmdline", pid); memset(l, 0, sizeof l); get(b, l, sizeof l); }
		if (strstr(l, "lab") && !strcmp(what, "resume")) return 0;
		if (strstr(l, "lab")) { kill(pid, SIGTERM); for (int i = 0; i < 40 && !kill(pid, 0); i++) ms(500); if (!kill(pid, 0)) { kill(-pid, SIGKILL); kill(pid, SIGKILL); ms(500); } puts("Stopped the older run."); }
	}
	if (!strcmp(what, "start")) {
		cmd("mkdir -p " HOME " /data/adb/service.d; rm -f " REPORT " " HOME "/stop");
		cmd("rm -f " STATE);
		if (!mock) {
			snprintf(b, sizeof b, "cp -f '%s' " SELF ".new && chmod 700 " SELF ".new && mv -f " SELF ".new " SELF, argv[0]); cmd(b);
			cmd("[ -f " HOME "/rescue.old ] || getprop persist.sys.disable_rescue > " HOME "/rescue.old; setprop persist.sys.disable_rescue true");
			cmd("printf '#!/system/bin/sh\\ndmesg | grep pmic_boot_status > " HOME "/why\\ngrep -hE \"sysrst|Internal error|Kernel panic|Unable to handle|atchdog\" /sys/fs/pstore/console-ramoops* | tail -n 4 | sed \"s/^/LAST /\" >> " HOME "/why\\nwhile [ \"$(getprop sys.boot_completed)\" != 1 ]; do sleep 3; done\\ndmesg | grep pmic_boot_status >> " HOME "/why\\nsleep 40\\n[ -x " SELF " ] && exec " SELF " resume\\n' > " BOOTSH "; chmod 700 " BOOTSH);
		} else unlink("/tmp/lab/state");
	}
	if (!strcmp(what, "start") && !mock) {
		pid_t p = fork();
		if (p) { watch(); return 0; }
		setsid();
	}
	rep = mock ? fopen("/tmp/lab/report.txt", "a") : fopen(REPORT, "a");
	if (rep && !mock) chmod(REPORT, 0644);
	if (!mock) { int fd = open("/dev/null", O_RDWR); FILE *f; dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); f = fopen(HOME "/lab.pid", "w"); if (f) { fprintf(f, "%d\n", getpid()); fclose(f); } }
	supervise(!strcmp(what, "resume"));
	cmd("rm -f " BOOTSH " " HOME "/lab.pid; " RESCUE);
	return 0;
}
