#ifdef _WIN32
#include "os.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <synchapi.h>
#include <dxgi.h>
#include <io.h>
#include <tlhelp32.h>
#include <timeapi.h>
#include <winhttp.h>

#include <SDL3/SDL_video.h>
#include <chrono>
#include <thread>

namespace fs = std::filesystem;

namespace os {
namespace {
std::wstring wide(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())).wstring(); }

fs::path known(const KNOWNFOLDERID& id) {
    PWSTR p = nullptr;
    fs::path r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) r = p;
    CoTaskMemFree(p);
    return r;
}
}

void yield() { SwitchToThread(); }

void precise_sleep(uint64_t ns) {
    thread_local HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) {
        std::this_thread::sleep_for(std::chrono::nanoseconds(ns));
        return;
    }
    LARGE_INTEGER due;
    due.QuadPart = -(LONGLONG)(ns / 100);
    if (due.QuadPart == 0) {
        SwitchToThread();
        return;
    }
    if (SetWaitableTimerEx(timer, &due, 0, nullptr, nullptr, nullptr, 0)) WaitForSingleObject(timer, INFINITE);
    else std::this_thread::sleep_for(std::chrono::nanoseconds(ns));
}

void wait_while(const void* word, uint32_t seen, unsigned ms) { WaitOnAddress((volatile void*)word, &seen, sizeof seen, ms); }
void wake_one(const void* word) { WakeByAddressSingle((void*)word); }
void wake_all(const void* word) { WakeByAddressAll((void*)word); }

Bell::Bell()
    : m_event(CreateEventW(nullptr, FALSE, FALSE, nullptr)),
      m_timer(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)) {}
void Bell::sound() { SetEvent(m_event); }
void Bell::rest(uint64_t ns) {
    LARGE_INTEGER due;
    due.QuadPart = -(LONGLONG)std::max<uint64_t>(ns / 100, 1);
    const HANDLE both[] = {m_event, m_timer};
    if (m_timer && SetWaitableTimerEx(m_timer, &due, 0, nullptr, nullptr, nullptr, 0)) WaitForMultipleObjects(2, both, FALSE, 100);
    else WaitForSingleObject(m_event, (DWORD)std::max<uint64_t>(ns / 1000000, 1));
}

void lower_priority(int steps) { SetThreadPriority(GetCurrentThread(), steps > 1 ? THREAD_PRIORITY_LOWEST : THREAD_PRIORITY_BELOW_NORMAL); }
void start_thread(void (*fn)(void*), void* user) { std::thread(fn, user).detach(); }
unsigned long thread_id() { return GetCurrentThreadId(); }

fs::path program() {
    wchar_t exe[1024];
    const DWORD n = GetModuleFileNameW(nullptr, exe, 1024);
    return n && n < 1024 ? fs::path(exe) : fs::path();
}

fs::path outer_program() { return program(); }

fs::path data_home() { return known(FOLDERID_RoamingAppData); }

fs::path path_from_env(const char* name) {
    const wchar_t* value = _wgetenv(wide(name).c_str());
    return value ? fs::path(value) : fs::path();
}

std::vector<fs::path> game_places() {
    std::vector<fs::path> out;
    const DWORD drives = GetLogicalDrives();
    for (int d = 0; d < 26; d++) {
        const std::wstring drive = std::wstring(1, (wchar_t)(L'A' + d)) + L":\\";
        if ((drives >> d & 1) && GetDriveTypeW(drive.c_str()) == DRIVE_FIXED)
            for (const wchar_t* n : {L"Games", L"Roms", L"Wii U", L"WiiU", L"Cemu", L"Emulation", L"Emulators"}) out.push_back(fs::path(drive) / n);
    }
    for (const KNOWNFOLDERID* id : {&FOLDERID_Downloads, &FOLDERID_Documents, &FOLDERID_Desktop})
        if (const fs::path p = known(*id); !p.empty()) out.push_back(p);
    if (const fs::path p = data_home(); !p.empty()) out.push_back(p / "Cemu" / "mlc01" / "usr" / "title");
    return out;
}

