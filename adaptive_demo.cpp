// language: C++, file: adaptive_demo.cpp, target: Windows 11 (MSYS2 UCRT64 g++)
// Adaptive Compilation System: self-compiling demoscene demo with runtime C++ codegen.
// Build: g++ -mwindows -O2 -std=c++17 -static -o adaptive_demo.exe adaptive_demo.cpp -lpsapi

#include <windows.h>
#include <psapi.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>
#include <array>
#include <algorithm>
#include <fstream>
#include <sstream>
#include <thread>
#include <chrono>

// ----------------------------------------------------------------------------
// constants
// ----------------------------------------------------------------------------

static const int EFFECT_COUNT = 4;
static const int VARIANT_COUNT = 4;
static const int TOOL_COUNT = 12;
static const int LUT_SIZE = 1024;

// Twelve compilation tiers are benchmarked as well as the code variants.
// 0-2: g++ tiers, 3: clang++, 4: Rust cdylib (raymarch kernels),
// 5: g++ with link-time optimization, 6: g++ with profile-guided optimization,
// 7: clang++ with link-time optimization, 8: g++ without exceptions/RTTI,
// 9: g++ with loop unrolling, 10: g++ preferring 256-bit vectors,
// 11: g++ with the auto-vectorizer disabled.
static const char* TOOL_NAMES[TOOL_COUNT] = {
    "O3", "native", "fast", "clang", "rust", "lto", "pgo", "clang_lto", "noeh",
    "unroll", "vwidth", "novec"
};
static const char* TOOL_FLAGS[TOOL_COUNT] = {
    "-O3", "-O3 -march=native", "-O3 -march=native -ffast-math",
    "-O3 -march=native -ffast-math", "rustc -O -C target-cpu=native",
    "-O3 -march=native -ffast-math -flto",
    "pgo: -fprofile-generate -> train -> -fprofile-use",
    "-O3 -march=native -ffast-math -flto -fuse-ld=lld",
    "-O3 -march=native -ffast-math -fno-exceptions -fno-rtti",
    "-O3 -march=native -ffast-math -funroll-loops",
    "-O3 -march=native -ffast-math -mprefer-vector-width=256",
    "-O3 -march=native -ffast-math -fno-tree-vectorize"
};
static const double ACCEPT_RATIO = 0.985; // accept only >=1.5% faster than control

static const char* EFFECT_NAMES[EFFECT_COUNT] = {
    "PLASMA / SIN-FIELD", "TUNNEL / POLAR", "JULIA / FIXED-POINT", "RAYMARCH / SDF WORLD"
};

static const char* KERNEL_NAMES[EFFECT_COUNT] = {
    "plasma", "tunnel", "julia", "raymarch"
};

// ----------------------------------------------------------------------------
// small utilities
// ----------------------------------------------------------------------------

static LARGE_INTEGER g_qpcFreq;

static int64_t NowTicks() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

static double TicksToMs(int64_t d) {
    return (double)d * 1000.0 / (double)g_qpcFreq.QuadPart;
}

static uint64_t HashBuffer(const uint32_t* p, size_t count) {
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < count; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

static std::vector<std::string> ReadLines(const std::string& path) {
    std::vector<std::string> out;
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) out.push_back(line);
    return out;
}

static std::string GetKey(const std::vector<std::string>& lines, const char* key, const char* def) {
    std::string k(key);
    for (const auto& line : lines) {
        std::string l = Trim(line);
        if (l.empty() || l[0] == ';' || l[0] == '#' || l[0] == '[') continue;
        size_t p = l.find('=');
        if (p == std::string::npos) continue;
        if (Trim(l.substr(0, p)) == k) return Trim(l.substr(p + 1));
    }
    return def;
}

static std::vector<std::string> GetAllKey(const std::vector<std::string>& lines, const char* key) {
    std::vector<std::string> out;
    std::string k(key);
    for (const auto& line : lines) {
        std::string l = Trim(line);
        if (l.empty() || l[0] == ';' || l[0] == '#' || l[0] == '[') continue;
        size_t p = l.find('=');
        if (p != std::string::npos && Trim(l.substr(0, p)) == k) out.push_back(Trim(l.substr(p + 1)));
    }
    return out;
}

static int GetInt(const std::vector<std::string>& lines, const char* key, int def) {
    return std::atoi(GetKey(lines, key, std::to_string(def).c_str()).c_str());
}

static double GetDouble(const std::vector<std::string>& lines, const char* key, double def) {
    return std::atof(GetKey(lines, key, std::to_string(def).c_str()).c_str());
}

static std::string ExeDir() {
    char buf[MAX_PATH] = {0};
    GetModuleFileNameA(nullptr, buf, MAX_PATH);
    std::string p(buf);
    size_t slash = p.find_last_of("\\/");
    return slash == std::string::npos ? std::string(".\\") : p.substr(0, slash + 1);
}

static void EnsureDir(const std::string& path) {
    CreateDirectoryA(path.c_str(), nullptr);
}

static std::string Timestamp() {
    time_t t = time(nullptr);
    char b[32];
    struct tm lt;
    localtime_s(&lt, &t);
    strftime(b, sizeof(b), "%Y-%m-%d %H:%M:%S", &lt);
    return b;
}

// ----------------------------------------------------------------------------
// hardware discovery
// ----------------------------------------------------------------------------

struct Hardware {
    int cores = 1;
    int logical = 1;
    uint64_t ram_mb = 0;
    std::string cpu;
    bool sse2 = false;
    bool avx2 = false;
    std::string fingerprint;
};

static void Cpuid(int out[4], int leaf, int sub) {
#ifdef _MSC_VER
    __cpuidex(out, leaf, sub);
#else
    __asm__ __volatile__("cpuid"
        : "=a"(out[0]), "=b"(out[1]), "=c"(out[2]), "=d"(out[3])
        : "a"(leaf), "c"(sub));
#endif
}

static Hardware DetectHardware() {
    Hardware h;
    int regs[4] = {0, 0, 0, 0};
    Cpuid(regs, 1, 0);
    h.logical = (regs[1] >> 16) & 0xFF;
    if (h.logical < 1) h.logical = 1;
    h.sse2 = (regs[3] & (1u << 26)) != 0;
    Cpuid(regs, 7, 0);
    h.avx2 = (regs[1] & (1u << 5)) != 0;

    char brand[65] = {0};
    if ((regs[0] & 0x80000000u) != 0) {
        Cpuid(regs, 0x80000000, 0);
        if ((unsigned)regs[0] >= 0x80000004u) {
            for (int leaf = 0x80000002; leaf <= 0x80000004; leaf++) {
                Cpuid(regs, leaf, 0);
                memcpy(brand + (leaf - 0x80000002) * 16, regs, 16);
            }
        }
    }
    h.cpu = Trim(std::string(brand));
    if (h.cpu.empty()) h.cpu = "unknown CPU";

    SYSTEM_INFO si;
    GetSystemInfo(&si);
    h.cores = (int)si.dwNumberOfProcessors;
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    GlobalMemoryStatusEx(&ms);
    h.ram_mb = ms.ullTotalPhys >> 20;

    char fp[128];
    snprintf(fp, sizeof(fp), "%x-%d-%llu-%d", HashBuffer((const uint32_t*)h.cpu.c_str(),
        (h.cpu.size() + 3) / 4) >> 32, h.cores,
        (unsigned long long)h.ram_mb, h.avx2 ? 1 : 0);
    h.fingerprint = fp;
    return h;
}

// ----------------------------------------------------------------------------
// configuration: deliberately starved resource budget
// ----------------------------------------------------------------------------

struct Config {
    int threads = 1;
    int cpu_percent = 6;
    int mem_mb = 48;
    int frame_ms = 8;
    int base_w = 160;
    int base_h = 90;
    int frames_for_recompile = 12000;
    int min_sessions = 2;
    bool enforce_affinity = true;
    int zero_start = 0; // start with only the baseline tier, unlock one tier per pass
};

static Config LoadConfig(const std::string& path) {
    Config c;
    std::ifstream f(path);
    if (!f.good()) {
        std::ofstream o(path);
        o << "; Resource budget handed to the demo at launch.\n"
          << "; The machine usually has far more - this is intentional.\n"
          << "[budget]\n"
          << "threads=1\n"
          << "cpu_percent=6\n"
          << "mem_mb=48\n"
          << "frame_ms=8\n"
          << "base_w=160\n"
          << "base_h=90\n"
          << "enforce_affinity=1\n"
          << "[optimizer]\n"
          << "frames_for_recompile=12000\n"
          << "min_sessions=2\n";
        o.close();
        return c;
    }
    auto lines = ReadLines(path);
    c.threads = std::clamp(GetInt(lines, "threads", c.threads), 1, 64);
    c.cpu_percent = std::clamp(GetInt(lines, "cpu_percent", c.cpu_percent), 1, 100);
    c.mem_mb = std::clamp(GetInt(lines, "mem_mb", c.mem_mb), 16, 4096);
    c.frame_ms = std::clamp(GetInt(lines, "frame_ms", c.frame_ms), 1, 1000);
    c.base_w = std::clamp(GetInt(lines, "base_w", c.base_w), 64, 1280);
    c.base_h = std::clamp(GetInt(lines, "base_h", c.base_h), 36, 720);
    c.frames_for_recompile = std::clamp(GetInt(lines, "frames_for_recompile", c.frames_for_recompile), 200, 10000000);
    c.min_sessions = std::clamp(GetInt(lines, "min_sessions", c.min_sessions), 1, 100);
    c.enforce_affinity = GetInt(lines, "enforce_affinity", 1) != 0;
    c.zero_start = GetInt(lines, "zero_start", 0) != 0;
    return c;
}

static void ApplyBudget(const Config& c, const Hardware& h) {
    HANDLE proc = GetCurrentProcess();
    if (c.enforce_affinity) {
        DWORD_PTR sysMask = 0, procMask = 0;
        if (GetProcessAffinityMask(proc, &procMask, &sysMask) && procMask) {
            DWORD_PTR target = 0;
            int picked = 0;
            for (int i = 0; i < 64 && picked < c.threads; i++) {
                DWORD_PTR bit = (DWORD_PTR)1 << i;
                if (procMask & bit) { target |= bit; picked++; }
            }
            if (target) SetProcessAffinityMask(proc, target);
        }
    }
    SIZE_T minWs = (SIZE_T)c.mem_mb * 1024 * 1024 / 2;
    SIZE_T maxWs = (SIZE_T)c.mem_mb * 1024 * 1024;
    SetProcessWorkingSetSize(proc, minWs, maxWs);
    (void)h;
}

// ----------------------------------------------------------------------------
// persisted optimizer state
// ----------------------------------------------------------------------------

struct VariantDesc { int mode = 0; int unroll = 1; };

struct State {
    int version = 1;
    std::string fingerprint;
    int level = 0;
    int pending = 0;
    int sessions = 0;
    uint64_t total_frames = 0;
    // counters since the last actual compilation pass: they drive the prompt
    uint64_t frames_since_pass = 0;
    int sessions_since_pass = 0;
    int scale_pct = 100;
    int last_hot_effect = -1;
    double last_hot_ms = 0.0;
    double last_p95_ms = 0.0;
    double last_drop_pct = 0.0;
    VariantDesc champ[EFFECT_COUNT];
    int champTool[EFFECT_COUNT] = {0, 0, 0, 0};
    int threads = 1;
    double best_ms[EFFECT_COUNT] = {0, 0, 0};
    std::vector<std::string> history;
};

static VariantDesc DefaultVariant(int effect) {
    (void)effect;
    return VariantDesc{0, 1};
}

static State LoadState(const std::string& path, const Hardware& hw, bool& fresh) {
    State s;
    fresh = false;
    std::ifstream f(path);
    if (!f.good()) { fresh = true; return s; }
    auto lines = ReadLines(path);
    s.version = GetInt(lines, "version", 1);
    s.fingerprint = GetKey(lines, "fingerprint", "");
    s.level = GetInt(lines, "level", 0);
    s.pending = GetInt(lines, "pending", 0);
    s.sessions = GetInt(lines, "sessions", 0);
    s.total_frames = (uint64_t)strtoull(GetKey(lines, "total_frames", "0").c_str(), nullptr, 10);
    s.frames_since_pass = (uint64_t)strtoull(GetKey(lines, "frames_since_pass", "0").c_str(), nullptr, 10);
    s.sessions_since_pass = GetInt(lines, "sessions_since_pass", 0);
    s.scale_pct = std::clamp(GetInt(lines, "scale_pct", 100), 60, 150);
    s.last_hot_effect = GetInt(lines, "last_hot_effect", -1);
    s.last_hot_ms = GetDouble(lines, "last_hot_ms", 0.0);
    s.last_p95_ms = GetDouble(lines, "last_p95_ms", 0.0);
    s.last_drop_pct = GetDouble(lines, "last_drop_pct", 0.0);
    s.threads = GetInt(lines, "threads", 1);
    for (int e = 0; e < EFFECT_COUNT; e++) {
        char k1[32], k2[32], k3[32];
        snprintf(k1, sizeof(k1), "champ%d_mode", e);
        snprintf(k2, sizeof(k2), "champ%d_unroll", e);
        snprintf(k3, sizeof(k3), "best%d_ms", e);
        s.champ[e].mode = GetInt(lines, k1, 0);
        s.champ[e].unroll = GetInt(lines, k2, 1);
        s.best_ms[e] = GetDouble(lines, k3, 0.0);
        char k4[32];
        snprintf(k4, sizeof(k4), "champTool%d", e);
        s.champTool[e] = std::clamp(GetInt(lines, k4, 0), 0, TOOL_COUNT - 1);
    }
    s.history = GetAllKey(lines, "history");
    if (s.version != 1 || s.fingerprint != hw.fingerprint) {
        // hardware changed: accumulated measurements no longer describe this machine
        State reset;
        reset.fingerprint = hw.fingerprint;
        reset.threads = s.threads;
        fresh = true;
        return reset;
    }
    return s;
}

