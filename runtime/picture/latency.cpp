#include "Cafe/HW/Latte/Renderer/Vulkan/VulkanAPI.h"

#include "latency.h"

#include "core/bridge.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <vector>

int g_sheikahReflex = 0;

namespace
{
	struct
	{
		std::mutex mtx;
		VkPhysicalDevice gpu = VK_NULL_HANDLE;
		VkDevice device = VK_NULL_HANDLE;
		VkSwapchainKHR chain = VK_NULL_HANDLE;
		VkSemaphore woke = VK_NULL_HANDLE;
		uint64_t wake = 0;
		int mode = -1;
		bool offered = false, budget = false, logged = false;
		PFN_vkSetLatencySleepModeNV set_mode = nullptr;
		PFN_vkLatencySleepNV sleep = nullptr;
		PFN_vkSetLatencyMarkerNV mark = nullptr;
		PFN_vkGetLatencyTimingsNV timings = nullptr;
		PFN_vkWaitSemaphores wait = nullptr;
		PFN_vkGetPhysicalDeviceMemoryProperties2 memory = nullptr;
	} l;

	std::atomic<bool> s_live{ false };
	std::atomic<uint32_t> s_asked{ 0 };
	std::atomic<float> s_delay{ 0.0f };
	uint32_t s_started = 0;
	uint32_t s_shown = 0;

	void mark(uint32_t id, VkLatencyMarkerNV what)
	{
		VkSetLatencyMarkerInfoNV m{ VK_STRUCTURE_TYPE_SET_LATENCY_MARKER_INFO_NV };
		m.presentID = id;
		m.marker = what;
		l.mark(l.device, l.chain, &m);
	}

	void mark_locked(uint32_t id, VkLatencyMarkerNV what)
	{
		std::lock_guard lk(l.mtx);
		if (l.chain && id)
			mark(id, what);
	}

	void read_timings()
	{
		VkLatencyTimingsFrameReportNV frames[64];
		for (auto& f : frames)
			f = { VK_STRUCTURE_TYPE_LATENCY_TIMINGS_FRAME_REPORT_NV };
		VkGetLatencyMarkerInfoNV info{ VK_STRUCTURE_TYPE_GET_LATENCY_MARKER_INFO_NV };
		info.timingCount = 64;
		info.pTimings = frames;
		l.timings(l.device, l.chain, &info);
		float took[64];
		int n = 0;
		for (uint32_t i = 0; i < std::min(info.timingCount, 64u); i++)
		{
			const uint64_t from = frames[i].inputSampleTimeUs, drawn = frames[i].gpuRenderEndTimeUs, to = std::max<uint64_t>(drawn, frames[i].presentEndTimeUs);
			if (from && drawn > from && to - from < 500000)
				took[n++] = (float)(to - from) / 1000.0f;
		}
		if (n)
		{
			std::nth_element(took, took + n / 2, took + n);
			s_delay = took[n / 2];
		}
	}
}

bool sheikah_latency_offers(VkPhysicalDevice gpu, const char* extension)
{
	uint32_t n = 0;
	vkEnumerateDeviceExtensionProperties(gpu, nullptr, &n, nullptr);
	std::vector<VkExtensionProperties> have(n);
	vkEnumerateDeviceExtensionProperties(gpu, nullptr, &n, have.data());
	for (auto& e : have)
		if (!strcmp(e.extensionName, extension))
			return true;
	return false;
}

