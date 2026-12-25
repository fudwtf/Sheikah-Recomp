#include "ppc_context.h"
#include "difftest_state.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <vector>

struct DtCase { uint32_t ins; uint8_t mem, ra, rb; void (*fn)(PPCContext&); };
extern const DtCase g_dt_cases[];
extern const uint32_t g_dt_count;

uint8_t* g_mem;
extern uint8_t* memory_base;

static constexpr uint32_t kBase = 0x10000000u, kSize = 0x01000000u;
static constexpr uint32_t kMemReg = 0x10800000u, kCode = 0x10FFF000u;
static constexpr uint32_t kWin = 0x107E0000u, kWinSize = 0x00040000u;

static std::mt19937_64 rng(42);
static uint32_t r32() { return (uint32_t)rng(); }

static uint32_t rand_gpr() {
    switch (rng() % 8) {
        case 0: { static const uint32_t sp[] = {0, 1, 2, 0xFFFFFFFFu, 0x80000000u, 0x7FFFFFFFu, 31, 32, 0xFFFF, 0x8000}; return sp[rng() % 10]; }
        case 1: return r32() & 0xFF;
        case 2: return r32() & 0xFFFF;
        case 3: return (uint32_t)-(int32_t)(r32() & 0xFFF);
        default: return r32();
    }
}
static double rand_fp(bool single) {
    float f;
    switch (rng() % 10) {
        case 0: {
            static const float sp[] = {0.f, -0.f, 1.f, -1.f, INFINITY, -INFINITY, NAN, 1.17549435e-38f, 3.40282347e+38f, 1e-40f, 0.5f, 2.f};
            return sp[rng() % 12];
        }
        case 1: { uint32_t u = r32(); memcpy(&f, &u, 4); return f; }
        case 2: if (!single) return std::ldexp((double)(int64_t)rng() / 9.2e18, (int)(rng() % 200) - 100);
                [[fallthrough]];
        default: return std::ldexp((float)((int32_t)r32()) / 2147483648.0f, (int)(rng() % 40) - 20);
    }
}

