#pragma once
#include <cstdint>
#include <cstring>
#include <cmath>

#define PPC_INLINE __attribute__((always_inline)) inline

#if defined(_MSC_VER)
#error "Sheikah Recomp is built with GCC/Clang (MSYS2 UCRT64 on Windows)."
#endif

#if defined(PPC_SEPARATE_GAME) && !defined(PPC_RUNTIME)
#define PPC_LOCAL __attribute__((visibility("hidden")))
#else
#define PPC_LOCAL
#endif

#ifdef PPC_DYNAMIC_GUEST_MEM
extern uint8_t* g_mem;
#else
#define PPC_GUEST_BASE 0x100000000000ull
#define g_mem ((uint8_t*)PPC_GUEST_BASE)
#endif

struct PPCPair { double ps0, ps1; };

struct PPCContext {
    uint32_t r[32];
    PPCPair  f[32];
    uint8_t  crb[32];
    uint32_t lr, ctr;
    uint8_t  so, ov, ca, xer_bc;
    uint32_t fpscr;
    uint32_t gqr[8];
    uint32_t msr;
    uint32_t reserve_addr, reserve_val;
    uint32_t thread;
    uint32_t core;

    PPC_INLINE void cr0(int32_t v) {
        crb[0] = v < 0; crb[1] = v > 0; crb[2] = v == 0; crb[3] = so;
    }
    PPC_INLINE void cr1() {
        crb[4] = (fpscr >> 31) & 1; crb[5] = (fpscr >> 30) & 1;
        crb[6] = (fpscr >> 29) & 1; crb[7] = (fpscr >> 28) & 1;
    }
    PPC_INLINE void cmp_s(int f, int32_t a, int32_t b) {
        crb[f * 4] = a < b; crb[f * 4 + 1] = a > b; crb[f * 4 + 2] = a == b; crb[f * 4 + 3] = so;
    }
    PPC_INLINE void cmp_u(int f, uint32_t a, uint32_t b) {
        crb[f * 4] = a < b; crb[f * 4 + 1] = a > b; crb[f * 4 + 2] = a == b; crb[f * 4 + 3] = so;
    }
    PPC_INLINE void fcmp(int f, double a, double b) {
        bool un = std::isnan(a) || std::isnan(b);
        crb[f * 4] = !un && a < b; crb[f * 4 + 1] = !un && a > b;
        crb[f * 4 + 2] = !un && a == b; crb[f * 4 + 3] = un;
        fpscr = (fpscr & ~0xF000u) | ((uint32_t)crb[f * 4] << 15) | ((uint32_t)crb[f * 4 + 1] << 14) |
                ((uint32_t)crb[f * 4 + 2] << 13) | ((uint32_t)un << 12);
    }
    inline uint32_t get_cr() const {
        uint32_t v = 0;
        for (int i = 0; i < 32; i++) v |= (uint32_t)(crb[i] & 1) << (31 - i);
        return v;
    }
    inline void set_cr(uint32_t v, uint32_t crm) {
        for (int f = 0; f < 8; f++)
            if (crm & (0x80u >> f))
                for (int b = 0; b < 4; b++) crb[f * 4 + b] = (v >> (31 - (f * 4 + b))) & 1;
    }
    inline uint32_t get_xer() const {
        return ((uint32_t)so << 31) | ((uint32_t)ov << 30) | ((uint32_t)ca << 29) | xer_bc;
    }
    inline void set_xer(uint32_t v) {
        so = (v >> 31) & 1; ov = (v >> 30) & 1; ca = (v >> 29) & 1; xer_bc = v & 0x7F;
    }
    inline void set_fpscr(uint32_t v, uint32_t fm) {
        for (int i = 0; i < 8; i++)
            if (fm & (0x80u >> i)) {
                uint32_t m = 0xF0000000u >> (i * 4);
                fpscr = (fpscr & ~m) | (v & m);
            }
    }
    inline void mcrfs(int d, int s) {
        int sh = 28 - 4 * s;
        uint32_t v = (fpscr >> sh) & 0xF;
        for (int b = 0; b < 4; b++) crb[d * 4 + b] = (v >> (3 - b)) & 1;
    }
};

#define PPC_FUNC(name) PPC_LOCAL void name(PPCContext& __restrict ctx)
typedef void (*PPCFunc)(PPCContext&);

