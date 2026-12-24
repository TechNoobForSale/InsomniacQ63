/*
 * InsomniacQ63 RAM: faster top RAM step for the MT6763T preloader, started from Android.
 *
 * Two ways to a faster start:
 *  - the speed built in below (q63_default): used after every power on, and after deliberate reboots
 *  - a request from Android in WDT_NONRST_REG2, for trying other speeds: used for one start
 * The register says "trying" until Android reports a good start. If a start with the built-in speed didn't
 * get that far (training error, watchdog, crash), the next one runs the stock code with the stock values
 * until the power goes off. Without a built-in speed everything is stock unless Android asks.
 *
 * Runs from the preloader's LPDDR4 only code, which this LPDDR3 phone never enters.
 */
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;

#define R32(a)   (*(volatile u32 *)(a))
#define W32(a,v) (*(volatile u32 *)(a) = (v))
#define W16(a,v) (*(volatile u16 *)(a) = (v))

#define RESET_KIND   R32(0x117190)         /* g_rgu_status: 1 watchdog ran out, 2 software reset. The status register itself is cleared by now */
#define WDT_LENGTH   0x10007004
#define WDT_RESTART  0x10007008
#define REG_STEP     0x10007020   /* WDT_NONRST_REG: how far a try got */
#define REG_REQ      0x10007024   /* WDT_NONRST_REG2: bits 28-31 and 0 belong to the watchdog driver */

/* REG_REQ */
#define MAGIC        0xa
#define F_MAGIC(v)   (((v) >> 24) & 15)
#define F_STATE(v)   (((v) >> 22) & 3)
#define F_SPEED(v)   (((v) >> 15) & 0x7f)   /* data rate / 26 MT/s */
#define F_VCORE(v)   (((v) >> 12) & 7)      /* 800 mV + n * 12.5 mV */
#define F_VDRAM(v)   (((v) >> 9) & 7)       /* 1.22 V + n * 10 mV */
#define F_TIMING(v)  (((v) >> 7) & 3)       /* 0 loose, 1 looser, 2 the chip's own, scaled */
#define F_DIV4(v)    (((v) >> 6) & 1)       /* 1: clock mode of the stock speeds */
#define F_HYST(v)    (((v) >> 5) & 1)       /* 1: keep the stock input settings */
#define F_SUM(v)     (((v) >> 1) & 15)
#define ST_REQUEST 1
#define ST_TRYING  2
#define ST_FAILED  3
#define STATE_MASK (3u << 22)

/* preloader functions (Thumb) */
#define FN(a) ((a) | 1)
#define init_dram   ((int (*)(u32, u32, void *, u32))FN(0x2193c8))
#define rreg        ((u32 (*)(u32))FN(0x201b38))
#define wreg        ((void (*)(u32, u32))FN(0x201b42))
#define wfield1     ((void (*)(u32, u32, u32))FN(0x201b54))   /* addr, value, mask: one channel */
#define wfield_all  ((void (*)(u32, u32, u32))FN(0x201bac))   /* both channels */
#define lp3_tail    ((void (*)(void *))FN(0x203b94))
#define calibrate   ((void (*)(void *))FN(0x218c84))
#define set_vdram   ((void (*)(u32))FN(0x21a588))
#define set_channel ((void (*)(void *, u32))FN(0x20ce6a))
#define set_rank    ((void (*)(void *, u32))FN(0x20ce72))
#define te_init     ((void (*)(void *, u32, u32, u32, u32))FN(0x205440))
#define te_run      ((u32 (*)(void *, u32, u32))FN(0x2055d8))
#define te_end      ((void (*)(void *))FN(0x2056d4))
#define udiv        ((u32 (*)(u32, u32))FN(0x2015c6))
#define pl_print    ((void (*)(const char *, ...))FN(0x226ab0))
#define wdt_reset   ((void (*)(u32))FN(0x22af54))
#define LP3_CTX     (*(u8 **)0x23c2f8)

#define P32(p,o) (*(volatile u32 *)((u8 *)(p) + (o)))
#define P16(p,o) (*(volatile u16 *)((u8 *)(p) + (o)))

extern void stub_dq7(void);
void hk_dq7(u32 a, u32 v, u32 m, void *p);
void hk_tail(void *p);
void hk_result(void *p, u32 type, u32 result);
void hk_calibrate(void *p);

/* never in .bss: nothing clears it here */
static u32 g_req __attribute__((section(".data"))) = 0;
static u32 g_freq __attribute__((section(".data"))) = 0;
static u32 g_err __attribute__((section(".data"))) = 0;

