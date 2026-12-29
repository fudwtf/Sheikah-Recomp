#include "runtime.h"
#include "menu/ui.h"
#include "os/os.h"
#include <tuple>
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <algorithm>
#include <vector>
#include <mutex>
#include <atomic>
#include <string>

int platform_handheld() {
    static const int kind = [] {
        if (const char* e = getenv("SHEIKAH_HANDHELD")) return atoi(e);
        struct Model { const char *maker, *product; int kind; };
        static const Model models[] = {
            {"Valve", "Jupiter", 2}, {"Valve", "Galileo", 2}, {"ASUS", "RC71L", 1}, {"ASUS", "RC72L", 1}, {"ASUS", "RC73", 1},
            {"LENOVO", "83E1", 1}, {"LENOVO", "83L3", 1}, {"LENOVO", "83N6", 1}, {"LENOVO", "83Q2", 1}, {"LENOVO", "83Q3", 1},
            {"LENOVO", "83N0", 1}, {"LENOVO", "83N1", 1}, {"Micro-Star", "Claw", 1}, {"ZOTAC", "ZONE", 1}, {"GPD", "G1617", 1},
            {"GPD", "G1618", 1}, {"AYANEO", "", 1}, {"AYADEVICE", "", 1}, {"ONE-NETBOOK", "", 1},
        };
        const auto [maker, product] = os::machine();
        for (const Model& m : models)
            if (maker.find(m.maker) != std::string::npos && product.find(m.product) != std::string::npos) return m.kind;
        const char* deck = getenv("SteamDeck");
        return deck && atoi(deck) ? 2 : 0;
    }();
    return kind;
}

namespace {
PFN_vkCreateInstance vkCreateInstance = nullptr;
PFN_vkAcquireNextImageKHR vkAcquireNextImageKHR = nullptr;
PFN_vkAllocateCommandBuffers vkAllocateCommandBuffers = nullptr;
PFN_vkBeginCommandBuffer vkBeginCommandBuffer = nullptr;
PFN_vkCmdClearColorImage vkCmdClearColorImage = nullptr;
PFN_vkCmdPipelineBarrier vkCmdPipelineBarrier = nullptr;
PFN_vkCreateCommandPool vkCreateCommandPool = nullptr;
PFN_vkCreateDevice vkCreateDevice = nullptr;
PFN_vkCreateFence vkCreateFence = nullptr;
PFN_vkCreateSemaphore vkCreateSemaphore = nullptr;
PFN_vkCreateSwapchainKHR vkCreateSwapchainKHR = nullptr;
PFN_vkDestroySwapchainKHR vkDestroySwapchainKHR = nullptr;
PFN_vkDeviceWaitIdle vkDeviceWaitIdle = nullptr;
PFN_vkEndCommandBuffer vkEndCommandBuffer = nullptr;
PFN_vkEnumeratePhysicalDevices vkEnumeratePhysicalDevices = nullptr;
PFN_vkGetDeviceQueue vkGetDeviceQueue = nullptr;
PFN_vkGetPhysicalDeviceProperties vkGetPhysicalDeviceProperties = nullptr;
PFN_vkGetPhysicalDeviceQueueFamilyProperties vkGetPhysicalDeviceQueueFamilyProperties = nullptr;
PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR vkGetPhysicalDeviceSurfaceCapabilitiesKHR = nullptr;
PFN_vkGetPhysicalDeviceSurfaceFormatsKHR vkGetPhysicalDeviceSurfaceFormatsKHR = nullptr;
PFN_vkGetPhysicalDeviceSurfaceSupportKHR vkGetPhysicalDeviceSurfaceSupportKHR = nullptr;
PFN_vkGetSwapchainImagesKHR vkGetSwapchainImagesKHR = nullptr;
PFN_vkQueuePresentKHR vkQueuePresentKHR = nullptr;
PFN_vkQueueSubmit vkQueueSubmit = nullptr;
PFN_vkResetCommandBuffer vkResetCommandBuffer = nullptr;
PFN_vkResetFences vkResetFences = nullptr;
PFN_vkWaitForFences vkWaitForFences = nullptr;

SDL_Window* g_window = nullptr;

VkInstance g_inst = VK_NULL_HANDLE;
VkSurfaceKHR g_surface = VK_NULL_HANDLE;
VkPhysicalDevice g_phys = VK_NULL_HANDLE;
VkDevice g_dev = VK_NULL_HANDLE;
VkQueue g_queue = VK_NULL_HANDLE;
uint32_t g_qfam = 0;
VkSwapchainKHR g_swap = VK_NULL_HANDLE;
std::vector<VkImage> g_images;
VkExtent2D g_extent{};
VkCommandPool g_pool = VK_NULL_HANDLE;
VkCommandBuffer g_cmd = VK_NULL_HANDLE;
VkSemaphore g_acquired = VK_NULL_HANDLE, g_rendered = VK_NULL_HANDLE;
VkFence g_fence = VK_NULL_HANDLE;
bool g_swap_dirty = false;

#define VKCHECK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { logf("vulkan: %s failed (%d)", #x, (int)r_); return false; } } while (0)

bool create_swapchain() {
    vkDeviceWaitIdle(g_dev);
    VkSurfaceCapabilitiesKHR caps;
    VKCHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_phys, g_surface, &caps));
    int w, h;
    SDL_GetWindowSizeInPixels(g_window, &w, &h);
    g_extent = caps.currentExtent.width != 0xFFFFFFFF ? caps.currentExtent : VkExtent2D{(uint32_t)w, (uint32_t)h};
    if (!g_extent.width || !g_extent.height) return false;
    uint32_t nfmt = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_phys, g_surface, &nfmt, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(nfmt);
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_phys, g_surface, &nfmt, fmts.data());
    VkSurfaceFormatKHR fmt = fmts[0];
    for (auto& f : fmts)
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM) fmt = f;
    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = g_surface;
    ci.minImageCount = std::max(caps.minImageCount, 2u);
    if (caps.maxImageCount) ci.minImageCount = std::min(ci.minImageCount, caps.maxImageCount);
    ci.imageFormat = fmt.format;
    ci.imageColorSpace = fmt.colorSpace;
    ci.imageExtent = g_extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = g_swap;
    VkSwapchainKHR sw;
    VKCHECK(vkCreateSwapchainKHR(g_dev, &ci, nullptr, &sw));
    if (g_swap) vkDestroySwapchainKHR(g_dev, g_swap, nullptr);
    g_swap = sw;
    uint32_t n = 0;
    vkGetSwapchainImagesKHR(g_dev, g_swap, &n, nullptr);
    g_images.resize(n);
    vkGetSwapchainImagesKHR(g_dev, g_swap, &n, g_images.data());
    g_swap_dirty = false;
    return true;
}

