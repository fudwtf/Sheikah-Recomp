#include "Cafe/OS/common/OSCommon.h"
#include "Cafe/OS/libs/coreinit/coreinit.h"
#include "Cafe/OS/libs/coreinit/coreinit_Thread.h"
#include "Cafe/OS/libs/coreinit/coreinit_MEM.h"
#include "Cafe/OS/libs/coreinit/coreinit_Misc.h"
#include "Cafe/OS/libs/coreinit/coreinit_Time.h"
#include "Cafe/OS/libs/coreinit/coreinit_Scheduler.h"
#include "Cafe/OS/libs/coreinit/coreinit_MessageQueue.h"
#include "Cafe/OS/libs/gx2/GX2.h"
#include "Cafe/OS/libs/TCL/TCL.h"
#include "Cafe/OS/libs/swkbd/swkbd.h"
#include "Cafe/OS/libs/erreula/erreula.h"
#include "Cafe/HW/MMU/MMU.h"
#include "Cafe/HW/Espresso/PPCState.h"
#include "Cafe/HW/Espresso/PPCCallback.h"
#include "Cafe/HW/Latte/Core/Latte.h"
#include "Cafe/HW/Latte/Core/LatteOverlay.h"
#include "Cafe/HW/Latte/Renderer/Renderer.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/VulkanAPI.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/VulkanRenderer.h"
#include "Cafe/CafeSystem.h"
#include "Cafe/GameProfile/GameProfile.h"
#include "Cafe/GraphicPack/GraphicPack2.h"
#include "Cafe/Account/Account.h"
#include "Cafe/Filesystem/fsc.h"
#include "Common/SysAllocator.h"
#include "config/ActiveSettings.h"
#include "dirty.h"
#include "tls.h"
#include "input/InputManager.h"
#include "audio/IAudioAPI.h"
#include "util/bootSound/BootSoundReader.h"
#include "imgui/imgui_extension.h"
#include "WindowSystem.h"

#include "core/bridge.h"
#include "menu/ui.h"
#include "os/os.h"

#include <cstdarg>

#if !BOOST_OS_WINDOWS
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_vulkan.h>

const std::vector<const char*>& sheikah_surface_extensions()
{
	static const std::vector<const char*> s_names = []
	{
		Uint32 count = 0;
		const char* const* names = SDL_Vulkan_GetInstanceExtensions(&count);
		return std::vector<const char*>(names, names + (names ? count : 0));
	}();
	return s_names;
}

VkSurfaceKHR sheikah_surface(VkInstance instance)
{
	VkSurfaceKHR surface = VK_NULL_HANDLE;
	if (!SDL_Vulkan_CreateSurface((SDL_Window*)WindowSystem::GetWindowInfo().window_main.surface, instance, nullptr, &surface))
		throw std::runtime_error(fmt::format("no surface for the window: {}", SDL_GetError()));
	return surface;
}
#endif

void cafe_libs_init();

uint8* memory_base = nullptr;

MMURange::MMURange(const uint32 baseAddress, const uint32 size, MMU_MEM_AREA_ID areaId, const std::string_view name, MFLAG flags)
	: baseAddress(baseAddress), initSize(size), name(name), flags(flags), areaId(areaId), size(size)
{
	m_isMapped = true;
}
void MMURange::mapMem() { m_isMapped = true; }
void MMURange::unmapMem() {}

MMURange mmuRange_MEM1{ 0xF4000000, 0x02000000, MMU_MEM_AREA_ID::MEM1, "MEM1" };

uint32 memory_virtualToPhysical(uint32 v) { return v; }
uint32 memory_physicalToVirtual(uint32 p) { return p; }
uint8* memory_getPointerFromPhysicalOffset(uint32 p) { return memory_base + p; }
uint8* memory_getPointerFromVirtualOffset(uint32 v) { return memory_base + v; }
uint8* memory_getPointerFromVirtualOffsetAllowNull(uint32 v) { return v ? memory_base + v : nullptr; }
uint32 memory_getVirtualOffsetFromPointer(void* ptr)
{
	if (!ptr)
		return MPTR_NULL;
	return (uint32)((uint8*)ptr - memory_base);
}
uint32 memory_readU32(uint32 a) { return _swapEndianU32(*(uint32*)(memory_base + a)); }
void memory_writeU32(uint32 a, uint32 v) { *(uint32*)(memory_base + a) = _swapEndianU32(v); }
void memory_writeU64(uint32 a, uint64 v) { *(uint64*)(memory_base + a) = _swapEndianU64(v); }
uint64 memory_readU64(uint32 a) { return _swapEndianU64(*(uint64*)(memory_base + a)); }