static void SaveState(const std::string& path, const State& s) {
    std::ofstream o(path, std::ios::trunc);
    o << "[state]\n";
    o << "version=1\n";
    o << "fingerprint=" << s.fingerprint << "\n";
    o << "level=" << s.level << "\n";
    o << "pending=" << s.pending << "\n";
    o << "sessions=" << s.sessions << "\n";
    o << "total_frames=" << s.total_frames << "\n";
    o << "frames_since_pass=" << s.frames_since_pass << "\n";
    o << "sessions_since_pass=" << s.sessions_since_pass << "\n";
    o << "scale_pct=" << s.scale_pct << "\n";
    o << "last_hot_effect=" << s.last_hot_effect << "\n";
    o << "last_hot_ms=" << s.last_hot_ms << "\n";
    o << "last_p95_ms=" << s.last_p95_ms << "\n";
    o << "last_drop_pct=" << s.last_drop_pct << "\n";
    o << "threads=" << s.threads << "\n";
    for (int e = 0; e < EFFECT_COUNT; e++) {
        o << "champ" << e << "_mode=" << s.champ[e].mode << "\n";
        o << "champ" << e << "_unroll=" << s.champ[e].unroll << "\n";
        o << "champTool" << e << "=" << s.champTool[e] << "\n";
        o << "best" << e << "_ms=" << s.best_ms[e] << "\n";
    }
    for (const auto& h : s.history) o << "history=" << h << "\n";
}

// ----------------------------------------------------------------------------
// shared kernel ABI. Every generated and built-in kernel renders a row band.
// ----------------------------------------------------------------------------

struct KParams {
    int32_t fx, fy, fd, speed, shift, seed, maxit;
};

typedef void(__cdecl* RenderFn)(uint32_t* dst, int w, int h, int y0, int y1,
                                int frame, const KParams* p);

static std::vector<int16_t> g_sin(LUT_SIZE);
static std::vector<uint32_t> g_palette(256);

static void InitTables() {
    const double twoPi = 6.28318530717958647692;
    for (int i = 0; i < LUT_SIZE; i++)
        g_sin[i] = (int16_t)lround(sin(i * twoPi / LUT_SIZE) * 32767.0);
    for (int i = 0; i < 256; i++) {
        int r = (int)lround(128.0 + 127.0 * sin(twoPi * i * 4 / 256.0));
        int g = (int)lround(128.0 + 127.0 * sin(twoPi * (i * 4 / 256.0 + 0.33)));
        int b = (int)lround(128.0 + 127.0 * sin(twoPi * (i * 4 / 256.0 + 0.66)));
        g_palette[i] = (uint32_t)(0xFF000000u | (b << 16) | (g << 8) | r);
    }
}

static inline int IsqrtFixed(int v) {
    if (v <= 0) return 0;
    int r = 0, bit = 1 << 30;
    while (bit > v) bit >>= 1;
    while (bit) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 1;
    }
    return r;
}

// Built-in fallback kernels (used only when no C++ compiler is available).
static void __cdecl BuiltinPlasma(uint32_t* dst, int w, int h, int y0, int y1, int frame, const KParams* p) {
    for (int y = y0; y < y1; y++) {
        uint32_t* row = dst + (size_t)y * w;
        int ay = y * p->fy;
        for (int x = 0; x < w; x++) {
            int v = g_sin[(x * p->fx + frame * p->speed) & 1023]
                  + g_sin[(ay + frame * p->speed / 2) & 1023]
                  + g_sin[((x + y) * p->fd / 2 + frame * p->speed * 3 / 4) & 1023]
                  + g_sin[((x * x + y * y) / 16 - frame * p->speed) & 1023];
            row[x] = g_palette[((((v >> 2) + 32768) >> p->shift) & 255)];
        }
    }
}

static void __cdecl BuiltinTunnel(uint32_t* dst, int w, int h, int y0, int y1, int frame, const KParams* p) {
    int cx = w / 2, cy = h / 2;
    for (int y = y0; y < y1; y++) {
        uint32_t* row = dst + (size_t)y * w;
        int dy = y - cy;
        for (int x = 0; x < w; x++) {
            int dx = x - cx;
            int dist = IsqrtFixed(dx * dx + dy * dy);
            int ang = (int)(atan2((double)dy, (double)dx) * 162.9746617261);
            int tx = ((ang + 1024) & 1023) >> 4;
            int ty = (dist * p->fx + frame * p->speed) & 63;
            row[x] = g_palette[(tx * 7 + ty * 11 + frame * 2) & 255]
                   ^ (g_palette[(ty * 4 + tx * 3) & 255] >> 1);
        }
    }
}

static void __cdecl BuiltinJulia(uint32_t* dst, int w, int h, int y0, int y1, int frame, const KParams* p) {
    for (int y = y0; y < y1; y++) {
        uint32_t* row = dst + (size_t)y * w;
        int64_t zi0 = (int64_t)(y - h / 2) * p->fx;
        for (int x = 0; x < w; x++) {
            int64_t zr = (int64_t)(x - w / 2) * p->fx;
            int64_t zi = zi0;
            int i = 0;
            for (; i < p->maxit; i++) {
                int64_t zr2 = (zr * zr) >> 16;
                int64_t zi2 = (zi * zi) >> 16;
                if (zr2 + zi2 > (4 << 16)) break;
                zi = ((2 * zr * zi) >> 16) + p->fd;
                zr = zr2 - zi2 + p->fy;
            }
            row[x] = g_palette[(i * 11 + frame * 2 + (int)(zr >> 12)) & 255];
        }
    }
}

struct HVec { float x, y, z; };
static inline HVec HV(float a, float b, float c) { HVec v = {a, b, c}; return v; }
static inline float HDot(HVec a, HVec b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
static inline HVec HCross(HVec a, HVec b) {
    HVec v = {a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x};
    return v;
}
static inline HVec HNorm(HVec a) {
    float l = 1.0f / sqrtf(HDot(a, a));
    HVec v = {a.x*l, a.y*l, a.z*l};
    return v;
}
static inline int HClamp(float v) { int i = (int)v; return i < 0 ? 0 : (i > 255 ? 255 : i); }

static void __cdecl BuiltinRaymarch(uint32_t* dst, int w, int h, int y0, int y1,
                                    int frame, const KParams* p) {
    const float anim = frame * 0.01f * (float)p->speed;
    const float sa = sinf(anim), ca = cosf(anim);
    const float bob = 0.3f * sinf(anim);
    const float orbY = 0.2f + 0.6f * cosf(anim * 1.3f);
    const HVec ro = HV(4.0f*sa, 1.5f + 0.5f*sinf(anim*0.7f), 4.0f*ca);
    const HVec fwd = HNorm(HV(-ro.x, -ro.y, -ro.z));
    const HVec right = HNorm(HCross(fwd, HV(0, 1, 0)));
    const HVec up = HCross(right, fwd);
    const HVec light = HNorm(HV(0.6f, 0.8f, -0.4f));
    const int steps = p->fx, shadowSteps = p->fy;
    const float invH = 1.6f / (float)h;
    auto map = [&](HVec q) -> float {
        const float ground = q.y + 1.0f;
        const HVec b = HV(q.x*ca - q.z*sa, q.y + bob, q.x*sa + q.z*ca);
        const HVec ab = HV(fabsf(b.x)-0.8f, fabsf(b.y)-0.8f, fabsf(b.z)-0.8f);
        const float ax = fmaxf(ab.x, 0.0f), ay = fmaxf(ab.y, 0.0f), az = fmaxf(ab.z, 0.0f);
        const float box = sqrtf(ax*ax + ay*ay + az*az)
                        + fminf(fmaxf(ab.x, fmaxf(ab.y, ab.z)), 0.0f) - 0.2f;
        const HVec r = HV(q.x*ca + q.z*sa, q.y + 0.2f, -q.x*sa + q.z*ca);
        const float rad = sqrtf(r.x*r.x + r.z*r.z) - 1.4f;
        const float tor = sqrtf(rad*rad + r.y*r.y) - 0.35f;
        const HVec s = HV(q.x - 1.8f*sa, q.y - orbY, q.z - 1.8f*ca);
        const float sph = sqrtf(HDot(s, s)) - 0.45f;
        return fminf(fminf(box, tor), fminf(sph, ground));
    };
    auto normal = [&](HVec q) -> HVec {
        const float e = 0.002f;
        const HVec n = HV(map(HV(q.x+e, q.y, q.z)) - map(HV(q.x-e, q.y, q.z)),
                          map(HV(q.x, q.y+e, q.z)) - map(HV(q.x, q.y-e, q.z)),
                          map(HV(q.x, q.y, q.z+e)) - map(HV(q.x, q.y, q.z-e)));
        return HNorm(n);
    };
    auto shadow = [&](HVec o, HVec dir) -> float {
        float res = 1.0f, t = 0.05f;
        for (int i = 0; i < shadowSteps; i++) {
            const float hh = map(HV(o.x + dir.x*t, o.y + dir.y*t, o.z + dir.z*t));
            res = fminf(res, 8.0f * hh / t);
            t += fminf(fmaxf(hh, 0.02f), 0.3f);
            if (res < 0.005f || t > 8.0f) break;
        }
        return fminf(fmaxf(res, 0.0f), 1.0f);
    };
    for (int y = y0; y < y1; y++) {
        uint32_t* row = dst + (size_t)y * w;
        const float vv = ((float)y - (float)h*0.5f) * invH;
        for (int x = 0; x < w; x++) {
            const float uu = ((float)x - (float)w*0.5f) * invH;
            const HVec rd = HNorm(HV(fwd.x + right.x*uu + up.x*vv,
                                     fwd.y + right.y*uu + up.y*vv,
                                     fwd.z + right.z*uu + up.z*vv));
            float t = 0.0f;
            bool hit = false;
            for (int i = 0; i < steps; i++) {
                const HVec pos = HV(ro.x + rd.x*t, ro.y + rd.y*t, ro.z + rd.z*t);
                const float d = map(pos);
                if (d < 0.0015f) { hit = true; break; }
                t += d * 0.85f;
                if (t > 25.0f) break;
            }
            if (hit) {
                const HVec pos = HV(ro.x + rd.x*t, ro.y + rd.y*t, ro.z + rd.z*t);
                const HVec n = normal(pos);
                const float diff = fmaxf(HDot(n, light), 0.0f);
                const float sh = shadow(HV(pos.x + n.x*0.01f, pos.y + n.y*0.01f, pos.z + n.z*0.01f), light);
                const float nl = 2.0f * HDot(n, light);
                const float spec = powf(fmaxf(-HDot(rd, HV(nl*n.x - light.x,
                                                          nl*n.y - light.y,
                                                          nl*n.z - light.z)), 0.0f), 16.0f);
                const float fog = expf(-t * 0.05f);
                const int idx = (int)fabsf((pos.x*2.0f + pos.z*1.5f + pos.y + (float)frame*0.01f)*32.0f) & 255;
                const uint32_t c = g_palette[idx];
                const float lum = (0.12f + 0.9f*diff*sh + 0.5f*spec) * fog;
                row[x] = (uint32_t)(0xFF000000u
                    | ((unsigned)HClamp((float)((c >> 16) & 255)*lum) << 16)
                    | ((unsigned)HClamp((float)((c >> 8) & 255)*lum) << 8)
                    | (unsigned)HClamp((float)(c & 255)*lum));
            } else {
                const int idx = (int)fabsf((uu + vv + (float)frame*0.01f)*120.0f) & 255;
                const uint32_t c = g_palette[idx];
                const float sky = 0.28f + 0.12f*rd.y;
                row[x] = (uint32_t)(0xFF000000u
                    | ((unsigned)HClamp((float)((c >> 16) & 255)*sky) << 16)
                    | ((unsigned)HClamp((float)((c >> 8) & 255)*sky) << 8)
                    | (unsigned)HClamp((float)(c & 255)*sky));
            }
        }
    }
}

// ----------------------------------------------------------------------------
// runtime C++ source generation
// ----------------------------------------------------------------------------

static std::string KernelSource(const std::vector<VariantDesc>& variants) {
    std::ostringstream o;
    o << "// AUTO-GENERATED by adaptive_demo.exe - do not edit.\n";
    o << "// Generation timestamp: " << Timestamp() << "\n";
    o << "#include <cstdint>\n#include <cmath>\n#include <vector>\n"
         "#if defined(__x86_64__) || defined(_M_X64)\n#include <immintrin.h>\n#endif\n\n";
    o << "#ifdef PGO_TRAINING\n"
         "// Training build only: lets the host flush the gcov profile before unload.\n"
         "extern \"C\" void __gcov_dump(void);\n"
         "extern \"C\" __declspec(dllexport) void flush_profile() { __gcov_dump(); }\n"
         "#endif\n\n";
    o << "struct KParams { int32_t fx, fy, fd, speed, shift, seed, maxit; };\n";
    o << "static const int16_t S[1024] = {";
    for (int i = 0; i < LUT_SIZE; i++) {
        if (i % 32 == 0) o << "\n";
        o << g_sin[i] << ",";
    }
    o << "\n};\n";
    o << "static const uint32_t P[256] = {";
    for (int i = 0; i < 256; i++) {
        if (i % 16 == 0) o << "\n";
        o << "0x";
        o.width(8); o.fill('0');
        o << std::hex << std::uppercase << g_palette[i] << std::dec << ",";
    }
    o << "\n};\n\n";
    o << R"KERNEL(
static inline int isqrt_fixed(int v) {
    if (v <= 0) return 0;
    int r = 0, bit = 1 << 30;
    while (bit > v) bit >>= 1;
    while (bit) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 1;
    }
    return r;
}

// MODE 0: direct per-pixel arithmetic.
// MODE 1: incremental x phases; identical results, fewer multiplies.
// UNROLL: inner stepping count, expanded by the optimizer at compile time.
template<int MODE, int UNROLL>
static void plasma_impl(uint32_t* dst, int w, int h, int y0, int y1,
                        int frame, const KParams* p) {
    const int sp = p->speed;
    for (int y = y0; y < y1; y++) {
        uint32_t* row = dst + (size_t)y * w;
        const int ay = y * p->fy;
        const int s1 = (ay + frame * sp / 2) & 1023;
        const int s3 = (y * y - frame * sp);
        int x = 0, ph0 = 0, ph2 = 0, sq = 0;
        for (int xe = 0; xe < w; xe += UNROLL) {
            for (int u = 0; u < UNROLL && x < w; u++, x++) {
                int a, b, c;
                if constexpr (MODE == 0) {
                    a = (x * p->fx + frame * sp) & 1023;
                    b = ((x + y) * p->fd / 2 + frame * sp * 3 / 4) & 1023;
                    c = (x * x + y * y) / 16 - frame * sp;
                } else {
                    if (x == 0) {
                        ph0 = frame * sp;
                        ph2 = y * p->fd / 2 + frame * sp * 3 / 4;
                        sq = y * y;
                    } else {
                        ph0 += p->fx;
                        ph2 += p->fd / 2;
                        sq += 2 * x - 1;
                    }
                    a = ph0 & 1023;
                    b = ph2 & 1023;
                    c = sq / 16 - frame * sp;
                }
                const int v = S[a] + S[s1] + S[b] + S[c & 1023];
                row[x] = P[((((v >> 2) + 32768) >> p->shift) & 255)];
            }
        }
    }
}

template<int MODE, int UNROLL>
static void tunnel_impl(uint32_t* dst, int w, int h, int y0, int y1,
                        int frame, const KParams* p) {
    const int cx = w / 2, cy = h / 2;
    for (int y = y0; y < y1; y++) {
        uint32_t* row = dst + (size_t)y * w;
        const int dy = y - cy;
        int x = 0, acc = 0;
        for (int xe = 0; xe < w; xe += UNROLL) {
            for (int u = 0; u < UNROLL && x < w; u++, x++) {
                int dx = x - cx;
                int dist;
                if constexpr (MODE == 0) {
                    dist = isqrt_fixed(dx * dx + dy * dy);
                } else {
                    if (x == 0) acc = dy * dy;
                    else acc += 2 * dx - 1;
                    dist = isqrt_fixed(acc);
                }
                const int ang = (int)(atan2((double)dy, (double)dx) * 162.9746617261);
                const int tx = ((ang + 1024) & 1023) >> 4;
                const int ty = (dist * p->fx + frame * p->speed) & 63;
                row[x] = P[(tx * 7 + ty * 11 + frame * 2) & 255]
                       ^ (P[(ty * 4 + tx * 3) & 255] >> 1);
            }
        }
    }
}

template<int MODE, int UNROLL>
static void julia_impl(uint32_t* dst, int w, int h, int y0, int y1,
                       int frame, const KParams* p) {
    for (int y = y0; y < y1; y++) {
        uint32_t* row = dst + (size_t)y * w;
        const int64_t zi0 = (int64_t)(y - h / 2) * p->fx;
        int x = 0;
        int64_t zr = 0, zi = 0;
        for (int xe = 0; xe < w; xe += UNROLL) {
            for (int u = 0; u < UNROLL && x < w; u++, x++) {
                if constexpr (MODE == 0) {
                    zr = (int64_t)(x - w / 2) * p->fx;
                    zi = zi0;
                } else {
                    if (x == 0) { zr = (int64_t)(x - w / 2) * p->fx; zi = zi0; }
                    else zr += p->fx;
                }
                int64_t a = zr, b = zi, i = 0;
                for (; i < p->maxit; i++) {
                    const int64_t a2 = (a * a) >> 16;
                    const int64_t b2 = (b * b) >> 16;
                    if (a2 + b2 > (4 << 16)) break;
                    b = ((2 * a * b) >> 16) + p->fd;
                    a = a2 - b2 + p->fy;
                }
                row[x] = P[(int)((i * 11 + frame * 2 + (a >> 12)) & 255)];
            }
        }
    }
}

// Heavy software 3D: signed-distance raymarcher with soft shadows and specular.
// This is the load-heavy effect: ~100 SDF evaluations per pixel.
struct Vec3 { float x, y, z; };
static inline Vec3 V3(float a, float b, float c) { Vec3 v = {a, b, c}; return v; }
static inline float Dot3(Vec3 a, Vec3 b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
static inline Vec3 Cross3(Vec3 a, Vec3 b) {
    Vec3 v = {a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x};
    return v;
}
static inline Vec3 Norm3(Vec3 a) {
    float l = 1.0f / sqrtf(Dot3(a, a));
    Vec3 v = {a.x*l, a.y*l, a.z*l};
    return v;
}
static inline int Clamp255(float v) { int i = (int)v; return i < 0 ? 0 : (i > 255 ? 255 : i); }

// MODE 2 helper: AVX2 marching over 8 lanes, mirroring every scalar operation
// in the same order. Writes the hit distance per pixel (-1 for a miss); the
// caller shades with the scalar path. Compiled only on x86-64: on other
// targets MODE 2 falls back to the scalar loop so the same source cross-builds.
#if defined(__x86_64__) || defined(_M_X64)
__attribute__((target("avx2"), always_inline))
static inline __m256 map8(__m256 x, __m256 y, __m256 z, __m256 sa, __m256 ca,
                          __m256 bob, __m256 orb) {
    const __m256 zero = _mm256_setzero_ps();
    const __m256 sign = _mm256_castsi256_ps(_mm256_set1_epi32(0x7fffffff));
    const __m256 ground = _mm256_add_ps(y, _mm256_set1_ps(1.0f));
    const __m256 bx = _mm256_sub_ps(_mm256_mul_ps(x, ca), _mm256_mul_ps(z, sa));
    const __m256 by = _mm256_add_ps(y, bob);
    const __m256 bz = _mm256_add_ps(_mm256_mul_ps(x, sa), _mm256_mul_ps(z, ca));
    const __m256 abx = _mm256_sub_ps(_mm256_and_ps(bx, sign), _mm256_set1_ps(0.8f));
    const __m256 aby = _mm256_sub_ps(_mm256_and_ps(by, sign), _mm256_set1_ps(0.8f));
    const __m256 abz = _mm256_sub_ps(_mm256_and_ps(bz, sign), _mm256_set1_ps(0.8f));
    const __m256 ax = _mm256_max_ps(abx, zero);
    const __m256 ay = _mm256_max_ps(aby, zero);
    const __m256 az = _mm256_max_ps(abz, zero);
    const __m256 len2 = _mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(ax, ax),
                                                   _mm256_mul_ps(ay, ay)),
                                     _mm256_mul_ps(az, az));
    const __m256 mx = _mm256_max_ps(abx, _mm256_max_ps(aby, abz));
    const __m256 boxd = _mm256_sub_ps(
        _mm256_add_ps(_mm256_sqrt_ps(len2), _mm256_min_ps(mx, zero)),
        _mm256_set1_ps(0.2f));
    const __m256 rx = _mm256_add_ps(_mm256_mul_ps(x, ca), _mm256_mul_ps(z, sa));
    const __m256 ry = _mm256_add_ps(y, _mm256_set1_ps(0.2f));
    const __m256 rz = _mm256_add_ps(_mm256_mul_ps(_mm256_sub_ps(zero, x), sa),
                                   _mm256_mul_ps(z, ca));
    const __m256 rad = _mm256_sub_ps(
        _mm256_sqrt_ps(_mm256_add_ps(_mm256_mul_ps(rx, rx), _mm256_mul_ps(rz, rz))),
        _mm256_set1_ps(1.4f));
    const __m256 tor = _mm256_sub_ps(
        _mm256_sqrt_ps(_mm256_add_ps(_mm256_mul_ps(rad, rad), _mm256_mul_ps(ry, ry))),
        _mm256_set1_ps(0.35f));
    const __m256 sx = _mm256_sub_ps(x, _mm256_mul_ps(_mm256_set1_ps(1.8f), sa));
    const __m256 sy = _mm256_sub_ps(y, orb);
    const __m256 sz = _mm256_sub_ps(z, _mm256_mul_ps(_mm256_set1_ps(1.8f), ca));
    const __m256 sph = _mm256_sub_ps(
        _mm256_sqrt_ps(_mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(sx, sx),
                                                  _mm256_mul_ps(sy, sy)),
                                    _mm256_mul_ps(sz, sz))),
        _mm256_set1_ps(0.45f));
    return _mm256_min_ps(_mm256_min_ps(boxd, tor), _mm256_min_ps(sph, ground));
}

