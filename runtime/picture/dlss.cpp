#include "dlss.h"

#include "core/bridge.h"
#include "menu/ui.h"
#include "present.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <thread>

void sheikah_recorder_run(void (*fn)(void*), const void* data, uint32_t size, bool wait);

#if defined(_WIN32) && __has_include("nvsdk_ngx_vk.h")

#include "nvsdk_ngx_vk.h"

namespace
{
	struct Params
	{
		virtual void Set(const char*, void*) = 0;
		virtual void SetD3D12(const char*, void*) = 0;
		virtual void SetD3D11(const char*, void*) = 0;
		virtual void Set(const char*, int) = 0;
		virtual void Set(const char*, unsigned) = 0;
		virtual void Set(const char*, double) = 0;
		virtual void Set(const char*, float) = 0;
		virtual void Set(const char*, unsigned long long) = 0;
		virtual NVSDK_NGX_Result Get(const char*, void**) const = 0;
		virtual NVSDK_NGX_Result GetD3D12(const char*, void**) const = 0;
		virtual NVSDK_NGX_Result GetD3D11(const char*, void**) const = 0;
		virtual NVSDK_NGX_Result Get(const char*, int*) const = 0;
		virtual NVSDK_NGX_Result Get(const char*, unsigned*) const = 0;
	};

	constexpr const char* kFramesAvailable = "FrameGeneration.Available";

	typedef NVSDK_NGX_Result (NVSDK_CONV* PFN_Init)(const char*, NVSDK_NGX_EngineType, const char*, const wchar_t*, VkInstance, VkPhysicalDevice,
		VkDevice, PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr, NVSDK_NGX_Version, const NVSDK_NGX_FeatureCommonInfo*);

	constexpr const char* kProject = "5f0c2f0e-8f0b-4c39-9a53-6d1c7be0a2d4";
	constexpr const char* kEngine = "0.1.4";

	struct
	{
		HMODULE core = nullptr;
		bool checked = false, offered = false, framesOffered = false, addresses = false, older = false;
		float part = 1;
		std::atomic<bool> ready{ false }, failed{ false }, framesReady{ false };
		std::atomic<int> framesMax{ 1 };
		bool framesFake = false;
		std::mutex mtx;
		std::string problem, framesProblem;
		std::wstring folder, data;
		const wchar_t* paths[1]{};
		NVSDK_NGX_FeatureCommonInfo common{};
		std::vector<VkExtensionProperties> extensions;
		Params* params = nullptr;
		NVSDK_NGX_Handle* feature = nullptr;
		unsigned model = 0;
		std::atomic<unsigned> broke{ 0 };
		Params* framesParams = nullptr;
		NVSDK_NGX_Handle* frames = nullptr;
		uint32 framesFor[4]{};
		VkFormat framesFormat = VK_FORMAT_UNDEFINED;
		std::atomic<unsigned> framesBroke{ 0 };

		PFN_Init init = nullptr;
		decltype(&NVSDK_NGX_VULKAN_GetCapabilityParameters) capabilities = nullptr;
		decltype(&NVSDK_NGX_VULKAN_AllocateParameters) allocate = nullptr;
		decltype(&NVSDK_NGX_VULKAN_CreateFeature1) create = nullptr;
		decltype(&NVSDK_NGX_VULKAN_EvaluateFeature_C) evaluate = nullptr;
		decltype(&NVSDK_NGX_VULKAN_ReleaseFeature) release = nullptr;
		decltype(&NVSDK_NGX_VULKAN_GetFeatureRequirements) requirements = nullptr;
		decltype(&NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements) device_extensions = nullptr;
	} d;

	bool refuse(const std::string& why)
	{
		{
			std::lock_guard lk(d.mtx);
			d.problem = why;
		}
		d.failed = true;
		logf("dlss: %s", why.c_str());
		return false;
	}

	bool refuse_frames(const std::string& why)
	{
		{
			std::lock_guard lk(d.mtx);
			d.framesProblem = why;
		}
		d.framesReady = false;
		logf("dlss: frame generation: %s", why.c_str());
		return false;
	}

	std::string code(NVSDK_NGX_Result r)
	{
		char b[24];
		snprintf(b, sizeof b, " (0x%08X)", (unsigned)r);
		return b;
	}

