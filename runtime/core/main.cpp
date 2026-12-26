#include "runtime.h"
#include "bridge.h"
#include "menu/ui.h"
#include "os/crash.h"
#include "os/os.h"
#include "words.h"
#include "cemu/prepare.h"
#include <chrono>
#include <csignal>
#include <cstring>
#include <exception>
#include <fstream>
#include <regex>
#include <thread>

extern std::atomic<bool> g_settings_dirty;

#ifdef SHEIKAH_PGO_GENERATE
#ifdef __clang__
extern "C" int __llvm_profile_write_file(void);
#define write_training_profile() __llvm_profile_write_file()
#else
extern "C" void __gcov_dump(void);
#define write_training_profile() __gcov_dump()
#endif
#endif

Config g_cfg;
extern std::atomic<uint64_t> g_gx2_frames;
extern std::atomic<uint32_t> g_gx2_clear_rgba;

fs::path sheikah_asset_dir(const char* name);

void exit_process(int code) {
    static std::atomic_flag leaving;
    if (leaving.test_and_set()) for (;;) std::this_thread::sleep_for(std::chrono::hours(1));
    prepare_leave();
#ifdef SHEIKAH_PGO_GENERATE
    write_training_profile();
#endif
    crash_end(code);
}

void cli_answer_here();

namespace {

template <class F>
void pump_while(F&& work) {
    std::atomic<bool> done{false};
    std::thread worker([&] {
        work();
        done = true;
    });
    while (!done) {
        if (g_cfg.headless) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            continue;
        }
        platform_pump();
        platform_wait_events(8);
    }
    worker.join();
}
fs::path default_user_root() {
    const fs::path p = os::user_root();
    return p.empty() ? fs::current_path() / "user" : p;
}

std::string read_text(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), {});
}

void classify(const fs::path& dir) {
    std::error_code ec;
    std::string meta = read_text(dir / "meta" / "meta.xml");
    std::smatch m;
    std::string tid, ver;
    if (std::regex_search(meta, m, std::regex("<title_id[^>]*>([0-9A-Fa-f]{16})<"))) tid = m[1];
    if (std::regex_search(meta, m, std::regex("<title_version[^>]*>(\\d+)<"))) ver = m[1];
    for (auto& c : tid) c = (char)toupper(c);
    bool botw = tid.size() == 16 && (tid.substr(8) == "101C9400" || tid.substr(8) == "101C9500" || tid.substr(8) == "101C9300");
    bool has_rpx = fs::exists(dir / "code" / "U-King.rpx", ec);
    if (tid.rfind("0005000C", 0) == 0 && botw) {
        if (g_cfg.dlc_dir.empty()) g_cfg.dlc_dir = dir;
    } else if (has_rpx && ver == "208") {
        if (g_cfg.update_dir.empty()) g_cfg.update_dir = dir;
    } else if (has_rpx || (botw && fs::exists(dir / "content", ec))) {
        if (g_cfg.base_dir.empty()) g_cfg.base_dir = dir;
    }
}

void scan(const fs::path& root) {
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return;
    if (fs::exists(root / "meta" / "meta.xml", ec)) { classify(root); return; }
    for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
         it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (it.depth() > 3) { it.disable_recursion_pending(); continue; }
        if (it->is_directory(ec) && fs::exists(it->path() / "meta" / "meta.xml", ec)) {
            classify(it->path());
            it.disable_recursion_pending();
        }
    }
}

void usage() {
    cli_answer_here();
    printf(
        "Sheikah Recomp - The Legend of Zelda: Breath of the Wild (Wii U v1.5.0), statically recompiled\n\n"
        "  --games <dir>     folder to scan for the base game, v208 update and DLC (default: the usual places)\n"
        "  --base <dir>      base game folder (code/ content/ meta/)\n"
        "  --update <dir>    v208 update folder (must contain code/U-King.rpx)\n"
        "  --dlc <dir>       DLC folder (optional)\n"
        "  --no-dlc          ignore DLC\n"
        "  --fullscreen      start fullscreen this time\n"
        "  --play            go straight into the game, without the start screen\n"
        "  --config          open the start screen first\n"
        "  --prepare-shaders prepare every shader, then quit\n"
        "  --seconds <n>     quit after n seconds\n"
        "  --headless        no window\n"
        "  --trace-hle       log every OS library call\n\n"
        "Commands that run without starting the game (add --json for output other programs can read):\n"
        "  status            what was found: game, update, DLC, save\n"
        "  settings list | get <name> | set <name> <value>\n"
        "  saves list | backup | restore <name> | profiles | use | create | copy | rename | delete\n"
        "  mods list | add <file or folder> | on <mod> | off <mod>\n"
        "  paths             where the settings, saves, log and game are\n"
        "  log               print the log of the last run (--previous, --follow)\n"
        "  add-to-steam      add the game to your Steam library (close Steam first)\n");
}
}