__attribute__((target("avx2")))
static void raymarch_march8(float* tOut, int w, int h, int y, int steps,
                            float sa, float ca, float bob, float orbY, float invH,
                            const float ro[3], const float fwd[3],
                            const float right[3], const float up[3]) {
    const __m256 zero = _mm256_setzero_ps();
    const __m256 one = _mm256_set1_ps(1.0f);
    const __m256 vsa = _mm256_set1_ps(sa), vca = _mm256_set1_ps(ca);
    const __m256 vbob = _mm256_set1_ps(bob), vorb = _mm256_set1_ps(orbY);
    const __m256 vrox = _mm256_set1_ps(ro[0]), vroy = _mm256_set1_ps(ro[1]), vroz = _mm256_set1_ps(ro[2]);
    const __m256 vfx = _mm256_set1_ps(fwd[0]), vfy = _mm256_set1_ps(fwd[1]), vfz = _mm256_set1_ps(fwd[2]);
    const __m256 vrx = _mm256_set1_ps(right[0]), vry = _mm256_set1_ps(right[1]), vrz = _mm256_set1_ps(right[2]);
    const __m256 vux = _mm256_set1_ps(up[0]), vuy = _mm256_set1_ps(up[1]), vuz = _mm256_set1_ps(up[2]);
    const __m256 vvv = _mm256_set1_ps(((float)y - (float)h * 0.5f) * invH);
    const __m256 vhalfw = _mm256_set1_ps((float)w * 0.5f);
    const __m256 vinvh = _mm256_set1_ps(invH);
    const __m256 veps = _mm256_set1_ps(0.0015f);
    const __m256 vfar = _mm256_set1_ps(25.0f);
    const __m256 vstep = _mm256_set1_ps(0.85f);
    float xs[8];
    for (int x0 = 0; x0 < w; x0 += 8) {
        for (int k = 0; k < 8; k++) xs[k] = (float)(x0 + k < w ? x0 + k : w - 1);
        const __m256 uu = _mm256_mul_ps(_mm256_sub_ps(_mm256_loadu_ps(xs), vhalfw), vinvh);
        __m256 rdx = _mm256_add_ps(_mm256_add_ps(vfx, _mm256_mul_ps(vrx, uu)), _mm256_mul_ps(vux, vvv));
        __m256 rdy = _mm256_add_ps(_mm256_add_ps(vfy, _mm256_mul_ps(vry, uu)), _mm256_mul_ps(vuy, vvv));
        __m256 rdz = _mm256_add_ps(_mm256_add_ps(vfz, _mm256_mul_ps(vrz, uu)), _mm256_mul_ps(vuz, vvv));
        const __m256 dot = _mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(rdx, rdx),
                                                      _mm256_mul_ps(rdy, rdy)),
                                        _mm256_mul_ps(rdz, rdz));
        const __m256 invl = _mm256_div_ps(one, _mm256_sqrt_ps(dot));
        rdx = _mm256_mul_ps(rdx, invl);
        rdy = _mm256_mul_ps(rdy, invl);
        rdz = _mm256_mul_ps(rdz, invl);
        __m256 t = zero;
        __m256 ts = zero;
        __m256 hitAcc = _mm256_castsi256_ps(_mm256_setzero_si256());
        __m256 active = _mm256_castsi256_ps(_mm256_set1_epi32(-1));
        for (int i = 0; i < steps; i++) {
            const __m256 px = _mm256_add_ps(vrox, _mm256_mul_ps(rdx, t));
            const __m256 py = _mm256_add_ps(vroy, _mm256_mul_ps(rdy, t));
            const __m256 pz = _mm256_add_ps(vroz, _mm256_mul_ps(rdz, t));
            const __m256 d = map8(px, py, pz, vsa, vca, vbob, vorb);
            const __m256 hit = _mm256_and_ps(active, _mm256_cmp_ps(d, veps, _CMP_LT_OQ));
            ts = _mm256_blendv_ps(ts, t, hit);
            hitAcc = _mm256_or_ps(hitAcc, hit);
            active = _mm256_andnot_ps(hit, active);
            t = _mm256_add_ps(t, _mm256_mul_ps(d, vstep));
            active = _mm256_andnot_ps(_mm256_cmp_ps(t, vfar, _CMP_GT_OQ), active);
            if (_mm256_movemask_ps(active) == 0) break;
        }
        float tsA[8];
        _mm256_storeu_ps(tsA, ts);
        const int hitBits = _mm256_movemask_ps(hitAcc);
        for (int k = 0; k < 8 && x0 + k < w; k++)
            tOut[x0 + k] = ((hitBits >> k) & 1) ? tsA[k] : -1.0f;
    }
}
#endif // x86-64