	HMODULE load_core()
	{
		for (const wchar_t* key : { L"System\\CurrentControlSet\\Services\\nvlddmkm\\Parameters\\NGXCore", L"System\\CurrentControlSet\\Services\\nvlddmkm\\NGXCore" })
		{
			wchar_t dir[MAX_PATH]{};
			DWORD size = sizeof dir - sizeof(wchar_t);
			if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"NGXPath", RRF_RT_REG_SZ, nullptr, dir, &size) != ERROR_SUCCESS)
				continue;
			if (HMODULE m = LoadLibraryExW((std::filesystem::path(dir) / L"_nvngx.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH))
				return m;
		}
		return nullptr;
	}

	template<typename T>
	bool find(T& fn, const char* name)
	{
		fn = (T)(void*)GetProcAddress(d.core, name);
		return fn != nullptr;
	}

	NVSDK_NGX_FeatureDiscoveryInfo discovery(NVSDK_NGX_Feature feature)
	{
		NVSDK_NGX_FeatureDiscoveryInfo info{};
		info.SDKVersion = NVSDK_NGX_Version_API;
		info.FeatureID = feature;
		info.Identifier.IdentifierType = NVSDK_NGX_Application_Identifier_Type_Project_Id;
		info.Identifier.v.ProjectDesc = { kProject, NVSDK_NGX_ENGINE_TYPE_CUSTOM, kEngine };
		info.ApplicationDataPath = d.data.c_str();
		info.FeatureInfo = &d.common;
		return info;
	}

	std::string supported(VkInstance instance, VkPhysicalDevice gpu, NVSDK_NGX_Feature feature)
	{
		const NVSDK_NGX_FeatureDiscoveryInfo info = discovery(feature);
		NVSDK_NGX_FeatureRequirement need{};
		if (const auto r = d.requirements(instance, gpu, &info, &need); r != NVSDK_NGX_Result_Success || need.FeatureSupported != 0)
			return "This graphics card or driver does not support it" + code(NVSDK_NGX_FAILED(r) ? r : (NVSDK_NGX_Result)need.FeatureSupported) + ".";
		uint32_t n = 0;
		VkExtensionProperties* list = nullptr;
		static VkExtensionProperties usual[] = { { VK_NVX_BINARY_IMPORT_EXTENSION_NAME, 1 }, { VK_NVX_IMAGE_VIEW_HANDLE_EXTENSION_NAME, 1 },
			{ VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME, 1 }, { VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, 1 } };
		const auto r = d.device_extensions(instance, gpu, &info, &n, &list);
		if (r == NVSDK_NGX_Result_FAIL_NotImplemented && feature == NVSDK_NGX_Feature_FrameGeneration)
		{
			list = usual;
			n = (uint32_t)std::size(usual);
		}
		else if (r != NVSDK_NGX_Result_Success)
			return "The driver did not say what it needs" + code(r) + ".";
		uint32_t m = 0;
		vkEnumerateDeviceExtensionProperties(gpu, nullptr, &m, nullptr);
		std::vector<VkExtensionProperties> have(m);
		vkEnumerateDeviceExtensionProperties(gpu, nullptr, &m, have.data());
		auto listed = [](const auto& in, const char* name) {
			return std::any_of(in.begin(), in.end(), [&](const VkExtensionProperties& e) { return !strcmp(e.extensionName, name); });
		};
		for (uint32_t i = 0; i < n; i++)
			if (!listed(have, list[i].extensionName))
				return std::string("The driver has no ") + list[i].extensionName + ".";
		for (uint32_t i = 0; i < n; i++)
			if (!listed(d.extensions, list[i].extensionName))
				d.extensions.push_back(list[i]);
		return {};
	}

	void check(VkInstance instance, VkPhysicalDevice gpu, bool upscale)
	{
		auto no = [&](const char* why) {
			if (upscale)
				refuse(why);
			refuse_frames(why);
		};
		wchar_t exe[MAX_PATH]{};
		GetModuleFileNameW(nullptr, exe, MAX_PATH);
		const std::filesystem::path folder = std::filesystem::path(exe).parent_path();
		std::error_code ec;
		const bool haveUp = std::filesystem::exists(folder / L"nvngx_dlss.dll", ec), haveFrames = std::filesystem::exists(folder / L"nvngx_dlssg.dll", ec);
		if (upscale && !haveUp)
			refuse("nvngx_dlss.dll is not beside the game.");
		if (!haveFrames)
			refuse_frames("nvngx_dlssg.dll is not beside the game.");
		upscale = upscale && haveUp;
		if (!upscale && !haveFrames)
			return;
		VkPhysicalDeviceProperties props;
		vkGetPhysicalDeviceProperties(gpu, &props);
		if (props.vendorID != 0x10DE)
			return no("It needs a GeForce RTX card.");
		d.older = strstr(props.deviceName, "RTX 2") || strstr(props.deviceName, "RTX 3");
		d.core = load_core();
		if (!d.core)
			return no("The NVIDIA driver has no DLSS support files.");
		if (!find(d.init, "NVSDK_NGX_VULKAN_Init_ProjectID_Ext") || !find(d.capabilities, "NVSDK_NGX_VULKAN_GetCapabilityParameters") ||
			!find(d.allocate, "NVSDK_NGX_VULKAN_AllocateParameters") ||
			!find(d.create, "NVSDK_NGX_VULKAN_CreateFeature1") || !find(d.evaluate, "NVSDK_NGX_VULKAN_EvaluateFeature") ||
			!find(d.release, "NVSDK_NGX_VULKAN_ReleaseFeature") || !find(d.requirements, "NVSDK_NGX_VULKAN_GetFeatureRequirements") ||
			!find(d.device_extensions, "NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements"))
			return no("The NVIDIA driver is too old for it.");
		d.folder = folder.wstring();
		d.data = std::filesystem::temp_directory_path(ec).wstring();
		d.paths[0] = d.folder.c_str();
		d.common.PathListInfo = { d.paths, 1 };
		if (upscale)
		{
			const std::string why = supported(instance, gpu, NVSDK_NGX_Feature_SuperSampling);
			d.offered = why.empty();
			if (!d.offered)
				refuse(why);
		}
		if (haveFrames)
		{
			const std::string why = supported(instance, gpu, NVSDK_NGX_Feature_FrameGeneration);
			d.framesOffered = why.empty();
			if (!d.framesOffered)
				refuse_frames(why);
		}
	}

	void start_up(VkInstance instance, VkPhysicalDevice gpu, VkDevice device)
	{
		auto no = [&](const std::string& why) {
			if (d.offered)
				refuse(why);
			if (d.framesOffered)
				refuse_frames(why);
		};
		const auto from = std::chrono::steady_clock::now();
		if (const auto r = d.init(kProject, NVSDK_NGX_ENGINE_TYPE_CUSTOM, kEngine, d.data.c_str(), instance, gpu, device,
				vkGetInstanceProcAddr, vkGetDeviceProcAddr, NVSDK_NGX_Version_API, &d.common); r != NVSDK_NGX_Result_Success)
			return no("It could not start" + code(r) + ".");
		NVSDK_NGX_Parameter* p = nullptr;
		if (const auto r = d.capabilities(&p); r != NVSDK_NGX_Result_Success || !p)
			return no("It could not start" + code(r) + ".");
		d.params = reinterpret_cast<Params*>(p);
		int available = 0;
		if (d.offered)
		{
			d.params->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &available);
			int why = 0;
			d.params->Get(NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult, &why);
			if (available)
				d.ready = true;
			else
				refuse("The driver refused it" + code((NVSDK_NGX_Result)why) + ".");
		}
		if (d.framesOffered)
		{
			available = 0;
			d.params->Get(kFramesAvailable, &available);
			NVSDK_NGX_Parameter* own = nullptr;
			if (!available)
				refuse_frames("The driver refused it.");
			else if (const auto r = d.allocate(&own); r != NVSDK_NGX_Result_Success || !own)
				refuse_frames("It could not start" + code(r) + ".");
			else
			{
				unsigned most = 1;
				d.params->Get("DLSSG.MultiFrameCountMax", &most);
				if (getenv("SHEIKAH_GEN_FAKE"))
					d.framesFake = true, most = kSheikahFramesMax;
				d.framesMax = std::clamp((int)most, 1, kSheikahFramesMax);
				d.framesParams = reinterpret_cast<Params*>(own);
				d.framesReady = true;
				logf("dlss: frame generation ready, up to %dx", d.framesMax + 1);
			}
		}
		logf("dlss: ready after %.1f s", std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count());
	}

