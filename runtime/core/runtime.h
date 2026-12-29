#pragma once
#include "ppc_context.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <new>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace fs = std::filesystem;
inline fs::path u8p(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
inline std::string u8s(const fs::path& p) { auto u = p.u8string(); return std::string(u.begin(), u.end()); }

void log_init(const fs::path& file);
#ifndef SHEIKAH_PRINTF
#ifdef _WIN32
#define SHEIKAH_PRINTF __attribute__((format(gnu_printf, 1, 2)))
#else
#define SHEIKAH_PRINTF __attribute__((format(printf, 1, 2)))
#endif
#endif

void logf(const char* fmt, ...) SHEIKAH_PRINTF;
[[noreturn]] void fatalf(const char* fmt, ...) SHEIKAH_PRINTF;
void recover_start();
void recover_thread();
bool recover_first(uint64_t place);
void recover_test(const std::string& kind);
[[noreturn]] void recover_stop(const char* why);
[[noreturn]] void recover_uncaught();

#ifdef PPC_SEPARATE_GAME
void game_code_load();
#endif
void find_game_folders();
struct Config {
    fs::path base_dir;
    fs::path update_dir;
    fs::path dlc_dir;
    fs::path user_root;
    bool trace_hle = false;
    bool no_dlc = false;
    bool headless = false;
    bool latte = true;
    double seconds = 0;
    int fps = 30;
    bool cli_fullscreen = false;
    bool cli_play = false, cli_config = false, prepare_only = false;
};
extern Config g_cfg;

uint64_t game_title_id();
uint32_t game_cafe_language();
uint32_t game_cafe_country();
extern std::atomic<bool> g_quit;

void mem_init();
void mem_commit(uint32_t addr, uint32_t size);
uint32_t sys_alloc(uint32_t size, uint32_t align = 0x40);
uint32_t guest_strdup(const char* s);
std::string guest_str(uint32_t addr, size_t max = 4096);

constexpr uint32_t MEM1_BASE = 0xF4000000u, MEM1_SIZE = 0x02000000u;
extern uint32_t g_mem2_end;
extern uint32_t g_overlay_size;
constexpr uint32_t SYS_ARENA_BASE = 0xE0000000u, SYS_ARENA_SIZE = 0x04000000u;
constexpr uint32_t HLE_THUNK_BASE = 0xC1000000u;
extern uint32_t g_mem2_base;

struct LoadedRpx {
    uint32_t entry = 0;
    uint32_t text_start = 0, text_end = 0;
    uint32_t data_start = 0, data_end = 0;
    uint32_t sda_base = 0, sda2_base = 0;
    uint32_t stack_size = 0;
    uint32_t tls_start = 0, tls_size = 0;
    struct Section { uint32_t addr, size, type, flags; };
    std::vector<Section> sections;
    uint32_t patch_crc = 0;
    std::vector<std::pair<uint32_t, uint32_t>> far_branches;
};
extern LoadedRpx g_rpx;
void load_rpx(const fs::path& path);

typedef void (*HleFunc)(PPCContext&);
struct HleRegistrar { HleRegistrar(const char* lib, const char* name, HleFunc fn); };
#define HLE_FUNC(lib, name)                                                        \
    static void hle_##lib##_##name(PPCContext& ctx);                               \
    static HleRegistrar hle_reg_##lib##_##name(#lib, #name, hle_##lib##_##name);   \
    static void hle_##lib##_##name([[maybe_unused]] PPCContext& ctx)

void hle_init();
uint32_t hle_make_thunk(const char* name, HleFunc fn);
uint32_t hle_thunk_for(const char* lib, const char* name);
bool hle_dispatch_addr(PPCContext& ctx, uint32_t addr);

#define ARG(i) (ctx.r[3 + (i)])
#define FARG(i) (ctx.f[1 + (i)].ps0)
#define RET(v) do { ctx.r[3] = (uint32_t)(v); return; } while (0)
static inline void RET64(PPCContext& ctx, uint64_t v) { ctx.r[3] = (uint32_t)(v >> 32); ctx.r[4] = (uint32_t)v; }
static inline uint64_t ARG64(PPCContext& ctx, int reg) { return ((uint64_t)ctx.r[reg] << 32) | ctx.r[reg + 1]; }

uint32_t guest_call(PPCContext& ctx, uint32_t addr, std::initializer_list<uint32_t> args = {});

void ppc_backtrace(PPCContext& ctx);

PPCContext* cur_ctx();
void threads_init();
void run_main_thread();
void threads_dump();
[[noreturn]] void exit_process(int code);
uint64_t os_time_ticks();
constexpr uint64_t TIMER_CLOCK = 248625000ull / 4;

fs::path resolve_guest_path(const std::string& guest);
fs::path voice_file(const char* volume, const std::string& rest);

bool platform_init(bool own_presenter);
void* platform_native_window();
bool platform_window_shown();
void platform_window_size(int& w, int& h);
void platform_on_resize(void (*fn)(int w, int h));
bool platform_screenshot(const char* path);
void platform_shutdown();
void platform_wait_for_previous();
void platform_relaunch_if_asked();
void platform_pump();
void platform_wait_events(int ms);
void platform_present(float r, float g, float b);
struct PadState {
    uint32_t hold = 0;
    float lx = 0, ly = 0, rx = 0, ry = 0;
    uint64_t acts = 0;
};
PadState platform_pad();
void input_rumble(float strength, uint32_t ms);

void play_init();
void ground_colours_install();
void play_tick(PPCContext& ctx, PadState& pad);
void settings_load();
extern bool g_first_setup;
void settings_save();
void boot_note_file(const std::string& guest_path);
void mods_init();
void mods_prepare(const std::function<void(int, int)>& progress);
void mods_finish_conflicts();
bool mods_resolve(std::string_view volume, std::string_view rest, fs::path& out);
bool mods_list_dir(std::string_view volume, std::string_view rest, std::vector<std::pair<std::string, fs::path>>& out);
void boot_note_save(const std::string& rel);
void boot_tick();
void loading_assets_start();