template<int MODE, int UNROLL>
static void raymarch_impl(uint32_t* dst, int w, int h, int y0, int y1,
                          int frame, const KParams* p) {
    (void)MODE;
    const float anim = frame * 0.01f * (float)p->speed;
    const float sa = sinf(anim), ca = cosf(anim);
    const float bob = 0.3f * sinf(anim);
    const float orbY = 0.2f + 0.6f * cosf(anim * 1.3f);
    const Vec3 ro = V3(4.0f*sa, 1.5f + 0.5f*sinf(anim*0.7f), 4.0f*ca);
    const Vec3 fwd = Norm3(V3(-ro.x, -ro.y, -ro.z));
    const Vec3 right = Norm3(Cross3(fwd, V3(0, 1, 0)));
    const Vec3 up = Cross3(right, fwd);
    const Vec3 light = Norm3(V3(0.6f, 0.8f, -0.4f));
    const int steps = p->fx, shadowSteps = p->fy;
    const float invH = 1.6f / (float)h;

    auto map = [&](Vec3 q) -> float {
        const float ground = q.y + 1.0f;
        const Vec3 b = V3(q.x*ca - q.z*sa, q.y + bob, q.x*sa + q.z*ca);
        const Vec3 ab = V3(fabsf(b.x)-0.8f, fabsf(b.y)-0.8f, fabsf(b.z)-0.8f);
        const float ax = fmaxf(ab.x, 0.0f), ay = fmaxf(ab.y, 0.0f), az = fmaxf(ab.z, 0.0f);
        const float box = sqrtf(ax*ax + ay*ay + az*az)
                        + fminf(fmaxf(ab.x, fmaxf(ab.y, ab.z)), 0.0f) - 0.2f;
        const Vec3 r = V3(q.x*ca + q.z*sa, q.y + 0.2f, -q.x*sa + q.z*ca);
        const float rad = sqrtf(r.x*r.x + r.z*r.z) - 1.4f;
        const float tor = sqrtf(rad*rad + r.y*r.y) - 0.35f;
        const Vec3 s = V3(q.x - 1.8f*sa, q.y - orbY, q.z - 1.8f*ca);
        const float sph = sqrtf(Dot3(s, s)) - 0.45f;
        return fminf(fminf(box, tor), fminf(sph, ground));
    };
    auto normal = [&](Vec3 q) -> Vec3 {
        const float e = 0.002f;
        const Vec3 n = V3(map(V3(q.x+e, q.y, q.z)) - map(V3(q.x-e, q.y, q.z)),
                          map(V3(q.x, q.y+e, q.z)) - map(V3(q.x, q.y-e, q.z)),
                          map(V3(q.x, q.y, q.z+e)) - map(V3(q.x, q.y, q.z-e)));
        return Norm3(n);
    };
    auto shadow = [&](Vec3 o, Vec3 dir) -> float {
        float res = 1.0f, t = 0.05f;
        for (int i = 0; i < shadowSteps; i++) {
            const float hh = map(V3(o.x + dir.x*t, o.y + dir.y*t, o.z + dir.z*t));
            res = fminf(res, 8.0f * hh / t);
            t += fminf(fmaxf(hh, 0.02f), 0.3f);
            if (res < 0.005f || t > 8.0f) break;
        }
        return fminf(fmaxf(res, 0.0f), 1.0f);
    };

#if defined(__x86_64__) || defined(_M_X64)
    if constexpr (MODE == 2) {
        std::vector<float> tbuf(w);
        const float roA[3] = {ro.x, ro.y, ro.z};
        const float fwdA[3] = {fwd.x, fwd.y, fwd.z};
        const float rightA[3] = {right.x, right.y, right.z};
        const float upA[3] = {up.x, up.y, up.z};
        for (int y = y0; y < y1; y++) {
            uint32_t* row = dst + (size_t)y * w;
            const float vv = ((float)y - (float)h*0.5f) * invH;
            raymarch_march8(tbuf.data(), w, h, y, steps, sa, ca, bob, orbY, invH,
                            roA, fwdA, rightA, upA);
            for (int x = 0; x < w; x++) {
                const float uu = ((float)x - (float)w*0.5f) * invH;
                const Vec3 rd = Norm3(V3(fwd.x + right.x*uu + up.x*vv,
                                        fwd.y + right.y*uu + up.y*vv,
                                        fwd.z + right.z*uu + up.z*vv));
                const float t = tbuf[x];
                if (t >= 0.0f) {
                    const Vec3 pos = V3(ro.x + rd.x*t, ro.y + rd.y*t, ro.z + rd.z*t);
                    const Vec3 n = normal(pos);
                    const float diff = fmaxf(Dot3(n, light), 0.0f);
                    const float sh = shadow(V3(pos.x + n.x*0.01f, pos.y + n.y*0.01f, pos.z + n.z*0.01f), light);
                    const float nl = 2.0f * Dot3(n, light);
                    const float spec = powf(fmaxf(-Dot3(rd, V3(nl*n.x - light.x,
                                                              nl*n.y - light.y,
                                                              nl*n.z - light.z)), 0.0f), 16.0f);
                    const float fog = expf(-t * 0.05f);
                    const int idx = (int)fabsf((pos.x*2.0f + pos.z*1.5f + pos.y + (float)frame*0.01f)*32.0f) & 255;
                    const uint32_t c = P[idx];
                    const float lum = (0.12f + 0.9f*diff*sh + 0.5f*spec) * fog;
                    const int r = Clamp255((float)(c & 255) * lum);
                    const int g = Clamp255((float)((c >> 8) & 255) * lum);
                    const int b = Clamp255((float)((c >> 16) & 255) * lum);
                    row[x] = (uint32_t)(0xFF000000u | (b << 16) | (g << 8) | r);
                } else {
                    const int idx = (int)fabsf((uu + vv + (float)frame*0.01f)*120.0f) & 255;
                    const uint32_t c = P[idx];
                    const float sky = 0.28f + 0.12f*rd.y;
                    row[x] = (uint32_t)(0xFF000000u
                        | ((unsigned)Clamp255((float)((c >> 16) & 255)*sky) << 16)
                        | ((unsigned)Clamp255((float)((c >> 8) & 255)*sky) << 8)
                        | (unsigned)Clamp255((float)(c & 255)*sky));
                }
            }
        }
        return;
    }
#endif

    for (int y = y0; y < y1; y++) {
        uint32_t* row = dst + (size_t)y * w;
        const float vv = ((float)y - (float)h*0.5f) * invH;
        for (int x = 0; x < w; x++) {
            const float uu = ((float)x - (float)w*0.5f) * invH;
            const Vec3 rd = Norm3(V3(fwd.x + right.x*uu + up.x*vv,
                                     fwd.y + right.y*uu + up.y*vv,
                                     fwd.z + right.z*uu + up.z*vv));
            float t = 0.0f;
            bool hit = false;
            for (int i = 0; i < steps; i += UNROLL) {
                for (int u = 0; u < UNROLL && i + u < steps; u++) {
                    const Vec3 pos = V3(ro.x + rd.x*t, ro.y + rd.y*t, ro.z + rd.z*t);
                    const float d = map(pos);
                    if (d < 0.0015f) { hit = true; break; }
                    t += d * 0.85f;
                    if (t > 25.0f) break;
                }
                if (hit || t > 25.0f) break;
            }
            if (hit) {
                const Vec3 pos = V3(ro.x + rd.x*t, ro.y + rd.y*t, ro.z + rd.z*t);
                const Vec3 n = normal(pos);
                const float diff = fmaxf(Dot3(n, light), 0.0f);
                const float sh = shadow(V3(pos.x + n.x*0.01f, pos.y + n.y*0.01f, pos.z + n.z*0.01f), light);
                const float nl = 2.0f * Dot3(n, light);
                const float spec = powf(fmaxf(-Dot3(rd, V3(nl*n.x - light.x,
                                                          nl*n.y - light.y,
                                                          nl*n.z - light.z)), 0.0f), 16.0f);
                const float fog = expf(-t * 0.05f);
                const int idx = (int)fabsf((pos.x*2.0f + pos.z*1.5f + pos.y + (float)frame*0.01f)*32.0f) & 255;
                const uint32_t c = P[idx];
                const float lum = (0.12f + 0.9f*diff*sh + 0.5f*spec) * fog;
                const int r = Clamp255((float)(c & 255) * lum);
                const int g = Clamp255((float)((c >> 8) & 255) * lum);
                const int b = Clamp255((float)((c >> 16) & 255) * lum);
                row[x] = (uint32_t)(0xFF000000u | (b << 16) | (g << 8) | r);
            } else {
                const int idx = (int)fabsf((uu + vv + (float)frame*0.01f)*120.0f) & 255;
                const uint32_t c = P[idx];
                const float sky = 0.28f + 0.12f*rd.y;
                row[x] = (uint32_t)(0xFF000000u
                    | ((unsigned)Clamp255((float)((c >> 16) & 255)*sky) << 16)
                    | ((unsigned)Clamp255((float)((c >> 8) & 255)*sky) << 8)
                    | (unsigned)Clamp255((float)(c & 255)*sky));
            }
        }
    }
}
)KERNEL";

    for (int e = 0; e < EFFECT_COUNT; e++) {
        for (int v = 0; v < VARIANT_COUNT; v++) {
            const VariantDesc& d = variants[e * VARIANT_COUNT + v];
            o << "extern \"C\" __declspec(dllexport) void " << KERNEL_NAMES[e] << v
              << "(uint32_t* d, int w, int h, int y0, int y1, int f, const KParams* p) { "
              << KERNEL_NAMES[e] << "_impl<" << d.mode << "," << d.unroll
              << ">(d,w,h,y0,y1,f,p); }\n";
        }
    }
    return o.str();
}

// ----------------------------------------------------------------------------
// compiler discovery, compilation, module loading
// ----------------------------------------------------------------------------

static std::string g_dir, g_genDir;

static bool FileExists(const std::string& p) {
    return GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

static std::wstring FindTool(const wchar_t* exeName, std::initializer_list<const wchar_t*> roots) {
    std::vector<std::wstring> candidates;
    for (const wchar_t* r : roots) {
        wchar_t buf[MAX_PATH] = {0};
        if (SearchPathW(nullptr, exeName, nullptr, MAX_PATH, buf, nullptr)) {
            std::wstring found(buf);
            if (std::find(candidates.begin(), candidates.end(), found) == candidates.end())
                candidates.push_back(found);
        }
        std::wstring full = std::wstring(r) + exeName;
        if (FileExists(std::string(full.begin(), full.end())) &&
            std::find(candidates.begin(), candidates.end(), full) == candidates.end())
            candidates.push_back(full);
    }
    return candidates.empty() ? L"" : candidates[0];
}

static std::wstring FindCompiler() {
    return FindTool(L"g++.exe", {L"C:\\msys64\\ucrt64\\bin\\", L"C:\\msys64\\mingw64\\bin\\",
                                 L"C:\\MinGW\\bin\\", L"C:\\cygwin64\\bin\\", L""});
}

static std::wstring FindClang() {
    return FindTool(L"clang++.exe", {L"C:\\msys64\\ucrt64\\bin\\", L"C:\\Program Files\\LLVM\\bin\\", L""});
}

static std::wstring FindRustc() {
    std::wstring home;
    wchar_t buf[MAX_PATH] = {0};
    if (GetEnvironmentVariableW(L"USERPROFILE", buf, MAX_PATH))
        home = std::wstring(buf) + L"\\.cargo\\bin\\";
    return FindTool(L"rustc.exe", {home.c_str(), L"C:\\Program Files\\Rust stable\\bin\\", L""});
}

static bool RunProcess(const std::wstring& cmd, const std::string& logPath) {
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE hLog = CreateFileA(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = nullptr;
    si.hStdOutput = hLog;
    si.hStdError = hLog;
    PROCESS_INFORMATION pi{};
    std::wstring cwdW(g_dir.begin(), g_dir.end());
    BOOL ok = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW, nullptr, cwdW.c_str(), &si, &pi);
    if (!ok) { if (hLog) CloseHandle(hLog); return false; }
    WaitForSingleObject(pi.hProcess, 120000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(hLog);
    return code == 0;
}

static bool CompileDll(const std::wstring& compiler, const std::string& srcPath,
                       const std::string& dllPath, const std::string& logPath,
                       const std::string& extraFlags) {
    std::wstring flags(extraFlags.begin(), extraFlags.end());
    std::wstring cmd = L"\"" + compiler + L"\" -shared -static -std=c++17 " + flags + L" -o \"" +
        std::wstring(dllPath.begin(), dllPath.end()) + L"\" \"" +
        std::wstring(srcPath.begin(), srcPath.end()) + L"\"";
    return RunProcess(cmd, logPath) && FileExists(dllPath);
}

static bool LogContains(const std::string& path, const char* needle) {
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line))
        if (line.find(needle) != std::string::npos) return true;
    return false;
}

static void RemoveTree(const std::string& dir) {
    WIN32_FIND_DATAA fd;
    HANDLE hf = FindFirstFileA((dir + "\\*").c_str(), &fd);
    if (hf == INVALID_HANDLE_VALUE) return;
    do {
        std::string name = fd.cFileName;
        if (name == "." || name == "..") continue;
        std::string full = dir + "\\" + name;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveTree(full);
        else DeleteFileA(full.c_str());
    } while (FindNextFileA(hf, &fd));
    FindClose(hf);
    RemoveDirectoryA(dir.c_str());
}

static int CountGcdaFiles(const std::string& dir) {
    WIN32_FIND_DATAA fd;
    HANDLE hf = FindFirstFileA((dir + "\\*").c_str(), &fd);
    if (hf == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do {
        std::string name = fd.cFileName;
        if (name == "." || name == "..") continue;
        std::string full = dir + "\\" + name;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) n += CountGcdaFiles(full);
        else if (name.size() > 5 && name.compare(name.size() - 5, 5, ".gcda") == 0) n++;
    } while (FindNextFileA(hf, &fd));
    FindClose(hf);
    return n;
}

static const char* RUST_KERNEL_SOURCE = R"RUST(
// Rust raymarch kernel exported with C ABI for the adaptive compilation demo.
#[repr(C)]
pub struct KParams { fx: i32, fy: i32, fd: i32, speed: i32, shift: i32, seed: i32, maxit: i32 }