	NVSDK_NGX_Resource_VK resource(const SheikahDlssImage& i, bool write)
	{
		NVSDK_NGX_Resource_VK r{};
		r.Type = NVSDK_NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW;
		r.Resource.ImageViewInfo = { i.view, i.image, i.range, i.format, i.w, i.h };
		r.ReadWrite = write;
		return r;
	}
}

bool sheikah_dlss_ready()
{
	return d.ready && !d.failed;
}

std::string sheikah_dlss_problem()
{
	std::lock_guard lk(d.mtx);
	return d.problem;
}

void sheikah_dlss_device(VkInstance instance, VkPhysicalDevice gpu, VkDevice device)
{
	if (d.offered || d.framesOffered)
		std::thread([=] { start_up(instance, gpu, device); }).detach();
}

void sheikah_dlss_extensions(VkInstance instance, VkPhysicalDevice gpu, std::vector<const char*>& used)
{
	if (d.checked)
		return;
	d.checked = true;
	check(instance, gpu, true);
	if (!d.offered && !d.framesOffered)
		return;
	std::string names;
	for (auto& e : d.extensions)
	{
		names += std::string(" ") + e.extensionName;
		if (!strcmp(e.extensionName, VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME))
		{
			d.addresses = true;
			continue;
		}
		d.addresses = d.addresses || !strcmp(e.extensionName, VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME);
		if (std::none_of(used.begin(), used.end(), [&](const char* u) { return !strcmp(u, e.extensionName); }))
			used.emplace_back(e.extensionName);
	}
	logf("dlss: offered, needs%s", names.c_str());
}