bool vulkan_init() {
    uint32_t next = 0;
    const char* const* sdl_ext = SDL_Vulkan_GetInstanceExtensions(&next);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Sheikah Recomp";
    app.apiVersion = VK_API_VERSION_1_2;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = next;
    ici.ppEnabledExtensionNames = sdl_ext;
    auto gipa = (PFN_vkGetInstanceProcAddr)SDL_Vulkan_GetVkGetInstanceProcAddr();
    if (!gipa) { logf("vulkan: no loader: %s", SDL_GetError()); return false; }
    vkCreateInstance = (PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance");
    VKCHECK(vkCreateInstance(&ici, nullptr, &g_inst));
    vkAcquireNextImageKHR = (PFN_vkAcquireNextImageKHR)gipa(g_inst, "vkAcquireNextImageKHR");
    vkAllocateCommandBuffers = (PFN_vkAllocateCommandBuffers)gipa(g_inst, "vkAllocateCommandBuffers");
    vkBeginCommandBuffer = (PFN_vkBeginCommandBuffer)gipa(g_inst, "vkBeginCommandBuffer");
    vkCmdClearColorImage = (PFN_vkCmdClearColorImage)gipa(g_inst, "vkCmdClearColorImage");
    vkCmdPipelineBarrier = (PFN_vkCmdPipelineBarrier)gipa(g_inst, "vkCmdPipelineBarrier");
    vkCreateCommandPool = (PFN_vkCreateCommandPool)gipa(g_inst, "vkCreateCommandPool");
    vkCreateDevice = (PFN_vkCreateDevice)gipa(g_inst, "vkCreateDevice");
    vkCreateFence = (PFN_vkCreateFence)gipa(g_inst, "vkCreateFence");
    vkCreateSemaphore = (PFN_vkCreateSemaphore)gipa(g_inst, "vkCreateSemaphore");
    vkCreateSwapchainKHR = (PFN_vkCreateSwapchainKHR)gipa(g_inst, "vkCreateSwapchainKHR");
    vkDestroySwapchainKHR = (PFN_vkDestroySwapchainKHR)gipa(g_inst, "vkDestroySwapchainKHR");
    vkDeviceWaitIdle = (PFN_vkDeviceWaitIdle)gipa(g_inst, "vkDeviceWaitIdle");
    vkEndCommandBuffer = (PFN_vkEndCommandBuffer)gipa(g_inst, "vkEndCommandBuffer");
    vkEnumeratePhysicalDevices = (PFN_vkEnumeratePhysicalDevices)gipa(g_inst, "vkEnumeratePhysicalDevices");
    vkGetDeviceQueue = (PFN_vkGetDeviceQueue)gipa(g_inst, "vkGetDeviceQueue");
    vkGetPhysicalDeviceProperties = (PFN_vkGetPhysicalDeviceProperties)gipa(g_inst, "vkGetPhysicalDeviceProperties");
    vkGetPhysicalDeviceQueueFamilyProperties = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)gipa(g_inst, "vkGetPhysicalDeviceQueueFamilyProperties");
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR = (PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)gipa(g_inst, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    vkGetPhysicalDeviceSurfaceFormatsKHR = (PFN_vkGetPhysicalDeviceSurfaceFormatsKHR)gipa(g_inst, "vkGetPhysicalDeviceSurfaceFormatsKHR");
    vkGetPhysicalDeviceSurfaceSupportKHR = (PFN_vkGetPhysicalDeviceSurfaceSupportKHR)gipa(g_inst, "vkGetPhysicalDeviceSurfaceSupportKHR");
    vkGetSwapchainImagesKHR = (PFN_vkGetSwapchainImagesKHR)gipa(g_inst, "vkGetSwapchainImagesKHR");
    vkQueuePresentKHR = (PFN_vkQueuePresentKHR)gipa(g_inst, "vkQueuePresentKHR");
    vkQueueSubmit = (PFN_vkQueueSubmit)gipa(g_inst, "vkQueueSubmit");
    vkResetCommandBuffer = (PFN_vkResetCommandBuffer)gipa(g_inst, "vkResetCommandBuffer");
    vkResetFences = (PFN_vkResetFences)gipa(g_inst, "vkResetFences");
    vkWaitForFences = (PFN_vkWaitForFences)gipa(g_inst, "vkWaitForFences");
    if (!SDL_Vulkan_CreateSurface(g_window, g_inst, nullptr, &g_surface)) {
        logf("vulkan: SDL_Vulkan_CreateSurface: %s", SDL_GetError());
        return false;
    }
    uint32_t ndev = 0;
    vkEnumeratePhysicalDevices(g_inst, &ndev, nullptr);
    std::vector<VkPhysicalDevice> devs(ndev);
    vkEnumeratePhysicalDevices(g_inst, &ndev, devs.data());
    const auto memory = (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(g_inst, "vkGetPhysicalDeviceMemoryProperties");
    std::vector<std::pair<double, VkPhysicalDevice>> ranked;
    for (VkPhysicalDevice d : devs) {
        VkPhysicalDeviceProperties about;
        VkPhysicalDeviceMemoryProperties heaps;
        vkGetPhysicalDeviceProperties(d, &about);
        memory(d, &heaps);
        VkDeviceSize most = 0;
        for (uint32_t i = 0; i < heaps.memoryHeapCount; i++)
            if (heaps.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) most = std::max(most, heaps.memoryHeaps[i].size);
        ranked.emplace_back(card_rank(about.deviceName, about.deviceType, most), d);
    }
    std::stable_sort(ranked.begin(), ranked.end(), [](auto& a, auto& b) { return a.first > b.first; });
    for (auto& [rank, d] : ranked) {
        uint32_t nq = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(d, &nq, nullptr);
        std::vector<VkQueueFamilyProperties> qs(nq);
        vkGetPhysicalDeviceQueueFamilyProperties(d, &nq, qs.data());
        for (uint32_t i = 0; i < nq && !g_phys; i++) {
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(d, i, g_surface, &present);
            if (!(qs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) || !present) continue;
            g_phys = d;
            g_qfam = i;
        }
        if (g_phys) break;
    }
    if (!g_phys) { logf("vulkan: no suitable GPU"); return false; }
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = g_qfam;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    const char* dext[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = dext;
    VKCHECK(vkCreateDevice(g_phys, &dci, nullptr, &g_dev));
    vkGetDeviceQueue(g_dev, g_qfam, 0, &g_queue);
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = g_qfam;
    VKCHECK(vkCreateCommandPool(g_dev, &pci, nullptr, &g_pool));
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = g_pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VKCHECK(vkAllocateCommandBuffers(g_dev, &cai, &g_cmd));
    VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VKCHECK(vkCreateSemaphore(g_dev, &sci, nullptr, &g_acquired));
    VKCHECK(vkCreateSemaphore(g_dev, &sci, nullptr, &g_rendered));
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    VKCHECK(vkCreateFence(g_dev, &fci, nullptr, &g_fence));
    return create_swapchain();
}

void barrier(VkImage img, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    b.srcAccessMask = 0;
    b.dstAccessMask = to == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL ? VK_ACCESS_TRANSFER_WRITE_BIT : 0;
    vkCmdPipelineBarrier(g_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
}

void (*g_on_resize)(int, int) = nullptr;
}

void input_init(SDL_Window* window);
void platform_window_size(int& w, int& h);
void input_apply_settings();
void input_handle_event(const SDL_Event& e);
void input_update();
void boot_tick();
extern std::atomic<bool> g_settings_dirty;

static struct { int fullscreen = 0, mode = 0, monitor = 0, w = 0, h = 0; bool size = false; } g_applied;

static SDL_DisplayID wanted_display() {
    int count = 0;
    SDL_DisplayID* all = SDL_GetDisplays(&count);
    const int n = settings().monitor;
    const SDL_DisplayID d = all && n > 0 && n <= count ? all[n - 1] : 0;
    SDL_free(all);
    return d;
}

static bool same_size(WindowSize a, WindowSize b) { return a.w == b.w && a.h == b.h; }

static SDL_DisplayID window_display() {
    const SDL_DisplayID d = g_window ? SDL_GetDisplayForWindow(g_window) : 0;
    return d ? d : SDL_GetPrimaryDisplay();
}

GamePaths game_paths() {
    GamePaths p{g_cfg.base_dir, g_cfg.update_dir, g_cfg.dlc_dir, {}};
    std::error_code ec;
#ifdef _WIN32
    const fs::path builder = os::beside("SheikahBuilder.exe");
#else
    const fs::path builder = os::beside("SheikahBuilder");
#endif
    if (fs::is_regular_file(builder, ec)) p.builder = builder;
    return p;
}

WindowSize platform_desktop_size() {
    const SDL_DisplayMode* m = SDL_GetDesktopDisplayMode(window_display());
    return m ? WindowSize{m->w, m->h} : WindowSize{1920, 1080};
}

WindowSize platform_picture_size() {
    const Settings& s = settings();
    if (s.fullscreen && s.fullscreen_size) return {s.window_w, s.window_h};
    WindowSize z;
    platform_window_size(z.w, z.h);
    return z;
}

struct ScreenShape {
    double across, down;
    std::initializer_list<int> heights;
    double ratio() const { return across / down; }
    WindowSize at(int h) const { return {(int)std::lround(h * across / down / 2) * 2, h}; }
};
static const ScreenShape kShapes[] = {
    {16, 9, {360, 540, 720, 900, 1080, 1440, 1620, 1800, 2160, 2880, 4320}},
    {16, 10, {720, 800, 900, 1050, 1200, 1600}},
    {64, 27, {720, 1080, 2160}},
    {43, 18, {1440}},
    {12, 5, {1600}},
    {32, 9, {1080, 1440, 2160}},
    {4, 3, {480, 600, 768, 960, 1200}},
    {5, 4, {1024}},
};

static size_t shape_of(WindowSize z) {
    size_t best = std::size(kShapes);
    double off = 0.03;
    for (size_t i = 0; i < std::size(kShapes); i++)
        if (const double d = std::abs((double)z.w / z.h / kShapes[i].ratio() - 1); d < off) { off = d; best = i; }
    return best;
}

std::vector<WindowSize> platform_window_sizes() {
    const Settings& s = settings();
    const WindowSize desk = platform_desktop_size();
    std::vector<WindowSize> out{desk};
    const auto take = [&](WindowSize z) {
        for (WindowSize o : out)
            if (same_size(o, z)) return;
        out.push_back(z);
    };
    int count = 0;
    SDL_DisplayMode** modes = s.fullscreen ? SDL_GetFullscreenDisplayModes(window_display(), &count) : nullptr;
    for (const ScreenShape& shape : kShapes)
        for (int h : shape.heights) {
            const WindowSize z = shape.at(h);
            bool fits = z.w <= desk.w && z.h <= desk.h;
            for (int i = 0; i < count && !fits; i++) fits = same_size({modes[i]->w, modes[i]->h}, z);
            if (fits) take(z);
        }
    SDL_free(modes);
    take({s.window_w, s.window_h});
    std::sort(out.begin() + 1, out.end(), [](WindowSize a, WindowSize b) { return std::tuple(shape_of(a), a.h, a.w) < std::tuple(shape_of(b), b.h, b.w); });
    return out;
}

static void apply_window(bool first) {
    const Settings& s = settings();
    const bool fs = s.fullscreen || (first && g_cfg.cli_fullscreen);
    if (!first && fs == (bool)g_applied.fullscreen && s.fullscreen_mode == g_applied.mode && s.monitor == g_applied.monitor && s.window_w == g_applied.w && s.window_h == g_applied.h && s.fullscreen_size == g_applied.size) return;
    const bool resized = first || s.window_w != g_applied.w || s.window_h != g_applied.h, moved = s.monitor != g_applied.monitor || (first && s.monitor);
    const bool was = g_applied.fullscreen;
    g_applied = {fs, s.fullscreen_mode, s.monitor, s.window_w, s.window_h, s.fullscreen_size};
    if (getenv("SHEIKAH_HIDDEN")) return;
    if (const SDL_DisplayID d = moved ? wanted_display() : 0) {
        if (was) SDL_SetWindowFullscreen(g_window, false);
        SDL_SetWindowPosition(g_window, SDL_WINDOWPOS_CENTERED_DISPLAY(d), SDL_WINDOWPOS_CENTERED_DISPLAY(d));
        SDL_SyncWindow(g_window);
    }
    if (!fs) {
        if (was) SDL_SetWindowFullscreen(g_window, false);
        if (resized && !first) SDL_SetWindowSize(g_window, s.window_w, s.window_h);
        return;
    }
    const SDL_DisplayID d = SDL_GetDisplayForWindow(g_window);
    const SDL_DisplayMode* desk = SDL_GetDesktopDisplayMode(d);
    SDL_DisplayMode mode{};
    const int w = desk && !s.fullscreen_size ? desk->w : s.window_w, h = desk && !s.fullscreen_size ? desk->h : s.window_h;
    const bool own = desk && w == desk->w && h == desk->h;
    const bool exclusive = desk && s.fullscreen_mode != 1 && (s.fullscreen_mode == 2 || !own) &&
                           SDL_GetClosestFullscreenDisplayMode(d, w, h, own ? desk->refresh_rate : 0, true, &mode) && mode.w == w && mode.h == h;
    SDL_SetWindowFullscreenMode(g_window, exclusive ? &mode : nullptr);
    SDL_SetWindowFullscreen(g_window, true);
    logf("platform: fullscreen, %s %dx%d", exclusive ? "exclusive" : "borderless", exclusive ? mode.w : desk ? desk->w : 0, exclusive ? mode.h : desk ? desk->h : 0);
}

static std::atomic<bool> g_display_hdr{false};
bool platform_display_hdr() { return g_display_hdr.load(std::memory_order_relaxed); }

static void watch_hdr() {
#ifdef __APPLE__
    constexpr bool kTrusted = false;
#else
    constexpr bool kTrusted = true;
#endif
    const bool on = kTrusted && g_window && SDL_GetBooleanProperty(SDL_GetWindowProperties(g_window), SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN, false);
    if (g_display_hdr.exchange(on) != on) logf("display: %s HDR is %s", os::kName, on ? "on" : "off");
}

bool platform_init(bool own_presenter) {
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, settings().background_input ? "1" : "0");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        logf("SDL_Init failed: %s", SDL_GetError());
        return false;
    }
    const Settings& s = settings();
    SDL_WindowFlags flags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (getenv("SHEIKAH_HIDDEN")) flags |= SDL_WINDOW_HIDDEN;
    g_window = SDL_CreateWindow("Sheikah Recomp", s.window_w, s.window_h, flags);
    if (!g_window) { logf("SDL_CreateWindow: %s", SDL_GetError()); return false; }
    SDL_SetWindowMinimumSize(g_window, 640, 360);
    os::window_icon(g_window);
    apply_window(true);
    input_init(g_window);
    if (!own_presenter) {
        logf("platform: window ready, rendering handed to Latte");
        return true;
    }
    if (!vulkan_init()) return false;
    logf("platform: window and Vulkan presenter ready (%ux%u)", g_extent.width, g_extent.height);
    return true;
}

void* platform_native_window() {
#ifdef _WIN32
    if (!g_window) return nullptr;
    return SDL_GetPointerProperty(SDL_GetWindowProperties(g_window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
#else
    return g_window;
#endif
}

bool platform_window_shown() { return g_window && !(SDL_GetWindowFlags(g_window) & SDL_WINDOW_MINIMIZED); }

void platform_window_size(int& w, int& h) {
    w = 1280, h = 720;
    if (g_window) SDL_GetWindowSizeInPixels(g_window, &w, &h);
}

void platform_on_resize(void (*fn)(int w, int h)) { g_on_resize = fn; }

#ifdef SHEIKAH_LATTE
void latte_grab(const std::string& path);
#endif

bool platform_screenshot(const char* path) {
    std::vector<uint32_t> px;
    int w = 0, h = 0;
    const bool got = os::window_picture(platform_native_window(), px, w, h);
#ifdef SHEIKAH_LATTE
    if (!got || std::all_of(px.begin(), px.end(), [&](uint32_t p) { return !((p ^ px[0]) & 0xFFFFFF); })) {
        latte_grab(path);
        return true;
    }
#endif
    if (!got) return false;
    SDL_Surface* surf = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_XRGB8888, px.data(), w * 4);
    const bool ok = surf && SDL_SavePNG(surf, path);
    if (surf) SDL_DestroySurface(surf);
    return ok;
}

void settings_save();
void platform_shutdown() {
    settings_save();
    if (g_window) SDL_HideWindow(g_window);
}

void platform_toggle_fullscreen() {
    settings().fullscreen = !(SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN);
    settings_changed();
}

static std::atomic<bool> g_restart{false};
void platform_request_quit() { g_quit = true; }
static std::atomic<bool> g_restart_to_start{false};
void platform_request_restart(bool to_start) {
    g_restart_to_start = to_start;
    g_restart = true;
    g_quit = true;
}

void platform_wait_for_previous() {
    const char* id = getenv("SHEIKAH_RESTART_OF");
    if (!id) return;
    os::wait_for_process(id);
    os::set_env("SHEIKAH_RESTART_OF", "");
}

void platform_relaunch_if_asked() {
    if (!g_restart) return;
    os::set_env("SHEIKAH_START", g_restart_to_start ? "screen" : "play");
    if (!os::start_again()) logf("restart failed");
}

void platform_wait_events(int ms) { SDL_WaitEventTimeout(nullptr, ms); }

void platform_pump() {
    watch_hdr();
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
            case SDL_EVENT_QUIT: g_quit = true; break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                g_swap_dirty = true;
                if (g_on_resize) g_on_resize(e.window.data1, e.window.data2);
                break;
            case SDL_EVENT_WINDOW_RESIZED:
                if (!(SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN)) {
                    settings().window_w = g_applied.w = e.window.data1;
                    settings().window_h = g_applied.h = e.window.data2;
                }
                break;
            case SDL_EVENT_DROP_FILE:
                if (!e.drop.data) break;
                overlay_notify("Adding a mod. See Mods in the menu (F1).", 4000);
                mods_add(u8p(e.drop.data));
                break;
            default: break;
        }
        input_handle_event(e);
    }
    if (g_settings_dirty.exchange(false)) {
        apply_window(false);
        input_apply_settings();
    }
    input_update();
    boot_tick();
}