#[inline(always)]
fn dot(a: (f32, f32, f32), b: (f32, f32, f32)) -> f32 { a.0*b.0 + a.1*b.1 + a.2*b.2 }
#[inline(always)]
fn norm(a: (f32, f32, f32)) -> (f32, f32, f32) {
    let l = 1.0 / dot(a, a).sqrt();
    (a.0*l, a.1*l, a.2*l)
}
#[inline(always)]
fn cross(a: (f32, f32, f32), b: (f32, f32, f32)) -> (f32, f32, f32) {
    (a.1*b.2 - a.2*b.1, a.2*b.0 - a.0*b.2, a.0*b.1 - a.1*b.0)
}
#[inline(always)]
fn palette(idx: i32) -> u32 {
    let i = (idx & 255) as f32 / 256.0;
    let tau = 6.28318530718_f32;
    let r = (128.0 + 127.0 * (tau * i * 4.0).sin()) as u8;
    let g = (128.0 + 127.0 * (tau * (i * 4.0 + 0.33)).sin()) as u8;
    let b = (128.0 + 127.0 * (tau * (i * 4.0 + 0.66)).sin()) as u8;
    0xFF00_0000u32 | ((b as u32) << 16) | ((g as u32) << 8) | (r as u32)
}
#[inline(always)]
fn sdf(q: (f32, f32, f32), sa: f32, ca: f32, bob: f32, orb: f32) -> f32 {
    let ground = q.1 + 1.0;
    let bx = q.0*ca - q.2*sa; let by = q.1 + bob; let bz = q.0*sa + q.2*ca;
    let abx = bx.abs() - 0.8; let aby = by.abs() - 0.8; let abz = bz.abs() - 0.8;
    let ax = abx.max(0.0); let ay = aby.max(0.0); let az = abz.max(0.0);
    let mx = abx.max(aby.max(abz));
    let boxd = (ax*ax + ay*ay + az*az).sqrt() + mx.min(0.0) - 0.2;
    let rx = q.0*ca + q.2*sa; let ry = q.1 + 0.2; let rz = -q.0*sa + q.2*ca;
    let rad = (rx*rx + rz*rz).sqrt() - 1.4;
    let tor = (rad*rad + ry*ry).sqrt() - 0.35;
    let sx = q.0 - 1.8*sa; let sy = q.1 - orb; let sz = q.2 - 1.8*ca;
    let sph = (sx*sx + sy*sy + sz*sz).sqrt() - 0.45;
    ground.min(boxd.min(tor.min(sph)))
}
#[inline(always)]
fn normal(q: (f32, f32, f32), sa: f32, ca: f32, bob: f32, orb: f32) -> (f32, f32, f32) {
    let e = 0.002_f32;
    norm((sdf((q.0+e, q.1, q.2), sa, ca, bob, orb) - sdf((q.0-e, q.1, q.2), sa, ca, bob, orb),
          sdf((q.0, q.1+e, q.2), sa, ca, bob, orb) - sdf((q.0, q.1-e, q.2), sa, ca, bob, orb),
          sdf((q.0, q.1, q.2+e), sa, ca, bob, orb) - sdf((q.0, q.1, q.2-e), sa, ca, bob, orb)))
}
#[inline(always)]
fn shadow(o: (f32, f32, f32), dir: (f32, f32, f32), sa: f32, ca: f32,
          bob: f32, orb: f32, steps: i32) -> f32 {
    let mut res = 1.0_f32; let mut t = 0.05_f32;
    for _ in 0..steps {
        let h = sdf((o.0 + dir.0*t, o.1 + dir.1*t, o.2 + dir.2*t), sa, ca, bob, orb);
        res = res.min(8.0*h/t);
        t += h.max(0.02).min(0.3);
        if res < 0.005 || t > 8.0 { break; }
    }
    res.max(0.0).min(1.0)
}
fn raymarch_impl<const U: i32>(dst: *mut u32, w: i32, h: i32, y0: i32, y1: i32,
                              frame: i32, p: &KParams) {
    let anim = frame as f32 * 0.01 * p.speed as f32;
    let sa = anim.sin(); let ca = anim.cos();
    let bob = 0.3*anim.sin();
    let orb = 0.2 + 0.6*(anim*1.3).cos();
    let ro = (4.0*sa, 1.5 + 0.5*(anim*0.7).sin(), 4.0*ca);
    let fwd = norm((-ro.0, -ro.1, -ro.2));
    let right = norm(cross(fwd, (0.0, 1.0, 0.0)));
    let up = cross(right, fwd);
    let light = norm((0.6, 0.8, -0.4));
    let steps = p.fx; let shadow_steps = p.fy;
    let inv_h = 1.6 / h as f32;
    let mut pal = [0u32; 256];
    for k in 0..256 { pal[k] = palette(k as i32); }
    unsafe {
        for y in y0..y1 {
            let row = dst.add((y as usize)*(w as usize));
            let vv = (y as f32 - h as f32*0.5)*inv_h;
            for x in 0..w {
                let uu = (x as f32 - w as f32*0.5)*inv_h;
                let rd = norm((fwd.0 + right.0*uu + up.0*vv,
                               fwd.1 + right.1*uu + up.1*vv,
                               fwd.2 + right.2*uu + up.2*vv));
                let mut t = 0.0_f32; let mut hit = false; let mut i = 0;
                while i < steps {
                    let mut u = 0;
                    while u < U && i + u < steps {
                        let pos = (ro.0 + rd.0*t, ro.1 + rd.1*t, ro.2 + rd.2*t);
                        let d = sdf(pos, sa, ca, bob, orb);
                        if d < 0.0015 { hit = true; break; }
                        t += d*0.85;
                        if t > 25.0 { break; }
                        u += 1;
                    }
                    i += U;
                    if hit || t > 25.0 { break; }
                }
                let c = if hit {
                    let pos = (ro.0 + rd.0*t, ro.1 + rd.1*t, ro.2 + rd.2*t);
                    let n = normal(pos, sa, ca, bob, orb);
                    let diff = dot(n, light).max(0.0);
                    let sh = shadow((pos.0 + n.0*0.01, pos.1 + n.1*0.01, pos.2 + n.2*0.01),
                                    light, sa, ca, bob, orb, shadow_steps);
                    let nl = 2.0*dot(n, light);
                    let refl = (nl*n.0 - light.0, nl*n.1 - light.1, nl*n.2 - light.2);
                    let spec = (-dot(rd, refl)).max(0.0).powf(16.0);
                    let fog = (-t*0.05).exp();
                    let idx = ((pos.0*2.0 + pos.2*1.5 + pos.1 + frame as f32*0.01)*32.0)
                        .abs() as i32 & 255;
                    let base = pal[(idx & 255) as usize];
                    let lum = (0.12 + 0.9*diff*sh + 0.5*spec)*fog;
                    let r = ((base & 255) as f32*lum) as u32;
                    let g = (((base >> 8) & 255) as f32*lum) as u32;
                    let b = (((base >> 16) & 255) as f32*lum) as u32;
                    0xFF00_0000u32 | (b.min(255) << 16) | (g.min(255) << 8) | r.min(255)
                } else {
                    let idx = ((uu + vv + frame as f32*0.01)*120.0).abs() as i32 & 255;
                    let base = pal[(idx & 255) as usize];
                    let sky = 0.28 + 0.12*rd.1;
                    let r = ((base & 255) as f32*sky) as u32;
                    let g = (((base >> 8) & 255) as f32*sky) as u32;
                    let b = (((base >> 16) & 255) as f32*sky) as u32;
                    0xFF00_0000u32 | (b.min(255) << 16) | (g.min(255) << 8) | r.min(255)
                };
                *row.add(x as usize) = c;
            }
        }
    }
}
#[no_mangle]
pub extern "C" fn raymarch0(d: *mut u32, w: i32, h: i32, y0: i32, y1: i32,
                                f: i32, p: *const KParams) {
    raymarch_impl::<1>(d, w, h, y0, y1, f, unsafe { &*p });
}
#[no_mangle]
pub extern "C" fn raymarch1(d: *mut u32, w: i32, h: i32, y0: i32, y1: i32,
                                f: i32, p: *const KParams) {
    raymarch_impl::<2>(d, w, h, y0, y1, f, unsafe { &*p });
}
#[no_mangle]
pub extern "C" fn raymarch2(d: *mut u32, w: i32, h: i32, y0: i32, y1: i32,
                                f: i32, p: *const KParams) {
    raymarch_impl::<4>(d, w, h, y0, y1, f, unsafe { &*p });
}
#[no_mangle]
pub extern "C" fn raymarch3(d: *mut u32, w: i32, h: i32, y0: i32, y1: i32,
                                f: i32, p: *const KParams) {
    raymarch_impl::<8>(d, w, h, y0, y1, f, unsafe { &*p });
}
)RUST";

static bool CompileRust(const std::wstring& rustc, const std::string& srcPath,
                        const std::string& dllPath, const std::string& logPath) {
    std::wstring cmd = L"\"" + rustc + L"\" --crate-type cdylib -O -C opt-level=3 "
        L"-C target-cpu=native -o \"" +
        std::wstring(dllPath.begin(), dllPath.end()) + L"\" \"" +
        std::wstring(srcPath.begin(), srcPath.end()) + L"\"";
    return RunProcess(cmd, logPath) && FileExists(dllPath);
}

// ----------------------------------------------------------------------------
// benchmark harness
// ----------------------------------------------------------------------------

static void RenderRows(RenderFn fn, uint32_t* dst, int w, int h, int frame,
                       const KParams* p, int threads) {
    int bands = std::max(1, std::min(threads, h));
    std::vector<std::thread> pool;
    for (int i = 1; i < bands; i++) {
        int y0 = h * i / bands, y1 = h * (i + 1) / bands;
        pool.emplace_back([fn, dst, w, h, y0, y1, frame, p]() {
            fn(dst, w, h, y0, y1, frame, p);
        });
    }
    fn(dst, w, h, 0, h / bands, frame, p);
    for (auto& t : pool) t.join();
}

struct BenchResult { double ms = 0.0; uint64_t hash = 0; bool ok = true; };

static BenchResult Benchmark(RenderFn fn, uint32_t* scratch, int w, int h,
                             int threads, const KParams& p, int reps) {
    for (int i = 0; i < 3; i++) fn(scratch, w, h, 0, h, i, &p);
    std::vector<double> rounds;
    uint64_t hash = 0;
    for (int round = 0; round < 3; round++) {
        int64_t t0 = NowTicks();
        for (int i = 0; i < reps; i++) RenderRows(fn, scratch, w, h, 40 + i, &p, threads);
        int64_t t1 = NowTicks();
        rounds.push_back(TicksToMs(t1 - t0) / reps);
        hash = HashBuffer(scratch, (size_t)w * h);
    }
    std::sort(rounds.begin(), rounds.end());
    BenchResult r;
    r.ms = rounds[1]; // median of three independent rounds
    r.hash = hash;
    return r;
}

// ----------------------------------------------------------------------------
// window / renderer globals
// ----------------------------------------------------------------------------

static HWND g_hwnd = nullptr;
static HDC g_hdcFrame = nullptr, g_hbmpFrameDc = nullptr;
static HBITMAP g_hbmpFrame = nullptr;
static void* g_bits = nullptr;
static HDC g_hdcBack = nullptr;
static HBITMAP g_hbmpBack = nullptr;
static int g_cw = 0, g_ch = 0;
static HFONT g_font = nullptr, g_fontBig = nullptr;

static std::string g_status = "INIT";
static bool g_ready = false;
static bool g_running = true;

static Config g_cfg;
static Hardware g_hw;
static State g_state;
static HMODULE g_dll[TOOL_COUNT] = {};
static RenderFn g_fn[TOOL_COUNT][EFFECT_COUNT][VARIANT_COUNT] = {};
static VariantDesc g_desc[EFFECT_COUNT][VARIANT_COUNT];
static int g_champ[EFFECT_COUNT] = {0, 0, 0, 0};
static int g_tool[EFFECT_COUNT] = {0, 0, 0, 0};
static uint32_t* g_scratch = nullptr;
static int g_bufW = 0, g_bufH = 0;
static std::array<uint64_t, VARIANT_COUNT> g_variantHashes[TOOL_COUNT][EFFECT_COUNT] = {};

static double g_fps = 0.0, g_fpsAvg = 0.0, g_renderMs = 0.0, g_totalMs = 0.0;
static double g_cpuPct = 0.0, g_memMb = 0.0;
static uint64_t g_frames = 0, g_drops = 0;
static double g_worstMs = 0.0;
static std::vector<double> g_graph(120, 0.0);
static size_t g_graphPos = 0;
static std::string g_compileNote = "";
static std::string g_hotNote = "";
static uint64_t g_startMs = 0;
static int g_effect = EFFECT_COUNT - 1; // start on the heavy 3D scene; no auto-cycling

struct Telemetry {
    uint64_t frames = 0;
    double sumRender = 0.0, sumTotal = 0.0;
    std::array<uint64_t, EFFECT_COUNT> effFrames = {0, 0, 0};
    std::array<double, EFFECT_COUNT> effSum = {0, 0, 0};
    std::array<double, EFFECT_COUNT> effWorst = {0, 0, 0};
    uint64_t drops = 0;
    double worst = 0.0;
};
static Telemetry g_tel;

static void SetStatus(const std::string& s, bool pump = true) {
    g_status = s;
    if (g_hwnd) {
        InvalidateRect(g_hwnd, nullptr, TRUE);
        UpdateWindow(g_hwnd);
    }
    if (pump) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
}

static void CreateFrameBuffers(int w, int h) {
    if (g_hdcFrame) { DeleteDC(g_hdcFrame); g_hdcFrame = nullptr; }
    if (g_hbmpFrame) { DeleteObject(g_hbmpFrame); g_hbmpFrame = nullptr; }
    g_bufW = w; g_bufH = h;
    HDC dc = GetDC(g_hwnd);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h; // top-down rows
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    g_hbmpFrame = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &g_bits, nullptr, 0);
    g_hdcFrame = CreateCompatibleDC(dc);
    SelectObject(g_hdcFrame, g_hbmpFrame);
    ReleaseDC(g_hwnd, dc);
}

static void CreateScratch(int w, int h) {
    if (g_scratch) { delete[] g_scratch; g_scratch = nullptr; }
    g_scratch = new uint32_t[(size_t)w * h];
}

static void ResizeBackbuffer(int w, int h) {
    if (g_hdcBack) DeleteDC(g_hdcBack);
    if (g_hbmpBack) DeleteObject(g_hbmpBack);
    g_cw = w; g_ch = h;
    HDC dc = GetDC(g_hwnd);
    g_hdcBack = CreateCompatibleDC(dc);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = h; bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    g_hbmpBack = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, nullptr, nullptr, 0);
    SelectObject(g_hdcBack, g_hbmpBack);
    ReleaseDC(g_hwnd, dc);
}

static void DrawTextLine(HDC dc, const std::string& text, int x, int y, COLORREF color) {
    std::wstring w = Utf8ToWide(text);
    SetTextColor(dc, color);
    TextOutW(dc, x, y, w.c_str(), (int)w.size());
}

