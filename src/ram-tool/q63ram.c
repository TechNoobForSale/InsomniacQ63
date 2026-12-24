/*
 * q63ram: InsomniacQ63 RAM, the Android side.
 *   q63ram try <MT/s> [vcore=mV] [vdram=mV] [timing=loose|looser|tight] [mode=new|old] [input=new|old]
 *                      asks the preloader for one start at this speed and reboots
 *   q63ram test [s]    what the last start did, real RAM clock, then a memory test on all cores
 *   q63ram gpu [s]     the same with GPU load, at every supply level the GPU steps use (it shares its supply with the RAM controller)
 *   q63ram keep        the speed that is running now also after the next reboot (gone after power off)
 *   q63ram off         next reboot at stock
 *   q63ram flash <f>   writes one of the known preloaders and reads it back
 *   q63ram install     start script that runs "good" a minute after a start: the built-in speed is used again after a reboot
 * A try is good for one start. If it doesn't reach Android, or after any reboot, the RAM is back at stock.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define REQ   0x10007024u
#define STEP  0x10007020u
#define SHUF  0x1022a0e4u                      /* bits 1-2: the RAM speed set in use, 0 = top */
#define PCW   0x10228d94u
#define LOGF  "/data/local/tmp/q63_ramtest.txt"
#define LAST  "/data/local/tmp/q63_ramlast"     /* what the last try came to */
#define GPU   "/sys/kernel/tegra_gpu/"

#ifdef MOCK
#define BOOT0 "boot0"
#define HOME  "home"
#define SVC   "home/q63ram.sh"
#else
#define BOOT0 "/dev/block/mmcblk0boot0"
#define HOME  "/data/adb/insomniac"
#define SVC   "/data/adb/service.d/q63ram.sh"
#endif

static FILE *lg;
static void say(const char *f, ...)
{
    va_list a;
    va_start(a, f); vprintf(f, a); va_end(a); fflush(stdout);
    if (lg) { va_start(a, f); vfprintf(lg, f, a); va_end(a); fflush(lg); fsync(fileno(lg)); }
}
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static int dbg(const char *cmd, char *out, int n)
{
    int fd = open("/proc/clkdbg", O_WRONLY), l = strlen(cmd), r = 0, k;
    if (fd < 0) return -1;
    k = write(fd, cmd, l); close(fd);
    if (k != l || (fd = open("/proc/clkdbg", O_RDONLY)) < 0) return -1;
    while (r < n - 1 && (k = read(fd, out + r, n - 1 - r)) > 0) r += k;
    close(fd); out[r] = 0;
    return r;
}
#ifdef MOCK
#undef GPU
#define GPU "gpu/"
#undef LAST
#define LAST "mocklast"
static int reg(uint32_t a, uint32_t *v) { const char *e = getenv(a == REQ ? "REQ" : a == STEP ? "STEP" : a == PCW ? "PCWV" : "ZERO"); *v = e ? strtoul(e, 0, 16) : 0; return 0; }
static int regw(uint32_t a, uint32_t v) { printf("[write %x = %08x]\n", a, v); return 0; }
#else
static int reg(uint32_t a, uint32_t *v)
{
    char c[64], b[512], *p;
    snprintf(c, sizeof c, "reg_read 0x%x", a);
    if (dbg(c, b, sizeof b) <= 0 || !(p = strstr(b, "): 0x"))) return -1;
    *v = strtoul(p + 3, NULL, 16);
    return 0;
}
static int regw(uint32_t a, uint32_t v)
{
    char c[64], b[512]; uint32_t r = 0;
    snprintf(c, sizeof c, "reg_write 0x%x 0x%x", a, v);
    if (dbg(c, b, sizeof b) <= 0) return -1;
    return reg(a, &r) || r != v ? -1 : 0;
}
#endif
static void text(const char *path, char *b, int n)
{
    int fd = open(path, O_RDONLY), r = fd < 0 ? -1 : (int)read(fd, b, n - 1);
    if (fd >= 0) close(fd);
    b[r > 0 ? r : 0] = 0; b[strcspn(b, "\n")] = 0;
}
static int put(const char *path, const char *v)
{
    int fd = open(path, O_WRONLY), l = strlen(v), r = fd < 0 ? -1 : (int)write(fd, v, l);
    if (fd >= 0) close(fd);
    return r == l ? 0 : -1;
}

