#include "core/runtime.h"
#include "menu/ui.h"
#include "game/play.h"
#include "menu/bench.h"
#include <chrono>
#include <mutex>
#include <thread>
#include <tuple>
#include <algorithm>
#include <unordered_map>
#include <zlib.h>

namespace {
PPCContext* callback_context(uint32_t core) {
    static thread_local PPCContext* c = nullptr;
    if (!c) {
        c = new PPCContext{};
        uint32_t stack = sys_alloc(0x10000, 0x100);
        c->r[1] = stack + 0x10000 - 0x20;
        c->r[2] = g_rpx.sda2_base;
        c->r[13] = g_rpx.sda_base;
        c->core = core;
        c->reserve_addr = 0xFFFFFFFF;
    }
    return c;
}
}

namespace {
std::mutex g_ax_mtx;
std::vector<uint32_t> g_ax_frame_cbs;
std::once_flag g_ax_once;
uint32_t g_ax_voice_pool = 0;
uint32_t g_ax_next_voice = 0;
constexpr uint32_t kMaxVoices = 96, kVoiceSize = 0x200;

void ax_loop() {
    auto next = std::chrono::steady_clock::now();
    for (;;) {
        next += std::chrono::milliseconds(3);
        std::this_thread::sleep_until(next);
        std::vector<uint32_t> cbs;
        {
            std::lock_guard lk(g_ax_mtx);
            cbs = g_ax_frame_cbs;
        }
        for (uint32_t cb : cbs) guest_call(*callback_context(0), cb);
    }
}
}

