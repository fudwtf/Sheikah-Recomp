#pragma once

enum : int { kNoYiga = 1, kNoSkeletons = 2, kNoKeese = 4, kNoChuchus = 8, kNoOctoroks = 16, kNoLizalfos = 32, kNoAnimals = 64 };

struct Tweaks {
    int scene_w = 1280, scene_h = 720;
    int hud = 0;
    int fps = 60;
    bool quick_travel = false;
    float actors = 1, objects = 1, trees = 0.5f, grass = 1000;
    float fov = 1, menu_speed = 1, wear = 1, arrow_speed = 1;
    bool far_sight = false, more_memory = false;
    bool stamina = false, hearts = false, arrows = false, amiibo = false, stamps = false;
    bool urbosa = false, revali = false, daruk = false, mipha = false, cycle_energy = false, cycle_everywhere = false;
    int master_flags = 0x1F9, no_spawn = 0;
    bool master_damage_all = false;
    bool operator==(const Tweaks&) const = default;
};

void tweaks_start(const Tweaks& t);
void tweaks_change(const Tweaks& t);