MPTR coreinit_allocFromSysArea(uint32 size, uint32 alignment)
{
	return sys_alloc(size, alignment < 0x10 ? 0x10 : alignment);
}

static uint32 va(const void* p) { return memory_getVirtualOffsetFromPointer((void*)p); }

namespace
{
	void ctx_to_cpu(const PPCContext& c, PPCInterpreter_t& h)
	{
		memcpy(h.gpr, c.r, sizeof(h.gpr));
		for (int i = 0; i < 32; i++)
		{
			h.fpr[i].fp0 = c.f[i].ps0;
			h.fpr[i].fp1 = c.f[i].ps1;
		}
		memcpy(h.cr, c.crb, 32);
		h.xer_ca = c.ca;
		h.xer_so = c.so;
		h.xer_ov = c.ov;
		h.fpscr = c.fpscr;
		h.spr.LR = c.lr;
		h.spr.CTR = c.ctr;
		memcpy(h.spr.UGQR, c.gqr, sizeof(h.spr.UGQR));
	}

	PPCInterpreter_t* dispatch_cpu(int depth)
	{
		void*& slot = fast_tls()->cpu_pool[depth];
		if (!slot) [[unlikely]]
		{
			if (depth >= 16)
				abort();
			slot = calloc(1, sizeof(PPCInterpreter_t));
			ctx_to_cpu(*thread_guest_ctx(), *(PPCInterpreter_t*)slot);
		}
		return (PPCInterpreter_t*)slot;
	}

	void cemu_dispatch(PPCContext& ctx, void* user)
	{
		FastTls* t = fast_tls();
		auto fn = reinterpret_cast<void (*)(PPCInterpreter_t*)>(user);
		PPCInterpreter_t* cpu = dispatch_cpu(t->cpu_depth);
		const volatile uint32* r = ctx.r;
		for (int i = 0; i < 16; i++)
			cpu->gpr[i] = r[i];
		for (int i = 0; i < 9; i++)
		{
			cpu->fpr[i].fp0 = const_cast<const volatile double&>(ctx.f[i].ps0);
			cpu->fpr[i].fp1 = const_cast<const volatile double&>(ctx.f[i].ps1);
		}
		cpu->spr.LR = ctx.lr;
		cpu->spr.CTR = ctx.ctr;
		cpu->instructionPointer = 0;

		void* prevCpu = t->cpu;
		PPCContext* prevCtx = t->cpu_ctx;
		t->cpu = cpu;
		t->cpu_ctx = &ctx;
		t->cpu_depth++;
		fn(cpu);
		t->cpu_depth--;
		t->cpu = prevCpu;
		t->cpu_ctx = prevCtx;

		ctx.r[3] = cpu->gpr[3];
		ctx.r[4] = cpu->gpr[4];
		ctx.f[1].ps0 = cpu->fpr[1].fp0;
		ctx.f[1].ps1 = cpu->fpr[1].fp1;
		uint32 ip = cpu->instructionPointer;
		if (ip != 0 && ip != cpu->spr.LR)
		{
			for (int i = 3; i <= 10; i++)
				ctx.r[i] = cpu->gpr[i];
			for (int i = 1; i <= 8; i++)
				ctx.f[i].ps0 = cpu->fpr[i].fp0;
			ppc_call_indirect(ctx, ip);
		}
	}
}

PPCInterpreter_t* PPCInterpreter_getCurrentInstance()
{
	if (void* cpu = fast_tls()->cpu) [[likely]]
		return (PPCInterpreter_t*)cpu;
	thread_local std::unique_ptr<PPCInterpreter_t> s_hostCpu;
	if (!s_hostCpu)
	{
		s_hostCpu = std::make_unique<PPCInterpreter_t>();
		memset(s_hostCpu.get(), 0, sizeof(PPCInterpreter_t));
		ctx_to_cpu(*thread_guest_ctx(), *s_hostCpu);
	}
	return s_hostCpu.get();
}

uint32 PPCInterpreter_getCoreIndex(PPCInterpreter_t* hCPU)
{
	return thread_guest_ctx()->core;
}

uint32 PPCInterpreter_getCurrentCoreIndex()
{
	return thread_guest_ctx()->core;
}

