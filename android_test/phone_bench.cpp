// Freestanding ARM64 benchmark for the adaptive-demo kernels, run on a phone via adb.
// No libc, no libm: syscalls + local math approximations. Built with clang --target=aarch64-linux-gnu.
typedef __UINT64_TYPE__ uint64_t;
typedef __INT64_TYPE__ int64_t;
typedef __UINT32_TYPE__ uint32_t;
typedef __INT32_TYPE__ int32_t;
typedef __UINT16_TYPE__ uint16_t;
typedef __INT16_TYPE__ int16_t;
using size_t = unsigned long;

static inline float FloorF(float v) {
    long i = (long)v;
    if (v < 0.0f && (float)i > v) return (float)(i - 1);
    return (float)i;
}
static inline float FAbsF(float v) { return v < 0.0f ? -v : v; }
static inline float FMinF(float a, float b) { return a < b ? a : b; }
static inline float FMaxF(float a, float b) { return a > b ? a : b; }
static inline float SqrtF(float v) {
    float r;
    asm volatile("fsqrt %s0, %s1" : "=w"(r) : "w"(v));
    return r;
}
static inline float SinF(float x) {
    const float tp = 6.283185307179586f;
    x -= tp * FloorF(x / tp);
    if (x > 3.14159265358979f) x -= tp;
    if (x < -3.14159265358979f) x += tp;
    float x2 = x * x;
    return x * (1.0f - x2 * (1.0f / 6.0f)
                + x2 * x2 * (1.0f / 120.0f)
                - x2 * x2 * x2 * (1.0f / 5040.0f)
                + x2 * x2 * x2 * x2 * (1.0f / 362880.0f));
}
static inline float CosF(float x) { return SinF(x + 1.5707963267948966f); }
static inline float ExpF(float x) {
    if (x < -12.0f) return 0.0f;
    float x2 = x * x;
    return 1.0f + x + x2 * 0.5f + x2 * x * (1.0f / 6.0f)
           + x2 * x2 * (1.0f / 24.0f) + x2 * x2 * x * (1.0f / 120.0f);
}
static inline float PowF(float x, float y) {
    int n = (int)y;
    float r = 1.0f;
    for (int i = 0; i < n; i++) r *= x;
    return r;
}
static inline float fabsf(float v) { return FAbsF(v); }
static inline float fminf(float a, float b) { return FMinF(a, b); }
static inline float fmaxf(float a, float b) { return FMaxF(a, b); }
static inline float sqrtf(float v) { return SqrtF(v); }
static inline float sinf(float v) { return SinF(v); }
static inline float cosf(float v) { return CosF(v); }
static inline float expf(float v) { return ExpF(v); }
static inline float powf(float a, float b) { return PowF(a, b); }

static inline double Atan(double x) {
    bool neg = x < 0.0;
    if (neg) x = -x;
    double r;
    if (x <= 1.0) {
        double x2 = x * x;
        r = x * (1.0 - x2 / 3.0 + x2 * x2 / 5.0 - x2 * x2 * x2 / 7.0
                 + x2 * x2 * x2 * x2 / 9.0 - x2 * x2 * x2 * x2 * x2 / 11.0);
    } else {
        double v = 1.0 / x, v2 = v * v;
        r = 1.5707963267948966 - v * (1.0 - v2 / 3.0 + v2 * v2 / 5.0
            - v2 * v2 * v2 / 7.0 + v2 * v2 * v2 * v2 / 9.0);
    }
    return neg ? -r : r;
}
static inline double atan2(double y, double x) {
    if (x == 0.0) return y > 0.0 ? 1.5707963267948966 : (y < 0.0 ? -1.5707963267948966 : 0.0);
    if (x > 0.0) return Atan(y / x);
    return y >= 0.0 ? Atan(y / x) + 3.141592653589793 : Atan(y / x) - 3.141592653589793;
}

#include "kernels_phone.inc"

extern "C" int64_t Sys(int64_t n, int64_t a, int64_t b, int64_t c,
                       int64_t d, int64_t e, int64_t f) {
    register int64_t x8 asm("x8") = n;
    register int64_t x0 asm("x0") = a;
    register int64_t x1 asm("x1") = b;
    register int64_t x2 asm("x2") = c;
    register int64_t x3 asm("x3") = d;
    register int64_t x4 asm("x4") = e;
    register int64_t x5 asm("x5") = f;
    asm volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x0), "r"(x1),
                 "r"(x2), "r"(x3), "r"(x4), "r"(x5) : "memory");
    return x0;
}

