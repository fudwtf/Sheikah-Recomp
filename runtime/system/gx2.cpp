#include "core/runtime.h"
#include <algorithm>
#include <chrono>
#include <mutex>
#include <thread>

std::atomic<uint64_t> g_gx2_frames{0};
std::atomic<uint32_t> g_gx2_clear_rgba{0x000000FFu};

namespace {
struct EventCb { uint32_t fn = 0, data = 0; };
std::mutex g_gx2_mtx;
EventCb g_callbacks[8];
std::atomic<uint64_t> g_vsyncs{0};
std::atomic<uint64_t> g_last_flip_ticks{0}, g_last_vsync_ticks{0};
std::once_flag g_vsync_once;

void fire(int type) {
    EventCb cb;
    {
        std::lock_guard lk(g_gx2_mtx);
        cb = g_callbacks[type];
    }
    if (!cb.fn) return;
    static thread_local PPCContext* c = nullptr;
    if (!c) {
        c = new PPCContext{};
        uint32_t stack = sys_alloc(0x8000, 0x100);
        c->r[1] = stack + 0x8000 - 0x20;
        c->r[2] = g_rpx.sda2_base;
        c->r[13] = g_rpx.sda_base;
        c->core = 1;
        c->reserve_addr = 0xFFFFFFFF;
    }
    guest_call(*c, cb.fn, {(uint32_t)type, cb.data});
}

void vsync_loop() {
    auto next = std::chrono::steady_clock::now();
    for (;;) {
        next += std::chrono::microseconds(16667);
        std::this_thread::sleep_until(next);
        g_vsyncs++;
        g_last_vsync_ticks = os_time_ticks();
        fire(2);
    }
}

uint32_t format_bpp(uint32_t fmt) {
    switch (fmt & 0x3F) {
        case 0x01: return 8;
        case 0x02: case 0x05: case 0x07: case 0x08: case 0x0A: case 0x0B: case 0x0C: return 16;
        case 0x0D: case 0x0E: case 0x0F: case 0x10: case 0x11: case 0x12: case 0x13: case 0x16:
        case 0x19: case 0x1A: case 0x1B: case 0x1C: return 32;
        case 0x1D: case 0x1E: case 0x1F: return 64;
        case 0x20: case 0x21: case 0x22: case 0x23: return 128;
        case 0x31: return 64;
        case 0x32: case 0x33: return 128;
        case 0x34: return 64;
        case 0x35: return 128;
        default: return 32;
    }
}
bool format_bc(uint32_t fmt) { uint32_t f = fmt & 0x3F; return f >= 0x31 && f <= 0x35; }
}