uint64 PPCInterpreter_getMainCoreCycleCounter()
{
	return os_time_ticks() * 20;
}

uint64 PPCTimer_getRawTsc()
{
	return os::cycles();
}

uint32 PPCInterpreter_makeCallableExportDepr(void (*fn)(PPCInterpreter_t* hCPU))
{
	return hle_make_thunk_ex("cemu_export", cemu_dispatch, (void*)fn);
}

PPCInterpreter_t* PPCCore_executeCallbackInternal(uint32 functionMPTR)
{
	PPCInterpreter_t* cpu = PPCInterpreter_getCurrentInstance();
	PPCContext* cpuCtx = fast_tls()->cpu_ctx;
	PPCContext* ctx = cpuCtx ? cpuCtx : thread_guest_ctx();
	PPCContext saved = *ctx;
	for (int i = 3; i <= 10; i++)
		ctx->r[i] = cpu->gpr[i];
	for (int i = 1; i <= 8; i++)
		ctx->f[i].ps0 = cpu->fpr[i].fp0;
	if (cpu->gpr[1])
		ctx->r[1] = cpu->gpr[1] - 16 * 4;
	guest_call(*ctx, functionMPTR, {});
	cpu->gpr[3] = ctx->r[3];
	cpu->gpr[4] = ctx->r[4];
	cpu->fpr[1].fp0 = ctx->f[1].ps0;
	*ctx = saved;
	return cpu;
}

uint8* PPCInterpreter_PushAndReturnStackPointer(sint32 offset)
{
	PPCInterpreter_t* cpu = PPCInterpreter_getCurrentInstance();
	cpu->gpr[1] -= offset;
	return memory_base + cpu->gpr[1];
}

void PPCInterpreterModifyStackPointer(sint32 offset)
{
	PPCInterpreter_getCurrentInstance()->gpr[1] -= offset;
}

void osLib_addFunctionInternal(const char* libraryName, const char* functionName, void (*osFunction)(PPCInterpreter_t* hCPU))
{
	hle_register_ex(libraryName, functionName, cemu_dispatch, (void*)osFunction);
}

void osLib_returnFromFunction(PPCInterpreter_t* hCPU, uint32 returnValue)
{
	hCPU->gpr[3] = returnValue;
	hCPU->instructionPointer = hCPU->spr.LR;
}

void osLib_returnFromFunction64(PPCInterpreter_t* hCPU, uint64 returnValue64)
{
	hCPU->gpr[3] = (uint32)(returnValue64 >> 32);
	hCPU->gpr[4] = (uint32)returnValue64;
	hCPU->instructionPointer = hCPU->spr.LR;
}

CoreinitSharedData* gCoreinitData = nullptr;

void __OSLockScheduler(void*) {}
void __OSUnlockScheduler(void*) {}
void PPCCore_switchToScheduler() { std::this_thread::yield(); }
void mic_updateOnAXFrame() {}
void PPCCore_boostQuantum(sint32) {}
void PPCCore_deboostQuantum(sint32) {}

namespace coreinit
{
	sint32 OSGetCoreId() { return (sint32)thread_guest_ctx()->core; }

	OSThread_t* OSGetCurrentThread()
	{
		return (OSThread_t*)memory_getPointerFromVirtualOffsetAllowNull(thread_guest_ctx()->thread);
	}

	uint64 OSGetSystemTime() { return os_time_ticks(); }

	uint32 __OSGetProcessSDKVersion() { return 21204; }

	void OSSleepTicks(uint64 ticks)
	{
		std::this_thread::sleep_for(std::chrono::nanoseconds((uint64)((unsigned __int128)ticks * 1000000000 / (248625000ull / 4))));
	}

	void OSInitThreadQueue(OSThreadQueue* threadQueue) { memset((void*)threadQueue, 0, 16); }

	void OSThreadQueueInternal::queueAndWait(OSThread_t* thread) { os_queue_sleep(va(this)); }

	void OSThreadQueueInternal::wakeupEntireWaitQueue(bool reschedule, bool sharedPriorityAndAffinityWorkaround)
	{
		os_queue_wake(va(this));
	}

	bool OSCreateThreadType(OSThread_t* thread, MPTR entryPoint, sint32 numParam, void* ptrParam, void* stackTop, sint32 stackSize, sint32 priority, uint32 attr, OSThread_t::THREAD_TYPE threadType)
	{
		return hle_call("coreinit", "OSCreateThread", { va(thread), entryPoint, (uint32)numParam, va(ptrParam), va(stackTop), (uint32)stackSize, (uint32)priority, attr }) != 0;
	}

