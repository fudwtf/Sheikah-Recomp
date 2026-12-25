#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct WorldPlace {
    std::string name, kind, flag, id;
    float x = 0, y = 0, z = 0;
    float mark_x = 0, mark_z = 0;
    bool from_air = false;
};
struct WorldStart {
    std::string name, square;
    float x = 0, y = 0, z = 0;
};
struct WorldKorok {
    uint32_t flag = 0;
    float x = 0, y = 0, z = 0;
};
struct WorldItem {
    std::string actor, name, set;
    int stars = 0, life = 0;
};
struct WorldData {
    std::vector<WorldPlace> places;
    std::vector<WorldStart> starts;
    std::vector<WorldKorok> koroks;
    std::vector<WorldItem> items;
};

struct FontSheet {
    std::vector<uint8_t> first;
    uint32_t width = 0, height = 0, cell_w = 0, cell_h = 0;
};

struct IconPicture { std::vector<uint8_t> raw; uint32_t width = 0, height = 0; int code = 0; };

uint32_t crc32_of(const std::string& s);
std::vector<FontSheet> font_sheets();
std::vector<IconPicture> icon_pictures();
std::vector<uint8_t> yaz0_unpack(const std::vector<uint8_t>& d);
void world_data_start();
const WorldData* world_data();
std::string world_text(const std::string& label);
