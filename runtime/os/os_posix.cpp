#ifndef _WIN32
#include "os.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <pthread.h>
#include <sched.h>
#include <shared_mutex>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>
#ifdef __APPLE__
#include <libproc.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <sys/sysctl.h>
extern "C" int __ulock_wait(uint32_t operation, void* addr, uint64_t value, uint32_t timeout_us);
extern "C" int __ulock_wake(uint32_t operation, void* addr, uint64_t wake_value);
#else
#include <linux/futex.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#endif

extern char** environ;
namespace fs = std::filesystem;

#ifdef SHEIKAH_RES_DIR
#ifdef __APPLE__
__asm__(".section __TEXT,__const\n.globl _sheikah_glyph_font\n.private_extern _sheikah_glyph_font\n.p2align 4\n_sheikah_glyph_font:\n"
        ".incbin \"" SHEIKAH_RES_DIR "/FiraSans-SemiBold.ttf\"\n.byte 0\n.text\n");
#else
__asm__(".pushsection .rodata,\"a\"\n.globl sheikah_glyph_font\n.hidden sheikah_glyph_font\n.p2align 4\nsheikah_glyph_font:\n"
        ".incbin \"" SHEIKAH_RES_DIR "/FiraSans-SemiBold.ttf\"\n.byte 0\n.popsection\n");
#endif
extern "C" __attribute__((visibility("hidden"))) const uint8_t sheikah_glyph_font[];
#endif