const void* sheikah_dlss_features(const void* next)
{
	static VkPhysicalDeviceBufferDeviceAddressFeatures address{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES };
	if (!(d.offered || d.framesOffered) || !d.addresses)
		return next;
	address.pNext = const_cast<void*>(next);
	address.bufferDeviceAddress = VK_TRUE;
	return &address;
}

static unsigned wanted_model()
{
	constexpr unsigned models[] = { NVSDK_NGX_DLSS_Hint_Render_Preset_K, NVSDK_NGX_DLSS_Hint_Render_Preset_J, NVSDK_NGX_DLSS_Hint_Render_Preset_K,
		NVSDK_NGX_DLSS_Hint_Render_Preset_L, NVSDK_NGX_DLSS_Hint_Render_Preset_M };
	if (!settings().dlss_model && !d.older && d.part < 0.54f)
		return d.part < 0.42f ? NVSDK_NGX_DLSS_Hint_Render_Preset_L : NVSDK_NGX_DLSS_Hint_Render_Preset_M;
	return models[std::clamp(settings().dlss_model, 0, 4)];
}

bool sheikah_dlss_stale() { return d.feature && d.model != wanted_model(); }

bool sheikah_dlss_start(VkCommandBuffer cmd, uint32 inW, uint32 inH, uint32 outW, uint32 outH)
{
	sheikah_dlss_stop();
	if (!sheikah_dlss_ready())
		return false;
	const float part = d.part = (float)inH / outH;
	const int quality = part > 0.99f ? NVSDK_NGX_PerfQuality_Value_DLAA : part > 0.62f ? NVSDK_NGX_PerfQuality_Value_MaxQuality :
		part > 0.54f ? NVSDK_NGX_PerfQuality_Value_Balanced : part > 0.42f ? NVSDK_NGX_PerfQuality_Value_MaxPerf : NVSDK_NGX_PerfQuality_Value_UltraPerformance;
	Params* p = d.params;
	const unsigned model = d.model = wanted_model();
	for (const char* hint : { NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,
			NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,
			NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance })
		p->Set(hint, model);
	p->Set(NVSDK_NGX_Parameter_CreationNodeMask, 1u);
	p->Set(NVSDK_NGX_Parameter_VisibilityNodeMask, 1u);
	p->Set(NVSDK_NGX_Parameter_Width, inW);
	p->Set(NVSDK_NGX_Parameter_Height, inH);
	p->Set(NVSDK_NGX_Parameter_OutWidth, outW);
	p->Set(NVSDK_NGX_Parameter_OutHeight, outH);
	p->Set(NVSDK_NGX_Parameter_PerfQualityValue, quality);
	p->Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, (int)(NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | (sheikah_hdr_state() > 0 ? NVSDK_NGX_DLSS_Feature_Flags_IsHDR : 0)));
	p->Set(NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects, 0);
	d.broke = 0;
	sheikah_recorder_run([](void* at) {
		const auto r = d.create(sheikah_vk::device(), *(VkCommandBuffer*)at, NVSDK_NGX_Feature_SuperSampling, reinterpret_cast<NVSDK_NGX_Parameter*>(d.params), &d.feature);
		if (r != NVSDK_NGX_Result_Success)
			d.broke = (unsigned)r;
	}, &cmd, sizeof cmd, true);
	if (const auto r = (NVSDK_NGX_Result)d.broke.load(); r != 0)
	{
		d.feature = nullptr;
		return refuse("It could not start at this size" + code(r) + ".");
	}
	logf("dlss: %ux%u to %ux%u, mode %d, model %c", inW, inH, outW, outH, quality, (char)('@' + model));
	return true;
}

