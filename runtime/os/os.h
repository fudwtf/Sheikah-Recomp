#pragma once
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#if defined(__x86_64__)
#include <x86intrin.h>
#endif

namespace os {
#if defined(_WIN32)
constexpr const char* kName = "Windows";
constexpr const char* kBin = "Recycle Bin";
#elif defined(__APPLE__)
constexpr const char* kName = "macOS";
constexpr const char* kBin = "Trash";
#else
constexpr const char* kName = "Linux";
constexpr const char* kBin = "Trash";
#endif

inline void relax() {
#if defined(__x86_64__)
    _mm_pause();
#else
    __asm__ volatile("yield");
#endif
}

inline uint64_t cycles() {
#if defined(__x86_64__)
    return __rdtsc();
#else
    uint64_t v;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v));
    return v;
#endif
}

constexpr unsigned kForever = ~0u;
void yield();
void precise_sleep(uint64_t ns);
void wait_while(const void* word, uint32_t seen, unsigned ms = kForever);
void wake_one(const void* word);
void wake_all(const void* word);
void lower_priority(int steps);
void start_thread(void (*fn)(void*), void* user);
unsigned long thread_id();

class Bell {
public:
    Bell();
    void ring() {
        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (m_waits.load(std::memory_order_relaxed) && m_waits.exchange(0)) sound();
    }
    template <class F>
    void wait(uint64_t ns, F ready) {
        m_waits.store(1);
        if (!ready()) rest(ns);
        m_waits.store(0, std::memory_order_relaxed);
    }

private:
    void sound();
    void rest(uint64_t ns);
    std::atomic<uint32_t> m_waits{0};
    void* m_event = nullptr;
    void* m_timer = nullptr;
};

std::filesystem::path program();
std::filesystem::path outer_program();
std::filesystem::path beside(std::string_view name);
std::filesystem::path data_home();
std::filesystem::path path_from_env(const char* name);
std::filesystem::path launcher_data();
std::filesystem::path user_root();
std::vector<std::filesystem::path> game_places();

std::string processor();
bool has_sse42();
bool has_avx2();
uint64_t memory_total();
uint64_t memory_free();
uint64_t memory_used();
std::pair<std::string, std::string> machine();
struct Card { std::string name; unsigned maker = 0; uint64_t memory = 0; };
std::vector<Card> cards();
void screen(int& w, int& h, int& hz);
enum class Letters { Plain, Japanese, Heading };
std::vector<std::string> fonts(Letters kind);
std::filesystem::path steam_folder();
bool steam_running();

std::vector<std::string> arguments(int argc, char** argv);
void remember_arguments(int argc, char** argv);
void prepare_process();
bool start_again();
void wait_for_process(const char* id);
void use_terminal();
void window_icon(void* window);
bool window_picture(void* window, std::vector<uint32_t>& pixels, int& w, int& h);
const uint8_t* embedded(const char* name);
void* load_library(const std::filesystem::path& p);
void* library_symbol(void* library, const char* name);

void message(const std::string& text, bool error);
void set_env(const char* name, const std::string& value);
bool local_time(time_t t, tm& out);
bool same_text(std::string_view a, std::string_view b);
bool starts_with(std::string_view text, std::string_view head);

FILE* open_file(const std::filesystem::path& p, const char* mode);
bool seek_file(FILE* f, uint64_t at);
void write_through(FILE* f);
std::filesystem::path any_case(const std::filesystem::path& p);
bool read_own(const void* from, void* to, size_t size);
const uint8_t* map_file(const std::filesystem::path& p, uint64_t& size);
void unmap_file(const uint8_t* view, uint64_t size);
void* map_shared(const std::filesystem::path& p, size_t size);
std::string file_url(const std::filesystem::path& p);
bool to_bin(const std::filesystem::path& p);
bool unpack(const std::filesystem::path& archive, const std::filesystem::path& to, std::string& why);
bool download(const std::string& url, size_t most, std::vector<uint8_t>& out);

struct Sha256 {
    Sha256();
    void add(const void* data, size_t size);
    std::string hex();

private:
    void block(const uint8_t* p);
    uint32_t h[8];
    uint8_t rest[64];
    uint64_t total = 0;
};
std::string sha256(const void* data, size_t size);
}
