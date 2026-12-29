#include "achievements.h"
#include "menu/ui.h"
#include "play.h"
#include "play_guest.h"
#include "world_data.h"

#include <atomic>
#include <vector>

namespace {
enum Tally { kShrines, kNewShrines, kTowers, kBeasts, kKoroks, kMazes, kLynels, kGuardians, kGanon, kRupees, kParaglider, kPurah, kImpa, kMemories, kMasterSword,
    kHouse, kTarrey, kHestu, kIsland, kHinox, kTalus, kMolduga, kHorse, kSwordTrials, kBallad, kMedallion, kTallies };

struct Flag { Tally tally; uint32_t crc; bool number; };
struct Goal { const char* event; Tally tally; int need; };

constexpr Goal kGoals[] = {
    {"shrine_1", kShrines, 1}, {"shrine_10", kShrines, 10}, {"shrine_30", kShrines, 30}, {"shrine_60", kShrines, 60}, {"shrine_90", kShrines, 90}, {"shrine_120", kShrines, 120},
    {"tower_1", kTowers, 1}, {"tower_5", kTowers, 5}, {"tower_15", kTowers, 15},
    {"beast_1", kBeasts, 1}, {"beast_2", kBeasts, 2}, {"beast_4", kBeasts, 4},
    {"korok_1", kKoroks, 1}, {"korok_50", kKoroks, 50}, {"korok_200", kKoroks, 200}, {"korok_441", kKoroks, 441}, {"korok_900", kKoroks, 900},
    {"maze_1", kMazes, 1}, {"maze_3", kMazes, 3},
    {"lynel_1", kLynels, 1}, {"lynel_10", kLynels, 10},
    {"guardian_1", kGuardians, 1}, {"guardian_20", kGuardians, 20},
    {"ganon", kGanon, 1}, {"rupees_10000", kRupees, 10000},
    {"paraglider", kParaglider, 1}, {"purah", kPurah, 1}, {"impa", kImpa, 1}, {"memories", kMemories, 1}, {"master_sword", kMasterSword, 1},
    {"house", kHouse, 1}, {"tarrey_town", kTarrey, 1}, {"hestu", kHestu, 1}, {"eventide", kIsland, 1},
    {"all_hinox", kHinox, 1}, {"all_talus", kTalus, 1}, {"all_molduga", kMolduga, 1}, {"horse", kHorse, 1},
    {"sword_trials", kSwordTrials, 1}, {"champions_ballad", kBallad, 1}, {"medallion", kMedallion, 1}, {"dlc_shrine_16", kNewShrines, 16},
};

std::vector<Flag> all_flags() {
    std::vector<Flag> out;
    const auto one = [&](Tally t, const std::string& name, bool number = false) { out.push_back({t, crc32_of(name), number}); };
    const auto numbered = [&](Tally t, const char* form, int first, int last) {
        for (int i = first; i <= last; i++) {
            char name[64];
            snprintf(name, sizeof name, form, i);
            one(t, name);
        }
    };
    numbered(kShrines, "Clear_Dungeon%03d", 0, 119);
    numbered(kNewShrines, "Clear_Dungeon%03d", 120, 135);
    numbered(kTowers, "MapTower_%02d", 1, 15);
    for (const char* n : {"Electric", "Fire", "Water", "Wind"}) one(kBeasts, std::string("Clear_Remains") + n);
    one(kKoroks, "HiddenKorok_Number", true);
    for (const char* n : {"Cliff_Maze_Finish", "Desert_Maze_Finish", "Solitary_Maze_Finish"}) one(kMazes, n);
    for (const char* n : {"Junior", "Middle", "Senior", "Dark", "Gold"}) one(kLynels, std::string("Defeated_Enemy_Lynel_") + n + "_Num", true);
    for (const char* n : {"A", "B", "C"}) one(kGuardians, std::string("Defeated_Enemy_Guardian_") + n + "_Num", true);
    one(kGanon, "Defeated_Enemy_GanonBeast_Num", true);
    one(kGanon, "GanonQuest_Finished");
    one(kRupees, "CurrentRupee", true);
    one(kParaglider, "IsGet_PlayerStole2");
    one(kPurah, "Hateno_SheikPad_PowerUp_Finish");
    one(kImpa, "Find_Impa_Finish");
    one(kMemories, "PictureMemory_Finish");
    one(kMasterSword, "Get_MasterSword_Finish");
    one(kMasterSword, "IsGet_Weapon_Sword_070");
    one(kHouse, "HatenoMini_MyHome_Finish");
    one(kTarrey, "UMiiMini_MakeVillage_Finish");
    one(kHestu, "OldKorok_Help_Finish");
    one(kIsland, "NakedIsland_Finish");
    one(kHinox, "IsGet_Obj_ProofGiantKiller");
    one(kTalus, "IsGet_Obj_ProofGolemKiller");
    one(kMolduga, "IsGet_Obj_ProofSandwormKiller");
    one(kHorse, "Horse_Is_Registration");
    one(kSwordTrials, "100enemy_Finish");
    one(kBallad, "BalladOfHeroes_Finish");
    one(kMedallion, "IsGet_Obj_WarpDLC");
    return out;
}

std::atomic<bool> g_loaded{true}, g_tell_loaded{false}, g_cheated{false};

bool cheats_on() {
    const Settings& s = settings();
    return s.infinite_hearts || s.infinite_stamina || s.infinite_arrows || s.infinite_amiibo || s.infinite_urbosa || s.infinite_revali || s.infinite_daruk || s.infinite_mipha ||
           s.infinite_motorcycle || s.infinite_rupees || s.motorcycle_everywhere || s.durability != 100 || s.arrow_speed != 100 || s.master_no_one_hit || !s.master_no_stun_lock ||
           !s.master_regen || !s.master_random_fire || !s.master_short_notice || s.master_damage || s.no_yiga || s.no_skeletons || s.no_keese || s.no_chuchus || s.no_octoroks ||
           s.no_lizalfos || s.no_animals;
}

std::string frame_field() { return ",\"frame\":" + std::to_string(play_status().frame); }
}