/* set by mkpl.py: a request without the bits of the watchdog driver, 0 = stock */
extern const volatile u32 q63_default;
__asm__("   .section .q63def,\"a\"\n   .balign 4\n   .globl q63_default\nq63_default:\n   .word 0x5136d3f0\n   .text\n");

#define OURS 0x0ffffffe                     /* bits of the register that belong to us */
static u32 g_count __attribute__((section(".data"))) = 0;

static inline void step(u32 s, u32 d) { W32(REG_STEP, 0x51000000 | s << 16 | (d & 0xffff)); }

static u32 checksum(u32 v)
{
    v &= 0x0fffffe0 & ~STATE_MASK;
    v ^= v >> 16; v ^= v >> 8; v ^= v >> 4;
    return (v ^ 5) & 15;
}

static int valid(u32 v)
{
    return F_MAGIC(v) == MAGIC && F_SUM(v) == checksum(v) && F_SPEED(v) >= 72 && F_SPEED(v) <= 104;
}

static void set_state(u32 v, u32 s) { W32(REG_REQ, (v & ~STATE_MASK) | s << 22); }

/* movw rd, #imm */
static void p_movw(u32 at, u32 rd, u32 imm)
{
    W16(at, 0xf240 | ((imm >> 11) & 1) << 10 | imm >> 12);
    W16(at + 2, ((imm >> 8) & 7) << 12 | rd << 8 | (imm & 0xff));
}

/* bl (link = 1) or b.w (link = 0) */
static void p_branch(u32 at, u32 to, u32 link)
{
    u32 o = (to & ~1u) - (at + 4), s = (o >> 24) & 1;
    u32 j1 = ((o >> 23) & 1) ^ s ^ 1, j2 = ((o >> 22) & 1) ^ s ^ 1;
    W16(at, 0xf000 | s << 10 | ((o >> 12) & 0x3ff));
    W16(at + 2, 0x9000 | link << 14 | j1 << 13 | j2 << 11 | ((o >> 1) & 0x7ff));
}

static void sync_code(void)
{
    __asm__ volatile("dsb sy\n mcr p15,0,%0,c7,c5,0\n mcr p15,0,%0,c7,c5,6\n dsb sy\n isb sy\n" : : "r"(0) : "memory");
}

/* index in the row, limit, then twice the clocks at 933 MHz: generic row, the chip's own */
static const u8 ac[][4] = {
    { 4, 15,  24,  22}, /* TRAS */
    { 5, 15,  19,  12}, /* TRP */
    { 6,  7,   3,   2}, /* TRPAB */
    { 7, 31,  47,  40}, /* TRC */
    { 8, 255, 172, 172}, /* TRFC */
    { 9, 255, 60,  60}, /* TRFCPB */
    {11,  7,   5,   4}, /* TRTP */
    {12, 15,  21,  14}, /* TRCD */
    {13, 31,  24,  24}, /* TWR */
    {14, 15,  14,  14}, /* TWTR */
    {15,  7,   6,   6}, /* TRRD */
    {16, 31,  29,  28}, /* TFAW */
    {21, 255, 202, 202}, /* TXREFCNT */
    {22, 63,  82,  82}, /* TZQCS */
};
#define ROW 0x23900c

static void timings(u32 f, u32 set)
{
    u32 i, rl16 = f > 940;

    if (f <= 940 && set == 0)
        return;                         /* stock speed: the stock row */
    for (i = 0; i < sizeof(ac) / sizeof(ac[0]); i++) {
        u32 b = ac[i][set == 2 ? 3 : 2], v = udiv(b * f + 1865, 1866);
        if (set == 1) v += (v + 7) >> 3;
        if (v > ac[i][1]) v = ac[i][1];
        W16(ROW + 2 * ac[i][0], v);
    }
    for (i = 27; i <= 43; i++) W16(ROW + 2 * i, 0);     /* half clocks: rounded up above */
    W16(ROW + 2 * 19, udiv(112 * f, 933));               /* refresh interval, never longer than stock */
    W16(ROW + 2 * 17, rl16 ? 9 : 8);
    W16(ROW + 2 * 18, rl16 ? 9 : 8);
    if (!rl16) return;
    W16(ROW + 2 * 23, 12);
    W16(ROW + 2 * 24, 13);
    W16(ROW + 2 * 46, 7);
    W16(ROW + 2 * 47, 11);
    W16(ROW + 2 * 49, f >= 1100 ? 7 : 6);   /* DQSINCTL */
    W16(ROW + 2 * 50, f >= 1100 ? 20 : 19); /* DATLAT, searched anyway */
    W16(ROW + 2 * 52, 16);
}

