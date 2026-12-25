#include "vendor.h"

#include "core/bridge.h"
#include "menu/ui.h"
#include "os/os.h"
#include "present.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <filesystem>
#include <mutex>
#include <thread>

int g_sheikahVendor = kVendorNone;

void sheikah_recorder_run(void (*fn)(void*), const void* data, uint32_t size, bool wait);

namespace
{
	bool listed(const std::vector<VkExtensionProperties>& list, const char* name)
	{
		return std::any_of(list.begin(), list.end(), [&](const VkExtensionProperties& e) { return !strcmp(e.extensionName, name); });
	}

	std::vector<VkExtensionProperties> extensions_of(VkPhysicalDevice gpu)
	{
		uint32_t n = 0;
		vkEnumerateDeviceExtensionProperties(gpu, nullptr, &n, nullptr);
		std::vector<VkExtensionProperties> have(n);
		vkEnumerateDeviceExtensionProperties(gpu, nullptr, &n, have.data());
		return have;
	}

	void want(std::vector<const char*>& used, const char* name)
	{
		if (std::none_of(used.begin(), used.end(), [&](const char* u) { return !strcmp(u, name); }))
			used.emplace_back(name);
	}

	struct Trouble
	{
		std::mutex mtx;
		std::string why;

		void set(const char* who, const std::string& text)
		{
			std::lock_guard lk(mtx);
			why = text;
			logf("%s: %s", who, text.c_str());
		}
		std::string get()
		{
			std::lock_guard lk(mtx);
			return why;
		}
	} s_fsrTrouble, s_xessTrouble;

	VkInstance s_instance = VK_NULL_HANDLE;
	VkPhysicalDevice s_gpu = VK_NULL_HANDLE;
}

#if defined(_WIN32) && __has_include("ffx_api/ffx_upscale.h")

#include "ffx_api/ffx_upscale.h"
#include "ffx_api/ffx_framegeneration.h"
#include "ffx_api/vk/ffx_api_vk.h"

namespace
{
	struct
	{
		void* dll = nullptr;
		bool checked = false, half = false;
		std::atomic<bool> ready{ false };
		std::atomic<unsigned> upBroke{ 0 }, genBroke{ 0 };
		VkPhysicalDevice gpu = VK_NULL_HANDLE;
		ffxContext up = nullptr, gen = nullptr;
		uint32 genIn[2]{}, genOut[2]{};
		uint32_t genFormat = 0;
		PfnFfxCreateContext create = nullptr;
		PfnFfxDestroyContext destroy = nullptr;
		PfnFfxConfigure configure = nullptr;
		PfnFfxDispatch dispatch = nullptr;
	} f;

	void said(uint32_t type, const wchar_t* text)
	{
		static std::atomic<int> told{ 0 };
		if (told++ < 40)
			logf("fsr: %s", std::filesystem::path(text).string().c_str());
	}

	FfxApiResource picture(const SheikahDlssImage& i, uint32_t state, uint32_t usage = FFX_API_RESOURCE_USAGE_READ_ONLY)
	{
		FfxApiResource r{};
		r.resource = (void*)i.image;
		r.state = state;
		r.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
		r.description.format = ffxApiGetSurfaceFormatVK(i.format);
		r.description.width = i.w;
		r.description.height = i.h;
		r.description.depth = 1;
		r.description.mipCount = 1;
		r.description.usage = usage | (ffxApiIsDepthFormat(i.format) ? FFX_API_RESOURCE_USAGE_DEPTHTARGET : 0) |
			(ffxApiIsStencilFormat(i.format) ? FFX_API_RESOURCE_USAGE_STENCILTARGET : 0);
		return r;
	}

	PFN_vkVoidFunction VKAPI_CALL device_proc(VkDevice device, const char* name)
	{
		const auto fn = vkGetDeviceProcAddr(device, name);
		const std::string_view n = name;
		return fn || !n.ends_with("KHR") ? fn : vkGetDeviceProcAddr(device, std::string(n.substr(0, n.size() - 3)).c_str());
	}

	ffxCreateBackendVKDesc backend()
	{
		ffxCreateBackendVKDesc b{};
		b.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
		b.vkDevice = sheikah_vk::device();
		b.vkPhysicalDevice = f.gpu;
		b.vkDeviceProcAddr = device_proc;
		return b;
	}