constexpr uint32_t kPPCCodeBase = 0x02000000u, kPPCCodeLimit = 0x10000000u;
constexpr uint32_t kPPCPatchedSize = (kPPCCodeLimit - kPPCCodeBase) / 32;
#if defined(PPC_SEPARATE_GAME) && defined(PPC_RUNTIME)
#define g_ppc_patched (g_ppc_game->patched)
#else
PPC_LOCAL extern uint8_t g_ppc_patched[kPPCPatchedSize];
#endif
void ppc_run_patched(PPCContext& ctx, uint32_t addr);
#define PPC_PATCHED(addr) (g_ppc_patched[((addr) - kPPCCodeBase) >> 5] & (1u << ((((addr) - kPPCCodeBase) >> 2) & 7)))
#define PPC_ENTRY(addr) if (PPC_PATCHED(addr)) [[unlikely]] { ppc_run_patched(ctx, addr); return; }

struct PPCFuncEntry { uint32_t addr; PPCFunc fn; };
struct PPCImportEntry { const char* lib; const char* name; uint32_t addr; uint32_t is_data; };

constexpr uint32_t kPPCGameLayout = 1;
struct PPCGame {
    uint32_t layout, context_size;
    const PPCFuncEntry* funcs;
    const PPCImportEntry* imports;
    const uint32_t* slot_addrs;
    uint8_t* slot_on;
    uint8_t* patched;
    const char* rpx_sha256;
    uint32_t func_count, import_count, slot_count, entry;
};
#if defined(PPC_SEPARATE_GAME) && defined(PPC_RUNTIME)
extern const PPCGame* g_ppc_game;
#define g_ppc_funcs (g_ppc_game->funcs)
#define g_ppc_func_count (g_ppc_game->func_count)
#define g_ppc_imports (g_ppc_game->imports)
#define g_ppc_import_count (g_ppc_game->import_count)
#define g_ppc_entry (g_ppc_game->entry)
#define g_ppc_rpx_sha256 (g_ppc_game->rpx_sha256)
#define g_ppc_slot_on (g_ppc_game->slot_on)
#define g_ppc_slot_addrs (g_ppc_game->slot_addrs)
#define g_ppc_slot_count (g_ppc_game->slot_count)
#else
PPC_LOCAL extern const PPCFuncEntry g_ppc_funcs[];
PPC_LOCAL extern const uint32_t g_ppc_func_count;
PPC_LOCAL extern const PPCImportEntry g_ppc_imports[];
PPC_LOCAL extern const uint32_t g_ppc_import_count;
PPC_LOCAL extern const uint32_t g_ppc_entry;
PPC_LOCAL extern const char g_ppc_rpx_sha256[];
PPC_LOCAL extern uint8_t g_ppc_slot_on[];
PPC_LOCAL extern const uint32_t g_ppc_slot_addrs[];
PPC_LOCAL extern const uint32_t g_ppc_slot_count;
#endif

static PPC_INLINE uint8_t  rd8(uint32_t a)  { return g_mem[a]; }
static PPC_INLINE uint16_t rd16(uint32_t a) { uint16_t v; memcpy(&v, g_mem + a, 2); return __builtin_bswap16(v); }
static PPC_INLINE uint32_t rd32(uint32_t a) { uint32_t v; memcpy(&v, g_mem + a, 4); return __builtin_bswap32(v); }
static PPC_INLINE uint64_t rd64(uint32_t a) { uint64_t v; memcpy(&v, g_mem + a, 8); return __builtin_bswap64(v); }
static PPC_INLINE void wr8(uint32_t a, uint8_t v)   { g_mem[a] = v; }
static PPC_INLINE void wr16(uint32_t a, uint16_t v) { v = __builtin_bswap16(v); memcpy(g_mem + a, &v, 2); }
static PPC_INLINE void wr32(uint32_t a, uint32_t v) { v = __builtin_bswap32(v); memcpy(g_mem + a, &v, 4); }
static PPC_INLINE void wr64(uint32_t a, uint64_t v) { v = __builtin_bswap64(v); memcpy(g_mem + a, &v, 8); }

