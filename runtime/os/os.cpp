#include "os.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cstdlib>
#include <cstring>

namespace fs = std::filesystem;

namespace os {
std::filesystem::path beside(std::string_view name) {
    const fs::path folder = program().parent_path();
#ifdef __APPLE__
    std::error_code ec;
    if (const fs::path inside = folder / ".." / "Resources" / name; !fs::exists(folder / name, ec) && fs::exists(inside, ec)) return inside;
#endif
    return folder / fs::path(name);
}

fs::path launcher_data() {
    static const fs::path found = [] {
        if (const fs::path given = path_from_env("RECOMPLAUNCHER_DATA"); !given.empty()) return given;
        const fs::path here = program().parent_path();
        std::error_code ec;
        for (const fs::path& install : {here, here.parent_path().parent_path()})
            if (const fs::path data = install / "recompdata"; fs::is_regular_file(data / "settings.ini", ec)) return data;
        return fs::path();
    }();
    return found;
}

fs::path user_root() {
    for (const fs::path& given : {path_from_env("SHEIKAH_USER_ROOT"), launcher_data()})
        if (!given.empty()) return given;
    const fs::path home = data_home();
    return home.empty() ? home : home / "SheikahRecomp";
}

#if defined(__x86_64__)
bool has_sse42() {
    __builtin_cpu_init();
    return __builtin_cpu_supports("ssse3") && __builtin_cpu_supports("sse4.2") && __builtin_cpu_supports("popcnt");
}

bool has_avx2() {
    __builtin_cpu_init();
    const char* off = getenv("SHEIKAH_NO_AVX2");
    return !(off && *off) && __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma") && __builtin_cpu_supports("bmi") &&
           __builtin_cpu_supports("bmi2") && __builtin_cpu_supports("lzcnt") && __builtin_cpu_supports("f16c") && __builtin_cpu_supports("movbe");
}
#else
bool has_sse42() { return true; }
bool has_avx2() { return true; }
#endif

std::string file_url(const fs::path& p) {
    std::error_code ec;
    const auto text = fs::absolute(p, ec).generic_u8string();
#ifdef _WIN32
    return "file:///" + std::string(text.begin(), text.end());
#else
    std::string url = "file://";
    for (const char8_t c : text) {
        char hex[4];
        snprintf(hex, sizeof hex, "%%%02X", (unsigned)c);
        if (c < 0x80 && (isalnum(c) || strchr("/-_.~", c))) url += (char)c;
        else url += hex;
    }
    return url;
#endif
}

bool same_text(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](unsigned char x, unsigned char y) { return tolower(x) == tolower(y); });
}

bool starts_with(std::string_view text, std::string_view head) { return text.size() >= head.size() && same_text(text.substr(0, head.size()), head); }

namespace {
constexpr uint32_t kRound[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74,
    0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d,
    0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e,
    0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
    0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
}

Sha256::Sha256() : h{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19} {}

void Sha256::block(const uint8_t* p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[i * 4] << 24 | p[i * 4 + 1] << 16 | p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (int i = 16; i < 64; i++)
        w[i] = w[i - 16] + w[i - 7] + (std::rotr(w[i - 15], 7) ^ std::rotr(w[i - 15], 18) ^ w[i - 15] >> 3) + (std::rotr(w[i - 2], 17) ^ std::rotr(w[i - 2], 19) ^ w[i - 2] >> 10);
    uint32_t v[8];
    memcpy(v, h, sizeof v);
    for (int i = 0; i < 64; i++) {
        const uint32_t a = v[0], e = v[4];
        const uint32_t t = v[7] + (std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25)) + ((e & v[5]) ^ (~e & v[6])) + kRound[i] + w[i];
        const uint32_t u = (std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22)) + ((a & v[1]) ^ (a & v[2]) ^ (v[1] & v[2]));
        memmove(v + 1, v, 7 * sizeof v[0]);
        v[4] += t;
        v[0] = t + u;
    }
    for (int i = 0; i < 8; i++) h[i] += v[i];
}

void Sha256::add(const void* data, size_t size) {
    const uint8_t* p = (const uint8_t*)data;
    const size_t held = total % 64;
    total += size;
    if (held) {
        const size_t n = std::min(size, 64 - held);
        memcpy(rest + held, p, n);
        p += n;
        size -= n;
        if (held + n < 64) return;
        block(rest);
    }
    for (; size >= 64; p += 64, size -= 64) block(p);
    memcpy(rest, p, size);
}

std::string Sha256::hex() {
    const uint64_t bits = total * 8;
    const uint8_t end = 0x80, none = 0;
    add(&end, 1);
    while (total % 64 != 56) add(&none, 1);
    uint8_t length[8];
    for (int i = 0; i < 8; i++) length[i] = (uint8_t)(bits >> (56 - 8 * i));
    add(length, 8);
    char text[65];
    for (int i = 0; i < 8; i++) snprintf(text + i * 8, 9, "%08x", h[i]);
    return text;
}

std::string sha256(const void* data, size_t size) {
    Sha256 s;
    s.add(data, size);
    return s.hex();
}
}