HLE_FUNC(gx2, GX2CalcSurfaceSizeAndAlignment) {
    uint32_t s = ARG(0);
    uint32_t dim = rd32(s), w = rd32(s + 4), h = rd32(s + 8), d = std::max<uint32_t>(rd32(s + 0xC), 1);
    uint32_t mips = std::max<uint32_t>(rd32(s + 0x10), 1), fmt = rd32(s + 0x14), aa = rd32(s + 0x18);
    uint32_t tile = rd32(s + 0x30);
    if (tile == 0) { tile = 4; wr32(s + 0x30, tile); }
    bool bc = format_bc(fmt);
    uint32_t bpp = format_bpp(fmt);
    uint32_t samples = 1u << (aa & 3);
    uint32_t layers = (dim == 2 || dim == 6 || dim == 7) ? d : 1;
    uint32_t align = 0x800;
    uint64_t base_size = 0, mip_total = 0;
    uint32_t pitch0 = 0;
    for (uint32_t m = 0; m < mips; m++) {
        uint32_t mw = std::max<uint32_t>(w >> m, 1), mh = std::max<uint32_t>(h >> m, 1);
        uint32_t md = dim == 3 ? std::max<uint32_t>(d >> m, 1) : layers;
        uint32_t ew = bc ? (mw + 3) / 4 : mw, eh = bc ? (mh + 3) / 4 : mh;
        uint32_t pitch = (ew + 31) & ~31u;
        uint32_t height = (eh + 7) & ~7u;
        uint64_t sz = (uint64_t)pitch * height * md * (bpp / 8) * samples;
        sz = (sz + align - 1) & ~(uint64_t)(align - 1);
        if (m == 0) { base_size = sz; pitch0 = pitch; }
        else {
            if (m < 14) wr32(s + 0x40 + (m - 1) * 4, (uint32_t)mip_total);
            mip_total += sz;
        }
    }
    if (mips > 1) wr32(s + 0x40, 0);
    wr32(s + 0x20, (uint32_t)base_size);
    wr32(s + 0x28, (uint32_t)mip_total);
    wr32(s + 0x38, align);
    wr32(s + 0x3C, bc ? pitch0 : pitch0);
}
HLE_FUNC(gx2, GX2CalcTVSize) {
    static const uint32_t dims[][2] = {{0, 0}, {640, 480}, {854, 480}, {1280, 720}, {1280, 720}, {1920, 1080}, {1920, 1080}, {1920, 1080}};
    uint32_t mode = std::min<uint32_t>(ARG(0), 7);
    uint32_t bufs = std::max<uint32_t>(ARG(2), 1);
    if (ARG(3)) wr32(ARG(3), dims[mode][0] * dims[mode][1] * 4 * bufs);
    if (ARG(4)) wr32(ARG(4), 0);
}
HLE_FUNC(gx2, GX2CalcDRCSize) {
    uint32_t bufs = std::max<uint32_t>(ARG(2), 1);
    if (ARG(3)) wr32(ARG(3), 854 * 480 * 4 * bufs);
    if (ARG(4)) wr32(ARG(4), 0);
}
HLE_FUNC(gx2, GX2CalcDepthBufferHiZInfo) {
    uint32_t w = rd32(ARG(0) + 4), h = rd32(ARG(0) + 8);
    if (ARG(1)) wr32(ARG(1), ((w + 63) / 64) * ((h + 63) / 64) * 64 * 64 / 8 + 0x1000);
    if (ARG(2)) wr32(ARG(2), 0x800);
}
HLE_FUNC(gx2, GX2CalcColorBufferAuxInfo) {
    uint32_t w = rd32(ARG(0) + 4), h = rd32(ARG(0) + 8);
    if (ARG(1)) wr32(ARG(1), ((w + 7) / 8) * ((h + 7) / 8) * 16 + 0x1000);
    if (ARG(2)) wr32(ARG(2), 0x800);
}
HLE_FUNC(gx2, GX2CalcFetchShaderSizeEx) { RET((ARG(0) + 4) * 16 + 64); }
HLE_FUNC(gx2, GX2CalcGeometryShaderInputRingBufferSize) { RET(ARG(0) * 4 * 64 * 1024); }
HLE_FUNC(gx2, GX2CalcGeometryShaderOutputRingBufferSize) { RET(ARG(0) * 4 * 64 * 1024); }
HLE_FUNC(gx2, GX2GetVertexShaderGPRs) { RET(64); }
HLE_FUNC(gx2, GX2GetGeometryShaderGPRs) { RET(64); }
HLE_FUNC(gx2, GX2GetPixelShaderGPRs) { RET(64); }
HLE_FUNC(gx2, GX2GetVertexShaderStackEntries) { RET(16); }
HLE_FUNC(gx2, GX2GetGeometryShaderStackEntries) { RET(16); }
HLE_FUNC(gx2, GX2GetPixelShaderStackEntries) { RET(16); }
HLE_FUNC(gx2, GX2TempGetGPUVersion) { RET(2); }