std::string processor() {
    char cpu[128] = "unknown";
    DWORD size = sizeof cpu;
    RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString", RRF_RT_REG_SZ, nullptr, cpu, &size);
    return cpu;
}

uint64_t memory_total() {
    MEMORYSTATUSEX m{sizeof m};
    return GlobalMemoryStatusEx(&m) ? m.ullTotalPhys : 0;
}

uint64_t memory_free() {
    MEMORYSTATUSEX m{sizeof m};
    return GlobalMemoryStatusEx(&m) ? m.ullAvailPhys : 0;
}

uint64_t memory_used() {
    PROCESS_MEMORY_COUNTERS m{};
    return GetProcessMemoryInfo(GetCurrentProcess(), &m, sizeof m) ? m.WorkingSetSize : 0;
}

std::pair<std::string, std::string> machine() {
    char maker[128] = {}, product[128] = {};
    const char* key = "HARDWARE\\DESCRIPTION\\System\\BIOS";
    DWORD n = sizeof maker;
    if (RegGetValueA(HKEY_LOCAL_MACHINE, key, "SystemManufacturer", RRF_RT_REG_SZ, nullptr, maker, &n)) maker[0] = 0;
    n = sizeof product;
    if (RegGetValueA(HKEY_LOCAL_MACHINE, key, "SystemProductName", RRF_RT_REG_SZ, nullptr, product, &n)) product[0] = 0;
    return {maker, product};
}

std::vector<Card> cards() {
    std::vector<Card> out;
    const HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
    using Create = HRESULT(WINAPI*)(REFIID, void**);
    const auto create = dxgi ? (Create)(void*)GetProcAddress(dxgi, "CreateDXGIFactory1") : nullptr;
    IDXGIFactory1* factory = nullptr;
    if (create && SUCCEEDED(create(__uuidof(IDXGIFactory1), (void**)&factory))) {
        IDXGIAdapter1* card = nullptr;
        for (UINT i = 0; factory->EnumAdapters1(i, &card) == S_OK; i++) {
            DXGI_ADAPTER_DESC1 about{};
            card->GetDesc1(&about);
            card->Release();
            if (about.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
            char name[256] = {};
            WideCharToMultiByte(CP_UTF8, 0, about.Description, -1, name, sizeof name - 1, nullptr, nullptr);
            out.push_back({name, about.VendorId, about.DedicatedVideoMemory});
        }
        factory->Release();
    }
    if (dxgi) FreeLibrary(dxgi);
    return out;
}

void screen(int& w, int& h, int& hz) {
    DEVMODEW mode{};
    mode.dmSize = sizeof mode;
    if (!EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &mode)) return;
    w = (int)mode.dmPelsWidth;
    h = (int)mode.dmPelsHeight;
    if (mode.dmDisplayFrequency > 1) hz = (int)mode.dmDisplayFrequency;
}

std::vector<std::string> fonts(Letters kind) {
    if (kind == Letters::Plain) return {"C:\\Windows\\Fonts\\segoeui.ttf", "C:\\Windows\\Fonts\\arial.ttf"};
    if (kind == Letters::Japanese) return {"C:\\Windows\\Fonts\\YuGothM.ttc", "C:\\Windows\\Fonts\\meiryo.ttc", "C:\\Windows\\Fonts\\msgothic.ttc"};
    return {"C:\\Windows\\Fonts\\pala.ttf", "C:\\Windows\\Fonts\\georgia.ttf"};
}

fs::path steam_folder() {
    wchar_t path[1024];
    DWORD size = sizeof path;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, path, &size) != ERROR_SUCCESS) return {};
    return path;
}