void sheikah_latency_extensions(VkPhysicalDevice gpu, bool presentId, std::vector<const char*>& used)
{
	l.gpu = gpu;
	l.budget = sheikah_latency_offers(gpu, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
	if (l.budget)
		used.emplace_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
	VkPhysicalDeviceTimelineSemaphoreFeatures timeline{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES };
	VkPhysicalDeviceFeatures2 f{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &timeline };
	vkGetPhysicalDeviceFeatures2(gpu, &f);
	l.offered = presentId && timeline.timelineSemaphore && sheikah_latency_offers(gpu, VK_NV_LOW_LATENCY_2_EXTENSION_NAME);
	if (l.offered)
		used.emplace_back(VK_NV_LOW_LATENCY_2_EXTENSION_NAME);
}

const void* sheikah_latency_features(const void* next)
{
	static VkPhysicalDeviceTimelineSemaphoreFeatures timeline{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES };
	if (!l.offered)
		return next;
	timeline.pNext = const_cast<void*>(next);
	timeline.timelineSemaphore = VK_TRUE;
	return &timeline;
}

void sheikah_latency_device(VkInstance instance, VkDevice device)
{
	l.device = device;
	l.memory = (PFN_vkGetPhysicalDeviceMemoryProperties2)vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceMemoryProperties2");
	if (!l.offered)
		return;
	l.set_mode = (PFN_vkSetLatencySleepModeNV)vkGetDeviceProcAddr(device, "vkSetLatencySleepModeNV");
	l.sleep = (PFN_vkLatencySleepNV)vkGetDeviceProcAddr(device, "vkLatencySleepNV");
	l.mark = (PFN_vkSetLatencyMarkerNV)vkGetDeviceProcAddr(device, "vkSetLatencyMarkerNV");
	l.timings = (PFN_vkGetLatencyTimingsNV)vkGetDeviceProcAddr(device, "vkGetLatencyTimingsNV");
	l.wait = (PFN_vkWaitSemaphores)vkGetDeviceProcAddr(device, "vkWaitSemaphores");
	VkSemaphoreTypeCreateInfo type{ VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
	type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
	VkSemaphoreCreateInfo info{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type };
	l.offered = l.set_mode && l.sleep && l.mark && l.timings && l.wait && vkCreateSemaphore(device, &info, nullptr, &l.woke) == VK_SUCCESS;
	logf("renderer: Reflex %s", l.offered ? "is available" : "is not available");
}

const void* sheikah_latency_chain_info(const void* next)
{
	static VkSwapchainLatencyCreateInfoNV info{ VK_STRUCTURE_TYPE_SWAPCHAIN_LATENCY_CREATE_INFO_NV };
	if (!l.offered || !g_sheikahReflex)
		return next;
	info.pNext = next;
	info.latencyModeEnable = VK_TRUE;
	return &info;
}

void sheikah_latency_chain(VkSwapchainKHR chain)
{
	std::lock_guard lk(l.mtx);
	l.chain = l.offered && g_sheikahReflex ? chain : VK_NULL_HANDLE;
	l.mode = -1;
	s_delay = 0;
	s_live = l.chain != VK_NULL_HANDLE;
}

void sheikah_latency_input()
{
	if (!s_live.load(std::memory_order_relaxed))
		return;
	const uint32_t id = s_asked.load(std::memory_order_relaxed) + 1;
	if (id == s_started)
		return;
	uint64_t value = 0;
	{
		std::lock_guard lk(l.mtx);
		if (!l.chain || !g_sheikahReflex)
			return;
		if (l.mode != g_sheikahReflex)
		{
			VkLatencySleepModeInfoNV m{ VK_STRUCTURE_TYPE_LATENCY_SLEEP_MODE_INFO_NV };
			m.lowLatencyMode = VK_TRUE;
			m.lowLatencyBoost = g_sheikahReflex == kSheikahReflexBoost;
			const VkResult r = l.set_mode(l.device, l.chain, &m);
			l.mode = g_sheikahReflex;
			logf("renderer: Reflex %s%s", l.mode == kSheikahReflexBoost ? "on with boost" : "on", r == VK_SUCCESS ? "" : " was refused by the driver");
		}
		value = l.wake + 1;
		VkLatencySleepInfoNV s{ VK_STRUCTURE_TYPE_LATENCY_SLEEP_INFO_NV };
		s.signalSemaphore = l.woke;
		s.value = value;
		if (l.sleep(l.device, l.chain, &s) == VK_SUCCESS)
			l.wake = value;
		else
			value = 0;
	}
	if (value)
	{
		VkSemaphoreWaitInfo w{ VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
		w.semaphoreCount = 1;
		w.pSemaphores = &l.woke;
		w.pValues = &value;
		l.wait(l.device, &w, 100000000);
	}
	std::lock_guard lk(l.mtx);
	if (!l.chain)
		return;
	mark(id, VK_LATENCY_MARKER_SIMULATION_START_NV);
	mark(id, VK_LATENCY_MARKER_INPUT_SAMPLE_NV);
	s_started = id;
	if (id % 60 == 0)
		read_timings();
}

uint32_t sheikah_latency_request()
{
	const uint32_t id = s_asked.fetch_add(1) + 1;
	if (s_live.load(std::memory_order_relaxed))
		mark_locked(id, VK_LATENCY_MARKER_SIMULATION_END_NV);
	return id;
}

void sheikah_latency_draw(uint32_t id)
{
	s_shown = id;
	if (s_live.load(std::memory_order_relaxed))
		mark_locked(id, VK_LATENCY_MARKER_RENDERSUBMIT_END_NV);
}

void sheikah_latency_drawn()
{
	if (s_live.load(std::memory_order_relaxed) && s_shown)
		mark_locked(s_shown + 1, VK_LATENCY_MARKER_RENDERSUBMIT_START_NV);
	s_shown = 0;
}

uint32_t sheikah_latency_present_id() { return s_live.load(std::memory_order_relaxed) ? s_shown : 0; }

void sheikah_latency_present(uint64_t id, bool done)
{
	if (s_live.load(std::memory_order_relaxed))
		mark_locked((uint32_t)id, done ? VK_LATENCY_MARKER_PRESENT_END_NV : VK_LATENCY_MARKER_PRESENT_START_NV);
}

std::string sheikah_gpu_name()
{
	if (!l.gpu)
		return "unknown";
	VkPhysicalDeviceProperties p{};
	vkGetPhysicalDeviceProperties(l.gpu, &p);
	return p.deviceName;
}

bool sheikah_reflex_offered() { return l.offered; }
float sheikah_reflex_delay_ms() { return s_live.load(std::memory_order_relaxed) ? s_delay.load(std::memory_order_relaxed) : 0.0f; }

bool sheikah_video_memory(float& used, float& budget, float& total)
{
	if (!l.budget || !l.memory || !l.device)
		return false;
	VkPhysicalDeviceMemoryBudgetPropertiesEXT b{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT };
	VkPhysicalDeviceMemoryProperties2 p{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &b };
	l.memory(l.gpu, &p);
	uint32_t best = 0;
	bool found = false;
	for (uint32_t i = 0; i < p.memoryProperties.memoryHeapCount; i++)
		if (p.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT &&
			(!found || p.memoryProperties.memoryHeaps[i].size > p.memoryProperties.memoryHeaps[best].size))
			best = i, found = true;
	if (!found)
		return false;
	constexpr float gb = 1.0f / (1024.0f * 1024.0f * 1024.0f);
	used = (float)b.heapUsage[best] * gb;
	budget = (float)b.heapBudget[best] * gb;
	total = (float)p.memoryProperties.memoryHeaps[best].size * gb;
	return true;
}
