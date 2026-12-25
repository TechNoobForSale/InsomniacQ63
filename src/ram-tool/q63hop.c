/* InsomniacQ63: does the phone survive the RAM changing its speed?
 * q63hop test [seconds]  changes the speed as fast as the kernel can while two threads check memory
 * q63hop on | off        keeps the RAM at its top step while the phone is awake, or gives that back
 * q63hop install | remove   the same after every start
 * q63hop sleep [minutes]    fills memory, goes on in the background, checks it again whenever the phone was asleep
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SHUF  0x1022a0e4u                      /* bits 1-2: the RAM speed set in use, 0 = top */
#define PCW   0x10228d94u                      /* top byte x 26 = MT/s of the top step, */
#define MODE  0x10228c18u                      /* if bit 26 is set: the clock mode that only the overclock uses */
#ifdef MOCK
#define VCORE "vcore_debug"
#define SVC   "q63hold.sh"
#define LOGF  "q63_hop.txt"
#else
#define VCORE "/sys/power/vcorefs/vcore_debug"
#define SVC   "/data/adb/service.d/q63hold.sh"
#define LOGF  "/data/local/tmp/q63_hop.txt"
#endif
#define FAST  "KIR_SYSFS 0\n"
#define FREE  "KIR_SYSFS -1\n"