bool steam_running() {
    HANDLE h = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (h == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W e{sizeof e};
    bool found = false;
    for (BOOL ok = Process32FirstW(h, &e); ok && !found; ok = Process32NextW(h, &e)) found = !_wcsicmp(e.szExeFile, L"steam.exe");
    CloseHandle(h);
    return found;
}

void use_terminal() {
    const DWORD out = GetFileType(GetStdHandle(STD_OUTPUT_HANDLE));
    if (out == FILE_TYPE_PIPE || out == FILE_TYPE_DISK || !AttachConsole(ATTACH_PARENT_PROCESS)) return;
    freopen("CONOUT$", "w", stdout);
    freopen("CONOUT$", "w", stderr);
}

std::vector<std::string> arguments(int, char**) {
    int count = 0;
    wchar_t** list = CommandLineToArgvW(GetCommandLineW(), &count);
    std::vector<std::string> out;
    for (int i = 1; i < count; i++) {
        const auto text = fs::path(list[i]).u8string();
        out.emplace_back(text.begin(), text.end());
    }
    LocalFree(list);
    return out;
}

void remember_arguments(int, char**) {}

void prepare_process() {
    timeBeginPeriod(1);
    PROCESS_POWER_THROTTLING_STATE throttling{PROCESS_POWER_THROTTLING_CURRENT_VERSION,
        PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION, 0};
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof throttling);
}

bool start_again() {
    set_env("SHEIKAH_RESTART_OF", std::to_string(GetCurrentProcessId()));
    std::wstring line = GetCommandLineW();
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

void wait_for_process(const char* id) {
    if (HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)strtoul(id, nullptr, 10))) {
        WaitForSingleObject(h, 15000);
        CloseHandle(h);
    }
}

void window_icon(void* window) {
    const HWND hwnd = (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties((SDL_Window*)window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    if (!hwnd) return;
    const auto icon = [](int size) { return (LPARAM)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, LR_DEFAULTCOLOR); };
    SendMessageW(hwnd, WM_SETICON, ICON_BIG, icon(GetSystemMetrics(SM_CXICON)));
    SendMessageW(hwnd, WM_SETICON, ICON_SMALL, icon(GetSystemMetrics(SM_CXSMICON)));
}

bool window_picture(void* window, std::vector<uint32_t>& pixels, int& w, int& h) {
    const HWND hwnd = (HWND)window;
    RECT rc{};
    if (!hwnd || !GetClientRect(hwnd, &rc)) return false;
    w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return false;
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mem, bmp);
    PrintWindow(hwnd, mem, PW_CLIENTONLY | PW_RENDERFULLCONTENT);
    SelectObject(mem, old);
    if (bits) pixels.assign((const uint32_t*)bits, (const uint32_t*)bits + (size_t)w * h);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    return !pixels.empty();
}

const uint8_t* embedded(const char* name) {
    const HRSRC found = FindResourceA(nullptr, name, MAKEINTRESOURCEA(10));
    const HGLOBAL data = found ? LoadResource(nullptr, found) : nullptr;
    return data ? (const uint8_t*)LockResource(data) : nullptr;
}

void* load_library(const fs::path& p) { return LoadLibraryW(p.wstring().c_str()); }
void* library_symbol(void* library, const char* name) { return (void*)GetProcAddress((HMODULE)library, name); }

void message(const std::string& text, bool error) {
    MessageBoxW(nullptr, wide(text).c_str(), L"Sheikah Recomp", (error ? MB_ICONERROR : MB_ICONWARNING) | MB_SETFOREGROUND);
}

void set_env(const char* name, const std::string& value) { _putenv_s(name, value.c_str()); }

bool local_time(time_t t, tm& out) { return !localtime_s(&out, &t) || !gmtime_s(&out, &t); }

FILE* open_file(const fs::path& p, const char* mode) {
    const std::string m = mode;
    return _wfopen(p.wstring().c_str(), std::wstring(m.begin(), m.end()).c_str());
}

bool seek_file(FILE* f, uint64_t at) { return _fseeki64(f, (long long)at, SEEK_SET) == 0; }

void write_through(FILE* f) {
    fflush(f);
    _commit(_fileno(f));
}

fs::path any_case(const fs::path& p) { return p; }

bool read_own(const void* from, void* to, size_t size) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), from, to, size, &got) && got == size;
}