static void evaluate(VkCommandBuffer cmd, const SheikahDlssIn& in)
{
	NVSDK_NGX_Resource_VK color = resource(in.color, false), depth = resource(in.depth, false), motion = resource(in.motion, false), out = resource(in.out, true);
	Params* p = d.params;
	p->Set(NVSDK_NGX_Parameter_Color, (void*)&color);
	p->Set(NVSDK_NGX_Parameter_Output, (void*)&out);
	p->Set(NVSDK_NGX_Parameter_Depth, (void*)&depth);
	p->Set(NVSDK_NGX_Parameter_MotionVectors, (void*)&motion);
	p->Set(NVSDK_NGX_Parameter_Jitter_Offset_X, in.jx);
	p->Set(NVSDK_NGX_Parameter_Jitter_Offset_Y, in.jy);
	p->Set(NVSDK_NGX_Parameter_MV_Scale_X, 1.0f);
	p->Set(NVSDK_NGX_Parameter_MV_Scale_Y, 1.0f);
	p->Set(NVSDK_NGX_Parameter_Sharpness, 0.0f);
	p->Set(NVSDK_NGX_Parameter_Reset, in.reset ? 1 : 0);
	p->Set(NVSDK_NGX_Parameter_DLSS_Pre_Exposure, 1.0f);
	p->Set(NVSDK_NGX_Parameter_DLSS_Exposure_Scale, 1.0f);
	p->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, in.color.w);
	p->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, in.color.h);
	if (const auto r = d.evaluate(cmd, d.feature, reinterpret_cast<NVSDK_NGX_Parameter*>(p), nullptr); r != NVSDK_NGX_Result_Success)
		d.broke = (unsigned)r;
}

bool sheikah_dlss_run(VkCommandBuffer cmd, const SheikahDlssIn& in)
{
	if (!d.feature)
		return false;
	if (const auto r = (NVSDK_NGX_Result)d.broke.load(); r != 0)
		return refuse("It stopped working" + code(r) + ".");
	struct Job
	{
		VkCommandBuffer cmd;
		SheikahDlssIn in;
	} job{ cmd, in };
	sheikah_recorder_run([](void* at) { evaluate(((Job*)at)->cmd, ((Job*)at)->in); }, &job, sizeof job, false);
	return true;
}

void sheikah_dlss_stop()
{
	if (d.feature)
		d.release(d.feature);
	d.feature = nullptr;
}

bool sheikah_dlss_frames_ready() { return d.framesReady; }
int sheikah_dlss_frames_max() { return d.framesMax; }

std::string sheikah_dlss_frames_problem()
{
	std::lock_guard lk(d.mtx);
	return d.framesProblem;
}

namespace
{
	const char* const kZeroWhole[] = { "ColorBuffersHDR", "DepthInverted", "AutomodeOverrideReset", "NotRenderingGameFrames", "OrthoProjection", "MenuDetectionEnabled",
		"MVecsSubrectBaseX", "MVecsSubrectBaseY", "MVecsSubrectWidth", "MVecsSubrectHeight", "DepthSubrectBaseX", "DepthSubrectBaseY", "DepthSubrectWidth",
		"DepthSubrectHeight", "HUDLessSubrectBaseX", "HUDLessSubrectBaseY", "HUDLessSubrectWidth", "HUDLessSubrectHeight", "UISubrectBaseX", "UISubrectBaseY",
		"UISubrectWidth", "UISubrectHeight", "UIAlphaSubrectBaseX", "UIAlphaSubrectBaseY", "UIAlphaSubrectWidth", "UIAlphaSubrectHeight",
		"BidirectionalDistortionFieldSubrectBaseX", "BidirectionalDistortionFieldSubrectBaseY", "BidirectionalDistortionFieldSubrectWidth",
		"BidirectionalDistortionFieldSubrectHeight", "BidirectionalDistortionFieldLowPrecision.IsLowPrecision", "InputBackbufferSubrectBaseX",
		"InputBackbufferSubrectBaseY", "InputBackbufferSubrectWidth", "InputBackbufferSubrectHeight", "OutputInterpolatedSubrectBaseX",
		"OutputInterpolatedSubrectBaseY", "OutputInterpolatedSubrectWidth", "OutputInterpolatedSubrectHeight", "OutputRealSubrectBaseX", "OutputRealSubrectBaseY",
		"OutputRealSubrectWidth", "OutputRealSubrectHeight" };
	const char* const kZeroPart[] = { "CameraPinholeOffsetX", "CameraPinholeOffsetY", "BidirectionalDistortionFieldLowPrecision.Bias",
		"BidirectionalDistortionFieldLowPrecision.Scale", "MinRelativeLinearDepthObjectSeparation" };
	const char* const kNone[] = { "UI", "UIAlpha", "BidirectionalDistortionField", "OutputReal", "OutputDisableInterpolation" };