static void note(const char *f, ...)
{
    va_list a; FILE *o = fopen(LAST, "w");
    if (!o) return;
    va_start(a, f); vfprintf(o, f, a); va_end(a); fflush(o); fsync(fileno(o)); fclose(o);
}

/* same layout as in the preloader */
static uint32_t sum(uint32_t v) { v &= 0x0fffffe0u & ~(3u << 22); v ^= v >> 16; v ^= v >> 8; v ^= v >> 4; return (v ^ 5) & 15; }
static int valid(uint32_t v) { return (v >> 24 & 15) == 0xa && (v >> 1 & 15) == sum(v) && (v >> 15 & 127) >= 72 && (v >> 15 & 127) <= 104; }
static int rate(uint32_t v) { return (v >> 15 & 127) * 26; }

static const char *step_name(uint32_t s)
{
    static const char *n[] = { "0", "1", "command timing", "write leveling", "gate timing", "read setup", "read lanes", "read window", "write window", "data latency" };
    static char b[64];
    uint32_t c = s >> 16 & 0xff;
    if (s >> 24 != 0x51) return "no note";
    if (c >= 0x10 && c < 0x1a) { snprintf(b, sizeof b, "after %s, chip %u", n[c - 0x10], s >> 4 & 3); return b; }
    return c == 1 ? "before the training" : c == 8 ? "chip started" : c == 0x20 ? "inside the controller's own memory test" :
           c == 0x21 ? "wrong values in the controller's own memory test" : c == 0x22 || c == 0x30 ? "training done" :
           c == 0x31 ? "wrong values in the CPU's memory test" : c == 0x3f ? "all passed in the preloader" : "?";
}

static void clocks(void)
{
    uint32_t v = 0, p = 0;
    reg(SHUF, &v); reg(PCW, &p);
    say("top step set to PLL %u x 26 = %u MHz, set in use now: %u\n", p >> 24, (p >> 24) * 26, v >> 1 & 3);
}

static int status(void)
{
    uint32_t v = 0, s = 0;
    char b[256];
    if (reg(REQ, &v) || reg(STEP, &s)) { say("registers can't be read, run it with su\n"); return -1; }
    text("/proc/version", b, sizeof b);
    say("q63ram 6, request 0x%08x, step 0x%08x\n", v, s);
    if (!valid(v)) { say("RAM: stock, nothing requested\n"); return 0; }
    switch (v >> 22 & 3) {
    case 1: {
        uint32_t p = 0;
        if (s >> 16 == 0x513f && !reg(PCW, &p) && p >> 24 == (v >> 15 & 127)) { say("RAM: RUNNING AT %d MT/s, and again at the next start\n", rate(v)); return 2; }
        say("RAM: %d MT/s asked for the next start\n", rate(v)); return 1;
    }
    case 2:
        if (s >> 16 == 0x513f) { say("RAM: RUNNING AT %d MT/s\n", rate(v)); return 2; }
        say("RAM: %d MT/s asked, but this preloader didn't do it (%s)\n", rate(v), step_name(s)); return 0;
    case 3:
        if (s >> 16 == 0x513f) {
            text(LAST, b, sizeof b);
            if (atoi(b) == rate(v) && strstr(b, "asked")) {
                say("RAM: stock. %d MT/s trained and passed in the preloader, but Android's start didn't get this far\n", rate(v));
                note("%d BAD\n", rate(v)); return 3;
            }
            say("RAM: stock. The last try (%d MT/s) ended with the reboot\n", rate(v)); return 0;
        }
        note("%d BAD\n", rate(v));
        say("RAM: stock. The try at %d MT/s FAILED: %s (0x%08x)\n", rate(v), step_name(s), s); return 3;
    }
    return 0;
}