struct Timespec { long tv_sec; long tv_nsec; };
static int64_t NowNs(int clockId) {
    Timespec ts;
    Sys(113, clockId, (int64_t)&ts, 0, 0, 0, 0);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void PStr(const char* s) {
    unsigned long n = 0;
    while (s[n]) n++;
    Sys(64, 1, (int64_t)s, (int64_t)n, 0, 0, 0);
}
static void PInt(int64_t v) {
    char b[32];
    int n = 0;
    bool neg = v < 0;
    if (neg) v = -v;
    do { b[n++] = char('0' + v % 10); v /= 10; } while (v);
    if (neg) b[n++] = '-';
    char out[32];
    for (int i = 0; i < n; i++) out[i] = b[n - 1 - i];
    Sys(64, 1, (int64_t)out, (int64_t)n, 0, 0, 0);
}
static void P3(int64_t v) {
    char b[4];
    b[0] = char('0' + (v / 100) % 10);
    b[1] = char('0' + (v / 10) % 10);
    b[2] = char('0' + v % 10);
    b[3] = 0;
    Sys(64, 1, (int64_t)b, 3, 0, 0, 0);
}
static void PMs(int64_t us) {
    PInt(us / 1000000);
    PStr(".");
    P3((us % 1000000) / 1000);
}

static const int W = 160, H = 90, FRAMES = 240;
static uint32_t* g_buf = nullptr;

typedef void (*RenderFn)(uint32_t*, int, int, int, int, int, const KParams*);
static RenderFn g_fn[4][4] = {
    {plasma0, plasma1, plasma2, plasma3},
    {tunnel0, tunnel1, tunnel2, tunnel3},
    {julia0, julia1, julia2, julia3},
    {raymarch0, raymarch1, raymarch2, raymarch3}
};
static const char* KN[4] = {"plasma", "tunnel", "julia", "raymarch"};

static KParams MakeParams(int e, int frame) {
    KParams p{};
    switch (e) {
    case 0: p.fx = 3; p.fy = 2; p.fd = 4; p.speed = 2; break;
    case 1: p.fx = 5; p.fy = 0; p.fd = 0; p.speed = 3; break;
    case 2: p.fx = 3072; p.fy = -1400; p.fd = -2700; p.speed = 0; break;
    default: p.fx = 72; p.fy = 16; p.fd = 0; p.speed = 1; break;
    }
    p.shift = 8; p.seed = 1; p.maxit = 24;
    (void)frame;
    return p;
}

static void Sort3(int64_t* a) {
    for (int i = 1; i < 3; i++)
        for (int j = i; j > 0 && a[j] < a[j - 1]; j--) {
            int64_t t = a[j]; a[j] = a[j - 1]; a[j - 1] = t;
        }
}

static int64_t Bench(RenderFn fn, const KParams& p, int reps) {
    for (int i = 0; i < 3; i++) fn(g_buf, W, H, 0, H, i, &p);
    int64_t rounds[3];
    for (int r = 0; r < 3; r++) {
        int64_t t0 = NowNs(1);
        for (int i = 0; i < reps; i++) fn(g_buf, W, H, 0, H, 40 + i, &p);
        rounds[r] = (NowNs(1) - t0) / reps / 1000; // microseconds per frame
    }
    Sort3(rounds);
    return rounds[1];
}

static int CountCores() {
    long mask[16] = {0};
    int64_t n = Sys(123, 0, 128, (int64_t)mask, 0, 0, 0);
    int c = 0;
    if (n > 0) for (int i = 0; i < 16; i++) {
        unsigned long v = (unsigned long)mask[i];
        while (v) { c++; v &= v - 1; }
    }
    return c ? c : 1;
}

extern "C" void _start() {
    int cores = CountCores();
    long mask[16] = {0};
    mask[0] = 1;
    bool pinned = Sys(122, 0, 128, (int64_t)mask, 0, 0, 0) == 0;
    g_buf = (uint32_t*)Sys(222, 0, (int64_t)W * H * 4, 3, 0x22, -1, 0);

    PStr("PHONE ARM64 BENCH  buffer 160x90  budget 1 core\n");
    PStr("cores="); PInt(cores); PStr("  pinned="); PStr(pinned ? "yes\n" : "no\n");

    int64_t best[4];
    int bestIdx[4];
    for (int e = 0; e < 4; e++) {
        KParams p = MakeParams(e, 0);
        int reps = (e == 3) ? 8 : 120;
        best[e] = (int64_t)1 << 60;
        bestIdx[e] = 0;
        int64_t vt[4] = {0, 0, 0, 0};
        for (int v = 0; v < 4; v++) {
            int64_t us = Bench(g_fn[e][v], p, reps);
            vt[v] = us;
            if (us < best[e]) { best[e] = us; bestIdx[e] = v; }
        }
        PStr("BENCH "); PStr(KN[e]); PStr(" best="); PStr(KN[e]); PInt(bestIdx[e]);
        PStr("  "); PMs(best[e] * 1000); PStr(" ms\n");
        if (e == 3) {
            PStr("VARIANTS raymarch:");
            for (int v = 0; v < 4; v++) {
                PStr(" v"); PInt(v); PStr("="); PMs(vt[v] * 1000);
            }
            PStr("\n");
        }
    }

    int scene = 3;
    int champ = bestIdx[scene];
    PStr("SESSION scene="); PStr(KN[scene]); PStr(" kernel="); PInt(champ); PStr("\n");
    int64_t times[FRAMES];
    int64_t w0 = NowNs(1);
    int64_t c0 = NowNs(2);
    for (int i = 0; i < FRAMES; i++) {
        int64_t f0 = NowNs(1);
        KParams p = MakeParams(scene, (int)(i * 16.0f / 60.0f));
        g_fn[scene][champ](g_buf, W, H, 0, H, i, &p);
        times[i] = NowNs(1) - f0;
    }
    int64_t wall = NowNs(1) - w0;
    int64_t cpuNs = NowNs(2) - c0;
    for (int i = 1; i < FRAMES; i++)
        for (int j = i; j > 0 && times[j] < times[j - 1]; j--) {
            int64_t t = times[j]; times[j] = times[j - 1]; times[j - 1] = t;
        }
    int64_t p95 = times[(int)(FRAMES * 0.95)];
    int64_t avgUs = wall / FRAMES / 1000;
    int64_t p95Us = p95 / 1000;
    int64_t fps100 = avgUs ? 100000000LL / avgUs : 0; // fps * 100
    int64_t cpu100 = wall ? cpuNs * 100 / wall : 0;
    PStr("RESULT fps="); PInt(fps100 / 100); PStr("."); P3(fps100 % 100);
    PStr("  avg="); PMs(avgUs * 1000); PStr(" ms  p95="); PMs(p95Us * 1000);
    PStr(" ms  cpu="); PInt(cpu100); PStr("%  frames="); PInt(FRAMES); PStr("\n");

    Sys(94, 0, 0, 0, 0, 0, 0);
}