namespace os {
namespace {
fs::path home() {
    const char* h = getenv("HOME");
    return h && *h ? fs::path(h) : fs::path("/tmp");
}

int run(const std::vector<std::string>& args) {
    std::vector<char*> argv;
    for (const std::string& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    posix_spawn_file_actions_t quiet;
    posix_spawn_file_actions_init(&quiet);
    posix_spawn_file_actions_addopen(&quiet, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&quiet, 1, "/dev/null", O_WRONLY, 0);
    pid_t pid = 0;
    const int failed = posix_spawnp(&pid, argv[0], &quiet, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&quiet);
    if (failed) return 127;
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

#ifdef __APPLE__
std::string about(const char* what) {
    char text[256] = {};
    size_t n = sizeof text - 1;
    return sysctlbyname(what, text, &n, nullptr, 0) ? std::string() : std::string(text);
}
#else
std::string first_line(const char* file) {
    std::string line;
    std::ifstream f(file);
    std::getline(f, line);
    return line;
}

uint64_t meminfo(const char* key) {
    std::ifstream f("/proc/meminfo");
    for (std::string line; std::getline(f, line);)
        if (line.rfind(key, 0) == 0) return strtoull(line.c_str() + strlen(key), nullptr, 10) * 1024;
    return 0;
}

struct Listing {
    timespec changed{};
    std::unordered_map<std::string, std::string> names;
};

std::string small(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return s;
}

std::optional<std::string> entry_of(const std::string& folder, const std::string& name) {
    static std::shared_mutex mtx;
    static std::unordered_map<std::string, std::shared_ptr<const Listing>> known;
    struct stat about{};
    if (stat(folder.c_str(), &about) || !S_ISDIR(about.st_mode)) return {};
    std::shared_ptr<const Listing> list;
    {
        std::shared_lock lk(mtx);
        if (const auto it = known.find(folder); it != known.end()) list = it->second;
    }
    if (!list || list->changed.tv_sec != about.st_mtim.tv_sec || list->changed.tv_nsec != about.st_mtim.tv_nsec) {
        auto fresh = std::make_shared<Listing>();
        fresh->changed = about.st_mtim;
        DIR* d = opendir(folder.c_str());
        if (!d) return {};
        while (const dirent* e = readdir(d)) fresh->names.emplace(small(e->d_name), e->d_name);
        closedir(d);
        list = fresh;
        std::unique_lock lk(mtx);
        known[folder] = std::move(fresh);
    }
    const auto it = list->names.find(small(name));
    if (it == list->names.end()) return {};
    return it->second;
}
#endif

std::vector<std::string>& own_arguments() {
    static std::vector<std::string> all;
    return all;
}

#ifndef __APPLE__
std::string matching_font(const char* wanted) {
    void* lib = dlopen("libfontconfig.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return {};
    const auto init = (int (*)())dlsym(lib, "FcInit");
    const auto parse = (void* (*)(const unsigned char*))dlsym(lib, "FcNameParse");
    const auto substitute = (int (*)(void*, void*, int))dlsym(lib, "FcConfigSubstitute");
    const auto defaults = (void (*)(void*))dlsym(lib, "FcDefaultSubstitute");
    const auto match = (void* (*)(void*, void*, int*))dlsym(lib, "FcFontMatch");
    const auto text = (int (*)(const void*, const char*, int, unsigned char**))dlsym(lib, "FcPatternGetString");
    const auto destroy = (void (*)(void*))dlsym(lib, "FcPatternDestroy");
    if (!init || !parse || !substitute || !defaults || !match || !text || !destroy || !init()) return {};
    void* pattern = parse((const unsigned char*)wanted);
    if (!pattern) return {};
    substitute(nullptr, pattern, 0);
    defaults(pattern);
    int result = 0;
    void* found = match(nullptr, pattern, &result);
    unsigned char* file = nullptr;
    std::string out;
    if (found && !text(found, "file", 0, &file) && file) out = (const char*)file;
    if (found) destroy(found);
    destroy(pattern);
    const std::string end = small(fs::path(out).extension().string());
    return end == ".ttf" || end == ".otf" || end == ".ttc" ? out : std::string();
}
#endif
}

void yield() { sched_yield(); }

void precise_sleep(uint64_t ns) {
    if (!ns) return yield();
    timespec t{(time_t)(ns / 1000000000), (long)(ns % 1000000000)};
    while (nanosleep(&t, &t) && errno == EINTR) {}
}

#ifdef __APPLE__
void wait_while(const void* word, uint32_t seen, unsigned ms) { __ulock_wait(0x01000001, const_cast<void*>(word), seen, ms == kForever ? 0 : ms * 1000); }
void wake_one(const void* word) { __ulock_wake(0x01000001, const_cast<void*>(word), 0); }
void wake_all(const void* word) { __ulock_wake(0x01000101, const_cast<void*>(word), 0); }

void Bell::rest(uint64_t ns) { __ulock_wait(0x01000001, &m_waits, 1, (uint32_t)std::clamp<uint64_t>(ns / 1000, 1, 0x7FFFFFFF)); }

void lower_priority(int) { pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0); }

unsigned long thread_id() {
    uint64_t id = 0;
    pthread_threadid_np(nullptr, &id);
    return (unsigned long)id;
}
#else
void wait_while(const void* word, uint32_t seen, unsigned ms) {
    const timespec t{(time_t)(ms / 1000), (long)(ms % 1000) * 1000000};
    syscall(SYS_futex, word, FUTEX_WAIT_PRIVATE, seen, ms == kForever ? nullptr : &t, nullptr, 0);
}
void wake_one(const void* word) { syscall(SYS_futex, word, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0); }
void wake_all(const void* word) { syscall(SYS_futex, word, FUTEX_WAKE_PRIVATE, 0x7FFFFFFF, nullptr, nullptr, 0); }

void Bell::rest(uint64_t ns) {
    const timespec t{(time_t)(ns / 1000000000), (long)(ns % 1000000000)};
    syscall(SYS_futex, &m_waits, FUTEX_WAIT_PRIVATE, 1u, &t, nullptr, 0);
}

void lower_priority(int steps) { setpriority(PRIO_PROCESS, (id_t)thread_id(), steps > 1 ? 15 : 5); }
unsigned long thread_id() { return (unsigned long)syscall(SYS_gettid); }
#endif

Bell::Bell() {}
void Bell::sound() { wake_one(&m_waits); }

void start_thread(void (*fn)(void*), void* user) {
    struct Start { void (*fn)(void*); void* user; };
    pthread_attr_t size;
    pthread_attr_init(&size);
    pthread_attr_setstacksize(&size, 8 << 20);
    pthread_attr_setdetachstate(&size, PTHREAD_CREATE_DETACHED);
    pthread_t id;
    const auto begin = [](void* p) -> void* {
        const Start s = *(Start*)p;
        delete (Start*)p;
        s.fn(s.user);
        return nullptr;
    };
    if (pthread_create(&id, &size, begin, new Start{fn, user})) abort();
    pthread_attr_destroy(&size);
}

fs::path program() {
#ifdef __APPLE__
    char exe[4096];
    uint32_t n = sizeof exe;
    if (_NSGetExecutablePath(exe, &n)) return {};
    std::error_code ec;
    return fs::canonical(exe, ec);
#else
    std::error_code ec;
    return fs::read_symlink("/proc/self/exe", ec);
#endif
}

fs::path outer_program() {
#ifndef __APPLE__
    std::error_code ec;
    if (const char* image = getenv("APPIMAGE"); image && *image == '/' && fs::is_regular_file(image, ec)) return image;
#endif
    return program();
}

std::vector<std::string> arguments(int argc, char** argv) { return argc > 1 ? std::vector<std::string>(argv + 1, argv + argc) : std::vector<std::string>(); }

fs::path path_from_env(const char* name) {
    const char* value = getenv(name);
    return value ? fs::path(value) : fs::path();
}

fs::path data_home() {
#ifdef __APPLE__
    return home() / "Library" / "Application Support";
#else
    const char* x = getenv("XDG_DATA_HOME");
    return x && *x == '/' ? fs::path(x) : home() / ".local" / "share";
#endif
}

std::vector<fs::path> game_places() {
    std::vector<fs::path> out;
    std::vector<fs::path> roots{home()};
#ifndef __APPLE__
    std::error_code ec;
    for (const char* media : {"/run/media", "/media"})
        for (auto& user : fs::directory_iterator(media, ec)) {
            roots.push_back(user.path());
            for (auto& drive : fs::directory_iterator(user.path(), ec)) roots.push_back(drive.path());
        }
    for (const char* n : {"Downloads", "Documents", "Desktop"}) out.push_back(home() / n);
    out.push_back(home() / ".var/app/info.cemu.Cemu/data/Cemu/mlc01/usr/title");
#endif
    for (const fs::path& r : roots)
        for (const char* n : {"Games", "Roms", "Wii U", "WiiU", "Cemu", "Emulation", "Emulators"}) out.push_back(r / n);
    out.push_back(data_home() / "Cemu" / "mlc01" / "usr" / "title");
    return out;
}

std::string processor() {
#ifdef __APPLE__
    const std::string name = about("machdep.cpu.brand_string");
    return name.empty() ? "unknown" : name;
#else
    std::ifstream f("/proc/cpuinfo");
    for (std::string line; std::getline(f, line);)
        if (line.rfind("model name", 0) == 0)
            if (const size_t at = line.find(": "); at != std::string::npos) return line.substr(at + 2);
    return "unknown";
#endif
}

uint64_t memory_total() {
#ifdef __APPLE__
    uint64_t v = 0;
    size_t n = sizeof v;
    return sysctlbyname("hw.memsize", &v, &n, nullptr, 0) ? 0 : v;
#else
    return meminfo("MemTotal:");
#endif
}

uint64_t memory_free() {
#ifdef __APPLE__
    vm_statistics64_data_t v{};
    mach_msg_type_number_t n = HOST_VM_INFO64_COUNT;
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&v, &n) != KERN_SUCCESS) return memory_total() / 2;
    return (uint64_t)(v.free_count + v.inactive_count + v.purgeable_count) * (uint64_t)getpagesize();
#else
    return meminfo("MemAvailable:");
#endif
}

uint64_t memory_used() {
#ifdef __APPLE__
    task_vm_info_data_t v{};
    mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
    return task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&v, &n) == KERN_SUCCESS ? v.phys_footprint : 0;
#else
    std::ifstream f("/proc/self/statm");
    uint64_t all = 0, resident = 0;
    f >> all >> resident;
    return resident * (uint64_t)getpagesize();
#endif
}