	std::string named(const char* name) { return std::string("DLSSG.") + name; }

	void make_frame(VkCommandBuffer cmd, SheikahFramesIn& in, int k)
	{
		Params* p = d.framesParams;
		NVSDK_NGX_Resource_VK color = resource(in.color, false), depth = resource(in.depth, false), motion = resource(in.motion, false);
		auto set3 = [&](const char* name, const float* v) {
			for (int i = 0; i < 3; i++)
				p->Set((named(name) + "XYZ"[i]).c_str(), v[i]);
		};
		p->Set("DLSSG.Backbuffer", (void*)&color);
		p->Set("DLSSG.HUDLess", (void*)&color);
		p->Set("DLSSG.MVecs", (void*)&motion);
		p->Set("DLSSG.Depth", (void*)&depth);
		for (auto n : kNone)
			p->Set(named(n).c_str(), (void*)nullptr);
		for (auto n : kZeroWhole)
			p->Set(named(n).c_str(), 0u);
		for (auto n : kZeroPart)
			p->Set(named(n).c_str(), 0.0f);
		float same[4][4] = { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } };
		p->Set("DLSSG.CameraViewToClip", (void*)in.viewToClip);
		p->Set("DLSSG.ClipToCameraView", (void*)in.clipToView);
		p->Set("DLSSG.ClipToLensClip", (void*)same);
		p->Set("DLSSG.ClipToPrevClip", (void*)in.clipToPrev);
		p->Set("DLSSG.PrevClipToClip", (void*)in.prevToClip);
		p->Set("DLSSG.MvecScaleX", (float)in.motion.w);
		p->Set("DLSSG.MvecScaleY", (float)in.motion.h);
		p->Set("DLSSG.MvecDilated", 1u);
		p->Set("DLSSG.JitterOffsetX", in.jx);
		p->Set("DLSSG.JitterOffsetY", in.jy);
		set3("CameraPos", in.place);
		set3("CameraUp", in.up);
		set3("CameraRight", in.right);
		set3("CameraFwd", in.forward);
		p->Set("DLSSG.CameraNear", in.near_);
		p->Set("DLSSG.CameraFar", in.far_);
		p->Set("DLSSG.CameraFOV", in.fov);
		p->Set("DLSSG.CameraAspectRatio", (float)in.depth.w / in.depth.h);
		p->Set("DLSSG.CameraMotionIncluded", 1u);
		p->Set("DLSSG.Reset", in.reset ? 1u : 0u);
		p->Set("DLSSG.MvecInvalidValue", 3.0e38f);
		p->Set("DLSSG.MultiFrameCount", d.framesFake ? 1u : (unsigned)in.count);
		NVSDK_NGX_Resource_VK out = resource(in.out[k], true);
		p->Set("DLSSG.OutputInterpolated", (void*)&out);
		p->Set("DLSSG.MultiFrameIndex", (unsigned)k + 1);
		if (d.framesBroke)
			return;
		if (const auto r = d.evaluate(cmd, d.frames, reinterpret_cast<NVSDK_NGX_Parameter*>(p), nullptr); r != NVSDK_NGX_Result_Success)
			d.framesBroke = (unsigned)r;
	}
}