	sint32 OSResumeThread(OSThread_t* thread) { return (sint32)hle_call("coreinit", "OSResumeThread", { va(thread) }); }

	void OSSetThreadName(OSThread_t* thread, const char* name) { hle_call("coreinit", "OSSetThreadName", { va(thread), va(name) }); }

	void OSInitSemaphore(OSSemaphore* semaphore, sint32 initialCount) { hle_call("coreinit", "OSInitSemaphore", { va(semaphore), (uint32)initialCount }); }
	sint32 OSWaitSemaphore(OSSemaphore* semaphore) { return (sint32)hle_call("coreinit", "OSWaitSemaphore", { va(semaphore) }); }
	sint32 OSSignalSemaphore(OSSemaphore* semaphore) { return (sint32)hle_call("coreinit", "OSSignalSemaphore", { va(semaphore) }); }

	void OSInitEvent(OSEvent* event, OSEvent::EVENT_STATE initialState, OSEvent::EVENT_MODE mode)
	{
		hle_call("coreinit", "OSInitEvent", { va(event), (uint32)initialState, (uint32)mode });
	}
	void OSWaitEvent(OSEvent* event) { hle_call("coreinit", "OSWaitEvent", { va(event) }); }
	void OSSignalEvent(OSEvent* event) { hle_call("coreinit", "OSSignalEvent", { va(event) }); }
	void OSResetEvent(OSEvent* event) { hle_call("coreinit", "OSResetEvent", { va(event) }); }
	void OSSignalEventAllInternal(OSEvent* event) { OSSignalEvent(event); }
	void OSSignalEventAll(OSEvent* event) { OSSignalEvent(event); }

	void OSInitMessageQueue(OSMessageQueue* q, OSMessage* msgs, uint32 count)
	{
		hle_call("coreinit", "OSInitMessageQueue", { va(q), va(msgs), count });
	}
	void OSInitMessageQueueEx(OSMessageQueue* q, OSMessage* msgs, uint32 count, void*) { OSInitMessageQueue(q, msgs, count); }
	sint32 OSSendMessage(OSMessageQueue* q, OSMessage* msg, uint32 flags)
	{
		return (sint32)hle_call("coreinit", "OSSendMessage", { va(q), va(msg), flags });
	}
	bool OSReceiveMessage(OSMessageQueue* q, OSMessage* msg, uint32 flags)
	{
		return hle_call("coreinit", "OSReceiveMessage", { va(q), va(msg), flags }) != 0;
	}

	void OSInitMutexEx(OSMutex* mutex, void*) { hle_call("coreinit", "OSInitMutex", { va(mutex) }); }
	void OSInitMutex(OSMutex* mutex) { OSInitMutexEx(mutex, nullptr); }
	void OSLockMutex(OSMutex* mutex) { hle_call("coreinit", "OSLockMutex", { va(mutex) }); }
	void OSUnlockMutex(OSMutex* mutex) { hle_call("coreinit", "OSUnlockMutex", { va(mutex) }); }

	bool __OSCreateThreadType(OSThread_t* thread, MPTR entryPoint, sint32 numParam, void* ptrParam, void* stackTop, sint32 stackSize, sint32 priority, uint32 attr, OSThread_t::THREAD_TYPE threadType)
	{
		return OSCreateThreadType(thread, entryPoint, numParam, ptrParam, stackTop, stackSize, priority, attr, threadType);
	}

	void OSExitThread(sint32) {}

	bool OSIsThreadTerminated(OSThread_t* thread)
	{
		hle_call("coreinit", "OSJoinThread", { va(thread), 0 });
		return true;
	}

	void* OSAllocFromSystem(uint32 size, uint32 alignment) { return _weak_MEMAllocFromDefaultHeapEx(size, (sint32)alignment); }
	void OSFreeToSystem(void* ptr) { _weak_MEMFreeToDefaultHeap(ptr); }

	void* _weak_MEMAllocFromDefaultHeapEx(uint32 size, sint32 alignment)
	{
		uint32 p = hle_call("coreinit", "data_MEMAllocFromDefaultHeapEx", { size, (uint32)alignment });
		return memory_getPointerFromVirtualOffsetAllowNull(p);
	}