static void DrawHud(HDC dc, int effect, int frame) {
    HFONT old = (HFONT)SelectObject(dc, g_font);
    SetBkMode(dc, TRANSPARENT);

    const int bx = 12, by = 12, bw = 366, bh = 224;
    RECT box{bx, by, bx + bw, by + bh};
    HBRUSH br = CreateSolidBrush(RGB(5, 9, 16));
    FillRect(dc, &box, br);
    DeleteObject(br);
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(38, 96, 128));
    HPEN oldPen = (HPEN)SelectObject(dc, pen);
    SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, bx, by, bx + bw, by + bh);
    SelectObject(dc, oldPen);
    DeleteObject(pen);

    int y = by + 10;
    const COLORREF CY = RGB(105, 230, 205);
    const COLORREF GR = RGB(140, 190, 170);
    const COLORREF YL = RGB(255, 210, 90);
    const COLORREF RD = RGB(255, 110, 110);

    DrawTextLine(dc, "ADAPTIVE COMPILATION SYSTEM  /  self-compiling demo", bx + 12, y, CY); y += 20;
    char line[256];
    snprintf(line, sizeof(line), "PASS %d   |   %s", g_state.level > 0 ? g_state.level : 1,
             g_compileNote.empty() ? "baseline" : g_compileNote.c_str());
    DrawTextLine(dc, line, bx + 12, y, GR); y += 18;

    snprintf(line, sizeof(line), "CPU  %d/%d cores (budget %d%% of machine)   load %5.1f%%",
             g_cfg.threads, g_hw.cores, g_cfg.cpu_percent, g_cpuPct);
    DrawTextLine(dc, line, bx + 12, y, g_cpuPct > 90 ? YL : GR); y += 18;
    snprintf(line, sizeof(line), "MEM  %.1f / %d MB budget   |   RAM detected %llu MB",
             g_memMb, g_cfg.mem_mb, (unsigned long long)g_hw.ram_mb);
    DrawTextLine(dc, line, bx + 12, y, GR); y += 18;
    snprintf(line, sizeof(line), "RES  %dx%d @%d%% internal -> %dx%d window",
             g_bufW, g_bufH, g_state.scale_pct, g_cw, g_ch);
    DrawTextLine(dc, line, bx + 12, y, GR); y += 18;

    snprintf(line, sizeof(line), "FPS  %6.1f   avg %6.1f   frame %6.2f ms", g_fps, g_fpsAvg, g_totalMs);
    DrawTextLine(dc, line, bx + 12, y, g_totalMs > g_cfg.frame_ms ? YL : CY); y += 18;
    snprintf(line, sizeof(line), "FRAME BUDGET %d ms   drops %4.1f%%   render %5.2f ms",
             g_cfg.frame_ms, g_frames ? 100.0 * g_drops / g_frames : 0.0, g_renderMs);
    DrawTextLine(dc, line, bx + 12, y, GR); y += 18;

    const VariantDesc& d = g_desc[effect][g_champ[effect]];
    snprintf(line, sizeof(line), "KERNEL %s%d t%d  mode %d / unroll %d  [from %s]",
             KERNEL_NAMES[effect], g_champ[effect], g_tool[effect], d.mode, d.unroll,
             (g_variantHashes[g_tool[effect]][effect][g_champ[effect]] != 0) ? "DLL" : "builtin");
    DrawTextLine(dc, line, bx + 12, y, CY); y += 18;
    snprintf(line, sizeof(line), "HOTSPOT %s   %s", g_hotNote.empty() ? "measuring..." : g_hotNote.c_str(),
             g_state.pending ? "recompile queued" : "");
    DrawTextLine(dc, line, bx + 12, y, GR); y += 18;

    uint64_t total = g_state.frames_since_pass + g_tel.frames;
    uint64_t need = (uint64_t)g_cfg.frames_for_recompile;
    int sess = g_state.sessions_since_pass + 1;
    snprintf(line, sizeof(line), "DATA  %llu / %llu frames   sessions %d/%d",
             (unsigned long long)total, (unsigned long long)need, sess, g_cfg.min_sessions);
    DrawTextLine(dc, line, bx + 12, y, total >= need && sess >= g_cfg.min_sessions ? YL : GR); y += 18;

    int progress = (int)std::min<uint64_t>(100, total * 100 / std::max<uint64_t>(1, need));
    RECT pr{bx + 12, y + 2, bx + 12 + (bw - 24) * progress / 100, y + 9};
    HBRUSH pbr = CreateSolidBrush(total >= need ? RGB(255, 190, 60) : RGB(60, 180, 150));
    FillRect(dc, &pr, pbr);
    DeleteObject(pbr);
    RECT track{bx + 12, y + 2, bx + bw - 12, y + 9};
    HBRUSH tbr = CreateSolidBrush(RGB(24, 40, 52));
    FillRect(dc, &track, tbr);
    DeleteObject(tbr);
    FillRect(dc, &pr, pbr = CreateSolidBrush(total >= need ? RGB(255, 190, 60) : RGB(60, 180, 150)));
    DeleteObject(pbr);

    // frame time scope
    const int gx = g_cw - 212, gy = 12, gw = 200, gh = 74;
    RECT gr{gx, gy, gx + gw, gy + gh};
    HBRUSH gbr = CreateSolidBrush(RGB(5, 9, 16));
    FillRect(dc, &gr, gbr);
    DeleteObject(gbr);
    DrawTextLine(dc, "FRAME TIME / 120f", gx + 8, gy + 5, CY);
    HPEN gp = CreatePen(PS_SOLID, 1, RGB(50, 90, 110));
    HPEN ogp = (HPEN)SelectObject(dc, gp);
    MoveToEx(dc, gx + 6, gy + 66, nullptr);
    LineTo(dc, gx + gw - 6, gy + 66);
    SelectObject(dc, ogp);
    DeleteObject(gp);
    gp = CreatePen(PS_SOLID, 1, RGB(110, 240, 190));
    ogp = (HPEN)SelectObject(dc, gp);
    for (size_t i = 0; i < g_graph.size(); i++) {
        size_t idx = (g_graphPos + i) % g_graph.size();
        int px = gx + 6 + (int)(i * (gw - 12) / g_graph.size());
        int py = gy + 64 - (int)std::min<double>(50.0, g_graph[idx] * 3.0);
        if (i == 0) MoveToEx(dc, px, py, nullptr); else LineTo(dc, px, py);
    }
    SelectObject(dc, ogp);
    DeleteObject(gp);

    // effect title + scroller
    SelectObject(dc, g_fontBig);
    DrawTextLine(dc, EFFECT_NAMES[effect], g_cw / 2 - 170, g_ch - 84, RGB(210, 235, 255));
    SelectObject(dc, g_font);
    int secs = frame / 60;
    snprintf(line, sizeof(line), "SCENE %d/%d  %02d:%02d  %s", effect + 1, EFFECT_COUNT,
             secs / 60, secs % 60,
             g_state.pending ? ">>> [R] RECOMPILE <<<" : ">>> self-compiling <<<");
    DrawTextLine(dc, line, 16, g_ch - 30, GR);
    snprintf(line, sizeof(line), "[R] recompile  [SPACE] effect  [ESC] exit");
    DrawTextLine(dc, line, g_cw - 336, g_ch - 30, GR);

    bool ready = !g_state.pending &&
                 (g_state.frames_since_pass + g_tel.frames >= (uint64_t)g_cfg.frames_for_recompile) &&
                 (g_state.sessions_since_pass + 1 >= g_cfg.min_sessions);
    if (ready) {
        const int pw = 730, ph = 74;
        RECT pbox{g_cw / 2 - pw / 2, g_ch / 2 - 90, g_cw / 2 + pw / 2, g_ch / 2 - 90 + ph};
        HBRUSH pbr2 = CreateSolidBrush(RGB(10, 12, 20));
        FillRect(dc, &pbox, pbr2);
        DeleteObject(pbr2);
        bool lit = (frame / 30) % 2 == 0;
        HPEN pp = CreatePen(PS_SOLID, 2, lit ? RGB(255, 200, 70) : RGB(110, 150, 170));
        HPEN opp = (HPEN)SelectObject(dc, pp);
        SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, pbox.left, pbox.top, pbox.right, pbox.bottom);
        SelectObject(dc, opp);
        DeleteObject(pp);
        SelectObject(dc, g_fontBig);
        DrawTextLine(dc, "ДАННЫХ ДОСТАТОЧНО — ПЕРЕЗАПУСК И НОВАЯ КОМПИЛЯЦИЯ [R]",
                     g_cw / 2 - 334, g_ch / 2 - 70,
                     lit ? RGB(255, 215, 90) : RGB(150, 190, 210));
        SelectObject(dc, g_font);
    }
    SelectObject(dc, old);
}

static void PaintToWindow(HDC target) {
    if (!g_hdcBack) return;
    BitBlt(target, 0, 0, g_cw, g_ch, g_hdcBack, 0, 0, SRCCOPY);
}