static FILE *lg;
static volatile int stop;
static long wrong;
static void say(const char *f, ...)
{
    va_list a;
    va_start(a, f); vprintf(f, a); va_end(a); fflush(stdout);
    if (lg) { va_start(a, f); vfprintf(lg, f, a); va_end(a); fflush(lg); fsync(fileno(lg)); }
}
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static int put(const char *path, const char *v)
{
    int fd = open(path, O_WRONLY), l = strlen(v), r = fd < 0 ? -1 : (int)write(fd, v, l);
    if (fd >= 0) close(fd);
    return r == l ? 0 : -1;
}
static int reg(uint32_t a, uint32_t *v)
{
#ifdef MOCK
    static int n; *v = a == PCW ? 94u << 24 : a == MODE ? 1u << 26 : (uint32_t)(n++ & 1) << 1; return 0;
#else
    char c[64], b[512], *p; int fd, r;
    snprintf(c, sizeof c, "reg_read 0x%x", a);
    if (put("/proc/clkdbg", c) || (fd = open("/proc/clkdbg", O_RDONLY)) < 0) return -1;
    r = read(fd, b, sizeof b - 1); close(fd);
    b[r > 0 ? r : 0] = 0;
    if (!(p = strstr(b, "): 0x"))) return -1;
    *v = strtoul(p + 3, NULL, 16);
    return 0;
#endif
}
static int set_now(void) { uint32_t v; return reg(SHUF, &v) ? -1 : (int)(v >> 1 & 3); }
static int top_mts(void)                       /* 0 = factory speed */
{
    uint32_t v, m;
    if (reg(PCW, &v) || reg(MODE, &m)) return -1;
    return m >> 26 & 1 ? (int)(v >> 24) * 26 : 0;
}
static double all_time(void) { struct timespec t; clock_gettime(CLOCK_BOOTTIME, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static uint64_t mix(uint64_t x) { x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ull; x ^= x >> 27; x *= 0x94d049bb133111ebull; return x ^ x >> 31; }
#define WORDS ((size_t)16 << 20)               /* 128 MB a thread */
static void *check(void *arg)
{
    uint64_t *m = arg, seed = (uintptr_t)arg, was; size_t i;
    for (i = 0; i < WORDS; i++) m[i] = mix(seed + i);
    while (!stop) {
        was = seed; seed = mix(seed);
        for (i = 0; i < WORDS && !stop; i++) {
            if (m[i] != mix(was + i)) __atomic_add_fetch(&wrong, 1, __ATOMIC_RELAXED);
            m[i] = mix(seed + i);
            if (!(i & 0xffff)) usleep(i & 0x10000 ? 200 : 2000);    /* gaps, so that it also changes speed at rest */
        }
        if (i < WORDS) break;
    }
    return NULL;
}
static void on_sig(int s) { (void)s; stop = 1; }

static int install(void)
{
    FILE *f = fopen(SVC, "w");
    if (!f) { say("can't write %s\n", SVC); return 1; }
    fputs("#!/system/bin/sh\n"
          "# InsomniacQ63: no changes of the RAM speed while the phone is awake\n"
          "until [ \"$(getprop sys.boot_completed)\" = 1 ]; do sleep 2; done\n"
          "sleep 45\n"
          "echo 'KIR_SYSFS 0' > /sys/power/vcorefs/vcore_debug\n", f);
    if (fclose(f) || chmod(SVC, 0755)) return 1;
    sync();
    return 0;
}

static int test(int secs)
{
    pthread_t t[2]; uint64_t *m; int i, s, top = 0, low = 0, bad = 0; long hops = 0; double t0, next;

    lg = fopen(LOGF, "a");
    s = top_mts();
    say("--- q63hop test, top step %d MT/s\n", s);
    if (s < 2000) { say("the RAM is at stock speed: power the phone off completely, on again, then repeat\n"); return 1; }
    m = mmap(NULL, WORDS * 16, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) { say("not enough memory\n"); return 1; }
    signal(SIGINT, on_sig); signal(SIGTERM, on_sig); signal(SIGHUP, SIG_IGN);
    put("/sys/power/wake_lock", "q63hop");
#ifndef MOCK
    if (!(s = fork())) { execl("/system/bin/sh", "sh", "-c", "input keyevent 223 >/dev/null 2>&1", (char *)NULL); _exit(1); }
    waitpid(s, NULL, 0);
#endif
    sleep(2);
    for (i = 0; i < 2; i++) if (pthread_create(&t[i], NULL, check, m + i * WORDS)) { say("no thread\n"); return 1; }
    t0 = now(); next = t0 + 5;
    say("changing the RAM speed for %d s, the screen goes dark\n", secs);
    while (!stop && now() < t0 + secs) {
        if (put(VCORE, FREE)) { say("can't write %s\n", VCORE); bad = 1; break; }
        usleep(500 + hops % 7 * 700);
        if (!(hops % 16)) { s = set_now(); if (s > 0) low++; else if (!s) top++; }
        if (put(VCORE, FAST)) { bad = 1; break; }
        usleep(500 + hops % 5 * 700);
        hops++;
        if (now() >= next) {
            say("%4.0f s: %ld round trips, went down in %d of %d looks, %ld wrong\n", now() - t0, hops, low, low + top, __atomic_load_n(&wrong, __ATOMIC_RELAXED));
            next += 5;
        }
    }
    stop = 1;
    for (i = 0; i < 2; i++) pthread_join(t[i], NULL);
    put(VCORE, FAST);
    put("/sys/power/wake_unlock", "q63hop");
    say("%s: %ld round trips, went down in %d of %d looks, %ld wrong\n", bad || wrong ? "FAILED" : low ? "SURVIVED" : "NO ANSWER, something else held the top step", hops, low, low + top, wrong);
    say("held at the top step now, set in use: %d\n", set_now());
    return bad || wrong;
}

/* runs without a cable: the phone has to be allowed to sleep */
static int nap(int minutes)
{
    size_t n = WORDS * 4, i; uint64_t *m; long bad = 0, naps = 0, looks = 0; double end, a0 = all_time() - now(), a, was = a0, said = 0; int mts = top_mts(); FILE *o;

    lg = fopen(LOGF, "a");
    say("--- q63hop sleep, top step %d MT/s (0 = factory), set in use %d\n", mts, set_now());
    m = mmap(NULL, n * 8, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) { say("not enough memory\n"); return 1; }
    for (i = 0; i < n; i++) m[i] = mix(i + 1);
    if (mlock(m, n * 8)) say("memory isn't locked\n");
    if ((o = fopen("/proc/self/oom_score_adj", "w"))) { fputs("-1000", o); fclose(o); }
    say("running for %d minutes: pull the cable now and turn the screen off\n", minutes);
#ifndef MOCK
    if (fork()) return 0;
    setsid();
    for (i = 0; i < 3; i++) close(i);
    open("/dev/null", O_RDWR); if (dup(0) < 0 || dup(0) < 0) return 1;
    for (i = 0; i < n; i++) m[i] = mix(i + 1);              /* own copy of the pages */
    mlock(m, n * 8);
#endif
    end = all_time() + minutes * 60;
    while (all_time() < end) {
        sleep(2);
        a = all_time() - now();
        if (a - was > 0.5) {                                /* it was asleep */
            naps++;
            for (i = 0; i < n; i++) if (m[i] != mix(i + 1)) { bad++; m[i] = mix(i + 1); }
            looks++; was = a;
        }
        if (all_time() - said > 30) { said = all_time(); say("naps %ld, asleep %.0f s, checks %ld, wrong %ld, set in use %d\n", naps, a - a0, looks, bad, set_now()); }
    }
    for (i = 0; i < n; i++) if (m[i] != mix(i + 1)) bad++;
    say("SLEEP %s: naps %ld, asleep %.0f s, wrong %ld\n", bad ? "FAILED" : naps ? "CLEAN" : "NO ANSWER, the phone never slept", naps, all_time() - now() - a0, bad);
    return bad != 0;
}

int main(int c, char **v)
{
    const char *a = c > 1 ? v[1] : "";
    if (!strcmp(a, "test")) return test(c > 2 ? atoi(v[2]) : 300);
    if (!strcmp(a, "sleep")) return nap(c > 2 ? atoi(v[2]) : 15);
    if (!strcmp(a, "on") || !strcmp(a, "off")) {
        if (put(VCORE, a[1] == 'n' ? FAST : FREE)) { say("can't write %s\n", VCORE); return 1; }
        usleep(100000); say("%s, set in use: %d (0 = top)\n", a[1] == 'n' ? "held at the top step" : "free", set_now());
        return 0;
    }
    if (!strcmp(a, "install")) { if (install()) return 1; say("installed for every start\n"); return 0; }
    if (!strcmp(a, "remove")) { unlink(SVC); put(VCORE, FREE); say("removed\n"); return 0; }
    say("q63hop test [s] | sleep [min] | on | off | install | remove\n");
    return 2;
}