void achievements_save_loaded() { g_loaded = g_tell_loaded = true; }
void achievements_cheated() { g_cheated = true; }

void achievements_tick(PPCContext& ctx, bool world, bool in_control, float seconds) {
    static const bool on = launcher_line_open();
    if (!on) return;
    static const std::vector<Flag> flags = all_flags();
    static bool had[std::size(kGoals)] = {}, told_cheats = false, first = true;
    static int64_t sums[kTallies] = {};
    static size_t next = 0;
    static float calm = 0;
    if (g_tell_loaded.exchange(false)) launcher_line_send("{\"t\":\"save_loaded\"" + frame_field() + "}");
    if (g_loaded.exchange(false)) {
        first = true;
        calm = 0;
    }
    if (!world) {
        next = 0;
        return;
    }
    if (!told_cheats && (g_cheated || cheats_on())) {
        told_cheats = true;
        launcher_line_send(R"({"t":"casual","reason":"cheats"})");
    }
    if (first && calm < 2) {
        calm = in_control ? calm + seconds : 0;
        next = 0;
        return;
    }
    if (!next) std::fill(std::begin(sums), std::end(sums), 0);
    for (int i = 0; i < 10 && next < flags.size(); i++, next++) {
        const Flag& f = flags[next];
        sums[f.tally] += std::max(0, guest::flag_stored(ctx, f.crc, f.number));
    }
    if (next < flags.size()) return;
    next = 0;
    for (size_t i = 0; i < std::size(kGoals); i++) {
        const bool now = sums[kGoals[i].tally] >= kGoals[i].need;
        if (now && (first || !had[i])) {
            logf("achievements: %s%s", kGoals[i].event, first ? ", had already" : "");
            launcher_line_send(std::string("{\"t\":\"event\",\"name\":\"") + kGoals[i].event + "\"" + frame_field() + (first ? ",\"earlier\":true}" : "}"));
        }
        had[i] = now;
    }
    if (first)
        logf("achievements: shrines %lld, towers %lld, beasts %lld, Koroks %lld, Lynels %lld, Guardians %lld", (long long)sums[kShrines], (long long)sums[kTowers], (long long)sums[kBeasts],
             (long long)sums[kKoroks], (long long)sums[kLynels], (long long)sums[kGuardians]);
    first = false;
}