static int try_(int c, char **a)
{
    int mt = c ? atoi(a[0]) : 0, n = (mt + 13) / 26, i, uv = 0, ud = 0, t = 0, old = 0, in = 0, force = 0;
    uint32_t v; char b[128];
    if (n < 72 || n > 104) { say("speed: 1872 to 2704 MT/s (above 2444 with preloader 2)\n"); return 1; }
    for (i = 1; i < c; i++) {
        double x = strchr(a[i], '=') ? atof(strchr(a[i], '=') + 1) : 0;
        if (!strncmp(a[i], "vcore=", 6)) uv = (int)((x - 800) / 12.5 + 0.5);
        else if (!strncmp(a[i], "vdram=", 6)) ud = (int)((x - 1220) / 10 + 0.5);
        else if (!strcmp(a[i], "force")) force = 1;
        else if (!strcmp(a[i], "timing=loose")) t = 0;
        else if (!strcmp(a[i], "timing=looser")) t = 1;
        else if (!strcmp(a[i], "timing=tight")) t = 2;
        else if (!strcmp(a[i], "mode=old")) old = 1;
        else if (!strcmp(a[i], "mode=new")) old = 0;
        else if (!strcmp(a[i], "input=old")) in = 1;
        else if (!strcmp(a[i], "input=new")) in = 0;
        else { say("unknown: %s\n", a[i]); return 1; }
    }
    if (uv < 0 || uv > 7 || ud < 0 || ud > 7) { say("vcore 800 to 887.5 mV, vdram 1220 to 1290 mV\n"); return 1; }
    if (reg(REQ, &v)) { say("registers can't be read, run it with su\n"); return 1; }
    text(LAST, b, sizeof b);
    if (strstr(b, "BAD") && !force) { say("The last try wasn't clean (%d MT/s), so nothing faster is started. Add the word force to go on anyway.\n", atoi(b)); return 1; }
    v = (v & 0xf0000001u) | 0xau << 24 | 1u << 22 | n << 15 | uv << 12 | ud << 9 | t << 7 | old << 6 | in << 5;
    v |= sum(v) << 1;
    if (regw(REQ, v)) { say("the request wasn't taken\n"); return 1; }
    say("next start: RAM at %d MT/s, logic %.1f mV, RAM %d mV, timing %s, request 0x%08x. Rebooting.\n", n * 26, 800 + uv * 12.5, 1220 + ud * 10, t == 2 ? "tight" : t ? "looser" : "loose", v);
    note("%d asked\n", n * 26);
    { FILE *o; mkdir(HOME, 0700); if ((o = fopen(HOME "/q63try", "w"))) { fprintf(o, "%08x\n", v); fclose(o); } }
    sync(); sleep(1);
#ifndef MOCK
    execl("/system/bin/reboot", "reboot", (char *)NULL);
    say("reboot by hand\n");
#endif
    return 0;
}

static int set_off(void)                                                   /* preloader 2: stock until the power goes off, also with a built-in speed */
{
    uint32_t v = 0;
    if (reg(REQ, &v)) return -1;
    v = (v & 0xf0000001u) | 0xau << 24 | 3u << 22;
    return regw(REQ, v | sum(v) << 1);
}
static void go_stock(void)                                                 /* at once, without writing back */
{
    say("Going back to stock now, so that nothing wrong gets saved.\n");
    set_off();
#ifndef MOCK
    syscall(SYS_reboot, 0xfee1dead, 672274793, 0x01234567, NULL);
#endif
}

/* memory test */
struct job { pthread_t t; int id; uint64_t *p; size_t n; double end; long bad, bytes; uint64_t bits; uint64_t addr; };
static volatile int stop_all;
static inline uint64_t mix(uint64_t x) { x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ull; x ^= x >> 27; x *= 0x94d049bb133111ebull; return x ^ x >> 31; }

static uint64_t value(int kind, uint64_t seed, size_t i)
{
    switch (kind) {
    case 0: return mix(seed + i);                                         /* random */
    case 1: return i & 1 ? 0 : ~0ull;                                      /* every line switches on every beat pair */
    case 2: return (i & 1 ? 0x5555555555555555ull : 0xaaaaaaaaaaaaaaaaull) ^ (i & 8 ? ~0ull : 0);
    case 3: { uint64_t b = 1ull << ((i + seed) & 63); return i & 4 ? ~b : b; }  /* one line against all others */
    default: return (uint64_t)i * 0x9e3779b97f4a7c15ull ^ seed;
    }
}
static void wrong(struct job *j, size_t i, uint64_t d) { if (!j->bad++) j->addr = i * 8; j->bits |= d; }