static void UpdateCpuMemory() {
    static FILETIME prevKernel{0, 0}, prevUser{0, 0};
    static int64_t prevTick = 0;
    static double accUsed = 0.0, accWallMs = 0.0;
    FILETIME ct, et, kt, ut;
    int64_t now = NowTicks();
    if (GetProcessTimes(GetCurrentProcess(), &ct, &et, &kt, &ut)) {
        if (prevTick != 0) {
            auto val = [](const FILETIME& ft) { return (double)(((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime); };
            accUsed += (val(kt) - val(prevKernel)) + (val(ut) - val(prevUser));
            accWallMs += TicksToMs(now - prevTick);
        }
        prevKernel = kt; prevUser = ut; prevTick = now;
        // integrate over >=250 ms; short windows read as 0 on a lightly loaded core
        if (accWallMs >= 250.0 && accWallMs > 0.0) {
            double sample = std::clamp(100.0 * accUsed / (accWallMs * 10000.0),
                                       0.0, 100.0 * (double)g_cfg.threads);
            g_cpuPct = g_cpuPct > 0 ? g_cpuPct * 0.4 + sample * 0.6 : sample;
            accUsed = 0.0; accWallMs = 0.0;
        }
    }
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
        g_memMb = pmc.WorkingSetSize / (1024.0 * 1024.0);
}

static void AppendTelemetryLog(uint64_t sessionFrames, double avgFps, double p95,
                               double cpu, double mem, int scalePct, int hotEffect, double dropPct) {
    std::string path = g_dir + "telemetry_log.csv";
    bool exists = FileExists(path);
    std::ofstream o(path, std::ios::app);
    if (!exists) o << "time,session,level,frames,avg_fps,p95_ms,cpu_pct,mem_mb,kernel_mask,scale_pct,hot_effect,drop_pct\n";
    int mask = 0;
    for (int e = 0; e < EFFECT_COUNT; e++)
        mask |= (g_tool[e] * VARIANT_COUNT + g_champ[e]) << (e * 6);
    o << Timestamp() << "," << g_state.sessions + 1 << "," << g_state.level << ","
      << sessionFrames << "," << avgFps << "," << p95 << "," << cpu << "," << mem << ","
      << mask << "," << scalePct << "," << hotEffect << "," << dropPct << "\n";
}

static double CurrentP95() {
    std::vector<double> v = g_graph;
    std::sort(v.begin(), v.end());
    return v.empty() ? 0.0 : v[(size_t)(v.size() * 0.95)];
}

static void FinishSession(bool scheduleRecompile) {
    if (scheduleRecompile) g_state.pending = 1;
    g_state.sessions++;
    g_state.total_frames += g_tel.frames;
    g_state.frames_since_pass += g_tel.frames;
    g_state.sessions_since_pass++;
    g_state.threads = g_cfg.threads;
    double p95 = CurrentP95();
    int hot = -1;
    double hotMs = 0.0;
    for (int e = 0; e < EFFECT_COUNT; e++) {
        double avg = g_tel.effSum[e] / std::max<uint64_t>(1, g_tel.effFrames[e]);
        if (avg > hotMs) { hotMs = avg; hot = e; }
    }
    g_state.last_hot_effect = hot;
    g_state.last_hot_ms = hotMs;
    g_state.last_p95_ms = p95;
    g_state.last_drop_pct = g_tel.frames ? 100.0 * g_tel.drops / g_tel.frames : 0.0;
    AppendTelemetryLog(g_tel.frames, g_fpsAvg, p95, g_cpuPct, g_memMb,
                       g_state.scale_pct, hot, g_state.last_drop_pct);
    SaveState(g_dir + "optimizer_state.txt", g_state);
}

// ----------------------------------------------------------------------------
// startup: generate -> compile -> load -> benchmark
// ----------------------------------------------------------------------------

static std::vector<VariantDesc> BuildCandidateSet(const State& state, bool fresh) {
    std::vector<VariantDesc> v(EFFECT_COUNT * VARIANT_COUNT);
    for (int e = 0; e < EFFECT_COUNT; e++) {
        VariantDesc base = fresh ? DefaultVariant(e) : state.champ[e];
        const int maxMode = (e == 3 && g_hw.avx2) ? 2 : 1; // mode 2 = AVX2 marching (raymarch only)
        base.mode = std::clamp(base.mode, 0, maxMode);
        base.unroll = std::clamp(base.unroll, 1, 16);
        v[e * VARIANT_COUNT + 0] = base; // keep the champion as a control
        bool hot = !fresh && state.last_hot_effect == e && state.last_hot_ms > 0;
        if (hot) {
            // Telemetry says this effect dominates frame time: search a wider neighborhood.
            v[e * VARIANT_COUNT + 1] = VariantDesc{base.mode, std::clamp(base.unroll * 2, 1, 16)};
            v[e * VARIANT_COUNT + 2] = VariantDesc{1 - base.mode, std::clamp(base.unroll + 3, 1, 16)};
            v[e * VARIANT_COUNT + 3] = VariantDesc{base.mode, std::clamp(base.unroll + 1, 1, 16)};
        } else {
            v[e * VARIANT_COUNT + 1] = VariantDesc{base.mode, std::clamp(base.unroll * 2, 1, 16)};
            v[e * VARIANT_COUNT + 2] = VariantDesc{1 - base.mode, base.unroll};
            v[e * VARIANT_COUNT + 3] = VariantDesc{1 - base.mode, std::clamp(base.unroll + 2, 1, 16)};
        }
        if (e == 3 && g_hw.avx2) {
            // Give the AVX2 marching its own slots next to the scalar champion.
            if (base.mode == 2) {
                v[e * VARIANT_COUNT + 2] = VariantDesc{0, base.unroll};
                v[e * VARIANT_COUNT + 3] = VariantDesc{1, std::clamp(base.unroll + 1, 1, 16)};
            } else {
                v[e * VARIANT_COUNT + 2] = VariantDesc{2, base.unroll};
                v[e * VARIANT_COUNT + 3] = VariantDesc{2, std::clamp(base.unroll * 2, 1, 16)};
            }
        }
    }
    return v;
}

static bool LoadVariantFunctions(int tool, const std::string& dllPath, bool allowPartial) {
    g_dll[tool] = LoadLibraryA(dllPath.c_str());
    if (!g_dll[tool]) return false;
    int loaded = 0;
    for (int e = 0; e < EFFECT_COUNT; e++) {
        for (int i = 0; i < VARIANT_COUNT; i++) {
            char n[32];
            snprintf(n, sizeof(n), "%s%d", KERNEL_NAMES[e], i);
            g_fn[tool][e][i] = reinterpret_cast<RenderFn>(GetProcAddress(g_dll[tool], n));
            g_variantHashes[tool][e][i] = g_fn[tool][e][i] ? 1 : 0;
            if (g_fn[tool][e][i]) loaded++;
        }
    }
    if (allowPartial) return loaded > 0;
    return loaded == EFFECT_COUNT * VARIANT_COUNT;
}

static void LoadBuiltins() {
    for (int i = 0; i < VARIANT_COUNT; i++) {
        g_fn[0][0][i] = BuiltinPlasma;
        g_fn[0][1][i] = BuiltinTunnel;
        g_fn[0][2][i] = BuiltinJulia;
        g_fn[0][3][i] = BuiltinRaymarch;
        g_variantHashes[0][0][i] = g_variantHashes[0][1][i] =
            g_variantHashes[0][2][i] = g_variantHashes[0][3][i] = 0;
    }
    for (int t = 1; t < TOOL_COUNT; t++)
        for (int e = 0; e < EFFECT_COUNT; e++)
            for (int i = 0; i < VARIANT_COUNT; i++) {
                g_fn[t][e][i] = g_fn[0][e][i];
                g_variantHashes[t][e][i] = g_variantHashes[0][e][i];
            }
}

static KParams MakeParams(int effect, int frame) {
    KParams p{};
    switch (effect) {
    case 0: p.fx = 3; p.fy = 2; p.fd = 4; p.speed = 2; break;
    case 1: p.fx = 5; p.fy = 0; p.fd = 0; p.speed = 3; break;
    case 2: p.fx = 3072; p.fy = -1400; p.fd = -2700; p.speed = 0; break;
    default: p.fx = 72; p.fy = 16; p.fd = 0; p.speed = 1; break;
    }
    p.shift = 8;
    p.seed = 1;
    p.maxit = 24;
    (void)frame;
    return p;
}

// Measures the p95 frame time of one kernel build over a short real trace.
static double MeasureTraceP95(RenderFn fn, int w, int h, int frames,
                              double& avgMs, double& cpuPct, double& dropPct) {
    std::vector<uint32_t> buf((size_t)w * h);
    std::vector<double> times;
    times.reserve(frames);
    KParams p = MakeParams(3, 0);
    for (int f = 0; f < 5; f++) fn(buf.data(), w, h, 0, h, f, &p);
    FILETIME ct, et, k0, u0, k1, u1;
    GetProcessTimes(GetCurrentProcess(), &ct, &et, &k0, &u0);
    int64_t t0 = NowTicks();
    for (int f = 0; f < frames; f++) {
        int64_t f0 = NowTicks();
        fn(buf.data(), w, h, 0, h, 40 + f, &p);
        times.push_back(TicksToMs(NowTicks() - f0));
    }
    int64_t t1 = NowTicks();
    GetProcessTimes(GetCurrentProcess(), &ct, &et, &k1, &u1);
    auto val = [](const FILETIME& ft) {
        return (double)(((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime);
    };
    double usedMs = (val(k1) - val(k0) + val(u1) - val(u0)) / 10000.0;
    double wallMs = TicksToMs(t1 - t0);
    avgMs = wallMs / frames;
    cpuPct = wallMs > 0 ? std::clamp(100.0 * usedMs / wallMs, 0.0, 100.0) : 0.0;
    std::sort(times.begin(), times.end());
    dropPct = 100.0 * (double)std::count_if(times.begin(), times.end(),
        [](double v) { return v > (double)g_cfg.frame_ms; }) / (double)frames;
    return times[(size_t)(times.size() * 0.95)];
}

// Tool-comparison rows use session=0 so they never mix with play sessions;
// kernel_mask then carries the raw toolchain index.
static void AppendToolCompareRow(int tool, int effect, int frames, double avgMs,
                                 double p95, double cpu, double mem, double dropPct) {
    std::string path = g_dir + "telemetry_log.csv";
    bool exists = FileExists(path);
    std::ofstream o(path, std::ios::app);
    if (!exists) o << "time,session,level,frames,avg_fps,p95_ms,cpu_pct,mem_mb,kernel_mask,scale_pct,hot_effect,drop_pct\n";
    o << Timestamp() << ",0," << g_state.level << "," << frames << ","
      << (avgMs > 0 ? 1000.0 / avgMs : 0.0) << "," << p95 << "," << cpu << "," << mem << ","
      << tool << "," << g_state.scale_pct << "," << effect << "," << dropPct << "\n";
}

// Two-phase profile-guided optimization: build an instrumented copy of the
// generated kernels, exercise every exported variant so the profile matches
// the real workload, flush gcov, then rebuild with -fprofile-use.
static bool TrainPgoProfile(const std::wstring& compiler, const std::string& srcPath) {
    // The gcov runtime cannot create the drive-letter component of the mangled
    // profile name inside a custom -fprofile-generate=dir on Windows, so the
    // profile is kept next to the DLL (the default location) instead.
    WIN32_FIND_DATAA fd;
    HANDLE hf = FindFirstFileA((g_genDir + "*.gcda").c_str(), &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        do { DeleteFileA((g_genDir + fd.cFileName).c_str()); } while (FindNextFileA(hf, &fd));
        FindClose(hf);
    }

    const std::string trainDll = g_genDir + "kernels_pgo.dll";
    const std::string genLog = g_genDir + "build_pgogen.log";
    const std::string genFlags =
        "-O3 -march=native -ffast-math -DPGO_TRAINING -fprofile-generate";
    if (!CompileDll(compiler, srcPath, trainDll, genLog, genFlags)) return false;

    HMODULE hTrain = LoadLibraryA(trainDll.c_str());
    if (!hTrain) return false;

    // Train on the real trace: the raymarch champion (candidate 0) rendered at
    // the working buffer scale dominates the profile, exactly like a session.
    const int runW = std::max(64, g_cfg.base_w * g_state.scale_pct / 100);
    const int runH = std::max(36, g_cfg.base_h * g_state.scale_pct / 100);
    std::vector<uint32_t> traceBuf((size_t)runW * runH);
    KParams pr = MakeParams(3, 0);
    RenderFn traceFn = reinterpret_cast<RenderFn>(GetProcAddress(hTrain, "raymarch0"));
    int traceFrames = 150;
    if (traceFn)
        for (int f = 0; f < traceFrames; f++)
            traceFn(traceBuf.data(), runW, runH, 0, runH, f, &pr);
    // Short coverage of every other export keeps -fprofile-use free of
    // missing-profile warnings.
    for (int e = 0; e < EFFECT_COUNT; e++) {
        KParams p = MakeParams(e, 0);
        for (int i = 0; i < VARIANT_COUNT; i++) {
            if (e == 3 && i == 0) continue; // already trained on the trace
            char n[32];
            snprintf(n, sizeof(n), "%s%d", KERNEL_NAMES[e], i);
            RenderFn fn = reinterpret_cast<RenderFn>(GetProcAddress(hTrain, n));
            if (!fn) continue;
            for (int f = 0; f < 4; f++)
                fn(g_scratch, g_cfg.base_w, g_cfg.base_h, 0, g_cfg.base_h, f, &p);
        }
    }
    auto flush = reinterpret_cast<void(*)()>(GetProcAddress(hTrain, "flush_profile"));
    if (flush) flush();
    FreeLibrary(hTrain);
    int gcda = CountGcdaFiles(g_genDir);
    char ph[200];
    snprintf(ph, sizeof(ph), "%s pgo train: raymarch0 trace %df @%dx%d + coverage, gcda=%d",
             Timestamp().c_str(), traceFrames, runW, runH, gcda);
    g_state.history.push_back(ph);
    return gcda > 0;
}

static void RunCompilation(bool fresh) {
    auto candidates = BuildCandidateSet(g_state, fresh);
    for (int e = 0; e < EFFECT_COUNT; e++)
        for (int i = 0; i < VARIANT_COUNT; i++)
            g_desc[e][i] = candidates[e * VARIANT_COUNT + i];

    // zero_start: begin with the baseline tier only and unlock one more per pass.
    const int toolLimit = g_cfg.zero_start ? std::min(TOOL_COUNT, 1 + g_state.level)
                                          : TOOL_COUNT;
    if (g_cfg.zero_start) {
        char zh[160];
        snprintf(zh, sizeof(zh), "%s zero start: %d/%d toolchain available at level %d",
                 Timestamp().c_str(), toolLimit, TOOL_COUNT, g_state.level);
        g_state.history.push_back(zh);
    }

    std::wstring compiler = FindCompiler();
    std::wstring clang = FindClang();
    std::wstring rustc = FindRustc();
    std::string srcPath = g_genDir + "kernels_gen.cpp";
    std::string rustPath = g_genDir + "rust_kernel.rs";
    int compiledTools = 0;

    if (!compiler.empty()) {
        SetStatus(fresh ? "ХОЛОДНАЯ КОМПИЛЯЦИЯ: генерация исходного кода ядер..." :
                          "НОВЫЙ ПРОХОД КОМПИЛЯЦИИ: генерация вариантов...");
        std::ofstream src(srcPath, std::ios::binary);
        src << KernelSource(candidates);
        src.close();
        std::ofstream rsrc(rustPath, std::ios::binary);
        rsrc << RUST_KERNEL_SOURCE;
        rsrc.close();
        for (int t = 0; t < toolLimit; t++) {
            std::string dllPath = g_genDir + "kernels_" + TOOL_NAMES[t] + ".dll";
            std::string logPath = g_genDir + "build_" + TOOL_NAMES[t] + ".log";
            bool ok = false;
            if (t <= 2) {
                SetStatus(std::string("КОМПИЛЯЦИЯ ") + TOOL_NAMES[t] + ": g++ " + TOOL_FLAGS[t]);
                ok = CompileDll(compiler, srcPath, dllPath, logPath, TOOL_FLAGS[t]);
            } else if ((t == 3 || t == 7) && !clang.empty()) {
                SetStatus(std::string("КОМПИЛЯЦИЯ ") + TOOL_NAMES[t] + ": clang++ " + TOOL_FLAGS[t]);
                ok = CompileDll(clang, srcPath, dllPath, logPath, TOOL_FLAGS[t]);
            } else if (t == 4 && !rustc.empty()) {
                SetStatus(std::string("КОМПИЛЯЦИЯ ") + TOOL_NAMES[t] + ": rustc " + TOOL_FLAGS[t]);
                ok = CompileRust(rustc, rustPath, dllPath, logPath);
            } else if (t == 5 || t == 8 || t == 9 || t == 10 || t == 11) {
                SetStatus(std::string("КОМПИЛЯЦИЯ ") + TOOL_NAMES[t] + ": g++ " + TOOL_FLAGS[t]);
                ok = CompileDll(compiler, srcPath, dllPath, logPath, TOOL_FLAGS[t]);
            } else if (t == 6) {
                SetStatus("PGO: инструментированная сборка и обучение профиля...");
                ok = TrainPgoProfile(compiler, srcPath);
                if (ok) {
                    SetStatus("КОМПИЛЯЦИЯ pgo: g++ -fprofile-use ...");
                    const std::string useFlags =
                        "-O3 -march=native -ffast-math -fprofile-use -fprofile-correction";
                    ok = CompileDll(compiler, srcPath, dllPath, logPath, useFlags) &&
                         !LogContains(logPath, "profile count data file not found");
                }
            }
            if (ok && LoadVariantFunctions(t, dllPath, t == 4)) compiledTools++;
        }
        // A tool whose DLL never loaded falls back to the primary kernels.
        // A partially loaded tool (Rust: raymarch only) keeps its nulls so it
        // is benchmarked only where it really has code.
        for (int t = 1; t < toolLimit; t++)
            if (!g_dll[t]) {
                g_state.history.push_back(Timestamp() + " tool " + TOOL_NAMES[t] +
                                          " failed to build: using O3 kernels");
                for (int e = 0; e < EFFECT_COUNT; e++)
                    for (int i = 0; i < VARIANT_COUNT; i++) {
                        g_fn[t][e][i] = g_fn[0][e][i];
                        g_variantHashes[t][e][i] = g_variantHashes[0][e][i];
                    }
            }
        bool primaryMissing = false;
        for (int e = 0; e < EFFECT_COUNT && !primaryMissing; e++)
            for (int i = 0; i < VARIANT_COUNT && !primaryMissing; i++)
                if (!g_fn[0][e][i]) primaryMissing = true;
        if (primaryMissing) LoadBuiltins();
    } else {
        SetStatus("КОМПИЛЯТОР НЕ НАЙДЕН: встроенные эталонные ядра");
        LoadBuiltins();
    }
    g_compileNote = compiledTools > 0 ? "runtime-compiled x" + std::to_string(compiledTools)
                                      : "fallback/builtin";

    SetStatus("БЕНЧМАРК: 7 toolchain x 4 варианта на эффект...");
    int w = g_cfg.base_w, h = g_cfg.base_h;
    int reps = 120;
    double candMs[TOOL_COUNT][EFFECT_COUNT][VARIANT_COUNT] = {};
    double best[EFFECT_COUNT] = {1e30, 1e30, 1e30, 1e30};
    int bestIdx[EFFECT_COUNT] = {0, 0, 0, 0};
    int bestTool[EFFECT_COUNT] = {0, 0, 0, 0};
    uint64_t refHash[TOOL_COUNT][EFFECT_COUNT] = {};
    for (int t = 0; t < TOOL_COUNT; t++)
        for (int e = 0; e < EFFECT_COUNT; e++)
            for (int i = 0; i < VARIANT_COUNT; i++) candMs[t][e][i] = 1e30;

    // Two interleaved sweeps: later toolchains are not penalized by thermal
    // drift or background load that would hit them first in a single sweep.
    for (int sweep = 0; sweep < 2; sweep++) {
        for (int t = 0; t < toolLimit; t++) {
            for (int e = 0; e < EFFECT_COUNT; e++) {
                KParams p = MakeParams(e, 0);
                int repsHere = (e == 3) ? 8 : reps;
                for (int i = 0; i < VARIANT_COUNT; i++) {
                    if (!g_fn[t][e][i]) continue;
                    BenchResult br = Benchmark(g_fn[t][e][i], g_scratch, w, h, 1, p, repsHere);
                    if (refHash[t][e] == 0) refHash[t][e] = br.hash;
                    if (br.hash != refHash[t][e]) { candMs[t][e][i] = 1e30; continue; }
                    candMs[t][e][i] = std::min(candMs[t][e][i], br.ms);
                }
            }
        }
    }
    for (int t = 0; t < toolLimit; t++)
        for (int e = 0; e < EFFECT_COUNT; e++)
            for (int i = 0; i < VARIANT_COUNT; i++)
                if (candMs[t][e][i] < best[e]) {
                    best[e] = candMs[t][e][i];
                    bestIdx[e] = i;
                    bestTool[e] = t;
                }
    for (int e = 0; e < EFFECT_COUNT; e++) {
        g_champ[e] = bestIdx[e];
        g_tool[e] = bestTool[e];
        char mb[320];
        int n = snprintf(mb, sizeof(mb), "%s bench %s:", Timestamp().c_str(), KERNEL_NAMES[e]);
        for (int t = 0; t < toolLimit; t++) {
            double bv = 1e30;
            for (int i = 0; i < VARIANT_COUNT; i++) bv = std::min(bv, candMs[t][e][i]);
            if (bv >= 1e29)
                n += snprintf(mb + n, sizeof(mb) - n, " %s=-", TOOL_NAMES[t]);
            else
                n += snprintf(mb + n, sizeof(mb) - n, " %s=%.3f", TOOL_NAMES[t], bv);
        }
        g_state.history.push_back(mb);
    }

    if (fresh) {
        for (int e = 0; e < EFFECT_COUNT; e++) {
            g_state.best_ms[e] = best[e];
            g_state.champ[e] = g_desc[e][g_champ[e]];
            g_state.champTool[e] = g_tool[e];
        }
        g_compileNote = "cold pass / 3 toolchains";
        g_state.frames_since_pass = 0;
        g_state.sessions_since_pass = 0;
        g_state.history.push_back(Timestamp() + " cold: baseline compiled and measured");
    } else if (g_state.pending) {
        g_state.level++;
        int oldScale = g_state.scale_pct;
        int prevScale = oldScale;
        if (g_state.last_drop_pct < 15.0 && g_state.last_p95_ms > 0.0 &&
            g_state.last_p95_ms <= g_cfg.frame_ms * 1.4) prevScale += 10;
        else if (g_state.last_drop_pct > 30.0 ||
                 g_state.last_p95_ms > g_cfg.frame_ms * 2.5) prevScale -= 10;
        g_state.scale_pct = std::clamp(prevScale, 60, 150);
        char sh[160];
        snprintf(sh, sizeof(sh), "%s pass=%d scale %d%% -> %d%% (p95=%.2fms drops=%.1f%%)",
                 Timestamp().c_str(), g_state.level, oldScale,
                 g_state.scale_pct, g_state.last_p95_ms, g_state.last_drop_pct);
        g_state.history.push_back(sh);
        int accepted = 0, rolled = 0;
        for (int e = 0; e < EFFECT_COUNT; e++) {
            int ctrlTool = g_state.champTool[e];
            double old = g_state.best_ms[e] > 0 ? g_state.best_ms[e] : candMs[ctrlTool][e][0];
            double control = candMs[ctrlTool][e][0];
            double mutant = 1e30;
            int mutantTool = ctrlTool, mutantIdx = 0;
            for (int t = 0; t < TOOL_COUNT; t++)
                for (int i = 0; i < VARIANT_COUNT; i++) {
                    if (t == ctrlTool && i == 0) continue;
                    if (candMs[t][e][i] < mutant) {
                        mutant = candMs[t][e][i];
                        mutantTool = t;
                        mutantIdx = i;
                    }
                }
            // Search includes compiler flags. Require a real >=1.5% gain over control.
            bool improved = mutant < control * ACCEPT_RATIO && mutant < old * 1.02;
            bool regressed = control > old * 1.15;
            int chosenTool = improved ? mutantTool : ctrlTool;
            int chosenIdx = improved ? mutantIdx : 0;
            double chosenMs = improved ? mutant : (regressed ? old : std::min(old, control));
            g_champ[e] = chosenIdx;
            g_tool[e] = chosenTool;
            g_state.best_ms[e] = chosenMs;
            g_state.champ[e] = g_desc[e][chosenIdx];
            g_state.champTool[e] = chosenTool;
            if (improved) accepted++;
            if (regressed) rolled++;
            char hb[360];
            snprintf(hb, sizeof(hb), "%s pass=%d effect=%s old=%.3f control=%s:%.3f best_mutant=%s:%.3f new=%.3f mode=%d unroll=%d %s",
                     Timestamp().c_str(), g_state.level, KERNEL_NAMES[e], old,
                     TOOL_NAMES[ctrlTool], control, TOOL_NAMES[mutantTool], mutant, chosenMs,
                     g_desc[e][chosenIdx].mode, g_desc[e][chosenIdx].unroll,
                     improved ? "ACCEPTED" : regressed ? "ROLLBACK" : "KEPT");
            g_state.history.push_back(hb);
        }
        g_compileNote = "pass " + std::to_string(g_state.level) + ": " +
                        std::to_string(accepted) + " accepted, " + std::to_string(rolled) + " rollback";
        g_state.pending = 0;
        g_state.frames_since_pass = 0;
        g_state.sessions_since_pass = 0;
    } else {
        // no recompile requested: run the persisted champion, never rewrite its baseline
        for (int e = 0; e < EFFECT_COUNT; e++) {
            g_tool[e] = g_state.champTool[e];
            g_champ[e] = 0;
            for (int i = 0; i < VARIANT_COUNT; i++)
                if (g_desc[e][i].mode == g_state.champ[e].mode &&
                    g_desc[e][i].unroll == g_state.champ[e].unroll) { g_champ[e] = i; break; }
            g_state.champ[e] = g_desc[e][g_champ[e]];
        }
        g_compileNote = "profile reused";
    }
    g_state.fingerprint = g_hw.fingerprint;
    g_state.threads = g_cfg.threads;
    for (int e = 0; e < EFFECT_COUNT; e++)
        if (g_state.champ[e].unroll < 1) g_state.champ[e] = g_desc[e][g_champ[e]];
    SaveState(g_dir + "optimizer_state.txt", g_state);

    // Real-trace p95 comparison of the fast / LTO / PGO builds on the raymarch
    // champion at the working buffer scale. Rows land in telemetry_log.csv.
    {
        int runW = std::max(64, g_cfg.base_w * g_state.scale_pct / 100);
        int runH = std::max(36, g_cfg.base_h * g_state.scale_pct / 100);
        const int traceFrames = 90;
        int tools[] = {2, 5, 6};
        for (int t : tools) {
            RenderFn fn = g_fn[t][3][g_champ[3]];
            if (!fn) continue;
            double avg = 0, cpu = 0, drop = 0;
            double p95 = MeasureTraceP95(fn, runW, runH, traceFrames, avg, cpu, drop);
            PROCESS_MEMORY_COUNTERS pmc{};
            GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc));
            AppendToolCompareRow(t, 3, traceFrames, avg, p95, cpu,
                                 pmc.WorkingSetSize / (1024.0 * 1024.0), drop);
            char th[200];
            snprintf(th, sizeof(th), "%s trace raymarch %s @%d%%: avg=%.3fms p95=%.3fms drops=%.1f%%",
                     Timestamp().c_str(), TOOL_NAMES[t], g_state.scale_pct, avg, p95, drop);
            g_state.history.push_back(th);
        }
        SaveState(g_dir + "optimizer_state.txt", g_state);
    }
    SetStatus("ГОТОВО: запуск демки");
}

// ----------------------------------------------------------------------------
// main frame
// ----------------------------------------------------------------------------

static void RenderFrame(int64_t frameStart) {
    int64_t rt0 = NowTicks();
    uint64_t elapsed = GetTickCount64() - g_startMs;
    int effect = g_effect;
    int frameInEffect = (int)(elapsed * 60 / 1000);

    KParams p = MakeParams(effect, frameInEffect);
    RenderFn fn = g_fn[g_tool[effect]][effect][g_champ[effect]];
    if (!fn) fn = g_fn[0][effect][g_champ[effect]]; // stale profile from a missing toolchain
    RenderRows(fn, (uint32_t*)g_bits, g_bufW, g_bufH, frameInEffect, &p, g_cfg.threads);
    int64_t rt1 = NowTicks();

    HDC dc = g_hdcBack;
    SetStretchBltMode(dc, COLORONCOLOR);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = g_bufW; bi.bmiHeader.biHeight = -g_bufH; bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    StretchDIBits(dc, 0, 0, g_cw, g_ch, 0, 0, g_bufW, g_bufH,
                  g_bits, &bi, DIB_RGB_COLORS, SRCCOPY);

    int64_t t1 = NowTicks();
    g_renderMs = TicksToMs(rt1 - rt0);
    double total = TicksToMs(t1 - frameStart);
    if (g_totalMs > 0) g_totalMs = g_totalMs * 0.9 + total * 0.1;
    else g_totalMs = total;
    double instFps = total > 0 ? 1000.0 / total : 0.0;
    g_fps = g_fps * 0.9 + instFps * 0.1;
    g_fpsAvg = g_frames ? (g_fpsAvg * g_frames + instFps) / (g_frames + 1) : instFps;
    g_graph[g_graphPos] = total;
    g_graphPos = (g_graphPos + 1) % g_graph.size();
    if (total > g_cfg.frame_ms) g_drops++;
    g_worstMs = std::max(g_worstMs, total);

    g_tel.frames++;
    g_tel.sumRender += g_renderMs;
    g_tel.sumTotal += total;
    g_tel.effFrames[effect]++;
    g_tel.effSum[effect] += g_renderMs;
    g_tel.effWorst[effect] = std::max(g_tel.effWorst[effect], g_renderMs);
    if (total > g_tel.worst) g_tel.worst = total;
    if (total > g_cfg.frame_ms) g_tel.drops++;

    if ((g_frames & 31) == 0) {
        int hot = 0;
        for (int e = 1; e < EFFECT_COUNT; e++)
            if (g_tel.effSum[e] / std::max<uint64_t>(1, g_tel.effFrames[e]) >
                g_tel.effSum[hot] / std::max<uint64_t>(1, g_tel.effFrames[hot])) hot = e;
        char hb[128];
        snprintf(hb, sizeof(hb), "%s %.2f ms", EFFECT_NAMES[hot],
                 g_tel.effSum[hot] / std::max<uint64_t>(1, g_tel.effFrames[hot]));
        g_hotNote = hb;
    }
    if ((g_frames & 15) == 0) UpdateCpuMemory();

    DrawHud(dc, effect, frameInEffect);
    HDC win = GetDC(g_hwnd);
    PaintToWindow(win);
    ReleaseDC(g_hwnd, win);
    g_frames++;
}

// ----------------------------------------------------------------------------
// window procedure
// ----------------------------------------------------------------------------

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        g_hwnd = hwnd;
        g_font = CreateFontW(-16, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
        g_fontBig = CreateFontW(-22, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
        if (!g_font) g_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        if (!g_fontBig) g_fontBig = g_font;
        ResizeBackbuffer(960, 540);
        return 0;
    case WM_SIZE: {
        int w = LOWORD(lp), h = HIWORD(lp);
        if (w > 0 && h > 0) ResizeBackbuffer(w, h);
        return 0;
    }
    case WM_PAINT: {
        if (!g_ready) {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT r;
            GetClientRect(hwnd, &r);
            FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
            SelectObject(dc, g_font ? g_font : (HFONT)GetStockObject(DEFAULT_GUI_FONT));
            SetTextColor(dc, RGB(110, 230, 200));
            SetBkMode(dc, TRANSPARENT);
            std::wstring s = Utf8ToWide(g_status);
            TextOutW(dc, 40, r.bottom / 2 - 20, s.c_str(), (int)s.size());
            TextOutW(dc, 40, r.bottom / 2 + 10, L"ADAPTIVE COMPILATION SYSTEM / boot sequence", 47);
            EndPaint(hwnd, &ps);
        } else {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            PaintToWindow(dc);
            EndPaint(hwnd, &ps);
        }
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == 'R') { FinishSession(true); g_running = false; PostQuitMessage(0); return 0; }
        if (wp == VK_ESCAPE) { FinishSession(false); g_running = false; PostQuitMessage(0); return 0; }
        if (wp == VK_SPACE) { g_effect = (g_effect + 1) % EFFECT_COUNT; g_startMs = GetTickCount64(); return 0; }
        return 0;
    case WM_CLOSE:
        FinishSession(false);
        g_running = false;
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int) {
    QueryPerformanceFrequency(&g_qpcFreq);
    g_dir = ExeDir();
    g_genDir = g_dir + "generated" + "\\";
    EnsureDir(g_genDir);
    // Relative PGO paths are resolved against the process cwd for both the
    // compiler child processes and the in-process training run.
    SetCurrentDirectoryA(g_dir.c_str());
    InitTables();

    g_cfg = LoadConfig(g_dir + "demo_budget.ini");
    g_hw = DetectHardware();
    ApplyBudget(g_cfg, g_hw);

    bool fresh = false;
    g_state = LoadState(g_dir + "optimizer_state.txt", g_hw, fresh);
    g_state.fingerprint = g_hw.fingerprint;

    WNDCLASSW wc{};
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(nullptr, reinterpret_cast<LPCWSTR>(IDI_APPLICATION));
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.hbrBackground = CreateSolidBrush(RGB(4, 6, 12));
    wc.lpszClassName = L"AdaptiveCompilationDemo";
    if (!RegisterClassW(&wc)) return 1;

    g_hwnd = CreateWindowExW(0, L"AdaptiveCompilationDemo",
        L"ADAPTIVE COMPILATION SYSTEM — self-compiling demoscene demo",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 976, 580,
        nullptr, nullptr, hInst, nullptr);
    if (!g_hwnd) return 2;
    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);

    SetStatus("Старт: анализ аппаратного обеспечения...");
    CreateScratch(g_cfg.base_w, g_cfg.base_h);
    RunCompilation(fresh);
    int runW = std::max(64, g_cfg.base_w * g_state.scale_pct / 100);
    int runH = std::max(36, g_cfg.base_h * g_state.scale_pct / 100);
    CreateFrameBuffers(runW, runH);

    g_ready = true;
    SetStatus("RUN");
    g_startMs = GetTickCount64();
    int64_t last = NowTicks();
    MSG msg;
    while (g_running) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { g_running = false; break; }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!g_running) break;
        int64_t now = NowTicks();
        RenderFrame(now);
        last = now;
        Sleep(0);
    }
    (void)last;

    for (int t = 0; t < TOOL_COUNT; t++)
        if (g_dll[t]) FreeLibrary(g_dll[t]);
    if (g_font) DeleteObject(g_font);
    if (g_fontBig) DeleteObject(g_fontBig);
    if (g_hdcFrame) DeleteDC(g_hdcFrame);
    if (g_hbmpFrame) DeleteObject(g_hbmpFrame);
    if (g_hdcBack) DeleteDC(g_hdcBack);
    if (g_hbmpBack) DeleteObject(g_hbmpBack);
    delete[] g_scratch;
    return 0;
}