static void apply(u32 v)
{
    u32 n = F_SPEED(v), f = n * 13, div4 = F_DIV4(v), uv;

    g_freq = f;
    p_movw(0x2042b2, 3, f);                 /* speed of the top step */
    p_movw(0x20869e, 0, f);                 /* highest speed */
    p_movw(0x203be8, 2, f);                 /* DLL idle count */
    p_movw(0x207d16, 2, f);                 /* DMSTBLAT */
    p_movw(0x203e16, 2, f);                 /* PLL */
    p_movw(0x203e4c, 3, (div4 ? 2 * n : n) << 8);
    if (div4) p_movw(0x203f36, 3, 0xffff);  /* stay in the stock clock mode */
    else      W16(0x203c40, 0x2703);        /* CAP_SEL and MIDPI_CAP_SEL = 3, as LPDDR4 up to 1333 MHz */
    if (f > 940) {
        W16(0x205d34, 0x221e);              /* MR2: RL16 WL8 */
        W16(0x205d10, 0x22c3);              /* MR1: nWR 16 */
    }
    timings(f, F_TIMING(v));

    uv = 800000 + F_VCORE(v) * 12500;
    W32(0x218b0c, uv);
    W32(0x21af68, uv);                      /* set once more after the training */

    p_branch(0x205e60, (u32)stub_dq7, 1);
    p_branch(0x205e7c, (u32)stub_dq7, 1);
    p_branch(0x2082e8, (u32)hk_tail, 0);
    p_branch(0x20ce8c, (u32)hk_result, 0);
    p_branch(0x219574, (u32)hk_calibrate, 1);
    sync_code();

    if (F_VDRAM(v)) set_vdram(1220000 + F_VDRAM(v) * 10000);
}

/* what this start should run: a request, or 0 for stock */
static u32 choose(void)
{
    u32 v = R32(REG_REQ), s = R32(REG_STEP), d = q63_default, own;

    g_count = 0;
    if ((v & OURS & ~(15u << 1)) == (MAGIC << 24 | ST_FAILED << 22) && F_SUM(v) == checksum(v))
        return 0;                           /* "stock until the power goes off" */
    if (valid(v) && F_STATE(v) == ST_REQUEST)
        return v;
    own = valid(d) && valid(v) && !((v ^ d) & OURS & ~STATE_MASK);
    if (own) {
        /* a start that went well up to Android and ended with a deliberate reset gets two more chances */
        if (F_STATE(v) == ST_TRYING && s >> 16 == 0x513f && RESET_KIND == 2 && (s >> 12 & 15) < 2) {
            g_count = (s >> 12 & 15) + 1;
            return v;
        }
    } else if (valid(d)) {
        pl_print("[Q63] RAM last 0x%x step 0x%x, built-in speed\n", v, s);
        return (v & ~OURS) | (d & OURS);
    }
    if (valid(v) && F_STATE(v) == ST_TRYING) set_state(v, ST_FAILED);
    return 0;
}

/* instead of the first Init_DRAM call */
int q63_first(u32 type, u32 cbt, void *info, u32 used)
{
    u32 v;

    g_req = 0;
    if (type == 3) {
        v = choose();
        if (v) {
            set_state(v, ST_TRYING);
            step(1, 0);
            g_req = v;
            pl_print("[Q63] RAM %d MT/s, request 0x%x, repeat %d\n", F_SPEED(v) * 26, v, g_count);
            W32(WDT_LENGTH, 512 << 5 | 8);  /* 8 s */
            W32(WDT_RESTART, 0x1971);
            apply(v);
        } else
            pl_print("[Q63] RAM stock, last 0x%x step 0x%x\n", R32(REG_REQ), R32(REG_STEP));
    }
    return init_dram(type, cbt, info, used);
}

/* early in the LPDDR3 init: the digital side has to know the clock mode */
void hk_dq7(u32 a, u32 v, u32 m, void *p)
{
    if (P16(p, 0x50) == g_freq && !F_DIV4(g_req)) v = (v & ~0x20u) | 0x10;
    wfield1(a, v, m);
}

/* end of the LPDDR3 init, before the training */
void hk_tail(void *p)
{
    if (P16(p, 0x50) == g_freq && g_freq > 940 && !F_HYST(g_req)) {
        wfield_all(0xa0c0c, 0, 0xc00);
        wfield_all(0xa0c8c, 0, 0xc00);
        wfield_all(0xa0c18, 0xc0000, 0xc0000);
        wfield_all(0xa0c98, 0xc0000, 0xc0000);
        wfield_all(0xa0d18, 0xc0000, 0xc0000);
    }
    step(8, P16(p, 0x50));
    lp3_tail(p);
}