static void *worker(void *q)
{
    struct job *j = q; int k = j->id; uint64_t s = 0x1234567 + j->id * 977; size_t i, n = j->n; uint64_t v;
    cpu_set_t c; CPU_ZERO(&c); CPU_SET(j->id & 7, &c); sched_setaffinity(0, sizeof c, &c);
    while (now() < j->end && !stop_all) {
        s = mix(s + 1);
        for (i = 0; i < n; i++) j->p[i] = value(k % 5, s, i);
#ifdef INJECT
        if (k == 3) j->p[777] ^= 1 << 9;
#endif
        for (i = 0; i < n; i++) { v = value(k % 5, s, i); if (__builtin_expect(j->p[i] != v, 0)) wrong(j, i, j->p[i] ^ v); j->p[i] = ~v; }
        memmove(j->p, j->p + n / 2, n * 4);                                /* fast copy, half onto half */
        for (i = 0; i < n / 2; i++) { v = ~value(k % 5, s, i + n / 2); if (__builtin_expect(j->p[i] != v, 0)) wrong(j, i, j->p[i] ^ v); }
        j->bytes += n * 8 * 5;
        k++;
    }
    return NULL;
}
struct bw { pthread_t t; int id; uint64_t *p; size_t n; double end; double got; };
static void *reader(void *q)
{
    struct bw *b = q; double t0 = now(), t; uint64_t x = 0; double by = 0;
    cpu_set_t c; CPU_ZERO(&c); CPU_SET(b->id & 7, &c); sched_setaffinity(0, sizeof c, &c);
    while ((t = now()) < b->end) {
        for (size_t i = 0; i < b->n; i += 8) x += b->p[i];                 /* one word per cache line */
        by += b->n * 8;
    }
    b->got = by / (t - t0) / 1e9; b->p[0] += x & 1;
    return NULL;
}
static double latency(uint64_t *p, size_t n)
{
    size_t lines = n / 8, i, k = 0, m = 1000000; double t;
    for (i = 0; i < lines; i++) p[i * 8] = i;
    for (i = lines - 1; i > 0; i--) { size_t r = mix(i) % i; uint64_t x = p[i * 8]; p[i * 8] = p[r * 8]; p[r * 8] = x; }
    t = now();
    for (i = 0; i < m; i++) k = p[k * 8];
    t = now() - t; p[1] = k;
    return t / m * 1e9;
}

static char gfloor[64], gcap[64]; static int held;
static void let_go(void) { if (held) { put(GPU "gpu_floor_rate", gfloor); put(GPU "gpu_cap_rate", gcap); held = 0; } }
static void on_sig(int s) { (void)s; stop_all = 1; }

static int temp(void)
{
    int i, best = 0; char p[96], b[64];
    for (i = 0; i < 40; i++) {
        snprintf(p, sizeof p, "/sys/class/thermal/thermal_zone%d/type", i); text(p, b, sizeof b);
        if (!strcmp(b, "mtktscpu") || !strcmp(b, "cpu-big") || !strcmp(b, "cpu-little") || !strcmp(b, "gpu")) {
            snprintf(p, sizeof p, "/sys/class/thermal/thermal_zone%d/temp", i); text(p, b, sizeof b);
            int t = atoi(b) / 1000; if (t > best && t < 200) best = t;
        }
    }
    return best;
}