std::pair<std::string, std::string> machine() {
#ifdef __APPLE__
    return {"Apple", about("hw.model")};
#else
    return {first_line("/sys/class/dmi/id/sys_vendor"), first_line("/sys/class/dmi/id/product_name")};
#endif
}

std::vector<Card> cards() {
    std::vector<Card> out;
    void* lib = nullptr;
#ifdef __APPLE__
    const char* own = getenv("SDL_VULKAN_LIBRARY");
    for (const char* name : {own ? own : "libvulkan.1.dylib", "libvulkan.1.dylib", "libMoltenVK.dylib", "/opt/homebrew/lib/libvulkan.1.dylib", "/opt/homebrew/lib/libMoltenVK.dylib"})
#else
    for (const char* name : {"libvulkan.so.1", "libvulkan.so"})
#endif
        if ((lib = dlopen(name, RTLD_NOW | RTLD_LOCAL))) break;
    const auto find = lib ? (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr") : nullptr;
    const auto create = find ? (PFN_vkCreateInstance)find(VK_NULL_HANDLE, "vkCreateInstance") : nullptr;
    const auto listed = find ? (PFN_vkEnumerateInstanceExtensionProperties)find(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties") : nullptr;
    if (!create || !listed) return out;
    uint32_t n = 0;
    listed(nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> have(n);
    listed(nullptr, &n, have.data());
    const char* portable = "VK_KHR_portability_enumeration";
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Sheikah Recomp";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo about{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    about.pApplicationInfo = &app;
    if (std::any_of(have.begin(), have.end(), [&](const VkExtensionProperties& e) { return !strcmp(e.extensionName, portable); })) {
        about.flags = 1;
        about.enabledExtensionCount = 1;
        about.ppEnabledExtensionNames = &portable;
    }
    VkInstance instance = VK_NULL_HANDLE;
    if (create(&about, nullptr, &instance) != VK_SUCCESS) return out;
    const auto devices = (PFN_vkEnumeratePhysicalDevices)find(instance, "vkEnumeratePhysicalDevices");
    const auto describe = (PFN_vkGetPhysicalDeviceProperties)find(instance, "vkGetPhysicalDeviceProperties");
    const auto memory = (PFN_vkGetPhysicalDeviceMemoryProperties)find(instance, "vkGetPhysicalDeviceMemoryProperties");
    const auto destroy = (PFN_vkDestroyInstance)find(instance, "vkDestroyInstance");
    n = 0;
    devices(instance, &n, nullptr);
    std::vector<VkPhysicalDevice> all(n);
    devices(instance, &n, all.data());
    all.resize(n);
    for (const VkPhysicalDevice d : all) {
        VkPhysicalDeviceProperties card{};
        VkPhysicalDeviceMemoryProperties heaps{};
        describe(d, &card);
        memory(d, &heaps);
        if (card.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) continue;
        uint64_t most = 0;
        if (card.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
            for (uint32_t i = 0; i < heaps.memoryHeapCount; i++)
                if (heaps.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) most = std::max<uint64_t>(most, heaps.memoryHeaps[i].size);
        out.push_back({card.deviceName, card.vendorID, most});
    }
    destroy(instance, nullptr);
    return out;
}

void screen(int& w, int& h, int& hz) {
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) return;
    if (const SDL_DisplayMode* m = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay())) {
        const float dense = m->pixel_density > 0 ? m->pixel_density : 1.0f;
        w = (int)(m->w * dense + 0.5f);
        h = (int)(m->h * dense + 0.5f);
        if (m->refresh_rate > 1) hz = (int)(m->refresh_rate + 0.5f);
    }
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

std::vector<std::string> fonts(Letters kind) {
#ifdef __APPLE__
    if (kind == Letters::Plain) return {"/System/Library/Fonts/Supplemental/Arial.ttf", "/System/Library/Fonts/Helvetica.ttc"};
    if (kind == Letters::Japanese) return {"/System/Library/Fonts/ヒラギノ角ゴシック W4.ttc", "/System/Library/Fonts/ヒラギノ角ゴシック W3.ttc", "/System/Library/Fonts/Hiragino Sans GB.ttc"};
    return {"/System/Library/Fonts/Palatino.ttc", "/System/Library/Fonts/Supplemental/Georgia.ttf"};
#else
    const auto look = [](Letters kind) {
        std::vector<const char*> folders, names;
        const char* wanted;
        if (kind == Letters::Plain) {
            folders = {"truetype/noto", "noto", "google-noto", "truetype/dejavu", "TTF", "dejavu-sans-fonts", "dejavu", "truetype/liberation", "liberation", "liberation-sans", "liberation-sans-fonts"};
            names = {"NotoSans-Regular.ttf", "DejaVuSans.ttf", "LiberationSans-Regular.ttf"};
            wanted = "sans-serif:style=Regular";
        } else if (kind == Letters::Japanese) {
            folders = {"opentype/noto", "noto-cjk", "google-noto-cjk", "google-noto-sans-cjk-fonts", "opentype/ipafont-gothic", "OTF"};
            names = {"NotoSansCJK-Regular.ttc", "ipag.ttf"};
            wanted = "sans-serif:lang=ja";
        } else {
            folders = {"opentype/urw-base35", "gsfonts", "urw-base35", "truetype/dejavu", "TTF", "dejavu-serif-fonts"};
            names = {"P052-Roman.otf", "DejaVuSerif.ttf"};
            wanted = "Palatino,Georgia,serif";
        }
        std::vector<std::string> out;
        for (const char* n : names)
            for (const char* f : folders)
                if (std::string p = std::string("/usr/share/fonts/") + f + "/" + n; !access(p.c_str(), R_OK)) out.push_back(std::move(p));
        if (std::string p = matching_font(wanted); !p.empty()) out.push_back(std::move(p));
        return out;
    };
    static const std::vector<std::string> plain = look(Letters::Plain), japanese = look(Letters::Japanese), heading = look(Letters::Heading);
    return kind == Letters::Plain ? plain : kind == Letters::Japanese ? japanese : heading;
#endif
}

fs::path steam_folder() {
    std::error_code ec;
#ifdef __APPLE__
    const fs::path p = data_home() / "Steam";
    return fs::is_directory(p, ec) ? p : fs::path();
#else
    fs::path first;
    for (const char* n : {".steam/steam", ".local/share/Steam", ".var/app/com.valvesoftware.Steam/.local/share/Steam", "snap/steam/common/.local/share/Steam"}) {
        const fs::path p = home() / n;
        if (fs::is_directory(p / "userdata", ec)) return p;
        if (first.empty() && fs::is_directory(p, ec)) first = p;
    }
    return first;
#endif
}

bool steam_running() {
#ifdef __APPLE__
    std::vector<pid_t> all((size_t)std::max(proc_listallpids(nullptr, 0), 0) + 64);
    all.resize((size_t)std::max(proc_listallpids(all.data(), (int)(all.size() * sizeof(pid_t))), 0));
    for (const pid_t id : all) {
        char name[256] = {};
        if (proc_name(id, name, sizeof name - 1) > 0 && !strcmp(name, "steam_osx")) return true;
    }
#else
    std::error_code ec;
    for (auto& e : fs::directory_iterator("/proc", ec))
        if (isdigit((unsigned char)e.path().filename().c_str()[0]) && first_line((e.path() / "comm").c_str()) == "steam") return true;
#endif
    return false;
}

void use_terminal() {}

void remember_arguments(int argc, char** argv) { own_arguments().assign(argv + std::min(argc, 1), argv + argc); }

void prepare_process() {
    signal(SIGPIPE, SIG_IGN);
    rlimit files{};
    if (!getrlimit(RLIMIT_NOFILE, &files) && files.rlim_cur < 8192) {
        files.rlim_cur = files.rlim_max == RLIM_INFINITY ? 8192 : std::min<rlim_t>(8192, files.rlim_max);
        setrlimit(RLIMIT_NOFILE, &files);
    }
#ifdef __APPLE__
    std::error_code ec;
    if (const fs::path own = beside("../Frameworks/libMoltenVK.dylib"); !getenv("SDL_VULKAN_LIBRARY") && fs::exists(own, ec)) setenv("SDL_VULKAN_LIBRARY", own.c_str(), 1);
    setenv("MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION", "1", 0);
#else
    prctl(PR_SET_TIMERSLACK, 1000ul, 0ul, 0ul, 0ul);
#endif
}

bool start_again() {
    const std::string exe = program().string();
    std::vector<char*> argv{const_cast<char*>(exe.c_str())};
    for (const std::string& a : own_arguments()) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    long most = sysconf(_SC_OPEN_MAX);
    if (most < 0 || most > 65536) most = 65536;
    for (int fd = 3; fd < most; fd++) {
        struct stat about{};
        if (!fstat(fd, &about) && !S_ISFIFO(about.st_mode) && !S_ISDIR(about.st_mode)) fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
    sigset_t none;
    sigemptyset(&none);
    pthread_sigmask(SIG_SETMASK, &none, nullptr);
    execv(exe.c_str(), argv.data());
    return false;
}

void wait_for_process(const char*) {}

void window_icon(void* window) {
    std::error_code ec;
    const fs::path file = beside("icon.png");
    if (!fs::exists(file, ec)) return;
    if (SDL_Surface* icon = SDL_LoadPNG(file.c_str())) {
        SDL_SetWindowIcon((SDL_Window*)window, icon);
        SDL_DestroySurface(icon);
    }
}

bool window_picture(void*, std::vector<uint32_t>&, int&, int&) { return false; }

const uint8_t* embedded([[maybe_unused]] const char* name) {
#ifdef SHEIKAH_RES_DIR
    if (!strcmp(name, "GLYPHFONT")) return sheikah_glyph_font;
#endif
    return nullptr;
}

void* load_library(const fs::path& p) { return dlopen(p.c_str(), RTLD_NOW | RTLD_LOCAL); }
void* library_symbol(void* library, const char* name) { return dlsym(library, name); }

void message(const std::string& text, bool error) {
    fprintf(stderr, "%s\n", text.c_str());
    SDL_ShowSimpleMessageBox(error ? SDL_MESSAGEBOX_ERROR : SDL_MESSAGEBOX_WARNING, "Sheikah Recomp", text.c_str(), nullptr);
}

void set_env(const char* name, const std::string& value) {
    if (value.empty()) unsetenv(name);
    else setenv(name, value.c_str(), 1);
}

bool local_time(time_t t, tm& out) { return localtime_r(&t, &out) || gmtime_r(&t, &out); }

FILE* open_file(const fs::path& p, const char* mode) {
    FILE* f = fopen(p.c_str(), mode);
    if (f) fcntl(fileno(f), F_SETFD, FD_CLOEXEC);
    return f;
}

bool seek_file(FILE* f, uint64_t at) { return fseeko(f, (off_t)at, SEEK_SET) == 0; }

void write_through(FILE* f) {
    fflush(f);
    fsync(fileno(f));
}

#ifdef __APPLE__
fs::path any_case(const fs::path& p) { return p; }

bool read_own(const void* from, void* to, size_t size) {
    vm_size_t got = 0;
    return vm_read_overwrite(mach_task_self(), (vm_address_t)from, size, (vm_address_t)to, &got) == KERN_SUCCESS && got == size;
}
#else
fs::path any_case(const fs::path& p) {
    if (p.empty() || !access(p.c_str(), F_OK)) return p;
    std::vector<fs::path> missing;
    fs::path known = p;
    do {
        if (!known.has_relative_path()) return p;
        if (known.has_filename()) missing.push_back(known.filename());
        known = known.parent_path();
    } while (!known.empty() && access(known.c_str(), F_OK));
    bool found = true;
    for (auto it = missing.rbegin(); it != missing.rend(); ++it) {
        std::optional<std::string> name;
        if (found) name = entry_of(known.empty() ? "." : known.string(), it->string());
        found = name.has_value();
        known /= found ? fs::path(*name) : *it;
    }
    return known;
}

bool read_own(const void* from, void* to, size_t size) {
    const iovec mine{to, size}, there{const_cast<void*>(from), size};
    const ssize_t got = process_vm_readv(getpid(), &mine, 1, &there, 1, 0);
    if (got < 0 && (errno == ENOSYS || errno == EPERM)) {
        memcpy(to, from, size);
        return true;
    }
    return got == (ssize_t)size;
}
#endif

const uint8_t* map_file(const fs::path& p, uint64_t& size) {
    size = 0;
    const int f = open(p.c_str(), O_RDONLY | O_CLOEXEC);
    if (f < 0) return nullptr;
    struct stat about{};
    void* view = MAP_FAILED;
    if (!fstat(f, &about) && S_ISREG(about.st_mode) && about.st_size > 0) view = mmap(nullptr, (size_t)about.st_size, PROT_READ, MAP_PRIVATE, f, 0);
    close(f);
    if (view == MAP_FAILED) return nullptr;
    size = (uint64_t)about.st_size;
    return (const uint8_t*)view;
}

void unmap_file(const uint8_t* view, uint64_t size) { munmap(const_cast<uint8_t*>(view), (size_t)size); }

void* map_shared(const fs::path& p, size_t size) {
    const int f = open(p.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (f < 0) return nullptr;
    struct stat about{};
    void* view = MAP_FAILED;
    if (!fstat(f, &about) && (about.st_size >= (off_t)size || !ftruncate(f, (off_t)size))) view = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0);
    close(f);
    return view == MAP_FAILED ? nullptr : view;
}

bool to_bin(const fs::path& p) {
    std::error_code ec;
    const fs::path from = fs::weakly_canonical(p, ec);
    if (ec || from.filename().empty()) return false;
#ifdef __APPLE__
    const fs::path files = home() / ".Trash";
#else
    const fs::path files = data_home() / "Trash" / "files", notes = data_home() / "Trash" / "info";
    fs::create_directories(notes, ec);
#endif
    fs::create_directories(files, ec);
    fs::path name = from.filename();
    for (int n = 2; fs::exists(files / name, ec); n++) name = from.filename().string() + " " + std::to_string(n);
#ifndef __APPLE__
    const fs::path note = notes / (name.string() + ".trashinfo");
    {
        std::string escaped;
        for (const unsigned char c : from.string()) {
            char hex[4];
            snprintf(hex, sizeof hex, "%%%02X", c);
            if (isalnum(c) || strchr("/-_.~", c)) escaped += (char)c;
            else escaped += hex;
        }
        tm now{};
        local_time(time(nullptr), now);
        char when[32];
        strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%S", &now);
        std::ofstream(note) << "[Trash Info]\nPath=" << escaped << "\nDeletionDate=" << when << "\n";
    }
#endif
    fs::rename(from, files / name, ec);
    const bool ok = !ec;
#ifndef __APPLE__
    if (!ok) fs::remove(note, ec);
#endif
    return ok;
}

bool unpack(const fs::path& archive, const fs::path& to, std::string& why) {
    std::error_code ec;
#ifdef __APPLE__
    const std::string tool = "/usr/bin/tar";
#else
    const std::string own = beside("bsdtar").string(), tool = fs::exists(own, ec) ? own : "bsdtar";
#endif
    const int code = run({tool, "-xf", fs::absolute(archive, ec).string(), "-C", fs::absolute(to, ec).string()});
    if (!code && !fs::is_empty(to, ec)) return true;
    why = code == 127 ? "the program bsdtar was not found. Install it (libarchive), or unpack the mod yourself and add the folder."
                      : "it could not be unpacked. It may be damaged or have a password. Unpack it yourself and add the folder.";
    return false;
}

bool download(const std::string& url, size_t most, std::vector<uint8_t>& out) {
    char name[] = "/tmp/sheikah-XXXXXX";
    const int f = mkstemp(name);
    if (f < 0) return false;
    close(f);
    int code = run({"curl", "-fsSL", "--proto", "=https", "--connect-timeout", "15", "--max-time", "60", "-o", name, url});
    if (code == 127) code = run({"wget", "-q", "--https-only", "-T", "30", "-O", name, url});
    if (!code) {
        std::ifstream in(name, std::ios::binary);
        char part[16384];
        while (out.size() <= most && (in.read(part, sizeof part), in.gcount() > 0)) out.insert(out.end(), part, part + in.gcount());
    }
    unlink(name);
    return !code;
}
}
#endif