HLE_FUNC(snd_core, AXInit) {
    std::call_once(g_ax_once, [] {
        g_ax_voice_pool = sys_alloc(kMaxVoices * kVoiceSize, 0x40);
        std::thread(ax_loop).detach();
    });
}
HLE_FUNC(snd_core, AXQuit) {}
HLE_FUNC(snd_core, AXInitProfile) {}
HLE_FUNC(snd_core, AXRegisterAppFrameCallback) {
    std::lock_guard lk(g_ax_mtx);
    g_ax_frame_cbs.push_back(ARG(0));
    RET(0);
}
HLE_FUNC(snd_core, AXDeregisterAppFrameCallback) {
    std::lock_guard lk(g_ax_mtx);
    std::erase(g_ax_frame_cbs, ARG(0));
    RET(0);
}
HLE_FUNC(snd_core, AXAcquireVoiceEx) {
    std::lock_guard lk(g_ax_mtx);
    if (!g_ax_voice_pool) RET(0);
    for (uint32_t i = 0; i < kMaxVoices; i++) {
        uint32_t idx = (g_ax_next_voice + i) % kMaxVoices;
        uint32_t v = g_ax_voice_pool + idx * kVoiceSize;
        if (rd32(v + 0x1FC) == 0) {
            memset(g_mem + v, 0, kVoiceSize);
            wr32(v + 0x00, idx);
            wr32(v + 0x0C, ARG(0));
            wr32(v + 0x1FC, 1);
            g_ax_next_voice = idx + 1;
            RET(v);
        }
    }
    RET(0);
}
HLE_FUNC(snd_core, AXFreeVoice) { if (ARG(0)) wr32(ARG(0) + 0x1FC, 0); }
HLE_FUNC(snd_core, AXGetVoiceOffsets) { memset(g_mem + ARG(1), 0, 0x14); }
HLE_FUNC(snd_core, AXGetVoiceCurrentOffsetEx) { RET(0); }
HLE_FUNC(snd_core, AXGetVoiceLoopCount) { RET(0); }
HLE_FUNC(snd_core, AXGetDeviceMode) { if (ARG(1)) wr32(ARG(1), 0); RET(0); }
HLE_FUNC(snd_core, AXGetAuxCallback) { if (ARG(3)) wr32(ARG(3), 0); if (ARG(4)) wr32(ARG(4), 0); RET(0); }
HLE_FUNC(snd_core, AXGetDeviceFinalMixCallback) { if (ARG(1)) wr32(ARG(1), 0); RET(0); }
HLE_FUNC(snd_core, AXGetDeviceUpsampleStage) { if (ARG(1)) wr32(ARG(1), 0); RET(0); }
HLE_FUNC(snd_core, AXGetSwapProfile) { RET(0); }
HLE_FUNC(snd_core, AXUserIsProtected) { RET(0); }
HLE_FUNC(snd_core, AXRmtGetSamplesLeft) { RET(0); }
HLE_FUNC(snd_core, AXRmtGetSamples) { RET(0); }
HLE_FUNC(snd_core, AXRmtAdvancePtr) { RET(0); }
#define AX_NOP(name) HLE_FUNC(snd_core, name) { RET(0); }
AX_NOP(AXComputeLpfCoefs) AX_NOP(AXDecodeAdpcmData) AX_NOP(AXGetDeviceFinalOutput)
AX_NOP(AXRegisterAuxCallback) AX_NOP(AXRegisterDeviceFinalMixCallback) AX_NOP(AXRegisterExceedCallback)
AX_NOP(AXSetAuxReturnVolume) AX_NOP(AXSetDRCVSDownmixBalance) AX_NOP(AXSetDRCVSLC) AX_NOP(AXSetDRCVSMode)
AX_NOP(AXSetDRCVSOutputGain) AX_NOP(AXSetDRCVSSpeakerPosition) AX_NOP(AXSetDRCVSSurroundDepth)
AX_NOP(AXSetDRCVSSurroundLevelGain) AX_NOP(AXSetDefaultMixerSelect) AX_NOP(AXSetDeviceCompressor)
AX_NOP(AXSetDeviceLinearUpsampler) AX_NOP(AXSetVoiceAdpcm) AX_NOP(AXSetVoiceAdpcmLoop) AX_NOP(AXSetVoiceBiquad)
AX_NOP(AXSetVoiceBiquadCoefs) AX_NOP(AXSetVoiceCurrentOffset) AX_NOP(AXSetVoiceDeviceMix) AX_NOP(AXSetVoiceEndOffsetEx)
AX_NOP(AXSetVoiceLoop) AX_NOP(AXSetVoiceLoopOffsetEx) AX_NOP(AXSetVoiceLpf) AX_NOP(AXSetVoiceLpfCoefs)
AX_NOP(AXSetVoiceMixerSelect) AX_NOP(AXSetVoiceOffsets) AX_NOP(AXSetVoicePriority) AX_NOP(AXSetVoiceRmtIIR)
AX_NOP(AXSetVoiceRmtIIRCoefs) AX_NOP(AXSetVoiceRmtOn) AX_NOP(AXSetVoiceSrc) AX_NOP(AXSetVoiceSrcRatio)
AX_NOP(AXSetVoiceSrcType) AX_NOP(AXSetVoiceState) AX_NOP(AXSetVoiceType) AX_NOP(AXSetVoiceVe)
AX_NOP(DRCVS_Process) AX_NOP(DRCVS_SetOutputMode)