int cli_run(int argc, char** argv);

static bool holds_whole_game(const fs::path& update) {
    std::error_code ec;
    return !update.empty() && fs::exists(update / "content" / "Layout" / "Horse.sblarc", ec);
}

void find_game_folders() {
    if (g_cfg.update_dir.empty() || (g_cfg.base_dir.empty() && !holds_whole_game(g_cfg.update_dir)))
        for (const fs::path& place : os::game_places()) {
            scan(place);
            if (!g_cfg.update_dir.empty() && !g_cfg.base_dir.empty()) break;
        }
    if (g_cfg.base_dir.empty() && holds_whole_game(g_cfg.update_dir)) g_cfg.base_dir = g_cfg.update_dir;
}
void console_developer();

void boot_begin();

#ifdef SHEIKAH_LATTE
static bool wants_start_screen() {
    const char* asked = getenv("SHEIKAH_START");
    const std::string how = asked ? asked : "";
    os::set_env("SHEIKAH_START", "");
    if (!g_cfg.latte || g_cfg.headless || how == "play") return false;
    if (how == "screen" || g_cfg.cli_config) return true;
    return settings().start_first && !g_cfg.cli_play && g_cfg.seconds <= 0 && !getenv("SHEIKAH_HIDDEN");
}

static void run_start_screen() {
    logf("start screen: open");
    const auto t0 = std::chrono::steady_clock::now();
    start_screen_show();
    while (!g_quit && !start_screen_choice()) {
        const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        ui_script_tick(t);
        platform_pump();
        platform_wait_events(4);
        if (g_cfg.seconds > 0 && t > g_cfg.seconds) platform_request_quit();
    }
    if (!g_quit && menu_other_card()) platform_request_restart();
    logf("start screen: %s", g_quit ? "closed" : "play");
    if (!g_quit) return;
    platform_shutdown();
    platform_relaunch_if_asked();
    exit_process(0);
}
#endif

static std::string dlc_gap() {
    if (g_cfg.no_dlc || g_cfg.dlc_dir.empty()) return "";
    const fs::path root = g_cfg.dlc_dir / "content" / "0010";
    std::error_code ec;
    for (auto [folder, count] : {std::pair{"Map", 1132}, {"NavMesh", 1280}, {"Physics", 1600}, {"Pack", 20}, {"System", 1}}) {
        int have = 0;
        for (fs::recursive_directory_iterator it(root / folder, ec), end; !ec && it != end; it.increment(ec)) have += !it->is_directory(ec);
        if (have < count) return std::string(folder) + ", " + std::to_string(have) + " / " + std::to_string(count);
    }
    return "";
}

static void choose_words() {
    words_language(settings().menu_language.empty() ? game_language().substr(2) : settings().menu_language);
}

static void dlc_check() {
    const std::string gap = dlc_gap();
    if (gap.empty()) return;
    logf("dlc: files are missing (%s)", gap.c_str());
    if (getenv("SHEIKAH_HIDDEN")) return;
    choose_words();
    const std::string text = tr(std::string("Files of the DLC are missing. The game can stay on a loading screen. Copy the DLC folder again.")) + "\n\n" + gap;
    os::message(text, false);
}

#ifdef PPC_SEPARATE_GAME
void game_code_make(char** argv);
#endif