	bool fsr_load()
	{
		if (f.checked)
			return f.dll != nullptr;
		f.checked = true;
		f.dll = os::load_library(os::beside("amd_fidelityfx_vk.dll"));
		if (!f.dll)
		{
			s_fsrTrouble.set("fsr", "amd_fidelityfx_vk.dll is not beside the game.");
			return false;
		}
		f.create = (PfnFfxCreateContext)os::library_symbol(f.dll, "ffxCreateContext");
		f.destroy = (PfnFfxDestroyContext)os::library_symbol(f.dll, "ffxDestroyContext");
		f.configure = (PfnFfxConfigure)os::library_symbol(f.dll, "ffxConfigure");
		f.dispatch = (PfnFfxDispatch)os::library_symbol(f.dll, "ffxDispatch");
		if (!f.create || !f.destroy || !f.configure || !f.dispatch)
		{
			s_fsrTrouble.set("fsr", "amd_fidelityfx_vk.dll is not the expected version.");
			f.dll = nullptr;
			return false;
		}
		return true;
	}

	bool fsr_start(uint32 inW, uint32 inH, uint32 outW, uint32 outH)
	{
		auto b = backend();
		ffxCreateContextDescUpscale c{};
		c.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
		c.header.pNext = &b.header;
		c.flags = (sheikah_hdr_state() > 0 ? FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE : FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE) | FFX_UPSCALE_ENABLE_DEPTH_INFINITE;
		if (getenv("SHEIKAH_FSR_CHECK"))
			c.flags |= FFX_UPSCALE_ENABLE_DEBUG_CHECKING;
		c.maxRenderSize = { inW, inH };
		c.maxUpscaleSize = { outW, outH };
		c.fpMessage = said;
		f.upBroke = 0;
		if (const auto r = f.create(&f.up, &c.header, nullptr); r != FFX_API_RETURN_OK)
		{
			f.up = nullptr;
			s_fsrTrouble.set("fsr", "FSR 3 could not start (" + std::to_string(r) + ").");
			f.ready = false;
			return false;
		}
		logf("fsr: %ux%u to %ux%u", inW, inH, outW, outH);
		return true;
	}