namespace {
uint32_t g_vpad_prev = 0;

uint32_t scripted_buttons() {
    static std::vector<std::tuple<double, uint32_t, double>> script;
    static std::once_flag once;
    static auto t0 = std::chrono::steady_clock::now();
    std::call_once(once, [] {
        const char* env = getenv("SHEIKAH_INPUT");
        if (!env) return;
        static const std::pair<const char*, uint32_t> names[] = {
            {"A", 0x8000}, {"B", 0x4000}, {"X", 0x2000}, {"Y", 0x1000}, {"LEFT", 0x0800}, {"RIGHT", 0x0400},
            {"UP", 0x0200}, {"DOWN", 0x0100}, {"ZL", 0x0080}, {"ZR", 0x0040}, {"L", 0x0020}, {"R", 0x0010},
            {"PLUS", 0x0008}, {"MINUS", 0x0004}, {"LS", 0x00040000}, {"RS", 0x00020000}, {"RSR", 0x10000000}, {"RSL", 0x20000000}, {"RSU", 0x40000000},
            {"RSD", 0x80000000}, {"LSR", 0x01000000}, {"LSL", 0x02000000}, {"LSU", 0x04000000}, {"LSD", 0x08000000}};
        std::string spec = env;
        size_t pos = 0;
        while (pos < spec.size()) {
            size_t end = spec.find(',', pos);
            std::string item = spec.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
            pos = end == std::string::npos ? spec.size() : end + 1;
            size_t colon = item.find(':');
            if (colon == std::string::npos) continue;
            std::string btn = item.substr(colon + 1);
            double dur = 0.25;
            if (size_t tilde = btn.find('~'); tilde != std::string::npos) {
                dur = atof(btn.c_str() + tilde + 1);
                btn.resize(tilde);
            }
            for (auto& [n, bit] : names)
                if (btn == n) script.emplace_back(atof(item.c_str()), bit, dur);
        }
        logf("input: %zu scripted presses", script.size());
    });
    double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    uint32_t m = 0;
    for (auto& [at, bit, dur] : script)
        if (t >= at && t < at + dur) m |= bit;
    return m;
}
}
void sheikah_latency_input();
HLE_FUNC(vpad, VPADRead) {
    uint32_t buf = ARG(1), count = ARG(2), err = ARG(3);
    if (ARG(0) != 0 || !count) { if (err) wr32(err, (uint32_t)-2); RET(0); }
#ifdef SHEIKAH_LATTE
    sheikah_latency_input();
#endif
    PadState p = platform_pad();
    if (uint32_t s = scripted_buttons()) {
        if (!(g_vpad_prev & s & 0xFFFF) && (s & 0xFFFF)) logf("input: pressing %04X", s & 0xFFFF);
        p.hold |= s & 0x6FFFF;
        for (int id = 0; id < kActions; id++)
            if (s & pad_button_bit(action_button(id))) p.acts |= 1ull << id;
        if (s & 0x10000000) p.rx = 1.0f;
        if (s & 0x20000000) p.rx = -1.0f;
        if (s & 0x40000000) p.ry = 1.0f;
        if (s & 0x80000000) p.ry = -1.0f;
        if (s & 0x01000000) p.lx = 1.0f;
        if (s & 0x02000000) p.lx = -1.0f;
        if (s & 0x04000000) p.ly = 1.0f;
        if (s & 0x08000000) p.ly = -1.0f;
    }
#ifdef SHEIKAH_LATTE
    bench_pad(p.hold, p.lx, p.ly, p.rx, p.ry);
#endif
    play_tick(ctx, p);
    memset(g_mem + buf, 0, 0xAC);
    wr32(buf + 0x00, p.hold);
    wr32(buf + 0x04, p.hold & ~g_vpad_prev);
    wr32(buf + 0x08, g_vpad_prev & ~p.hold);
    wrf32(buf + 0x0C, p.lx); wrf32(buf + 0x10, p.ly);
    wrf32(buf + 0x14, p.rx); wrf32(buf + 0x18, p.ry);
    wrf32(buf + 0x20, -1.0f);
    wrf32(buf + 0x28, 1.0f);
    wrf32(buf + 0x30, 1.0f);
    wrf32(buf + 0x6C, 1.0f);
    wrf32(buf + 0x7C, 1.0f);
    wrf32(buf + 0x8C, 1.0f);
    VpadMotion mo;
    if (g_vpad_motion && g_vpad_motion(mo)) {
        if (play_mirrored()) {
            for (float* v : {&mo.acc[0], &mo.acc_xy[0], &mo.gyro[1], &mo.gyro[2], &mo.angle[1], &mo.angle[2], &mo.dir[1], &mo.dir[2], &mo.dir[3], &mo.dir[6]}) *v = -*v;
        }
        for (int i = 0; i < 3; i++) {
            wrf32(buf + 0x1C + i * 4, mo.acc[i]);
            wrf32(buf + 0x38 + i * 4, mo.gyro[i]);
            wrf32(buf + 0x44 + i * 4, mo.angle[i]);
        }
        wrf32(buf + 0x28, mo.acc_mag);
        wrf32(buf + 0x2C, mo.acc_accel);
        wrf32(buf + 0x30, mo.acc_xy[0]);
        wrf32(buf + 0x34, mo.acc_xy[1]);
        for (int i = 0; i < 9; i++) wrf32(buf + 0x6C + i * 4, mo.dir[i]);
    }
    for (uint32_t tp : {0x52u, 0x5Au, 0x62u}) wr16(buf + tp + 6, 3);
    wr8(buf + 0xA0, 0x40);
    wr8(buf + 0xA1, 6);
    g_vpad_prev = p.hold;
    if (err) wr32(err, 0);
    RET(1);
}
HLE_FUNC(vpad, VPADGetTPCalibratedPoint) { memmove(g_mem + ARG(1), g_mem + ARG(2), 8); }
HLE_FUNC(vpadbase, VPADBASEGetHeadphoneStatus) { RET(0); }
#define VPAD_NOP(name) HLE_FUNC(vpad, name) { RET(0); }
HLE_FUNC(vpad, VPADControlMotor) {
    uint32_t pattern = ARG(1), length = std::min<uint32_t>(ARG(2), 120);
    if (!pattern || !length) RET(0);
    uint32_t on = 0;
    for (uint32_t i = 0; i < length; i++) on += (rd8(pattern + i / 8) >> (7 - i % 8)) & 1;
    if (on) input_rumble(0.35f + 0.65f * (float)on / (float)length, length * 1000 / 120 + 10);
    RET(0);
}
HLE_FUNC(vpad, VPADStopMotor) { input_rumble(0.0f, 0); }
VPAD_NOP(VPADDisableGyroDirRevise) VPAD_NOP(VPADEnableGyroAccRevise)
VPAD_NOP(VPADSetGyroAccReviseParam) VPAD_NOP(VPADSetGyroDirection) VPAD_NOP(VPADSetGyroZeroDriftMode)
VPAD_NOP(VPADSetSamplingCallback)