HLE_FUNC(gx2, GX2Init) {
    logf("gx2: GX2Init");
    std::call_once(g_vsync_once, [] { std::thread(vsync_loop).detach(); });
}
HLE_FUNC(gx2, GX2SetEventCallback) {
    std::lock_guard lk(g_gx2_mtx);
    if (ARG(0) < 8) g_callbacks[ARG(0)] = {ARG(1), ARG(2)};
}
HLE_FUNC(gx2, GX2SetSwapInterval) {}
HLE_FUNC(gx2, GX2SwapScanBuffers) {
    uint64_t f = ++g_gx2_frames;
    g_last_flip_ticks = os_time_ticks();
    if (f == 1 || f % 600 == 0) logf("gx2: frame %llu", (unsigned long long)f);
    fire(3);
}
HLE_FUNC(gx2, GX2WaitForVsync) {
    uint64_t v = g_vsyncs;
    while (g_vsyncs == v && !g_quit) std::this_thread::sleep_for(std::chrono::microseconds(500));
}
HLE_FUNC(gx2, GX2GetSwapStatus) {
    uint64_t f = g_gx2_frames;
    if (ARG(0)) wr32(ARG(0), (uint32_t)f);
    if (ARG(1)) wr32(ARG(1), (uint32_t)f);
    if (ARG(2)) wr64(ARG(2), g_last_flip_ticks);
    if (ARG(3)) wr64(ARG(3), g_last_vsync_ticks);
}
HLE_FUNC(gx2, GX2DrawDone) { RET(1); }
HLE_FUNC(gx2, GX2Flush) {}
HLE_FUNC(gx2, GX2GPUTimeToCPUTime) { RET64(ctx, ARG64(ctx, 3)); }
HLE_FUNC(gx2, GX2SampleTopGPUCycle) { wr64(ARG(0), os_time_ticks()); }
HLE_FUNC(gx2, GX2SampleBottomGPUCycle) { wr64(ARG(0), os_time_ticks()); }
HLE_FUNC(gx2, GX2QueryGetOcclusionResult) { if (ARG(1)) wr64(ARG(1), 0); RET(1); }
HLE_FUNC(gx2, GX2ClearColor) {
    auto c = [](double v) { return (uint32_t)std::clamp(v * 255.0 + 0.5, 0.0, 255.0); };
    g_gx2_clear_rgba = c(ctx.f[1].ps0) << 24 | c(ctx.f[2].ps0) << 16 | c(ctx.f[3].ps0) << 8 | c(ctx.f[4].ps0);
}

namespace { thread_local uint32_t t_dl_base = 0, t_dl_size = 0; }
HLE_FUNC(gx2, GX2BeginDisplayListEx) { t_dl_base = ARG(0); t_dl_size = ARG(1); }
HLE_FUNC(gx2, GX2EndDisplayList) { t_dl_base = 0; RET(0); }
HLE_FUNC(gx2, GX2GetCurrentDisplayList) {
    if (ARG(0)) wr32(ARG(0), t_dl_base);
    if (ARG(1)) wr32(ARG(1), t_dl_size);
    RET(t_dl_base != 0);
}
HLE_FUNC(gx2, GX2GetContextStateDisplayList) {
    if (ARG(1)) wr32(ARG(1), 0);
    if (ARG(2)) wr32(ARG(2), 0);
}