static uint64_t bits(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
static double dbl(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }

static bool fp_close(uint64_t a, uint64_t b, double tol) {
    if (a == b) return true;
    double x = dbl(a), y = dbl(b);
    if (std::isnan(x) && std::isnan(y)) return true;
    if (!std::isfinite(x) || !std::isfinite(y)) return false;
    double m = std::max(std::fabs(x), std::fabs(y));
    if (m < 1e-30) return true;
    return std::fabs(x - y) <= tol * m;
}

static bool is_estimate(uint32_t ins) {
    uint32_t op = ins >> 26, xo5 = (ins >> 1) & 31;
    return (op == 59 && xo5 == 24) || (op == 63 && xo5 == 26) || (op == 4 && (xo5 == 24 || xo5 == 26));
}
static bool is_fp_arith(uint32_t ins) {
    uint32_t op = ins >> 26, xo5 = (ins >> 1) & 31;
    if (op == 59) return true;
    if (op == 63) return xo5 >= 18 && xo5 != 23;
    if (op == 4) return xo5 >= 10 && xo5 != 23 && ((ins >> 1) & 0x3F) != 6 && ((ins >> 1) & 0x3F) != 7;
    return false;
}

int main(int argc, char** argv) {
    int iters = argc > 1 ? atoi(argv[1]) : 200;
    std::vector<uint8_t> init(kSize), memA(kSize), memB(kSize);
    for (auto& b : init) b = (uint8_t)rng();
    uint32_t bad_cases = 0, approx_cases = 0;
    for (uint32_t ci = 0; ci < g_dt_count; ci++) {
        const DtCase& c = g_dt_cases[ci];
        int mism = 0, approx = 0;
        std::string first;
        bool fpi = is_fp_arith(c.ins);
        double tol = is_estimate(c.ins) ? 2e-3 : 2e-7;
        for (int it = 0; it < iters && mism < 1; it++) {
            PPCContext ctx{};
            DtState s{};
            bool single = (c.ins >> 26) == 4 || (c.ins >> 26) == 59 || (c.mem & 4);
            for (int i = 0; i < 32; i++) {
                ctx.r[i] = rand_gpr();
                ctx.f[i].ps0 = rand_fp(single);
                ctx.f[i].ps1 = rand_fp(true);
                ctx.crb[i] = rng() & 1;
            }
            if (c.mem & 3) {
                ctx.r[c.ra] = kMemReg + (r32() & 0x3F0);
                if ((c.mem & 3) == 1) ctx.r[c.rb] = r32() & 0xFFF3;
            }
            ctx.ca = rng() & 1; ctx.so = rng() & 1; ctx.ov = rng() & 1;
            ctx.lr = r32(); ctx.ctr = r32();
            for (int i = 0; i < 8; i++) {
                static const uint32_t types[] = {0, 4, 5, 6, 7};
                uint32_t t = types[rng() % 5], sc = (uint32_t)(rng() % 64);
                ctx.gqr[i] = i == 0 ? 0 : (sc << 24) | (t << 16) | (sc << 8) | t;
            }
            ctx.fpscr = 0;
            for (int i = 0; i < 32; i++) {
                s.r[i] = ctx.r[i]; s.f0[i] = bits(ctx.f[i].ps0); s.f1[i] = bits(ctx.f[i].ps1); s.cr[i] = ctx.crb[i];
            }
            s.ca = ctx.ca; s.so = ctx.so; s.ov = ctx.ov; s.lr = ctx.lr; s.ctr = ctx.ctr;
            for (int i = 0; i < 8; i++) s.gqr[i] = ctx.gqr[i];
            s.ip = kCode;
            const DtState before = s;
            memcpy(memA.data() + (kWin - kBase), init.data() + (kWin - kBase), kWinSize);
            memcpy(memB.data() + (kWin - kBase), init.data() + (kWin - kBase), kWinSize);
            uint32_t w = __builtin_bswap32(c.ins);
            memcpy(memB.data() + (kCode - kBase), &w, 4);
            g_mem = memA.data() - kBase;
            memory_base = memB.data() - kBase;

            c.fn(ctx);
            ref_step(&s);

            char buf[512];
            auto fail = [&](const char* what, int idx, uint64_t mine, uint64_t ref, uint64_t was) {
                if (first.empty()) {
                    snprintf(buf, sizeof buf, "%s%d ours=%016llX cemu=%016llX before=%016llX", what, idx,
                             (unsigned long long)mine, (unsigned long long)ref, (unsigned long long)was);
                    first = buf;
                }
                mism++;
            };
            for (int i = 0; i < 32; i++) if (ctx.r[i] != s.r[i]) fail("r", i, ctx.r[i], s.r[i], before.r[i]);
            for (int i = 0; i < 32; i++) if ((ctx.crb[i] & 1) != (s.cr[i] & 1)) fail("crbit", i, ctx.crb[i], s.cr[i], before.cr[i]);
            if (ctx.ca != s.ca) fail("ca", 0, ctx.ca, s.ca, before.ca);
            if (ctx.ov != s.ov) fail("ov", 0, ctx.ov, s.ov, before.ov);
            if (ctx.so != s.so) fail("so", 0, ctx.so, s.so, before.so);
            if (ctx.lr != s.lr) fail("lr", 0, ctx.lr, s.lr, before.lr);
            if (ctx.ctr != s.ctr) fail("ctr", 0, ctx.ctr, s.ctr, before.ctr);
            for (int i = 0; i < 32; i++) {
                uint64_t a0 = bits(ctx.f[i].ps0), a1 = bits(ctx.f[i].ps1);
                if (a0 != s.f0[i]) {
                    if (fpi && fp_close(a0, s.f0[i], tol)) approx++;
                    else if (std::isnan(dbl(a0)) && std::isnan(dbl(s.f0[i]))) {}
                    else fail("f.ps0 ", i, a0, s.f0[i], before.f0[i]);
                }
                if (a1 != s.f1[i]) {
                    if (fpi && fp_close(a1, s.f1[i], tol)) approx++;
                    else if (std::isnan(dbl(a1)) && std::isnan(dbl(s.f1[i]))) {}
                    else fail("f.ps1 ", i, a1, s.f1[i], before.f1[i]);
                }
            }
            if (memcmp(memA.data() + (kWin - kBase), memB.data() + (kWin - kBase), kWinSize)) {
                for (uint32_t o = 0; o < kWinSize; o += 4) {
                    uint32_t x, y;
                    memcpy(&x, memA.data() + (kWin - kBase) + o, 4);
                    memcpy(&y, memB.data() + (kWin - kBase) + o, 4);
                    if (x != y) {
                        uint32_t z; memcpy(&z, init.data() + (kWin - kBase) + o, 4);
                        fail("mem@", (int)(kWin + o), __builtin_bswap32(x), __builtin_bswap32(y), __builtin_bswap32(z));
                        break;
                    }
                }
            }
            if (mism) {
                char st[256];
                snprintf(st, sizeof st, " | r%u=%08X r%u=%08X", (c.ins >> 16) & 31, before.r[(c.ins >> 16) & 31],
                         (c.ins >> 11) & 31, before.r[(c.ins >> 11) & 31]);
                first += st;
            }
        }
        if (mism) {
            bad_cases++;
            printf("MISMATCH %08X (op %u xo %u): %s\n", c.ins, c.ins >> 26, (c.ins >> 1) & 0x3FF, first.c_str());
        } else if (approx) {
            approx_cases++;
        }
    }
    printf("difftest: %u cases, %u mismatching, %u with rounding-level FP differences only\n", g_dt_count,
           bad_cases, approx_cases);
    return bad_cases ? 1 : 0;
}
