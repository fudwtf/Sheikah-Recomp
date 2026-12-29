#include "core/runtime.h"
#include <mutex>
#include <unordered_map>

namespace {
struct ArgSource {
    uint32_t gpr[8];
    double fpr[8];
    int gi, fi;
    uint32_t overflow;

    uint32_t next32() {
        if (gi < 8) return gpr[gi++];
        uint32_t v = rd32(overflow);
        overflow += 4;
        return v;
    }
    uint64_t next64() {
        if (gi < 7) {
            if (gi & 1) gi++;
            uint64_t v = ((uint64_t)gpr[gi] << 32) | gpr[gi + 1];
            gi += 2;
            return v;
        }
        gi = 8;
        overflow = (overflow + 7) & ~7u;
        uint64_t v = rd64(overflow);
        overflow += 8;
        return v;
    }
    double nextf() {
        if (fi < 8) return fpr[fi++];
        overflow = (overflow + 7) & ~7u;
        double v = rdf64(overflow);
        overflow += 8;
        return v;
    }
};

ArgSource args_from_regs(PPCContext& ctx, int first_gpr) {
    ArgSource a{};
    for (int i = 0; i < 8; i++) { a.gpr[i] = ctx.r[3 + i]; a.fpr[i] = ctx.f[1 + i].ps0; }
    a.gi = first_gpr;
    a.fi = 0;
    a.overflow = ctx.r[1] + 8;
    return a;
}

ArgSource args_from_valist(uint32_t va) {
    ArgSource a{};
    a.gi = rd8(va);
    a.fi = rd8(va + 1);
    a.overflow = rd32(va + 4);
    uint32_t save = rd32(va + 8);
    for (int i = 0; i < 8; i++) { a.gpr[i] = rd32(save + i * 4); a.fpr[i] = rdf64(save + 32 + i * 8); }
    return a;
}
}