	void fsr_run(VkCommandBuffer cmd, const SheikahDlssIn& in)
	{
		ffxDispatchDescUpscale d{};
		d.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
		d.commandList = cmd;
		d.color = picture(in.color, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
		d.depth = picture(in.depth, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
		d.motionVectors = picture(in.motion, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
		d.output = picture(in.out, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS, FFX_API_RESOURCE_USAGE_UAV);
		d.jitterOffset = { in.jx, in.jy };
		d.motionVectorScale = { 1.0f, 1.0f };
		d.renderSize = { in.color.w, in.color.h };
		d.upscaleSize = { in.out.w, in.out.h };
		d.frameTimeDelta = in.ms;
		d.preExposure = 1.0f;
		d.reset = in.reset;
		d.cameraNear = in.near_;
		d.cameraFar = FLT_MAX;
		d.cameraFovAngleVertical = in.fov;
		d.viewSpaceToMetersFactor = 1.0f;
		d.flags = sheikah_hdr_state() > 0 ? 0 : FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;
		if (const auto r = f.dispatch(&f.up, &d.header); r != FFX_API_RETURN_OK)
			f.upBroke = r;
	}
}

bool sheikah_fsr_offered() { return f.dll && f.ready; }

bool sheikah_fsr_frames_start(uint32 inW, uint32 inH, uint32 outW, uint32 outH, VkFormat format)
{
	if (!sheikah_fsr_offered())
		return false;
	const uint32_t want = ffxApiGetSurfaceFormatVK(format);
	if ((f.gen || f.genBroke) && f.genIn[0] == inW && f.genIn[1] == inH && f.genOut[0] == outW && f.genOut[1] == outH && f.genFormat == want)
		return !f.genBroke;
	sheikah_fsr_frames_stop();
	auto b = backend();
	ffxCreateContextDescFrameGeneration c{};
	c.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
	c.header.pNext = &b.header;
	c.flags = FFX_FRAMEGENERATION_ENABLE_DEPTH_INFINITE | (sheikah_hdr_state() > 0 ? FFX_FRAMEGENERATION_ENABLE_HIGH_DYNAMIC_RANGE : 0);
	c.displaySize = { outW, outH };
	c.maxRenderSize = { inW, inH };
	c.backBufferFormat = want;
	f.genIn[0] = inW;
	f.genIn[1] = inH;
	f.genOut[0] = outW;
	f.genOut[1] = outH;
	f.genFormat = want;
	f.genBroke = 0;
	if (const auto r = f.create(&f.gen, &c.header, nullptr); r != FFX_API_RETURN_OK)
	{
		f.gen = nullptr;
		f.genBroke = r;
		logf("fsr: frame generation could not start (%u)", r);
		s_fsrTrouble.set("fsr", "FSR 3 frame generation could not start (" + std::to_string(r) + ").");
		return false;
	}
	logf("fsr: frame generation, %ux%u in %ux%u", inW, inH, outW, outH);
	return true;
}

void sheikah_fsr_frames_prepare(VkCommandBuffer cmd, const SheikahFrameIn& in)
{
	if (!f.gen || f.genBroke)
		return;
	struct Job
	{
		VkCommandBuffer cmd;
		SheikahFrameIn in;
	} job{ cmd, in };
	sheikah_recorder_run([](void* at) {
		const Job& j = *(Job*)at;
		ffxDispatchDescFrameGenerationPrepare p{};
		p.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE;
		ffxDispatchDescFrameGenerationPrepareCameraInfo eye{};
		eye.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_CAMERAINFO;
		memcpy(eye.cameraPosition, j.in.place, sizeof j.in.place);
		memcpy(eye.cameraUp, j.in.up, sizeof j.in.up);
		memcpy(eye.cameraRight, j.in.right, sizeof j.in.right);
		memcpy(eye.cameraForward, j.in.forward, sizeof j.in.forward);
		p.header.pNext = &eye.header;
		p.frameID = j.in.id;
		p.flags = FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY;
		p.commandList = j.cmd;
		p.renderSize = { j.in.depth.w, j.in.depth.h };
		p.jitterOffset = { j.in.jx, j.in.jy };
		p.motionVectorScale = { j.in.scaleX, j.in.scaleY };
		p.frameTimeDelta = j.in.ms;
		p.cameraNear = j.in.near_;
		p.cameraFar = FLT_MAX;
		p.cameraFovAngleVertical = j.in.fov;
		p.viewSpaceToMetersFactor = 1.0f;
		p.depth = picture(j.in.depth, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
		p.motionVectors = picture(j.in.motion, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
		if (const auto r = f.dispatch(&f.gen, &p.header); r != FFX_API_RETURN_OK)
			f.genBroke = r;
	}, &job, sizeof job, false);
}

void sheikah_fsr_frames_make(VkCommandBuffer cmd, const SheikahDlssImage& shown, const SheikahDlssImage& plain, const SheikahDlssImage& to, uint64 id, bool reset)
{
	struct Job
	{
		VkCommandBuffer cmd;
		SheikahDlssImage shown, plain, to;
		uint64 id;
		bool reset;
	} job{ cmd, shown, plain, to, id, reset };
	sheikah_recorder_run([](void* at) {
		const Job& j = *(Job*)at;
		ffxConfigureDescFrameGeneration c{};
		c.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
		c.frameGenerationEnabled = true;
		c.HUDLessColor = picture(j.plain, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
		c.flags = FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY;
		c.generationRect = { 0, 0, (int32_t)j.shown.w, (int32_t)j.shown.h };
		c.frameID = j.id;
		if (const auto r = f.configure(&f.gen, &c.header); r != FFX_API_RETURN_OK)
		{
			f.genBroke = 100 + r;
			return;
		}
		ffxDispatchDescFrameGeneration d{};
		d.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION;
		d.commandList = j.cmd;
		d.presentColor = picture(j.shown, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
		d.outputs[0] = picture(j.to, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS, FFX_API_RESOURCE_USAGE_UAV);
		d.numGeneratedFrames = 1;
		d.reset = j.reset;
		d.backbufferTransferFunction = FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
		d.minMaxLuminance[1] = 1000.0f;
		d.generationRect = { 0, 0, (int32_t)j.shown.w, (int32_t)j.shown.h };
		d.frameID = j.id;
		if (const auto r = f.dispatch(&f.gen, &d.header); r != FFX_API_RETURN_OK)
			f.genBroke = 200 + r;
	}, &job, sizeof job, false);
}

bool sheikah_fsr_frames_broken()
{
	static unsigned told = 0;
	const unsigned now = f.genBroke;
	if (now && now != told)
		logf("fsr: frame generation stopped (%u)", now);
	told = now;
	return now != 0;
}

void sheikah_fsr_frames_stop()
{
	if (f.gen)
	{
		sheikah_recorder_run([](void*) {}, "", 1, true);
		vkDeviceWaitIdle(sheikah_vk::device());
		f.destroy(&f.gen, nullptr);
	}
	f.gen = nullptr;
}

#else

namespace
{
	struct { VkPhysicalDevice gpu; void* up; bool half; std::atomic<bool> ready{ false }; std::atomic<unsigned> upBroke{ 0 }; } f;
	bool fsr_load() { s_fsrTrouble.set("fsr", "This build was made without it."); return false; }
	bool fsr_start(uint32, uint32, uint32, uint32) { return false; }
	void fsr_run(VkCommandBuffer, const SheikahDlssIn&) {}
}
bool sheikah_fsr_offered() { return false; }
bool sheikah_fsr_frames_start(uint32, uint32, uint32, uint32, VkFormat) { return false; }
void sheikah_fsr_frames_prepare(VkCommandBuffer, const SheikahFrameIn&) {}
void sheikah_fsr_frames_make(VkCommandBuffer, const SheikahDlssImage&, const SheikahDlssImage&, const SheikahDlssImage&, uint64, bool) {}
bool sheikah_fsr_frames_broken() { return true; }
void sheikah_fsr_frames_stop() {}

#endif

#if defined(_WIN32) && __has_include("xess/xess_vk.h")

#include "xess/xess_vk.h"

namespace
{
	struct
	{
		void* dll = nullptr;
		bool checked = false, offered = false, started = false;
		std::atomic<bool> ready{ false };
		std::atomic<int> broke{ 0 };
		xess_context_handle_t context = nullptr;
		decltype(&xessVKGetRequiredDeviceExtensions) extensions = nullptr;
		decltype(&xessVKGetRequiredDeviceFeatures) features = nullptr;
		decltype(&xessVKCreateContext) create = nullptr;
		decltype(&xessVKInit) init = nullptr;
		decltype(&xessVKExecute) execute = nullptr;
		decltype(&xessDestroyContext) destroy = nullptr;
	} x;

	template<typename T>
	bool find(T& fn, const char* name)
	{
		fn = (T)os::library_symbol(x.dll, name);
		return fn != nullptr;
	}

	bool xess_refuse(const std::string& why)
	{
		s_xessTrouble.set("xess", why);
		x.offered = false;
		x.ready = false;
		return false;
	}

	std::string code(int r) { return " (" + std::to_string(r) + ")"; }

	bool xess_load()
	{
		if (x.checked)
			return x.dll != nullptr;
		x.checked = true;
		x.dll = os::load_library(os::beside("libxess.dll"));
		if (!x.dll)
			return xess_refuse("libxess.dll is not beside the game.");
		if (!find(x.extensions, "xessVKGetRequiredDeviceExtensions") || !find(x.features, "xessVKGetRequiredDeviceFeatures") ||
			!find(x.create, "xessVKCreateContext") || !find(x.init, "xessVKInit") || !find(x.execute, "xessVKExecute") || !find(x.destroy, "xessDestroyContext"))
		{
			x.dll = nullptr;
			return xess_refuse("libxess.dll is not the expected version.");
		}
		return true;
	}

	void xess_extensions(VkInstance instance, VkPhysicalDevice gpu, std::vector<const char*>& used)
	{
		if (!xess_load())
			return;
		uint32_t n = 0;
		const char* const* names = nullptr;
		if (const auto r = x.extensions(instance, gpu, &n, &names); r < 0)
		{
			xess_refuse("This graphics card or driver does not support it" + code(r) + ".");
			return;
		}
		const auto have = extensions_of(gpu);
		for (uint32_t i = 0; i < n; i++)
			if (!listed(have, names[i]))
			{
				xess_refuse(std::string("The driver has no ") + names[i] + ".");
				return;
			}
		for (uint32_t i = 0; i < n; i++)
			want(used, names[i]);
		x.offered = true;
	}

	const void* xess_features(const void* next)
	{
		if (!x.offered)
			return next;
		void* chain = const_cast<void*>(next);
		if (const auto r = x.features(s_instance, s_gpu, &chain); r < 0)
		{
			xess_refuse("The driver lacks something it needs" + code(r) + ".");
			return next;
		}
		return chain;
	}

	bool xess_start(uint32 inW, uint32 inH, uint32 outW, uint32 outH)
	{
		const float part = (float)outH / inH;
		xess_vk_init_params_t p{};
		p.outputResolution = { outW, outH };
		p.qualitySetting = part < 1.02f ? XESS_QUALITY_SETTING_AA : part < 1.4f ? XESS_QUALITY_SETTING_ULTRA_QUALITY_PLUS : part < 1.6f ? XESS_QUALITY_SETTING_ULTRA_QUALITY :
			part < 1.85f ? XESS_QUALITY_SETTING_QUALITY : part < 2.2f ? XESS_QUALITY_SETTING_BALANCED : XESS_QUALITY_SETTING_ULTRA_PERFORMANCE;
		p.initFlags = sheikah_hdr_state() > 0 ? XESS_INIT_FLAG_NONE : XESS_INIT_FLAG_LDR_INPUT_COLOR;
		x.broke = 0;
		vkDeviceWaitIdle(sheikah_vk::device());
		if (const auto r = x.init(x.context, &p); r < 0)
			return xess_refuse("It could not start at this size" + code(r) + ".");
		x.started = true;
		logf("xess: %ux%u to %ux%u, mode %d", inW, inH, outW, outH, (int)p.qualitySetting);
		return true;
	}

	xess_vk_image_view_info view(const SheikahDlssImage& i) { return { i.view, i.image, i.range, i.format, i.w, i.h }; }

	void xess_run(VkCommandBuffer cmd, const SheikahDlssIn& in)
	{
		xess_vk_execute_params_t p{};
		p.colorTexture = view(in.color);
		p.velocityTexture = view(in.motion);
		p.depthTexture = view(in.depth);
		p.outputTexture = view(in.out);
		p.jitterOffsetX = in.jx;
		p.jitterOffsetY = in.jy;
		p.exposureScale = 1.0f;
		p.resetHistory = in.reset;
		p.inputWidth = in.color.w;
		p.inputHeight = in.color.h;
		if (const auto r = x.execute(x.context, cmd, &p); r < 0)
			x.broke = r;
	}
}

#else

namespace
{
	struct { bool offered, started; std::atomic<bool> ready{ false }; std::atomic<int> broke{ 0 }; void* context; } x;
	bool xess_refuse(const std::string&) { return false; }
	std::string code(int) { return {}; }
	void xess_extensions(VkInstance, VkPhysicalDevice, std::vector<const char*>&) { s_xessTrouble.set("xess", "This build was made without it."); }
	const void* xess_features(const void* next) { return next; }
	bool xess_start(uint32, uint32, uint32, uint32) { return false; }
	void xess_run(VkCommandBuffer, const SheikahDlssIn&) {}
}

#endif

void sheikah_vendor_extensions(VkInstance instance, VkPhysicalDevice gpu, std::vector<const char*>& used)
{
	s_instance = instance;
	s_gpu = f.gpu = gpu;
	xess_extensions(instance, gpu, used);
	if (fsr_load())
	{
		const auto have = extensions_of(gpu);
		if (listed(have, VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME))
			want(used, VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME);
		f.half = true;
	}
}

namespace
{
	VkPhysicalDeviceFeatures2* s_whole = nullptr;

	const void* fold(const void* chain)
	{
		VkPhysicalDeviceVulkan11Features* v11 = nullptr;
		VkPhysicalDeviceVulkan12Features* v12 = nullptr;
		VkPhysicalDeviceVulkan13Features* v13 = nullptr;
		for (auto* p = (VkBaseOutStructure*)const_cast<void*>(chain); p; p = p->pNext)
			switch (p->sType)
			{
			case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2: s_whole = (VkPhysicalDeviceFeatures2*)p; break;
			case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES: v11 = (VkPhysicalDeviceVulkan11Features*)p; break;
			case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES: v12 = (VkPhysicalDeviceVulkan12Features*)p; break;
			case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES: v13 = (VkPhysicalDeviceVulkan13Features*)p; break;
			default: break;
			}
		VkBaseOutStructure head{};
		head.pNext = (VkBaseOutStructure*)const_cast<void*>(chain);
		for (VkBaseOutStructure* before = &head; before->pNext;)
		{
			VkBaseOutStructure* p = before->pNext;
			bool gone = true;
			if (v12 && p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES)
			{
				v12->shaderFloat16 |= ((VkPhysicalDeviceShaderFloat16Int8Features*)p)->shaderFloat16;
				v12->shaderInt8 |= ((VkPhysicalDeviceShaderFloat16Int8Features*)p)->shaderInt8;
			}
			else if (v12 && p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES)
			{
				v12->shaderStorageBufferArrayNonUniformIndexing |= ((VkPhysicalDeviceDescriptorIndexingFeatures*)p)->shaderStorageBufferArrayNonUniformIndexing;
				v12->shaderSampledImageArrayNonUniformIndexing |= ((VkPhysicalDeviceDescriptorIndexingFeatures*)p)->shaderSampledImageArrayNonUniformIndexing;
			}
			else if (v12 && p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES)
				v12->timelineSemaphore |= ((VkPhysicalDeviceTimelineSemaphoreFeatures*)p)->timelineSemaphore;
			else if (v12 && p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES)
				v12->bufferDeviceAddress |= ((VkPhysicalDeviceBufferDeviceAddressFeatures*)p)->bufferDeviceAddress;
			else if (v11 && p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES)
			{
				v11->storageBuffer16BitAccess |= ((VkPhysicalDevice16BitStorageFeatures*)p)->storageBuffer16BitAccess;
				v11->uniformAndStorageBuffer16BitAccess |= ((VkPhysicalDevice16BitStorageFeatures*)p)->uniformAndStorageBuffer16BitAccess;
			}
			else if (v13 && p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES)
			{
				v13->subgroupSizeControl |= ((VkPhysicalDeviceSubgroupSizeControlFeatures*)p)->subgroupSizeControl;
				v13->computeFullSubgroups |= ((VkPhysicalDeviceSubgroupSizeControlFeatures*)p)->computeFullSubgroups;
			}
			else if (v13 && p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES)
				v13->pipelineCreationCacheControl |= ((VkPhysicalDevicePipelineCreationCacheControlFeatures*)p)->pipelineCreationCacheControl;
			else
				gone = false;
			if (gone)
				before->pNext = p->pNext;
			else
				before = p;
		}
		if (v12)
		{
			VkPhysicalDeviceVulkan12Features have{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
			VkPhysicalDeviceFeatures2 all{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &have };
			vkGetPhysicalDeviceFeatures2(s_gpu, &all);
			v12->descriptorIndexing |= have.descriptorIndexing;
			v12->samplerMirrorClampToEdge |= have.samplerMirrorClampToEdge;
		}
		return head.pNext;
	}
}

const void* sheikah_vendor_features(const void* next)
{
	next = xess_features(next);
	if (!f.half)
		return fold(next);
	static VkPhysicalDeviceShaderFloat16Int8Features small{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES };
	static VkPhysicalDevice16BitStorageFeatures stored{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES };
	static VkPhysicalDeviceSubgroupSizeControlFeatures groups{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES };
	static VkPhysicalDeviceDescriptorIndexingFeatures arrays{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES };
	static VkPhysicalDeviceFeatures2 all{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
	all.pNext = &small;
	small.pNext = &stored;
	stored.pNext = &groups;
	groups.pNext = &arrays;
	arrays.pNext = nullptr;
	vkGetPhysicalDeviceFeatures2(f.gpu, &all);
	const VkPhysicalDeviceDescriptorIndexingFeatures have = arrays;
	arrays = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES };
	arrays.shaderStorageBufferArrayNonUniformIndexing = have.shaderStorageBufferArrayNonUniformIndexing;
	arrays.shaderSampledImageArrayNonUniformIndexing = have.shaderSampledImageArrayNonUniformIndexing;
	auto held = [&](VkStructureType type) {
		for (auto* p = (const VkBaseInStructure*)next; p; p = p->pNext)
			if (p->sType == type)
				return true;
		return false;
	};
	for (VkBaseOutStructure* s : { (VkBaseOutStructure*)&small, (VkBaseOutStructure*)&stored, (VkBaseOutStructure*)&groups, (VkBaseOutStructure*)&arrays })
		if (!held(s->sType))
		{
			s->pNext = (VkBaseOutStructure*)const_cast<void*>(next);
			next = s;
		}
	return fold(next);
}

const VkPhysicalDeviceFeatures* sheikah_vendor_basics(const VkPhysicalDeviceFeatures* basics)
{
	static VkPhysicalDeviceFeatures more;
	if (!f.half && !x.offered)
		return basics;
	VkPhysicalDeviceFeatures2 all{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
	vkGetPhysicalDeviceFeatures2(s_gpu, &all);
	const VkPhysicalDeviceFeatures& have = all.features;
	more = *basics;
	more.shaderInt16 = have.shaderInt16;
	more.shaderStorageImageExtendedFormats = have.shaderStorageImageExtendedFormats;
	more.shaderStorageImageReadWithoutFormat = have.shaderStorageImageReadWithoutFormat;
	more.shaderStorageImageWriteWithoutFormat = have.shaderStorageImageWriteWithoutFormat;
	more.shaderImageGatherExtended = have.shaderImageGatherExtended;
	if (!s_whole)
		return &more;
	auto* into = (VkBool32*)&s_whole->features;
	auto* from = (const VkBool32*)&more;
	for (size_t i = 0; i < sizeof more / sizeof(VkBool32); i++)
		into[i] |= from[i];
	return nullptr;
}

void sheikah_vendor_device(VkInstance instance, VkPhysicalDevice gpu, VkDevice device)
{
	f.ready = f.half;
}

static bool xess_ready()
{
#if defined(_WIN32) && __has_include("xess/xess_vk.h")
	static bool asked = false;
	if (x.offered && !std::exchange(asked, true))
		std::thread([] {
			if (const auto r = x.create(s_instance, s_gpu, sheikah_vk::device(), &x.context); r < 0)
			{
				xess_refuse("It could not start" + code(r) + ".");
				return;
			}
			logf("xess: ready");
			x.ready = true;
		}).detach();
#endif
	return x.ready;
}

bool sheikah_vendor_ready()
{
	return g_sheikahVendor == kVendorDlss ? sheikah_dlss_ready() : g_sheikahVendor == kVendorFsr ? f.ready.load() : g_sheikahVendor == kVendorXess && xess_ready();
}

bool sheikah_vendor_reads(VkFormat format)
{
#if defined(_WIN32) && __has_include("ffx_api/ffx_upscale.h")
	if (g_sheikahVendor == kVendorFsr)
		return ffxApiGetSurfaceFormatVK(format) != FFX_API_SURFACE_FORMAT_UNKNOWN;
#endif
	return true;
}

std::string sheikah_vendor_problem(int vendor)
{
	return vendor == kVendorDlss ? sheikah_dlss_problem() : vendor == kVendorFsr ? s_fsrTrouble.get() : vendor == kVendorXess ? s_xessTrouble.get() : std::string();
}

bool sheikah_vendor_start(VkCommandBuffer cmd, uint32 inW, uint32 inH, uint32 outW, uint32 outH)
{
	sheikah_vendor_stop();
	if (!sheikah_vendor_ready())
		return false;
	if (g_sheikahVendor == kVendorDlss)
		return sheikah_dlss_start(cmd, inW, inH, outW, outH);
	return g_sheikahVendor == kVendorFsr ? fsr_start(inW, inH, outW, outH) : xess_start(inW, inH, outW, outH);
}

bool sheikah_vendor_run(VkCommandBuffer cmd, const SheikahDlssIn& in)
{
	if (g_sheikahVendor == kVendorDlss)
		return sheikah_dlss_run(cmd, in);
	const bool fsr = g_sheikahVendor == kVendorFsr;
	if (fsr && f.upBroke)
	{
		s_fsrTrouble.set("fsr", "FSR 3 stopped working (" + std::to_string(f.upBroke) + ").");
		f.ready = false;
		return false;
	}
	if (!fsr && x.broke)
		return xess_refuse("It stopped working" + code(x.broke) + ".");
	if (fsr ? !f.up : !x.started)
		return false;
	struct Job
	{
		VkCommandBuffer cmd;
		SheikahDlssIn in;
		bool fsr;
	} job{ cmd, in, fsr };
	sheikah_recorder_run([](void* at) {
		const Job& j = *(Job*)at;
		j.fsr ? fsr_run(j.cmd, j.in) : xess_run(j.cmd, j.in);
	}, &job, sizeof job, false);
	return true;
}

void sheikah_vendor_stop()
{
	sheikah_dlss_stop();
	x.started = false;
#if defined(_WIN32) && __has_include("ffx_api/ffx_upscale.h")
	if (f.up)
		f.destroy(&f.up, nullptr);
#endif
	f.up = nullptr;
}
