#pragma once

bool platform_display_hdr();
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <vector>
#include <utility>
#include "ppc_context.h"

typedef void (*HleFuncEx)(PPCContext& ctx, void* user);

void hle_register_ex(const char* lib, const char* name, HleFuncEx fn, void* user);
uint32_t hle_make_thunk_ex(const char* name, HleFuncEx fn, void* user);
uint32_t hle_thunk_for(const char* lib, const char* name);
uint32_t hle_call(const char* lib, const char* name, std::initializer_list<uint32_t> args,
                  uint32_t* r4 = nullptr);

PPCContext* thread_guest_ctx();
uint32_t guest_call(PPCContext& ctx, uint32_t addr, std::initializer_list<uint32_t> args);
uint32_t sys_alloc(uint32_t size, uint32_t align);
uint64_t os_time_ticks();

void os_queue_sleep(uint32_t queue);
void os_queue_wake(uint32_t queue);

bool hle_is_dispatch_addr(uint32_t addr);
bool hle_dispatch_addr(PPCContext& ctx, uint32_t addr);
PPCFunc ppc_native_entry(uint32_t addr);
const PPCFuncEntry* ppc_func_containing(uint32_t addr);
void ppc_override_function(uint32_t entry, void (*fn)(PPCContext&, uint32_t));
typedef void (*PPCSlotHook)(PPCContext& ctx);
typedef bool (*PPCSlotRun)(PPCContext& ctx);
enum class PPCSlotResult { InMemory, Next, Leave };
bool ppc_slot_patch(uint32_t addr, uint32_t ins);
bool ppc_slot_word(uint32_t addr, uint32_t ins);
bool ppc_slot_run(uint32_t addr, PPCSlotRun fn);
extern uint32_t g_mem2_end;
bool ppc_slot_hook(uint32_t addr, uint32_t original, PPCSlotHook fn);
bool ppc_slot_active(uint32_t addr);
PPCSlotResult ppc_slot_interpret(PPCContext& ctx, uint32_t addr);
void ppc_set_slot_call(bool (*fn)(PPCContext&, uint32_t, uint32_t));
void mem_commit(uint32_t addr, uint32_t size);
struct GameSection { uint32_t addr, size, type, flags; };
struct GameModule { uint32_t text_start, text_end; const GameSection* sections; uint32_t count; uint32_t crc; const std::pair<uint32_t, uint32_t>* far_branches; uint32_t far_count; };

#ifndef SHEIKAH_PRINTF
#ifdef _WIN32
#define SHEIKAH_PRINTF __attribute__((format(gnu_printf, 1, 2)))
#else
#define SHEIKAH_PRINTF __attribute__((format(printf, 1, 2)))
#endif
#endif

void logf(const char* fmt, ...) SHEIKAH_PRINTF;
uint64_t sheikah_title_id();

bool latte_init(void* hwnd, int width, int height, const char* cache_dir);
void latte_set_window_size(int width, int height);
void latte_title_started();
struct AmiiboFigure {
    std::string name, series, key, path;
    uint8_t id[8] = {}, uid[7] = {};
};
std::string amiibo_folder();
std::vector<AmiiboFigure> amiibo_figures();
void amiibo_choose(const std::string& key);
bool amiibo_saved(const AmiiboFigure& f);
bool amiibo_reset(const AmiiboFigure& f);
void latte_stats(uint32_t* flips, uint32_t* draws);
void game_code_ready(const GameModule& game);
float scene_shape();
void mods_add_pack_file(const std::string& virtual_path, const std::string& host, int priority, const std::string& pack);
struct ModPack { std::string rules_path, name; std::vector<std::pair<std::string, std::string>> choices; };
std::vector<ModPack> mods_code_packs();
void mem_set_ram_mappings(uint32_t mem2_end, uint32_t overlay_end);
std::filesystem::path resolve_guest_path(const std::string& guest);
std::filesystem::path unmodded_guest_path(const std::string& guest);