void platform_present(float r, float g, float b) {
    if (!g_dev) return;
    if (g_swap_dirty && !create_swapchain()) return;
    vkWaitForFences(g_dev, 1, &g_fence, VK_TRUE, UINT64_MAX);
    uint32_t idx;
    VkResult ar = vkAcquireNextImageKHR(g_dev, g_swap, UINT64_MAX, g_acquired, VK_NULL_HANDLE, &idx);
    if (ar == VK_ERROR_OUT_OF_DATE_KHR) { g_swap_dirty = true; return; }
    vkResetFences(g_dev, 1, &g_fence);
    vkResetCommandBuffer(g_cmd, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(g_cmd, &bi);
    barrier(g_images[idx], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearColorValue cv{{r, g, b, 1.0f}};
    VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(g_cmd, g_images[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &range);
    barrier(g_images[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    vkEndCommandBuffer(g_cmd);
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &g_acquired;
    si.pWaitDstStageMask = &stage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &g_cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &g_rendered;
    vkQueueSubmit(g_queue, 1, &si, g_fence);
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &g_rendered;
    pi.swapchainCount = 1;
    pi.pSwapchains = &g_swap;
    pi.pImageIndices = &idx;
    VkResult pr = vkQueuePresentKHR(g_queue, &pi);
    if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR) g_swap_dirty = true;
}

const uint8_t* platform_resource(const char* name) {
    return os::embedded(name);
}