const uint8_t* map_file(const fs::path& p, uint64_t& size) {
    HANDLE f = CreateFileW(p.wstring().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return nullptr;
    LARGE_INTEGER sz{};
    const uint8_t* view = nullptr;
    if (GetFileSizeEx(f, &sz) && sz.QuadPart > 0) {
        if (HANDLE m = CreateFileMappingW(f, nullptr, PAGE_READONLY, 0, 0, nullptr)) {
            view = (const uint8_t*)MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
            CloseHandle(m);
        }
    }
    CloseHandle(f);
    size = view ? (uint64_t)sz.QuadPart : 0;
    return view;
}

void unmap_file(const uint8_t* view, uint64_t) { UnmapViewOfFile(view); }

void* map_shared(const fs::path& p, size_t size) {
    HANDLE f = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return nullptr;
    HANDLE map = CreateFileMappingW(f, nullptr, PAGE_READWRITE, 0, (DWORD)size, nullptr);
    CloseHandle(f);
    if (!map) return nullptr;
    void* view = MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, size);
    CloseHandle(map);
    return view;
}

bool to_bin(const fs::path& p) {
    std::error_code ec;
    std::wstring from = fs::absolute(p, ec).make_preferred().wstring();
    from.push_back(0);
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI | FOF_WANTNUKEWARNING;
    return SHFileOperationW(&op) == 0 && !fs::exists(p, ec);
}

bool unpack(const fs::path& archive, const fs::path& to, std::string& why) {
    wchar_t system[MAX_PATH] = {};
    GetSystemDirectoryW(system, MAX_PATH);
    const std::wstring tar = std::wstring(system) + L"\\tar.exe";
    if (GetFileAttributesW(tar.c_str()) == INVALID_FILE_ATTRIBUTES) {
        why = "Windows is too old to unpack it. Unpack it yourself and add the folder.";
        return false;
    }
    std::wstring command = L"\"" + tar + L"\" -xf \"" + fs::path(archive).make_preferred().wstring() + L"\" -C \"" + fs::path(to).make_preferred().wstring() + L"\"";
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(tar.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        why = "it could not be unpacked.";
        return false;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    std::error_code ec;
    if (!code && !fs::is_empty(to, ec)) return true;
    why = "Windows could not unpack it. It may be damaged, have a password, or be a kind this Windows cannot read. Unpack it yourself and add the folder.";
    return false;
}

bool download(const std::string& url, size_t most, std::vector<uint8_t>& out) {
    struct Handles {
        std::vector<HINTERNET> all;
        HINTERNET keep(HINTERNET h) { if (h) all.push_back(h); return h; }
        ~Handles() { for (; !all.empty(); all.pop_back()) WinHttpCloseHandle(all.back()); }
    } open;
    const std::string scheme = "https://";
    const size_t slash = url.find('/', scheme.size());
    if (url.rfind(scheme, 0) != 0 || slash == std::string::npos) return false;
    const std::wstring host = wide(url.substr(scheme.size(), slash - scheme.size())), path = wide(url.substr(slash));
    const HINTERNET session = open.keep(WinHttpOpen(L"Mozilla/5.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0));
    if (session) WinHttpSetTimeouts(session, 10000, 10000, 15000, 15000);
    const HINTERNET server = session ? open.keep(WinHttpConnect(session, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0)) : nullptr;
    const HINTERNET request = server ? open.keep(WinHttpOpenRequest(server, L"GET", path.c_str(), nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE)) : nullptr;
    DWORD status = 0, size = sizeof status;
    if (!request || !WinHttpSendRequest(request, nullptr, 0, nullptr, 0, 0, 0) || !WinHttpReceiveResponse(request, nullptr) ||
        !WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr) || status != 200)
        return false;
    uint8_t part[16384];
    for (DWORD got = 0; out.size() <= most && WinHttpReadData(request, part, sizeof part, &got) && got;) out.insert(out.end(), part, part + got);
    return true;
}
}
#endif
