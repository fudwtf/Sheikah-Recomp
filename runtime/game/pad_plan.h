#pragma once
#include <array>

namespace pads {
enum Key { East, South, North, West, Up, Down, Left, Right, LeftStick, RightStick, Plus, Minus, LeftBumper, RightBumper, LeftTrigger, RightTrigger, KeyCount };

struct Spot { float x, y, half_w, half_h; };
struct View { bool top; float x, y, side; };

constexpr float kFrontWidth = 380, kFrontHeight = 190, kTopWidth = 380, kTopHeight = 92;
constexpr int kPictures = 7, kFirstView = 2;

struct Plan {
    Spot stick[2], cross, faces, plus, minus, bumper, trigger;
    float face_radius;
    View view[kPictures - kFirstView];

    constexpr Spot at(int key) const {
        const auto side = [](Spot s, float way) { return Spot{s.x * way, s.y, s.half_w, s.half_h}; };
        const auto around = [](const Spot& s, int way, float r) {
            constexpr float dx[] = {1, 0, 0, -1}, dy[] = {0, -1, 1, 0};
            return Spot{s.x + dx[way] * s.half_w, s.y + dy[way] * s.half_h, r, r};
        };
        constexpr int ways[] = {2, 1, 3, 0};
        switch (key) {
        case East: case South: case North: case West: return around(faces, key, face_radius);
        case Up: case Down: case Left: case Right: return around(cross, ways[key - Up], cross.half_w * 0.5f);
        case LeftStick: return stick[0];
        case RightStick: return stick[1];
        case Plus: return plus;
        case Minus: return minus;
        case LeftBumper: return side(bumper, -1);
        case RightBumper: return bumper;
        case LeftTrigger: return side(trigger, -1);
        default: return trigger;
        }
    }
};

enum Device { Deck, Xbox, DualSense, DualShock, SwitchPro, DeviceCount };

constexpr std::array<Plan, DeviceCount> kPlans = {{
    {{{-124, 40, 14, 14}, {124, 40, 14, 14}}, {-157, 42, 8, 8}, {157, 42, 10, 10}, {135, 60, 4.6f, 2.2f}, {-135, 60, 4.6f, 2.2f}, {142, 2, 30, 6}, {146, 20, 24, 11}, 4.9f,
     {{true, -140, 6, 92}, {true, 140, 6, 92}, {false, 128, 14, 140}, {false, -128, 14, 140}, {false, 0, 10, 290}}},
    {{{-77, 40, 18, 18}, {46, -4, 18, 18}}, {-38, -5, 14, 14}, {80, 41, 18, 18}, {21, 41, 5.4f, 5.4f}, {-21, 41, 5.4f, 5.4f}, {76, -1, 34, 7}, {88, 19, 17, 14}, 9.2f,
     {{true, -80, 6, 92}, {true, 80, 6, 92}, {false, 64, 6, 150}, {false, -64, 6, 150}, {false, 0, 42, 100}}},
    {{{-41.5f, 22, 17, 17}, {41.5f, 22, 17, 17}}, {-80, 51, 15, 15}, {80, 51, 18.5f, 18.5f}, {60, 79, 3.4f, 5.6f}, {-60, 79, 3.4f, 5.6f}, {92, 1, 19, 8.5f}, {92, 21, 17, 13}, 8.6f,
     {{true, -90, 6, 92}, {true, 90, 6, 92}, {false, 62, 18, 150}, {false, -62, 18, 150}, {false, 0, 60, 170}}},
    {{{-47.5f, -1, 19.5f, 19.5f}, {47.5f, -1, 19.5f, 19.5f}}, {-93, 41, 16, 16}, {93, 41, 21, 21}, {60.5f, 69, 4.6f, 8}, {-60.5f, 69, 4.6f, 8}, {93, 1, 20, 7.5f}, {93, 19, 17, 13}, 9.2f,
     {{true, -90, 6, 92}, {true, 90, 6, 92}, {false, 70, 10, 165}, {false, -70, 10, 165}, {false, 0, 50, 170}}},
    {{{-77, 46, 16, 16}, {37, 7, 16, 16}}, {-42, 7, 14, 14}, {77, 46, 19, 19}, {33, 65, 5.2f, 5.2f}, {-33, 65, 5.2f, 5.2f}, {80, 0, 34, 7}, {86, 19, 24, 12}, 9.2f,
     {{true, -84, 6, 92}, {true, 84, 6, 92}, {false, 60, 10, 160}, {false, -60, 10, 160}, {false, 0, 55, 120}}},
}};
}