#define GX2_NOP(name) HLE_FUNC(gx2, name) { RET(0); }
GX2_NOP(GX2CallDisplayList) GX2_NOP(GX2DirectCallDisplayList) GX2_NOP(GX2CopyDisplayList)
GX2_NOP(GX2PatchDisplayList) GX2_NOP(GX2ClearBuffersEx) GX2_NOP(GX2ClearDepthStencilEx)
GX2_NOP(GX2ConvertDepthBufferToTextureSurface) GX2_NOP(GX2CopyColorBufferToScanBuffer)
GX2_NOP(GX2CopySurface) GX2_NOP(GX2DrawEx) GX2_NOP(GX2DrawIndexedEx) GX2_NOP(GX2DrawIndexedEx2)
GX2_NOP(GX2ExpandAAColorBuffer) GX2_NOP(GX2ExpandDepthBuffer) GX2_NOP(GX2InitColorBufferRegs)
GX2_NOP(GX2InitDepthBufferHiZEnable) GX2_NOP(GX2InitDepthBufferRegs) GX2_NOP(GX2InitFetchShaderEx)
GX2_NOP(GX2InitSampler) GX2_NOP(GX2InitSamplerBorderType) GX2_NOP(GX2InitSamplerClamping)
GX2_NOP(GX2InitSamplerDepthCompare) GX2_NOP(GX2InitSamplerLOD) GX2_NOP(GX2InitSamplerXYFilter)
GX2_NOP(GX2InitSamplerZMFilter) GX2_NOP(GX2InitTextureRegs) GX2_NOP(GX2Invalidate)
GX2_NOP(GX2QueryBegin) GX2_NOP(GX2QueryBeginConditionalRender) GX2_NOP(GX2QueryEnd)
GX2_NOP(GX2QueryEndConditionalRender) GX2_NOP(GX2SaveStreamOutContext) GX2_NOP(GX2SetAlphaTest)
GX2_NOP(GX2SetAlphaTestReg) GX2_NOP(GX2SetAlphaToMaskReg) GX2_NOP(GX2SetAttribBuffer)
GX2_NOP(GX2SetBlendConstantColorReg) GX2_NOP(GX2SetBlendControl) GX2_NOP(GX2SetBlendControlReg)
GX2_NOP(GX2SetClearDepthStencil) GX2_NOP(GX2SetColorBuffer) GX2_NOP(GX2SetColorControl)
GX2_NOP(GX2SetColorControlReg) GX2_NOP(GX2SetComputeShader) GX2_NOP(GX2SetContextState)
GX2_NOP(GX2SetCullOnlyControl) GX2_NOP(GX2SetDRCBuffer) GX2_NOP(GX2SetDRCEnable) GX2_NOP(GX2SetDRCScale)
GX2_NOP(GX2SetDefaultState) GX2_NOP(GX2SetDepthBuffer) GX2_NOP(GX2SetDepthOnlyControl)
GX2_NOP(GX2SetDepthStencilControl) GX2_NOP(GX2SetDepthStencilControlReg) GX2_NOP(GX2SetFetchShader)
GX2_NOP(GX2SetGPUFence) GX2_NOP(GX2SetGeometrySampler) GX2_NOP(GX2SetGeometrySamplerBorderColor)
GX2_NOP(GX2SetGeometryShader) GX2_NOP(GX2SetGeometryShaderInputRingBuffer)
GX2_NOP(GX2SetGeometryShaderOutputRingBuffer) GX2_NOP(GX2SetGeometryTexture)
GX2_NOP(GX2SetGeometryUniformBlock) GX2_NOP(GX2SetLineWidth) GX2_NOP(GX2SetPixelSampler)
GX2_NOP(GX2SetPixelSamplerBorderColor) GX2_NOP(GX2SetPixelShader) GX2_NOP(GX2SetPixelTexture)
GX2_NOP(GX2SetPixelUniformBlock) GX2_NOP(GX2SetPixelUniformReg) GX2_NOP(GX2SetPointLimits)
GX2_NOP(GX2SetPointSize) GX2_NOP(GX2SetPolygonControl) GX2_NOP(GX2SetPolygonControlReg)
GX2_NOP(GX2SetPolygonOffsetReg) GX2_NOP(GX2SetRasterizerClipControl) GX2_NOP(GX2SetScissor)
GX2_NOP(GX2SetShaderModeEx) GX2_NOP(GX2SetSpecialState) GX2_NOP(GX2SetStencilMaskReg)
GX2_NOP(GX2SetStreamOutBuffer) GX2_NOP(GX2SetStreamOutContext) GX2_NOP(GX2SetStreamOutEnable)
GX2_NOP(GX2SetSurfaceSwizzle) GX2_NOP(GX2SetTVBuffer) GX2_NOP(GX2SetTVEnable) GX2_NOP(GX2SetTVScale)
GX2_NOP(GX2SetTargetChannelMasksReg) GX2_NOP(GX2SetVerifyLevel) GX2_NOP(GX2SetVertexSampler)
GX2_NOP(GX2SetVertexSamplerBorderColor) GX2_NOP(GX2SetVertexShader) GX2_NOP(GX2SetVertexTexture)
GX2_NOP(GX2SetVertexUniformBlock) GX2_NOP(GX2SetVertexUniformReg) GX2_NOP(GX2SetViewport)
GX2_NOP(GX2SetupContextStateEx)