static PPC_INLINE uint64_t f64bits(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
static PPC_INLINE double   bitsf64(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }
static PPC_INLINE float    rdf32(uint32_t a) { uint32_t u = rd32(a); float f; memcpy(&f, &u, 4); return f; }
static PPC_INLINE double   rdf64(uint32_t a) { return bitsf64(rd64(a)); }
static PPC_INLINE void     wrf32(uint32_t a, float f) { uint32_t u; memcpy(&u, &f, 4); wr32(a, u); }
static PPC_INLINE void     wrf64(uint32_t a, double d) { wr64(a, f64bits(d)); }
static PPC_INLINE double rdf32d(uint32_t a) {
    uint32_t u = rd32(a);
    if (__builtin_expect((u & 0x7F800000u) == 0x7F800000u && (u & 0x007FFFFFu), 0))
        return bitsf64(((uint64_t)(u >> 31) << 63) | (0x7FFull << 52) | ((uint64_t)(u & 0x007FFFFFu) << 29));
    float f; memcpy(&f, &u, 4); return (double)f;
}
static PPC_INLINE void wrf32d(uint32_t a, double d) {
    uint64_t b = f64bits(d);
    uint32_t e = (uint32_t)(b >> 52) & 0x7FF;
    uint32_t w;
    if (__builtin_expect(e > 896 || (b << 1) == 0 || e < 874, 1))
        w = (uint32_t)(b >> 32 & 0xC0000000u) | (uint32_t)(b >> 29 & 0x3FFFFFFFu);
    else {
        uint64_t m = (b & 0x000FFFFFFFFFFFFFull) | (1ull << 52);
        w = (uint32_t)(b >> 63) << 31 | (uint32_t)(m >> (29 + 897 - e));
    }
    wr32(a, w);
}

static PPC_INLINE double ppc_widen(float f) {
    if (__builtin_expect(f != f, 0)) {
        uint32_t u; memcpy(&u, &f, 4);
        return bitsf64(((uint64_t)(u >> 31) << 63) | (0x7FFull << 52) | ((uint64_t)(u & 0x007FFFFFu) << 29));
    }
    return (double)f;
}
static PPC_INLINE void ppc_stfs(uint32_t a, double d) {
    float f = (float)d;
    if (__builtin_expect(f != f || (f == 0 && d != 0), 0)) wrf32d(a, d);
    else wrf32(a, f);
}
static PPC_INLINE float ppc_ftz(float f) { return __builtin_fabsf(f) < 1.17549435e-38f ? __builtin_copysignf(0.0f, f) : f; }

double ppc_fres(double x);
double ppc_frsqrte(double x);
static PPC_INLINE double round25(double d) {
    constexpr uint64_t kDropped = (1ull << 28) - 1;
    return bitsf64((f64bits(d) + (1ull << 27)) & ~kDropped);
}
static PPC_INLINE double ftz_single(double d) {
    float f = (float)d;
    if (std::fpclassify(f) == FP_SUBNORMAL) f = std::copysign(0.0f, f);
    return f;
}

static PPC_INLINE uint32_t rotl32(uint32_t v, uint32_t s) { s &= 31; return s ? (v << s) | (v >> (32 - s)) : v; }

static PPC_INLINE uint32_t ppc_divw(uint32_t a, uint32_t b) {
    int32_t sa = (int32_t)a, sb = (int32_t)b;
    if (sb == 0 || (sa == INT32_MIN && sb == -1)) return sa < 0 ? 0xFFFFFFFFu : 0u;
    return (uint32_t)(sa / sb);
}
static PPC_INLINE uint32_t ppc_sraw(PPCContext& ctx, uint32_t v, uint32_t sh) {
    int32_t s = (int32_t)v;
    if (sh > 31) { ctx.ca = s < 0; return s < 0 ? 0xFFFFFFFFu : 0u; }
    uint32_t r = (uint32_t)(s >> sh);
    ctx.ca = (s < 0) && sh && (v & ((1u << sh) - 1));
    return r;
}
void ppc_flush_line(uint32_t ea);
static PPC_INLINE void ppc_dcbz(uint32_t ea) { memset(g_mem + (ea & ~31u), 0, 32); }

void ppc_call_indirect(PPCContext& ctx, uint32_t addr);
void ppc_call_indirect_cached(PPCContext& ctx, uint32_t addr, uint64_t* cache);
#ifdef PPC_SEPARATE_GAME
#define PPC_NEAR ((uintptr_t)g_ppc_patched)
#else
#define PPC_NEAR ((uintptr_t)&ppc_call_indirect)
#endif
static PPC_INLINE void ppc_call_cached(PPCContext& ctx, uint32_t addr, uint64_t* cache) {
    const uint64_t v0 = __atomic_load_n(&cache[0], __ATOMIC_RELAXED);
    if ((uint32_t)(v0 >> 32) == addr && (uint32_t)v0) [[likely]] {
        ((PPCFunc)(PPC_NEAR + (intptr_t)(int32_t)(uint32_t)v0))(ctx);
        return;
    }
    const uint64_t v1 = __atomic_load_n(&cache[1], __ATOMIC_RELAXED);
    if ((uint32_t)(v1 >> 32) == addr && (uint32_t)v1) {
        ((PPCFunc)(PPC_NEAR + (intptr_t)(int32_t)(uint32_t)v1))(ctx);
        return;
    }
    ppc_call_indirect_cached(ctx, addr, cache);
}
#define PPC_CALL_IC(addr) do { static uint64_t ic_[2]; ppc_call_cached(ctx, (addr), ic_); } while (0)

bool ppc_slot_exec(PPCContext& ctx, uint32_t slot, uint32_t ret = 0);
void ppc_call_import(PPCContext& ctx, uint32_t index);
void ppc_syscall(PPCContext& ctx, uint32_t pc);
void ppc_tw(PPCContext& ctx, uint32_t to, uint32_t a, uint32_t b, uint32_t pc);
void ppc_rfi(PPCContext& ctx);
[[noreturn]] void ppc_unimplemented(PPCContext& ctx, uint32_t pc, uint32_t ins);
uint32_t ppc_mfspr(PPCContext& ctx, uint32_t spr);
void ppc_mtspr(PPCContext& ctx, uint32_t spr, uint32_t v);
uint32_t ppc_mftb(int upper);
static PPC_INLINE void ppc_reread() { __asm__ volatile("" ::: "memory"); }
static PPC_INLINE void ppc_sync() {
#ifdef __aarch64__
    __asm__ volatile("dmb ish" ::: "memory");
#else
    __asm__ volatile("" ::: "memory");
#endif
}
static PPC_INLINE uint32_t ppc_lwarx(PPCContext& ctx, uint32_t ea) {
    const uint32_t v = __builtin_bswap32(__atomic_load_n((uint32_t*)(g_mem + ea), __ATOMIC_ACQUIRE));
    ctx.reserve_addr = ea;
    ctx.reserve_val = v;
    return v;
}
void ppc_stwcx(PPCContext& ctx, uint32_t ea, uint32_t v);
static PPC_INLINE void ppc_lmw(PPCContext& ctx, uint32_t rd, uint32_t ea) {
    for (uint32_t r = rd; r < 32; r++, ea += 4) ctx.r[r] = rd32(ea);
}
static PPC_INLINE void ppc_stmw(PPCContext& ctx, uint32_t rs, uint32_t ea) {
    for (uint32_t r = rs; r < 32; r++, ea += 4) wr32(ea, ctx.r[r]);
}
static PPC_INLINE bool ppc_stwcx_ok(PPCContext& ctx, uint32_t ea, uint32_t v) {
    bool ok = false;
    if (ctx.reserve_addr == ea) {
        uint32_t expect = __builtin_bswap32(ctx.reserve_val), desired = __builtin_bswap32(v);
        ok = __atomic_compare_exchange_n((uint32_t*)(g_mem + ea), &expect, desired, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }
    ctx.reserve_addr = 0xFFFFFFFF;
    return ok;
}
void ppc_lswi(PPCContext& ctx, uint32_t rd, uint32_t ea, uint32_t n);
void ppc_stswi(PPCContext& ctx, uint32_t rs, uint32_t ea, uint32_t n);
double ppc_fctiw(PPCContext& ctx, double v, int truncate);
void ppc_psq_load_q(PPCContext& ctx, uint32_t ea, uint32_t fd, uint32_t w, uint32_t gqr);
void ppc_psq_store_q(PPCContext& ctx, uint32_t ea, uint32_t fs, uint32_t w, uint32_t gqr);
void ppc_psq_load_qs(PPCContext& ctx, uint32_t ea, float* out, uint32_t w, uint32_t gqr);
void ppc_psq_store_qs(PPCContext& ctx, uint32_t ea, double a, double b, uint32_t w, uint32_t gqr);
static PPC_INLINE void ppc_psq_load(PPCContext& ctx, uint32_t ea, uint32_t fd, uint32_t w, uint32_t gqr) {
    if (__builtin_expect(((ctx.gqr[gqr] >> 16) & 7) < 4, 1)) {
        ctx.f[fd].ps0 = rdf32d(ea);
        ctx.f[fd].ps1 = w ? 1.0 : rdf32d(ea + 4);
        return;
    }
    ppc_psq_load_q(ctx, ea, fd, w, gqr);
}
static PPC_INLINE void ppc_psq_store(PPCContext& ctx, uint32_t ea, uint32_t fs, uint32_t w, uint32_t gqr) {
    if (__builtin_expect((ctx.gqr[gqr] & 7) < 4, 1)) {
        wrf32d(ea, ctx.f[fs].ps0);
        if (!w) wrf32d(ea + 4, ctx.f[fs].ps1);
        return;
    }
    ppc_psq_store_q(ctx, ea, fs, w, gqr);
}
static PPC_INLINE float ppc_fmaf(float a, float b, float c) {
#if defined(__FMA__) || defined(__aarch64__)
    return __builtin_fmaf(a, b, c);
#else
    return (float)((double)a * (double)b + (double)c);
#endif
}
static PPC_INLINE double ppc_fma(double a, double b, double c) {
#if defined(__FMA__) || defined(__aarch64__)
    return __builtin_fma(a, b, c);
#else
    return a * b + c;
#endif
}