	void _weak_MEMFreeToDefaultHeap(void* ptr) { hle_call("coreinit", "data_MEMFreeToDefaultHeap", { va(ptr) }); }
}

void ActiveSettings::SetPaths(bool isPortableMode, const fs::path& executablePath, const fs::path& userDataPath,
	const fs::path& configPath, const fs::path& cachePath, const fs::path& dataPath, std::set<fs::path>& failedWriteAccess)
{
	s_isPortableMode = isPortableMode;
	s_executable_path = executablePath;
	s_user_data_path = userDataPath;
	s_config_path = configPath;
	s_cache_path = cachePath;
	s_data_path = dataPath;
	s_setPathsCalled = true;
}
bool ActiveSettings::RenderUpsideDownEnabled() { return false; }
bool ActiveSettings::AudioOutputOnlyAux() { return false; }
bool ActiveSettings::WaitForGX2DrawDoneEnabled() { return false; }
float ActiveSettings::GetTVGamma() { return 2.2f; }
float ActiveSettings::GetDRCGamma() { return 2.2f; }
uint32 ActiveSettings::GetPersistentId() { return Account::kMinPersistendId; }
bool ActiveSettings::DumpShadersEnabled() { static bool on = getenv("SHEIKAH_DUMP_SHADERS") != nullptr; return on; }
bool ActiveSettings::DumpTexturesEnabled() { static bool on = getenv("SHEIKAH_DUMP_TEXTURES") != nullptr; return on; }
bool ActiveSettings::ShaderPreventInfiniteLoopsEnabled() { return false; }
bool ActiveSettings::FlushGPUCacheOnSwap() { return !dirty::enabled; }
bool ActiveSettings::ForceSamplerRoundToPrecision() { return false; }

std::unique_ptr<GameProfile> g_current_game_profile = std::make_unique<GameProfile>();

Account::Account(uint32 persistent_id, std::wstring_view mii_name) {}
const Account& Account::GetAccount(uint32 persistent_id)
{
	static Account s_account(Account::kMinPersistendId, L"Player");
	return s_account;
}
std::wstring_view Account::GetMiiName() const { return L"Player"; }

std::atomic_bool g_isGPUInitFinished = false;
static std::atomic_bool s_titleRunning = false;

namespace CafeSystem
{
	bool IsTitleRunning() { return s_titleRunning; }
	TitleId GetForegroundTitleId() { return sheikah_title_id(); }
	std::string GetMlcStoragePath(TitleId titleId) { return {}; }
	uint32 GetRPXHashBase() { return 0x4B1D5AE5; }
}

InputManager::InputManager() {}
InputManager::~InputManager() {}
EmulatedControllerPtr InputManager::get_controller(size_t) const { return {}; }
std::shared_ptr<VPADController> InputManager::get_vpad_controller(size_t) const { return {}; }
bool EmulatedController::is_battery_low() const { return false; }

BootSoundReader::BootSoundReader(FSCVirtualFile* f, sint32 blockSize) : bootsndFile(f), blockSize(blockSize)
{
	buffer.resize(blockSize * 2);
}
sint16* BootSoundReader::getSamples() { return buffer.data(); }

void swkbd_render(bool) {}
bool swkbd_hasKeyboardInputHook() { return false; }
namespace nn::erreula { void render(bool) {} }

std::mutex g_friend_notification_mutex;
std::vector<std::pair<std::string, int>> g_friend_notifications;

FSCVirtualFile* fsc_open(const char*, FSC_ACCESS_FLAG, sint32* fscStatus, sint32)
{
	if (fscStatus)
		*fscStatus = FSC_STATUS_FILE_NOT_FOUND;
	return nullptr;
}
void fsc_close(FSCVirtualFile*) {}
uint32 fsc_getFileSize(FSCVirtualFile*) { return 0; }
uint32 fsc_readFile(FSCVirtualFile*, void*, uint32) { return 0; }
bool fsc_doesFileExist(const char*, sint32) { return false; }

namespace GX2 { void _test_AddrLib() {} }

uint64 s_loggingFlagMask = cemuLog_getFlag(LogType::Force);

bool cemuLog_log(LogType type, std::string_view text)
{
	if (!cemuLog_isLoggingEnabled(type))
		return false;
	logf("cemu: %.*s", (int)text.size(), text.data());
	return true;
}
bool cemuLog_advancedPPCLoggingEnabled() { return false; }
void cemuLog_waitForFlush() {}