/* same as the stock function, plus a note of how far the training got */
void hk_result(void *p, u32 type, u32 result)
{
    u32 i = ((P32(p, 4) * 2 + P32(p, 0xc)) * 4 + P32(p, 0x14)) * 4, b = 1u << type;

    P32(p, 0xbc + i) |= b;
    if (result) P32(p, 0x7c + i) |= b;
    else        P32(p, 0x7c + i) &= ~b;
    step(0x10 + type, (P32(p, 0x10) << 8) | P32(p, 4) << 6 | P32(p, 0xc) << 4 | (result != 0));
}

static void fail(u32 s, u32 d)
{
    step(s, d);
    pl_print("[Q63] RAM try failed, step 0x%x 0x%x\n", s, d);
    wdt_reset(1);
    for (;;) ;
}

/* training of the top step, then the controller's own test on every channel and rank */
void hk_calibrate(void *p)
{
    u32 ch, rk, pat, i, e;

    static const u8 keep[] = {0x0c, 0x1c, 0x90, 0x94, 0x98, 0x9c, 0xa0, 0xc8, 0xd0};
    u32 old[sizeof(keep)];

    calibrate(p);
    step(0x20, 0);
    g_err = 0;
    for (ch = 0; ch < P32(p, 0); ch++) {
        set_channel(p, ch);
        for (i = 0; i < sizeof(keep); i++) old[i] = rreg(0x60000 + (ch << 16) + keep[i]);
        for (rk = 0; rk < P32(p, 8); rk++) {
            set_rank(p, rk);
            for (pat = 0; pat <= 2; pat += 2)
                for (i = 0; i < 64; i++) {
                    te_init(p, P32(p, 0x44), P32(p, 0x48), pat, 0);
                    e = te_run(p, 0, pat);
                    te_end(p);
                    if (e) g_err |= 1u << (ch * 4 + rk * 2 + pat / 2);
                }
        }
        for (i = 0; i < sizeof(keep); i++) wreg(0x60000 + (ch << 16) + keep[i], old[i]);
    }
    set_rank(p, 0);
    set_channel(p, 0);
    if (g_err) fail(0x21, g_err);
    step(0x22, 0);
}

/* written and read back by the CPU, 1 MB at the given place */
static u32 cpu_test(u32 base)
{
    u32 pass, i, x, bad = 0;

    for (pass = 0; pass < 4; pass++) {
        x = 0x9e3779b9 * (pass + 1) ^ base;
        for (i = 0; i < 0x100000; i += 4) {
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            W32(base + i, pass & 1 ? ((i & 4) ? ~x : x) : x);
        }
        x = 0x9e3779b9 * (pass + 1) ^ base;
        for (i = 0; i < 0x100000; i += 4) {
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            if (R32(base + i) != (pass & 1 ? ((i & 4) ? ~x : x) : x)) bad++;
        }
    }
    return bad;
}

/* instead of the second Init_DRAM call */
int q63_second(u32 type, u32 cbt, void *info, u32 used)
{
    int r = init_dram(type, cbt, info, used);
    u8 *p = LP3_CTX;
    u32 a, b, i;

    if (type != 3) return r;
    for (i = 0; i < 3; i++)
        pl_print("[Q63] RAM set %d: %d MHz, failed 0x%x 0x%x 0x%x 0x%x\n", i, P16(p, 0x54 + 2 * i),
                 P32(p, 0x7c + i * 4), P32(p, 0x8c + i * 4), P32(p, 0x9c + i * 4), P32(p, 0xac + i * 4));
    if (!g_req) return r;

    step(0x30, 0);
    a = cpu_test(0x50000000);
    b = cpu_test(0xd0000000);
    if (a | b) fail(0x31, a > 0xffff ? 0xffff : a ? a : b);
    step(0x3f, g_count << 12 | F_SPEED(g_req) * 26);
    pl_print("[Q63] RAM try passed at %d MT/s\n", F_SPEED(g_req) * 26);
    W32(WDT_LENGTH, 2047 << 5 | 8);
    W32(WDT_RESTART, 0x1971);
    return r;
}

__asm__(
"   .syntax unified\n   .thumb\n   .globl stub_dq7\n   .thumb_func\n"
"stub_dq7:\n"
"   mov r3, r4\n"                 /* the LPDDR3 init keeps its context in r4 */
"   b.w hk_dq7\n");