int main(int argc, char** argv) {
    os::remember_arguments(argc, argv);
    std::vector<std::string> words = os::arguments(argc, argv);
    std::vector<char*> list{argv[0]};
    for (std::string& w : words) list.push_back(w.data());
    argc = (int)list.size();
    list.push_back(nullptr);
    argv = list.data();
#ifdef PPC_SEPARATE_GAME
    if (!words.empty() && words[0] == "--prepare") game_code_make(argv);
#endif
    g_cfg.user_root = default_user_root();
    if (const int code = cli_run(argc, argv); code >= 0) return code;
    platform_wait_for_previous();
    std::vector<fs::path> scan_roots;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i], given;
        const size_t eq = a.rfind("--", 0) == 0 ? a.find('=') : std::string::npos;
        if (eq != std::string::npos) given = a.substr(eq + 1), a.resize(eq);
        auto next = [&]() -> std::string {
            if (eq != std::string::npos) return given;
            if (i + 1 >= argc) { usage(); exit(2); }
            return argv[++i];
        };
        if (a == "--games") scan_roots.push_back(u8p(next()));
        else if (a == "--base") g_cfg.base_dir = u8p(next());
        else if (a == "--update" || a == "--game") g_cfg.update_dir = u8p(next());
        else if (a == "--dlc") g_cfg.dlc_dir = u8p(next());
        else if (a == "--no-dlc") g_cfg.no_dlc = true;
        else if (a == "--seconds") g_cfg.seconds = atof(next().c_str());
        else if (a == "--headless") g_cfg.headless = true, cli_answer_here();
        else if (a == "--no-latte") g_cfg.latte = false;
        else if (a == "--trace-hle") g_cfg.trace_hle = true;
        else if (a == "-dev") console_developer();
        else if (a == "--fullscreen") g_cfg.cli_fullscreen = true;
        else if (a == "--play") g_cfg.cli_play = true;
        else if (a == "--config") g_cfg.cli_config = true;
        else if (a == "--prepare-shaders") g_cfg.prepare_only = g_cfg.cli_play = true, cli_answer_here();
        else if (a == "-h" || a == "--help") { usage(); return 0; }
        else { cli_answer_here(); printf("unknown option %s\n\n", a.c_str()); usage(); return 2; }
    }
    if (!os::launcher_data().empty()) {
        const char* mode = getenv("RECOMPLAUNCHER_MODE");
        if (mode && !strcmp(mode, "bigpicture")) g_cfg.cli_fullscreen = true;
        if (!g_cfg.update_dir.empty() && g_cfg.dlc_dir.empty()) g_cfg.no_dlc = true;
    }
    g_cfg.user_root = default_user_root();
    log_init(g_cfg.user_root / "runtime.log");
    os::prepare_process();
    std::set_terminate(recover_uncaught);
    signal(SIGABRT, [](int) { logf("CRASH: abort()"); recover_stop("abort"); });
#ifdef PPC_SEPARATE_GAME
    game_code_load();
#else
    if (std::ifstream made(os::beside("builder") / "work" / "build.stamp"); made && !os::has_avx2())
        for (std::string line; std::getline(made, line);)
            if (line == "avx2=1") fatalf("The game was built for a processor with AVX2. Run Sheikah Builder on this PC to build it again.");
#endif
    recover_start();
    logf("Sheikah Recomp (%s, Vulkan) - guest RPX sha256 %.16s...", os::kName, g_ppc_rpx_sha256);

    for (auto& r : scan_roots) scan(r);
    settings_load();
    loading_assets_start();
    find_game_folders();
    choose_words();
    if (g_cfg.update_dir.empty())
        fatalf("The game's update (version 208) was not found. Choose its folder in Sheikah Builder, or start with --update <folder>.");
    if (g_cfg.base_dir.empty()) logf("warning: base game not found; only update content will be available");
    logf("base:   %s", u8s(g_cfg.base_dir).c_str());
    logf("update: %s", u8s(g_cfg.update_dir).c_str());
    logf("dlc:    %s", g_cfg.dlc_dir.empty() ? "(none)" : u8s(g_cfg.dlc_dir).c_str());
    settings_save();
    logf("startup: settings saved");

    mem_init();
    threads_init();
    logf("startup: memory and threads ready");
    load_rpx(g_cfg.update_dir / "code" / "U-King.rpx");

#ifndef SHEIKAH_LATTE
    g_cfg.latte = false;
#endif
    if (g_cfg.headless) g_cfg.latte = false;
    if (!g_cfg.headless && !platform_init(!g_cfg.latte)) fatalf("The game window could not be opened.");
#ifdef SHEIKAH_LATTE
    if (g_cfg.latte) {
        int w, h;
        platform_window_size(w, h);
        fs::path cache = g_cfg.user_root / "cache";
        std::error_code ec;
        fs::create_directories(cache, ec);
        prepare_open();
        if (!latte_init(platform_native_window(), w, h, u8s(cache).c_str()))
            fatalf("Vulkan could not be started. Install the newest driver for your graphics card.");
        platform_on_resize(latte_set_window_size);
    }
#endif
    hle_init();
    mods_init();
    if (std::string note = saves_startup(); !note.empty()) overlay_notify(note, 6000);
    if (saves_none_yet() && !saves_import_pending() && !saves_other_copy().empty())
        overlay_notify("Another copy of Sheikah Recomp has a save. Press F1 and open Saves to bring it here.", 12000);
    if (g_first_setup) overlay_notify("Picture settings chosen for this PC: " + hardware_summary() + " Change them with F1.", 9000);
#ifdef SHEIKAH_LATTE
    if (wants_start_screen()) {
        menu_other_card();
        run_start_screen();
        mods_init();
        if (saves_reopen() || saves_import_pending())
            if (const std::string note = saves_startup(); !note.empty()) overlay_notify(note, 6000);
    }
    dlc_check();
    menu_game_loads();
    shaders_clear_if_asked();
