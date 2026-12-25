#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct PlaySpot {
    std::string name;
    float x = 0, y = 0, z = 0;
    bool from_air = false;
    bool turn = false;
    float yaw = 0, pitch = 0;
};

struct PlayStatus {
    bool in_world = false;
    float x = 0, y = 0, z = 0;
    int life = 0, max_life = 0;
    int koroks_found = 0, koroks_total = 0;
    bool traveling = false;
    float travel_left = 0;
    std::string travel_name, stage;
    bool in_control = false, entering = false;
    bool photo = false, path_playing = false, path_loop = false;
    int keyframes = 0;
    float path_seconds = 0;
    int target_life = 0, target_max = 0, target_hit = 0;
    double target_age = 1e9;
    float hour = 0, stamina = 0;
    int rupees = 0;
    double uptime = 0, fps = 0;
    uint64_t frame = 0;
};
PlayStatus play_status();
bool play_log();
struct ItemLabel { float x = 0, y = 0; int now = 0, full = 0; };
std::vector<ItemLabel> play_item_labels();
bool play_durability_prompt();
struct QuickView { bool on = false, sort = false, drop = false, back = false, swap = false; };
QuickView play_quick();
bool play_place_visited(size_t index);
bool play_korok_found(size_t index);

void play_travel(const PlaySpot& to);
void play_inside(const std::string& map, const std::string& start);

void play_item(const std::string& actor, int count);
void play_rupees(int count);
void play_heal();
void play_life(int quarters);
void play_chest(const std::string& actor);
void play_travel_stop();
enum GameOption { kCameraInvertY, kCameraInvertX, kCameraSpeed, kJumpSwap, kMotionAim, kMapNorth, kHudPro, kTextOpaque, kAmiiboRune, kFurigana, kGameOptions };
int game_option(int id);
int game_option_default(int id);
void game_option_set(int id, int value);
void play_hearts(int count);
void play_hour(float hour);
void play_blood_moon();

void play_photo_toggle();
bool play_photo_active();
bool play_photo_key(int scancode);
struct PhotoFilter { const char* name; int saturation, contrast, temperature, exposure; };
const PhotoFilter* play_photo_filter();
struct FreeCamera { float x = 0, y = 0, z = 0, yaw = 0, pitch = 0; };
FreeCamera play_camera();
bool play_mirrored();

struct BenchView { bool on = false; float x = 0, y = 0, z = 0, yaw = 0, pitch = 0; };
void play_bench_view(const BenchView& v);