namespace WindowSystem
{
	static WindowInfo s_info;

	WindowInfo& GetWindowInfo() { return s_info; }
	void UpdateWindowTitles(bool, bool, double) {}
	void GetWindowPhysSize(int& w, int& h)
	{
		w = s_info.phys_width;
		h = s_info.phys_height;
	}
	void GetPadWindowPhysSize(int& w, int& h)
	{
		w = s_info.phys_pad_width;
		h = s_info.phys_pad_height;
	}
	double GetWindowDPIScale() { return 1.0; }
	double GetPadDPIScale() { return 1.0; }
	bool IsPadWindowOpen() { return false; }
	bool IsKeyDown(uint32) { return false; }
	bool IsKeyDown(PlatformKeyCodes) { return false; }
	void ShowErrorDialog(std::string_view message, std::string_view title, std::optional<ErrorCategory>)
	{
		logf("cemu error: %.*s", (int)message.size(), message.data());
	}
}

void latte_set_window_size(int width, int height)
{
	auto& info = WindowSystem::GetWindowInfo();
	info.width = width;
	info.height = height;
	info.phys_width = width;
	info.phys_height = height;
}

bool latte_init(void* hwnd, int width, int height, const char* cache_dir)
{
	memory_base = g_mem;

	if (const char* e = getenv("SHEIKAH_CEMU_LOG"))
	{
		for (const char* p = e; *p;)
		{
			s_loggingFlagMask |= 1ULL << (strtoul(p, (char**)&p, 10) & 63);
			while (*p == ',' || *p == ' ')
				p++;
		}
	}

	auto& info = WindowSystem::GetWindowInfo();
	info.app_active = true;
	info.dpi_scale = 1.0;
	info.pad_dpi_scale = 1.0;
	info.pad_open = false;
	latte_set_window_size(width, height);
	using Backend = WindowSystem::WindowHandleInfo::Backend;
#if BOOST_OS_WINDOWS
	constexpr Backend backend = Backend::Windows;
#elif BOOST_OS_MACOS
	constexpr Backend backend = Backend::Cocoa;
#else
	constexpr Backend backend = Backend::X11;
#endif
	info.window_main = { backend, nullptr, hwnd };
	info.canvas_main = info.window_main;

	std::set<fs::path> failed;
	fs::path cache = _utf8ToPath(cache_dir);
	ActiveSettings::SetPaths(false, cache.parent_path(), cache.parent_path(), cache, cache, cache, failed);

	SysAllocatorContainer::GetInstance().Initialize();

	gCoreinitData = (CoreinitSharedData*)memory_getPointerFromVirtualOffset(coreinit_allocFromSysArea(sizeof(CoreinitSharedData), 0x20));
	memset((void*)gCoreinitData, 0, sizeof(CoreinitSharedData));
	gCoreinitData->MEMAllocFromDefaultHeap = MEMPTR<void>(hle_thunk_for("coreinit", "data_MEMAllocFromDefaultHeap"));
	gCoreinitData->MEMAllocFromDefaultHeapEx = MEMPTR<void>(hle_thunk_for("coreinit", "data_MEMAllocFromDefaultHeapEx"));
	gCoreinitData->MEMFreeToDefaultHeap = MEMPTR<void>(hle_thunk_for("coreinit", "data_MEMFreeToDefaultHeap"));

	if (!InitializeGlobalVulkan())
	{
		logf("latte: no usable Vulkan driver");
		return false;
	}
	try
	{
		g_renderer = std::make_unique<VulkanRenderer>();
		VulkanRenderer::GetInstance()->InitializeSurface({ width, height }, true);
	}
	catch (const std::exception& ex)
	{
		logf("latte: Vulkan renderer failed: %s", ex.what());
		return false;
	}

	TCL::GetModule()->RPLMapped();
	TCL::GetModule()->rpl_entry(0, coreinit::RplEntryReason::Loaded);
	GX2::GetModule()->RPLMapped();
	cafe_libs_init();

	Latte_Start();
	logf("latte: GPU thread running (%dx%d)", width, height);
	return true;
}

void latte_stats(uint32_t* flips, uint32_t* draws)
{
	*flips = LatteGPUState.flipCounter;
	*draws = LatteGPUState.drawCallCounter;
}

void latte_title_started()
{
	s_titleRunning = true;
}


uint64 ppcMainThreadDECCycleValue = 0;
uint64 ppcMainThreadDECCycleStart = 0;