bool sheikah_dlss_frames_start(VkCommandBuffer cmd, uint32 inW, uint32 inH, uint32 outW, uint32 outH, VkFormat format)
{
	if (!d.framesReady)
		return false;
	const uint32 want[4] = { inW, inH, outW, outH };
	if (d.frames && !memcmp(want, d.framesFor, sizeof want) && d.framesFormat == format)
		return true;
	sheikah_dlss_frames_stop();
	Params* p = d.framesParams;
	p->Set(NVSDK_NGX_Parameter_CreationNodeMask, 1u);
	p->Set(NVSDK_NGX_Parameter_VisibilityNodeMask, 1u);
	p->Set(NVSDK_NGX_Parameter_Width, outW);
	p->Set(NVSDK_NGX_Parameter_Height, outH);
	p->Set("DLSSG.BackbufferFormat", (unsigned)format);
	p->Set("DLSSG.Width", outW);
	p->Set("DLSSG.Height", outH);
	d.framesBroke = 0;
	sheikah_recorder_run([](void* at) {
		const auto r = d.create(sheikah_vk::device(), *(VkCommandBuffer*)at, NVSDK_NGX_Feature_FrameGeneration, reinterpret_cast<NVSDK_NGX_Parameter*>(d.framesParams), &d.frames);
		if (r != NVSDK_NGX_Result_Success)
			d.framesBroke = (unsigned)r;
	}, &cmd, sizeof cmd, true);
	if (const auto r = (NVSDK_NGX_Result)d.framesBroke.load(); r != 0)
	{
		d.frames = nullptr;
		return refuse_frames("It could not start at this size" + code(r) + ".");
	}
	memcpy(d.framesFor, want, sizeof want);
	d.framesFormat = format;
	logf("dlss: frame generation, %ux%u in %ux%u", inW, inH, outW, outH);
	return true;
}

bool sheikah_dlss_frames_make(VkCommandBuffer cmd, const SheikahFramesIn& in)
{
	if (!d.frames)
		return false;
	if (const auto r = (NVSDK_NGX_Result)d.framesBroke.load(); r != 0)
		return refuse_frames("It stopped working" + code(r) + ".");
	struct Job
	{
		VkCommandBuffer cmd;
		SheikahFramesIn in;
		int k;
	} job{ cmd, in, 0 };
	for (; job.k < in.count; job.k++)
	{
		if (job.k)
			sheikah_vk::barrier_all(cmd);
		if (d.framesFake && job.k)
		{
			const VkClearColorValue plain{ { job.k == 1 ? 0.5f : 0.0f, job.k == 2 ? 0.5f : 0.0f, 0.0f, 1.0f } };
			vkCmdClearColorImage(cmd, in.out[job.k].image, VK_IMAGE_LAYOUT_GENERAL, &plain, 1, &in.out[job.k].range);
			continue;
		}
		sheikah_recorder_run([](void* at) { make_frame(((Job*)at)->cmd, ((Job*)at)->in, ((Job*)at)->k); }, &job, sizeof job, false);
	}
	return true;
}

void sheikah_dlss_frames_stop()
{
	if (d.frames)
	{
		sheikah_recorder_run([](void*) {}, "", 1, true);
		vkDeviceWaitIdle(sheikah_vk::device());
		d.release(d.frames);
	}
	d.frames = nullptr;
}

#else

bool sheikah_dlss_ready() { return false; }
void sheikah_dlss_device(VkInstance, VkPhysicalDevice, VkDevice) {}
std::string sheikah_dlss_problem() { return "This build was made without it."; }
void sheikah_dlss_extensions(VkInstance, VkPhysicalDevice, std::vector<const char*>&) {}
const void* sheikah_dlss_features(const void* next) { return next; }
bool sheikah_dlss_start(VkCommandBuffer, uint32, uint32, uint32, uint32) { return false; }
bool sheikah_dlss_run(VkCommandBuffer, const SheikahDlssIn&) { return false; }
void sheikah_dlss_stop() {}
bool sheikah_dlss_stale() { return false; }
bool sheikah_dlss_frames_ready() { return false; }
int sheikah_dlss_frames_max() { return 1; }
std::string sheikah_dlss_frames_problem() { return "This build was made without it."; }
bool sheikah_dlss_frames_start(VkCommandBuffer, uint32, uint32, uint32, uint32, VkFormat) { return false; }
bool sheikah_dlss_frames_make(VkCommandBuffer, const SheikahFramesIn&) { return false; }
void sheikah_dlss_frames_stop() {}

#endif