/* share of the CPU other programs use, waits up to 40 s for it to fall below 15 % */
static int settle(void)
{
    double end = now() + 40; int pct = 100;
    while (!stop_all) {
        unsigned long long a[8], z[8], all = 0, idle; char b[512]; int i;
        text("/proc/stat", b, sizeof b);
        if (sscanf(b, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", a, a+1, a+2, a+3, a+4, a+5, a+6, a+7) != 8) return -1;
        sleep(2);
        text("/proc/stat", b, sizeof b);
        if (sscanf(b, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", z, z+1, z+2, z+3, z+4, z+5, z+6, z+7) != 8) return -1;
        for (i = 0; i < 8; i++) all += z[i] - a[i];
        idle = z[3] - a[3] + z[4] - a[4];                                   /* idle + waiting for storage */
        pct = all ? (int)(100 - idle * 100 / all) : 0;
        if (pct < 15 || now() > end) break;
    }
    return pct;
}

static int test(int secs)
{
    enum { T = 8 };
    size_t each = (size_t)48 << 17, i;                                     /* 48 MB in 8-byte words */
    struct job j[T]; struct bw b[T]; double t0, sum1 = 0, lat, last; long bad = 0; int k, top = 0, seen = 0, max = 0, st, busy;
    uint64_t *m;

    st = status(); clocks();
#ifdef MOCK
    each = 1 << 16;
#endif
    m = mmap(NULL, each * 8 * T, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) { say("not enough memory\n"); return 1; }
    for (i = 0; i < each * T; i += 512) m[i] = i;
    signal(SIGINT, on_sig); signal(SIGTERM, on_sig); signal(SIGHUP, SIG_IGN);
    text(GPU "gpu_floor_rate", gfloor, sizeof gfloor); text(GPU "gpu_cap_rate", gcap, sizeof gcap);
    if (gfloor[0] && gcap[0]) {                                            /* a GPU step that asks for the top RAM level, at its tested voltage */
        held = 1;
        if (atol(gcap) < 850000000) put(GPU "gpu_cap_rate", "850000000");
        put(GPU "gpu_floor_rate", "850000000");
    }
    busy = settle();
    lat = 1e9;
    for (i = 0; i < 5 && !stop_all; i++) {                                 /* best of five: other programs only make it slower */
        double sum = 0, l;
        for (k = 0; k < T; k++) { b[k] = (struct bw){ .id = k, .p = m + k * each, .n = each, .end = now() + 1.2 }; pthread_create(&b[k].t, NULL, reader, &b[k]); }
        for (k = 0; k < T; k++) { pthread_join(b[k].t, NULL); sum += b[k].got; }
        if (sum > sum1) sum1 = sum;
        l = latency(m, each * T); if (l < lat) lat = l;
    }
    say("read speed %.2f GB/s, delay %.0f ns (best of 5, other programs used %d%% of the CPU)\n", sum1, lat, busy);
    say("testing %d MB on all cores for %d s\n", (int)(each * 8 * T >> 20), secs);
    t0 = last = now();
    for (k = 0; k < T; k++) { j[k] = (struct job){ .id = k, .p = m + k * each, .n = each, .end = t0 + secs }; pthread_create(&j[k].t, NULL, worker, &j[k]); }
    while (now() < t0 + secs && !stop_all) {
        uint32_t v = 0; int c;
        usleep(200000);
        if (!reg(SHUF, &v)) { seen++; top += !(v >> 1 & 3); }
        c = temp(); if (c > max) max = c;
        if (now() - last > 10) {
            for (bad = 0, k = 0; k < T; k++) bad += j[k].bad;
            say("  %3.0f s: %ld wrong, %d C\n", now() - t0, bad, c); last = now();
        }
    }
    double gb = 0; uint64_t bits = 0, first = 0; uint32_t rq = 0;
    for (bad = 0, k = 0; k < T; k++) { pthread_join(j[k].t, NULL); bad += j[k].bad; gb += j[k].bytes / 1e9; bits |= j[k].bits; if (j[k].bad && !first) first = k * each * 8 + j[k].addr; }
    let_go();
    say("%s: %ld wrong values in %.0f GB, RAM at the top step %d%% of the time, hottest %d C\n", bad ? "ERRORS" : "CLEAN", bad, gb, seen ? top * 100 / seen : -1, max);
    if (bad) say("lines with errors 0x%016llx, first at 0x%llx\n", (unsigned long long)bits, (unsigned long long)first);
    if (reg(REQ, &rq) == 0 && st == 2) note("%d %s\n", rate(rq), bad ? "BAD" : "clean");
    if (bad && st == 2) {
        go_stock();
    }
    return bad != 0;
}

#include "gpuload.h"

/* Vcore as the power chip delivers it, in mV */
static double supply(void)
{
    char b[64], *p; int fd = open("/sys/devices/platform/mt-pmic/pmic_access", O_RDWR), r;
    if (fd < 0) return 0;
    if (write(fd, "be0", 3) != 3) { close(fd); return 0; }
    close(fd);
    text("/sys/devices/platform/mt-pmic/pmic_access", b, sizeof b);
    p = strstr(b, "0x"); r = strtol(p ? p : b, NULL, p ? 0 : 16);
    return 500 + (r & 0x7f) * 6.25;
}

static int gpu_step(int mhz)                                               /* floor and cap, 0 = reached */
{
    char b[32]; int i;
    snprintf(b, sizeof b, "%d000000", mhz);
    put(GPU "gpu_floor_rate", "390000000");
    for (i = 0; i < 5; i++) {
        if (put(GPU "gpu_cap_rate", b)) { usleep(300000); continue; }
        put(GPU "gpu_floor_rate", b); usleep(200000);
        text(GPU "gpu_cap_rate", b, sizeof b);
        if (atol(b) / 1000000 == mhz) return 0;
        snprintf(b, sizeof b, "%d000000", mhz);
    }
    return -1;
}

/* RAM on all cores plus GPU, at every supply level the GPU steps need, then with constant changes */
static int gputest(int secs)
{
    enum { T = 8 };
    static const int step[] = { 850, 1150, 1250, 1350, 1450, 1500, 0 };
    size_t each = (size_t)32 << 17, i; struct job j[T]; int n, k, st, max = 0, c, load, cores; long all = 0; double gb = 0; uint64_t bits = 0; uint32_t rq = 0, v;
    uint64_t *m;

    st = status(); clocks();
    m = mmap(NULL, each * 8 * T, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) { say("not enough memory\n"); return 1; }
    for (i = 0; i < each * T; i += 512) m[i] = i;
    signal(SIGINT, on_sig); signal(SIGTERM, on_sig); signal(SIGHUP, SIG_IGN);
    text(GPU "gpu_floor_rate", gfloor, sizeof gfloor); text(GPU "gpu_cap_rate", gcap, sizeof gcap);
    if (!gfloor[0] || !gcap[0]) { say("this needs InsomniacQ63 1.1\n"); return 1; }
    held = 1;
    settle();
    load = !gpu_start();
    say("RAM %d MB on all cores%s, %d s per step\n", (int)(each * 8 * T >> 20), load ? " + GPU load" : "", secs);
    for (n = 0; n < (int)(sizeof step / sizeof *step) && !stop_all && !all; n++) {
        double t0, mv = 0, mv2, lo = 9999; long bad = 0, g0 = 0, g1 = 0; int seen = 0, set[4] = { 0 }, at = 0;
        if (step[n] && gpu_step(step[n])) { say("%4d MHz: not reached, skipped\n", step[n]); continue; }
        if (load) for (k = 0; k < KINDS; k++) { g0 += atomic_load(&sh->bad[k]); }
        t0 = now();
        cores = step[n] ? T : 2;                                           /* changes: less load, so that the RAM's speed set moves too */
        if (load) atomic_store(&sh->bursts, !step[n]);
        for (k = 0; k < cores; k++) { j[k] = (struct job){ .id = k * (T / cores), .p = m + k * each, .n = each, .end = t0 + secs }; pthread_create(&j[k].t, NULL, worker, &j[k]); }
        while (now() < t0 + secs && !stop_all) {
            usleep(step[n] ? 200000 : 30000);
            if (!step[n]) put(GPU "gpu_floor_rate", ++at % 3 == 0 ? "390000000" : at % 3 == 1 ? "1500000000" : "770000000");
            if (!reg(SHUF, &v)) { seen++; set[v >> 1 & 3]++; }
            mv2 = supply(); if (mv2 > mv) mv = mv2;
            if (mv2 < lo) lo = mv2;
            c = temp(); if (c > max) max = c;
        }
        for (k = 0; k < cores; k++) { pthread_join(j[k].t, NULL); bad += j[k].bad; gb += j[k].bytes / 1e9; bits |= j[k].bits; }
        if (load) for (k = 0; k < KINDS; k++) g1 += atomic_load(&sh->bad[k]);
        c = temp(); if (c > max) max = c;
        if (step[n]) say("%4d MHz", step[n]); else say("changing");
        say(": supply %.0f to %.0f mV, RAM %ld wrong, GPU %ld wrong, RAM sets %d/%d/%d %%, %d C\n", lo, mv, bad, g1 - g0,
            seen ? set[0] * 100 / seen : 0, seen ? set[1] * 100 / seen : 0, seen ? set[2] * 100 / seen : 0, c);
        if (load && now() - atomic_load(&sh->beat) > 4) { say("the GPU stopped answering, its load is off from here: %s\n", sh->why); kill(gpu_pid, SIGKILL); gpu_pid = 0; load = 0; }
        all += bad;
    }
    gpu_stop(); let_go();
    say("%s: %ld wrong RAM values in %.0f GB, hottest %d C\n", all ? "ERRORS" : "CLEAN", all, gb, max);
    if (all) say("lines with errors 0x%016llx\n", (unsigned long long)bits);
    if (reg(REQ, &rq) == 0 && st == 2) note("%d %s\n", rate(rq), all ? "BAD" : "clean");
    if (all && st == 2) {
        go_stock();
    }
    return all != 0;
}

/* ---- preloader ---- */
#define RO    "/sys/block/mmcblk0boot0/force_ro"
#define PLSZ  4194304
static const char *names[][2] = {                                          /* sha256 of the only images that may be written, by build */
#include "images.h"
};

static int whole(const char *p, uint8_t *b, int direct)
{
    int fd = open(p, O_RDONLY | (direct ? O_DIRECT : 0)), r = 0, k; uint8_t x;
    if (fd < 0) return -1;
    while (r < PLSZ && (k = read(fd, b + r, PLSZ - r)) > 0) r += k;
    k = r == PLSZ && !direct ? (int)read(fd, &x, 1) : 0;
    close(fd);
    return r == PLSZ && k == 0 ? 0 : -1;
}
static int sha(const char *p, char *out)                                   /* 64 hex digits */
{
    char c[256]; FILE *f; int n;
    snprintf(c, sizeof c, "sha256sum '%s'", p);
    if (!(f = popen(c, "r"))) return -1;
    n = fread(out, 1, 64, f); out[n > 0 ? n : 0] = 0;
    while (fread(c, 1, sizeof c, f) > 0) ;
    return pclose(f) || n != 64 ? -1 : 0;
}
static const char *known(const char *h)
{
    size_t i;
    for (i = 0; i < sizeof names / sizeof *names; i++) if (!strcmp(names[i][0], h)) return names[i][1];
    return NULL;
}

/* the first preloader copy, from Android; the second copy stays stock */
static int flash(const char *file)
{
    uint8_t *a, *b; char h[65], old[65]; const char *n; int fd, i, k, w = 0;
    if (posix_memalign((void **)&a, 4096, PLSZ) || posix_memalign((void **)&b, 4096, PLSZ)) return 1;
    if (strchr(file, 39) || whole(file, a, 0) || sha(file, h) || !(n = known(h))) { say("%s isn't a preloader made for this phone, or the download is damaged. Nothing written.\n", file); return 1; }
    if (whole(BOOT0, b, 1) || sha(BOOT0, old)) { say("the preloader can't be read, nothing written\n"); return 1; }
    say("preloader now: %s\n", known(old) ? known(old) : "unknown");
    if (!known(old)) { say("I don't know that one, nothing written\n"); return 1; }
    if (!memcmp(a, b, PLSZ)) { say("%s is already in place\n", n); return 0; }
#ifndef MOCK
    if (put(RO, "0")) { say("the phone doesn't unlock that area, nothing written\n"); return 1; }
#endif
    if ((fd = open(BOOT0, O_WRONLY | O_SYNC)) < 0) { say("can't be opened for writing, nothing written\n"); put(RO, "1"); return 1; }
    signal(SIGINT, SIG_IGN); signal(SIGTERM, SIG_IGN); signal(SIGHUP, SIG_IGN);
    for (k = 0; k < 2; k++) {                                              /* new image; if it can't be read back right, the old one again */
        uint8_t *src = k ? b : a;
        for (i = 0; i < PLSZ; i += 4096) {                                 /* only blocks that differ from what is there */
            if (!k && !memcmp(a + i, b + i, 4096)) continue;
            if (pwrite(fd, src + i, 4096, i) != 4096) break;
            w++;
        }
        fsync(fd);
        uint8_t *c; if (posix_memalign((void **)&c, 4096, PLSZ)) c = NULL;
        if (c && i == PLSZ && !whole(BOOT0, c, 1) && !memcmp(c, src, PLSZ)) { free(c); break; }
        free(c);
        say(k ? "THE OLD ONE COULDN'T BE PUT BACK. Don't switch the phone off, write to me first.\n" : "wrong after writing (%s), putting the old one back\n", strerror(errno));
    }
    close(fd); put(RO, "1");
    if (k) { if (k == 1) say("the old preloader is in place again\n"); return 1; }
    say("written and read back: %s (%d blocks changed)\n", n, w);
    return 0;
}

/* copy of this tool and a start script that reports a good start to the preloader */
static int install(const char *self)
{
    char c[512]; FILE *f;
    mkdir(HOME, 0700);
    if (strcmp(self, HOME "/q63ram")) {
        snprintf(c, sizeof c, "cp '%s' " HOME "/q63ram && chmod 700 " HOME "/q63ram", self);
        if (system(c)) { say("couldn't copy the tool\n"); return 1; }
    }
    if (!(f = fopen(SVC, "w"))) { say("no start script folder\n"); return 1; }
    fprintf(f, "#!/system/bin/sh\n# InsomniacQ63 RAM: a minute after a good start, tells the preloader to use the same RAM speed next time\n"
               "while [ \"$(getprop sys.boot_completed)\" != 1 ]; do sleep 3; done\nsleep 60\n" HOME "/q63ram good\n");
    if (fclose(f) || chmod(SVC, 0700)) { say("couldn't write the start script\n"); return 1; }
    unlink(HOME "/q63try");                                                /* the built-in speed may have been a try before */
    say("start script in place\n");
    return 0;
}

int main(int c, char **a)
{
    uint32_t v = 0;
    const char *w = c > 1 ? a[1] : "";
    static const char *cmds[] = { "try", "test", "gpu", "keep", "off", "good", "flash", "install" };
    size_t i;
    for (i = 0; i < sizeof cmds / sizeof *cmds && strcmp(w, cmds[i]); i++) ;
    if (i == sizeof cmds / sizeof *cmds) { printf("q63ram try <MT/s> | test [seconds] | gpu [seconds per step] | keep | off | flash <file> | install\n"); return 1; }
    lg = fopen(LOGF, "a");
    say("--- q63ram %s\n", w);
    if (!strcmp(w, "try")) return try_(c - 2, a + 2);
    if (!strcmp(w, "test")) return test(c > 2 ? atoi(a[2]) : 40);
    if (!strcmp(w, "gpu")) return gputest(c > 2 ? atoi(a[2]) : 12);
    if (!strcmp(w, "flash")) return c > 2 ? flash(a[2]) : 1;
    if (!strcmp(w, "install")) return install(a[0]);
    if (reg(REQ, &v)) { say("registers can't be read, run it with su\n"); return 1; }
    if (!strcmp(w, "off")) {                                               /* preloader 2: stock until the power goes off */
        say(set_off() ? "not taken\n" : "next reboot: stock RAM, until the power goes off\n"); return 0;
    }
    if (!strcmp(w, "good")) {                                              /* speeds asked for with "try" stay one-time */
        char t[32]; uint32_t x;
        text(HOME "/q63try", t, sizeof t); x = strtoul(t, NULL, 16);
        if (x && !((x ^ v) & 0x0f3fffe0u)) { say("a try, not repeated by itself\n"); return 0; }
    }
    if (status() != 2) { say("only a speed that is running can be kept\n"); return 1; }
    v = (v & ~(3u << 22)) | 1u << 22;
    say(regw(REQ, v) ? "not taken\n" : "the next reboot trains %d MT/s again\n", rate(v));
    return 0;
}