std::string guest_format(uint32_t fmt_addr, ArgSource& args) {
    std::string out, fmt = guest_str(fmt_addr, 8192);
    for (size_t i = 0; i < fmt.size(); i++) {
        if (fmt[i] != '%') { out += fmt[i]; continue; }
        size_t start = i++;
        std::string spec = "%";
        while (i < fmt.size() && strchr("-+ #0", fmt[i])) spec += fmt[i++];
        if (i < fmt.size() && fmt[i] == '*') { spec += std::to_string((int32_t)args.next32()); i++; }
        while (i < fmt.size() && isdigit((unsigned char)fmt[i])) spec += fmt[i++];
        if (i < fmt.size() && fmt[i] == '.') {
            spec += fmt[i++];
            if (i < fmt.size() && fmt[i] == '*') { spec += std::to_string((int32_t)args.next32()); i++; }
            while (i < fmt.size() && isdigit((unsigned char)fmt[i])) spec += fmt[i++];
        }
        int longs = 0;
        while (i < fmt.size() && strchr("hlLqjzt", fmt[i])) {
            if (fmt[i] == 'l' || fmt[i] == 'q' || fmt[i] == 'L' || fmt[i] == 'j') longs++;
            i++;
        }
        if (i >= fmt.size()) { out += fmt.substr(start); break; }
        char conv = fmt[i];
        char buf[512];
        switch (conv) {
            case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'c':
                if (longs >= 2) snprintf(buf, sizeof buf, (spec + "ll" + conv).c_str(), (long long)args.next64());
                else if (conv == 'd' || conv == 'i') snprintf(buf, sizeof buf, (spec + conv).c_str(), (int32_t)args.next32());
                else snprintf(buf, sizeof buf, (spec + conv).c_str(), args.next32());
                out += buf;
                break;
            case 'p':
                snprintf(buf, sizeof buf, "0x%08X", args.next32());
                out += buf;
                break;
            case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
                snprintf(buf, sizeof buf, (spec + conv).c_str(), args.nextf());
                out += buf;
                break;
            case 's': {
                std::string s = guest_str(args.next32(), 4096);
                snprintf(buf, sizeof buf, (spec + "s").c_str(), s.c_str());
                out += buf;
                break;
            }
            case 'n': args.next32(); break;
            case '%': out += '%'; break;
            default: out += fmt.substr(start, i - start + 1); break;
        }
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}

HLE_FUNC(coreinit, OSReport) {
    ArgSource a = args_from_regs(ctx, 1);
    logf("[game] %s", guest_format(ARG(0), a).c_str());
}
HLE_FUNC(coreinit, COSWarn) {
    ArgSource a = args_from_regs(ctx, 2);
    logf("[game:warn] %s", guest_format(ARG(1), a).c_str());
}
HLE_FUNC(coreinit, OSVReport) {
    ArgSource a = args_from_valist(ARG(1));
    logf("[game] %s", guest_format(ARG(0), a).c_str());
}
HLE_FUNC(coreinit, OSConsoleWrite) {
    std::string s((const char*)g_mem + ARG(0), ARG(1));
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    logf("[game] %s", s.c_str());
}
HLE_FUNC(coreinit, OSPanic) {
    ArgSource a = args_from_regs(ctx, 3);
    fatalf("OSPanic %s:%u: %s", guest_str(ARG(0)).c_str(), ARG(1), guest_format(ARG(2), a).c_str());
}
HLE_FUNC(coreinit, OSFatal) { fatalf("OSFatal: %s", guest_str(ARG(0)).c_str()); }

HLE_FUNC(coreinit, exit) { logf("game called exit(%d)", (int32_t)ARG(0)); g_quit = true; exit_process((int)ARG(0)); }
HLE_FUNC(coreinit, _Exit) { logf("game called _Exit(%d)", (int32_t)ARG(0)); g_quit = true; exit_process((int)ARG(0)); }
HLE_FUNC(coreinit, OSGetShutdownReason) { RET(0); }
HLE_FUNC(coreinit, OSIsDebuggerPresent) { RET(0); }
HLE_FUNC(coreinit, OSIsDebuggerInitialized) { RET(0); }
HLE_FUNC(coreinit, OSIsHomeButtonMenuEnabled) { RET(1); }
HLE_FUNC(coreinit, OSEnableHomeButtonMenu) { RET(1); }
HLE_FUNC(coreinit, OSSavesDone_ReadyToRelease) {}
HLE_FUNC(coreinit, IMDisableDim) { RET(0); }
HLE_FUNC(coreinit, IMEnableDim) { RET(0); }
HLE_FUNC(coreinit, ENVGetEnvironmentVariable) { if (ARG(1) && ARG(2)) wr8(ARG(1), 0); RET(1); }

HLE_FUNC(coreinit, __tls_get_addr) {
    static std::mutex m;
    static std::unordered_map<uint32_t, uint32_t> blocks;
    thread_local uint32_t t_thread = 0, t_block = 0;
    uint32_t offset = rd32(ARG(0) + 4);
    if (t_thread != ctx.thread || !t_block) [[unlikely]] {
        std::lock_guard lk(m);
        uint32_t& b = blocks[ctx.thread];
        if (!b) {
            uint32_t size = std::max<uint32_t>(g_rpx.tls_size, 4);
            b = sys_alloc(size, 0x20);
            memcpy(g_mem + b, g_mem + g_rpx.tls_start, g_rpx.tls_size);
        }
        t_thread = ctx.thread;
        t_block = b;
    }
    RET(t_block + offset);
}

HLE_FUNC(coreinit, MCP_Open) { RET(1); }
HLE_FUNC(coreinit, MCP_Close) { RET(0); }
HLE_FUNC(coreinit, MCP_GetSysProdSettings) {
    const uint32_t region = game_title_id() == 0x00050000101C9300ull ? 1 : game_title_id() == 0x00050000101C9500ull ? 4 : 2;
    memset(g_mem + ARG(1), 0, 0x46);
    wr32(ARG(1) + 0, region);
    wr32(ARG(1) + 4, region);
    RET(0);
}

HLE_FUNC(coreinit, UCOpen) { RET(1); }
HLE_FUNC(coreinit, UCClose) { RET(0); }
HLE_FUNC(coreinit, UCReadSysConfig) {
    uint32_t count = ARG(1), arr = ARG(2);
    for (uint32_t i = 0; i < count; i++) {
        uint32_t e = arr + i * 0x54;
        std::string name = guest_str(e, 64);
        uint32_t size = rd32(e + 0x4C), data = rd32(e + 0x50);
        wr32(e + 0x48, 0);
        uint32_t value = 0;
        if (name == "cafe.language") value = game_cafe_language();
        else if (name == "cafe.cntry_reg") value = game_cafe_country();
        else if (name == "cafe.eula_agree") value = 1;
        else if (name == "cafe.initial_launch") value = 2;
        if (data && size) {
            memset(g_mem + data, 0, size);
            if (size == 1) wr8(data, (uint8_t)value);
            else if (size == 2) wr16(data, (uint16_t)value);
            else if (size >= 4) wr32(data, value);
        }
        if (g_cfg.trace_hle) logf("uc: %s (%u bytes) = %u", name.c_str(), size, value);
    }
    RET(0);
}

HLE_FUNC(coreinit, OSDynLoad_SetAllocator) { RET(0); }
HLE_FUNC(coreinit, OSDynLoad_Acquire) {
    std::string name = guest_str(ARG(0));
    logf("os: OSDynLoad_Acquire(\"%s\")", name.c_str());
    if (ARG(1)) wr32(ARG(1), guest_strdup(name.c_str()));
    RET(0);
}
HLE_FUNC(coreinit, OSDynLoad_Release) {}
HLE_FUNC(coreinit, OSDynLoad_FindExport) {
    std::string mod = guest_str(ARG(0)), sym = guest_str(ARG(2));
    uint32_t addr = 0;
    for (uint32_t i = 0; i < g_ppc_import_count; i++)
        if (sym == g_ppc_imports[i].name && !g_ppc_imports[i].is_data) { addr = g_ppc_imports[i].addr; break; }
    if (!addr && mod.rfind("swkbd", 0) == 0) addr = hle_thunk_for("swkbd", sym.c_str());
    logf("os: OSDynLoad_FindExport(%s, %s) -> %08X", mod.c_str(), sym.c_str(), addr);
    if (ARG(3)) wr32(ARG(3), addr);
    RET(addr ? 0 : 0xBAD10001u);
}

HLE_FUNC(sysapp, SYSGetArguments) { RET(0); }
HLE_FUNC(sysapp, SYSLaunchMenu) { logf("game requested Wii U Menu; quitting"); g_quit = true; }
HLE_FUNC(sysapp, SYSLaunchSettings) { RET(0); }
HLE_FUNC(sysapp, SYSSwitchToEShop) { RET(0); }