HLE_FUNC(padscore, KPADGetMplsWorkSize) { RET(0x5FE0); }
HLE_FUNC(padscore, KPADSetMplsWorkarea) {}
HLE_FUNC(padscore, KPADInitEx) {}
HLE_FUNC(padscore, KPADReadEx) { if (ARG(3)) wr32(ARG(3), (uint32_t)-2); RET(0); }
HLE_FUNC(padscore, WPADProbe) { if (ARG(1)) wr32(ARG(1), 0xFD); RET((uint32_t)-1); }
#define WPAD_NOP(name) HLE_FUNC(padscore, name) { RET(0); }
WPAD_NOP(WENCGetEncodeData) WPAD_NOP(WPADCanSendStreamData) WPAD_NOP(WPADControlMotor)
WPAD_NOP(WPADControlSpeaker) WPAD_NOP(WPADEnableURCC) WPAD_NOP(WPADSendStreamData) WPAD_NOP(WPADStartSyncDevice)

HLE_FUNC(proc_ui, ProcUIInit) {}
HLE_FUNC(proc_ui, ProcUIShutdown) {}
HLE_FUNC(proc_ui, ProcUIRegisterCallback) {}
HLE_FUNC(proc_ui, ProcUIDrawDoneRelease) {}
HLE_FUNC(proc_ui, ProcUIProcessMessages) { RET(g_quit ? 3 : 0); }

