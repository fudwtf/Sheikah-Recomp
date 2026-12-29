#ifdef PPC_SEPARATE_GAME
#include "runtime.h"
#include "os/os.h"

#include <fstream>
#include <unistd.h>

const PPCGame* g_ppc_game = nullptr;

namespace {
#ifdef __APPLE__
constexpr const char* kLibrary = "game.dylib";
#else
constexpr const char* kLibrary = "game.so";
#endif

bool made_for_this_version(const fs::path& folder) {
    std::ifstream f(folder / "work" / "build.stamp");
    bool version = false, avx2 = true;
    for (std::string line; std::getline(f, line);) {
        version |= line == "version=" SHEIKAH_VERSION;
        avx2 &= line != "avx2=0";
    }
    return version && (!avx2 || os::has_avx2());
}

fs::path find_library() {
    std::error_code ec;
    if (const char* own = getenv("SHEIKAH_GAME_CODE"); own && *own) return u8p(own);
    if (const fs::path p = os::beside(kLibrary); fs::is_regular_file(p, ec)) return p;
    const fs::path made = g_cfg.user_root / "game";
    return fs::is_regular_file(made / kLibrary, ec) && made_for_this_version(made) ? made / kLibrary : fs::path();
}

[[noreturn]] void open_builder() {
    const std::string builder = os::beside("SheikahBuilder").string();
    if (!g_cfg.headless && !g_cfg.prepare_only) execl(builder.c_str(), builder.c_str(), (char*)nullptr);
    fatalf("The game is not built yet. Run Sheikah Builder first.");
}
}

void game_code_make(char** argv) {
    const std::string builder = os::beside("SheikahBuilder").string();
    execv(builder.c_str(), argv);
    printf("SheikahBuilder could not be started.\n");
    _exit(1);
}

void game_code_load() {
    const fs::path p = find_library();
    if (p.empty()) open_builder();
    void* library = os::load_library(p);
    const auto* game = library ? (const PPCGame*)os::library_symbol(library, "sheikah_game") : nullptr;
    if (!game || game->layout != kPPCGameLayout || game->context_size != sizeof(PPCContext)) {
        logf("game code: %s cannot be used", u8s(p).c_str());
        open_builder();
    }
    g_ppc_game = game;
    logf("game code: %s", u8s(p).c_str());
}
#endif