#endif
    voices_choose();
    boot_begin();
    pump_while([] {
        mods_prepare([](int done, int all) { boot_set_detail("Combining mods: " + std::to_string(done) + " of " + std::to_string(all)); });
        boot_set_detail("");
    });
#ifdef SHEIKAH_LATTE
    if (g_cfg.latte) {
        pump_while([] {
            std::vector<GameSection> secs;
            for (auto& s : g_rpx.sections) secs.push_back({s.addr, s.size, s.type, s.flags});
            game_code_ready({g_rpx.text_start, g_rpx.text_end, secs.data(), (uint32_t)secs.size(), g_rpx.patch_crc,
                             g_rpx.far_branches.data(), (uint32_t)g_rpx.far_branches.size()});
            play_init();
            ground_colours_install();
        });
    }
#endif
    mods_finish_conflicts();
#ifdef SHEIKAH_LATTE
    if (g_cfg.latte) latte_title_started();
#endif

    std::thread game([] {
        run_main_thread();
        g_quit = true;
    });
    game.detach();

    std::vector<int> shots;
    if (const char* e = getenv("SHEIKAH_SHOT")) {
        std::string str = e;
        for (size_t p = 0; p < str.size();) {
            size_t q = str.find(',', p);
            shots.push_back(atoi(str.substr(p, q - p).c_str()));
            p = q == std::string::npos ? str.size() : q + 1;
        }
    }
    std::vector<int> menu_toggles;
    if (const char* e = getenv("SHEIKAH_MENU")) {
        std::string str = e;
        for (size_t p = 0; p < str.size();) {
            size_t q = str.find(',', p);
            menu_toggles.push_back(atoi(str.substr(p, q - p).c_str()));
            p = q == std::string::npos ? str.size() : q + 1;
        }
    }
    std::vector<std::pair<double, std::string>> timed_settings;
    if (const char* e = getenv("SHEIKAH_SET")) {
        std::string str = e;
        for (size_t p = 0; p < str.size();) {
            size_t q = str.find(';', p);
            std::string item = str.substr(p, q - p);
            if (size_t c = item.find(':'); c != std::string::npos) timed_settings.emplace_back(atof(item.c_str()), item.substr(c + 1));
            p = q == std::string::npos ? str.size() : q + 1;
        }
    }
    auto start = std::chrono::steady_clock::now();
    while (!g_quit) {
        if (!timed_settings.empty() &&
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() >= timed_settings.front().first) {
            const std::string& kv = timed_settings.front().second;
            if (size_t eq = kv.find('='); eq != std::string::npos) {
                settings_apply(settings(), kv.substr(0, eq), kv.substr(eq + 1));
                logf("settings: %s", kv.c_str());
                g_settings_dirty = true;
            }
            timed_settings.erase(timed_settings.begin());
        }
        if (!menu_toggles.empty() &&
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() >= menu_toggles.front()) {
            overlay_toggle_menu();
            menu_toggles.erase(menu_toggles.begin());
        }
        if (!shots.empty() && !g_cfg.headless) {
            double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            if (t >= shots.front()) {
                std::string name = "shot_" + std::to_string(shots.front()) + ".png";
                logf("screenshot %s: %s", name.c_str(), platform_screenshot(name.c_str()) ? "ok" : "failed");
                shots.erase(shots.begin());
            }
        }
        if (!g_cfg.headless) {
            ui_script_tick(std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
            platform_pump();
            if (g_cfg.latte) {
                platform_wait_events(4);
            } else {
                uint32_t c = g_gx2_clear_rgba;
                platform_present((c >> 24) / 255.f, ((c >> 16) & 0xFF) / 255.f, ((c >> 8) & 0xFF) / 255.f);
            }
        } else {
            boot_tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
        if (g_cfg.seconds > 0 &&
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() > g_cfg.seconds) {
            uint32_t flips = (uint32_t)g_gx2_frames.load(), draws = 0;
#ifdef SHEIKAH_LATTE
            if (g_cfg.latte) latte_stats(&flips, &draws);
#endif
            logf("--seconds elapsed (%u frames presented, %u draw calls); exiting", flips, draws);
            if (getenv("SHEIKAH_DUMP_THREADS")) threads_dump();
            break;
        }
    }
    g_quit = true;
    if (!g_cfg.headless) platform_shutdown();
    logf("exit");
    platform_relaunch_if_asked();
    exit_process(0);
}

#ifndef SHEIKAH_LATTE
bool overlay_menu_open() { return false; }
void overlay_toggle_menu() {}
void overlay_toggle_console() {}
void overlay_set_menu(bool) {}
void overlay_notify(const std::string& text, int) { logf("%s", text.c_str()); }
#endif