HLE_FUNC(nn_act, Initialize__Q2_2nn3actFv) { RET(0); }
HLE_FUNC(nn_act, Finalize__Q2_2nn3actFv) { RET(0); }
HLE_FUNC(nn_act, GetSlotNo__Q2_2nn3actFv) { RET(1); }
#define RET_THIS(lib, name) HLE_FUNC(lib, name) { RET(ARG(0)); }
#define RET_ZERO(lib, name) HLE_FUNC(lib, name) { RET(0); }
RET_THIS(nn_boss, __ct__Q3_2nn4boss10TaskResultFQ2_2nn6Result)
RET_THIS(nn_boss, __ct__Q3_2nn4boss17PlayReportSettingFv)
RET_THIS(nn_boss, __dt__Q3_2nn4boss17PlayReportSettingFv)
RET_THIS(nn_boss, __ct__Q3_2nn4boss4TaskFv)
RET_THIS(nn_boss, __dt__Q3_2nn4boss4TaskFv)
RET_ZERO(nn_boss, ErrorCode__Q3_2nn4boss10TaskResultCFv)
RET_ZERO(nn_boss, Finalize__Q2_2nn4bossFv)
RET_ZERO(nn_boss, GetResult__Q3_2nn4boss4TaskCFPUi)
RET_ZERO(nn_boss, GetTurnState__Q3_2nn4boss4TaskCFPUi)
RET_ZERO(nn_boss, Initialize__Q2_2nn4bossFv)
RET_ZERO(nn_boss, Initialize__Q3_2nn4boss17PlayReportSettingFPvUi)
RET_ZERO(nn_boss, Initialize__Q3_2nn4boss4TaskFPCc)
RET_ZERO(nn_boss, IsRegistered__Q3_2nn4boss4TaskCFv)
RET_ZERO(nn_boss, Register__Q3_2nn4boss4TaskFRQ3_2nn4boss11TaskSetting)
RET_ZERO(nn_boss, Run__Q3_2nn4boss4TaskFb)
RET_ZERO(nn_boss, Set__Q3_2nn4boss17PlayReportSettingFPCcUi)
RET_ZERO(nn_boss, Unregister__Q3_2nn4boss4TaskFv)
RET_ZERO(nn_nfp, Initialize__Q2_2nn3nfpFv)
RET_ZERO(nn_nfp, Finalize__Q2_2nn3nfpFv)
RET_ZERO(nn_nfp, GetNfpState__Q2_2nn3nfpFv)
RET_ZERO(nn_nfp, StartDetection__Q2_2nn3nfpFv)
RET_ZERO(nn_nfp, StopDetection__Q2_2nn3nfpFv)
RET_ZERO(nn_nfp, SetActivateEvent__Q2_2nn3nfpFP7OSEvent)
RET_ZERO(nn_nfp, SetDeactivateEvent__Q2_2nn3nfpFP7OSEvent)
RET_ZERO(nn_nfp, InitializeAmiiboSettingsArgsIn__Q2_2nn3nfpFPQ3_2nn3nfp20AmiiboSettingsArgsIn)

namespace {
uint64_t dlc_title() { return (game_title_id() & 0xFFFFFFFFull) | 0x0005000C00000000ull; }
std::string dlc_volume() {
    char b[32];
    snprintf(b, sizeof b, "/vol/aoc%016llx", (unsigned long long)dlc_title());
    return b;
}
bool dlc_present() {
    std::error_code ec;
    return !g_cfg.no_dlc && !g_cfg.dlc_dir.empty() && fs::exists(g_cfg.dlc_dir / "content", ec);
}
}
HLE_FUNC(nn_aoc, AOC_Initialize) { RET(0); }
HLE_FUNC(nn_aoc, AOC_CalculateWorkBufferSize) { RET(0x1000); }
HLE_FUNC(nn_aoc, AOC_DebugRealDeviceAccess) { RET(0); }
HLE_FUNC(nn_aoc, AOC_CloseTitle) { RET(0); }
HLE_FUNC(nn_aoc, AOC_GetPurchaseInfo) {
    uint32_t flags = ARG(0), count = ARG(5);
    uint32_t owned = dlc_present() && (((uint64_t)ARG(2) << 32) | ARG(3)) == dlc_title() ? 1 : 0;
    if (flags) for (uint32_t i = 0; i < count && i < 0x10000; i++) wr32(flags + i * 4, owned);
    RET(0);
}
HLE_FUNC(nn_aoc, AOC_ListTitle) {
    bool have = dlc_present();
    if (ARG(0)) wr32(ARG(0), have ? 1 : 0);
    if (have && ARG(1) && ARG(2)) {
        uint32_t t = ARG(1);
        memset(g_mem + t, 0, 0x68);
        wr64(t, dlc_title());
        wr16(t + 0xC, 80);
        strcpy((char*)g_mem + t + 0xE, dlc_volume().c_str());
    }
    RET(0);
}
HLE_FUNC(nn_aoc, AOC_OpenTitle) {
    if (ARG(0)) strcpy((char*)g_mem + ARG(0), dlc_volume().c_str());
    RET(0);
}

namespace {
std::mutex g_z_mtx;
std::unordered_map<uint32_t, z_stream*> g_z;
z_stream* zs(uint32_t g) { std::lock_guard lk(g_z_mtx); auto it = g_z.find(g); return it == g_z.end() ? nullptr : it->second; }
void z_in(uint32_t g, z_stream* s) {
    s->next_in = g_mem + rd32(g + 0x00); s->avail_in = rd32(g + 0x04);
    s->next_out = g_mem + rd32(g + 0x0C); s->avail_out = rd32(g + 0x10);
}
void z_out(uint32_t g, z_stream* s) {
    wr32(g + 0x00, (uint32_t)(s->next_in - g_mem)); wr32(g + 0x04, s->avail_in);
    wr32(g + 0x08, (uint32_t)s->total_in);
    wr32(g + 0x0C, (uint32_t)(s->next_out - g_mem)); wr32(g + 0x10, s->avail_out);
    wr32(g + 0x14, (uint32_t)s->total_out);
    wr32(g + 0x2C, (uint32_t)s->data_type); wr32(g + 0x30, (uint32_t)s->adler);
}
}
HLE_FUNC(zlib125, inflateInit2_) {
    auto* s = new z_stream{};
    z_in(ARG(0), s);
    int r = inflateInit2(s, (int32_t)ARG(1));
    { std::lock_guard lk(g_z_mtx); g_z[ARG(0)] = s; }
    z_out(ARG(0), s);
    RET(r);
}
HLE_FUNC(zlib125, inflate) {
    z_stream* s = zs(ARG(0));
    if (!s) RET(Z_STREAM_ERROR);
    z_in(ARG(0), s);
    int r = ::inflate(s, (int)ARG(1));
    z_out(ARG(0), s);
    RET(r);
}
HLE_FUNC(zlib125, inflateEnd) {
    z_stream* s = zs(ARG(0));
    if (!s) RET(Z_STREAM_ERROR);
    int r = ::inflateEnd(s);
    { std::lock_guard lk(g_z_mtx); g_z.erase(ARG(0)); }
    delete s;
    RET(r);
}
HLE_FUNC(zlib125, deflateInit2_) {
    auto* s = new z_stream{};
    z_in(ARG(0), s);
    int r = deflateInit2(s, (int32_t)ARG(1), (int32_t)ARG(2), (int32_t)ARG(3), (int32_t)ARG(4), (int32_t)ARG(5));
    { std::lock_guard lk(g_z_mtx); g_z[ARG(0)] = s; }
    z_out(ARG(0), s);
    RET(r);
}
HLE_FUNC(zlib125, deflate) {
    z_stream* s = zs(ARG(0));
    if (!s) RET(Z_STREAM_ERROR);
    z_in(ARG(0), s);
    int r = ::deflate(s, (int)ARG(1));
    z_out(ARG(0), s);
    RET(r);
}
HLE_FUNC(zlib125, deflateEnd) {
    z_stream* s = zs(ARG(0));
    if (!s) RET(Z_STREAM_ERROR);
    int r = ::deflateEnd(s);
    { std::lock_guard lk(g_z_mtx); g_z.erase(ARG(0)); }
    delete s;
    RET(r);
}

HLE_FUNC(h264, H264DECMemoryRequirement) { if (ARG(4)) wr32(ARG(4), 0x1000); RET(0); }
HLE_FUNC(h264, H264DECCheckMemSegmentation) { RET(0); }
HLE_FUNC(h264, H264DECInitParam) { RET(0); }
HLE_FUNC(h264, H264DECOpen) { RET(0); }
HLE_FUNC(h264, H264DECClose) { RET(0); }
HLE_FUNC(h264, H264DECBegin) { RET(0); }
HLE_FUNC(h264, H264DECEnd) { RET(0); }
HLE_FUNC(h264, H264DECSetBitstream) { RET(0); }
HLE_FUNC(h264, H264DECExecute) { RET(0x80); }
HLE_FUNC(h264, H264DECGetImageSize) { RET((uint32_t)-1); }
HLE_FUNC(h264, H264DECSetParam_FPTR_OUTPUT) { RET(0); }
HLE_FUNC(h264, H264DECSetParam_OUTPUT_PER_FRAME) { RET(0); }
HLE_FUNC(h264, H264DECSetParam_USER_MEMORY) { RET(0); }
