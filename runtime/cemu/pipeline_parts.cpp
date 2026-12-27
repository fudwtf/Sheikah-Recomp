#include "Common/precompiled.h"

#include "core/bridge.h"
#include "picture/rt.h"
#include "vk.h"
#include "pipeline_parts.h"
#include "Cafe/HW/Latte/Core/LatteShader.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/VulkanPipelineCompiler.h"

#include <condition_variable>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>

namespace
{
	struct Part
	{
		VkPipeline pipeline = VK_NULL_HANDLE;
		bool built = false;
	};

	std::mutex s_mutex;
	std::condition_variable s_built;
	std::unordered_map<std::string, Part> s_parts;
	std::unordered_set<uint64> s_pixel_done;
	bool s_on = false;

	template <class T>
	void add(std::string& key, const T& value) { key.append((const char*)&value, sizeof value); }

	void add_shader(std::string& key, RendererShaderVk* s)
	{
		add(key, s->BaseHash());
		add(key, s->AuxHash());
		add(key, s->GetShaderModule());
	}

	VkPipelineRobustnessCreateInfoEXT robustness()
	{
		VkPipelineRobustnessCreateInfoEXT r{ VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO_EXT };
		r.storageBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_EXT;
		r.uniformBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_EXT;
		r.vertexInputs = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DEVICE_DEFAULT_EXT;
		r.images = VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_DEVICE_DEFAULT_EXT;
		return r;
	}

	VkPipelineLayout part_layout(std::initializer_list<VkDescriptorSetLayout> sets)
	{
		VkPipelineLayoutCreateInfo info{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
		info.flags = VK_PIPELINE_LAYOUT_CREATE_INDEPENDENT_SETS_BIT_EXT;
		info.setLayoutCount = (uint32)sets.size();
		info.pSetLayouts = sets.begin();
		const VkPushConstantRange range{ VK_SHADER_STAGE_VERTEX_BIT, 0, kSheikahRtPush };
		if (g_sheikahRt)
		{
			info.pPushConstantRanges = &range;
			info.pushConstantRangeCount = 1;
		}
		VkPipelineLayout layout = VK_NULL_HANDLE;
		return vkCreatePipelineLayout(sheikah_vk::device(), &info, nullptr, &layout) == VK_SUCCESS ? layout : VK_NULL_HANDLE;
	}

	VkPipeline build(VkGraphicsPipelineCreateInfo info, VkGraphicsPipelineLibraryFlagsEXT kind, bool robust)
	{
		VkPipelineRobustnessCreateInfoEXT careful = robustness();
		VkGraphicsPipelineLibraryCreateInfoEXT library{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT };
		library.flags = kind;
		if (robust && VulkanRenderer::GetInstance()->UsePipelineRobustness())
			library.pNext = &careful;
		info.pNext = &library;
		info.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
		return VulkanRenderer::GetInstance()->CreatePipelineWithCache(info);
	}

	template <class Build>
	VkPipeline part(const std::string& key, Build&& make, bool* missed = nullptr)
	{
		std::unique_lock lock(s_mutex);
		auto [it, added] = s_parts.try_emplace(key);
		Part& p = it->second;
		if (!added)
		{
			s_built.wait(lock, [&] { return p.built; });
			return p.pipeline;
		}
		lock.unlock();
		if (missed)
			*missed = true;
		const VkPipeline made = make();
		lock.lock();
		p.pipeline = made;
		p.built = true;
		lock.unlock();
		s_built.notify_all();
		return made;
	}

	const VkPipelineShaderStageCreateInfo* pixel_stage(const VkGraphicsPipelineCreateInfo& whole)
	{
		for (uint32 i = 0; i < whole.stageCount; i++)
			if (whole.pStages[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT)
				return &whole.pStages[i];
		return nullptr;
	}

	bool suits(const PipelineCompiler& c)
	{
		return s_on && c.m_vkVertexShader && c.m_vkPixelShader && !c.rasterizer.rasterizerDiscardEnable && !sheikah_rt_reads(c.m_vkPixelShader->BaseHash());
	}

	VkPipeline pixel_part(PipelineCompiler& c, const VkGraphicsPipelineCreateInfo& whole, bool* missed = nullptr)
	{
		std::string key = "p";
		add_shader(key, c.m_vkPixelShader);
		add(key, c.m_limitOutput);
		add(key, c.m_renderPassObj->m_hashForPipeline);
		add(key, *whole.pDepthStencilState);
		add(key, c.m_requestRobustBufferAccess);
		return part(key, [&]() -> VkPipeline {
			VkGraphicsPipelineCreateInfo info = whole;
			info.stageCount = 1;
			info.pStages = pixel_stage(whole);
			info.pVertexInputState = nullptr;
			info.pInputAssemblyState = nullptr;
			info.pViewportState = nullptr;
			info.pRasterizationState = nullptr;
			info.pColorBlendState = nullptr;
			info.layout = part_layout({ VK_NULL_HANDLE, c.m_vkrObjPipeline->m_pixelDSL });
			if (!info.pStages || !info.layout)
				return VK_NULL_HANDLE;
			return build(info, VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT, c.m_requestRobustBufferAccess);
		}, missed);
	}

	VkPipeline vertex_part(PipelineCompiler& c, const VkGraphicsPipelineCreateInfo& whole)
	{
		std::string key = "v";
		add_shader(key, c.m_vkVertexShader);
		boost::container::static_vector<VkPipelineShaderStageCreateInfo, 4> stages;
		for (uint32 i = 0; i < whole.stageCount; i++)
			if (whole.pStages[i].stage != VK_SHADER_STAGE_FRAGMENT_BIT)
			{
				stages.push_back(whole.pStages[i]);
				add(key, whole.pStages[i].module);
			}
		VkPipelineRasterizationStateCreateInfo raster = *whole.pRasterizationState;
		raster.pNext = nullptr;
		add(key, raster);
		VkPipelineRasterizationDepthClipStateCreateInfoEXT clip = c.rasterizerExt;
		clip.pNext = nullptr;
		add(key, clip);
		add(key, c.m_renderPassObj->m_hashForPipeline);
		add(key, c.m_requestRobustBufferAccess);
		return part(key, [&]() -> VkPipeline {
			VkGraphicsPipelineCreateInfo info = whole;
			info.stageCount = (uint32)stages.size();
			info.pStages = stages.data();
			info.pVertexInputState = nullptr;
			info.pInputAssemblyState = nullptr;
			info.pMultisampleState = nullptr;
			info.pDepthStencilState = nullptr;
			info.pColorBlendState = nullptr;
			info.layout = c.m_vkrObjPipeline->m_geometryDSL
				? part_layout({ c.m_vkrObjPipeline->m_vertexDSL, VK_NULL_HANDLE, c.m_vkrObjPipeline->m_geometryDSL })
				: part_layout({ c.m_vkrObjPipeline->m_vertexDSL, VK_NULL_HANDLE });
			return info.layout ? build(info, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, c.m_requestRobustBufferAccess) : VK_NULL_HANDLE;
		});
	}

	VkPipeline input_part(const VkGraphicsPipelineCreateInfo& whole)
	{
		std::string key = "i";
		add(key, whole.pInputAssemblyState->topology);
		add(key, whole.pInputAssemblyState->primitiveRestartEnable);
		return part(key, [&] {
			VkGraphicsPipelineCreateInfo info{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
			info.pInputAssemblyState = whole.pInputAssemblyState;
			info.pDynamicState = whole.pDynamicState;
			return build(info, VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT, false);
		});
	}

	VkPipeline output_part(PipelineCompiler& c, const VkGraphicsPipelineCreateInfo& whole)
	{
		std::string key = "o";
		add(key, c.colorBlendAttachments);
		add(key, c.colorBlending.logicOpEnable);
		add(key, c.colorBlending.logicOp);
		add(key, c.m_renderPassObj->m_hashForPipeline);
		return part(key, [&] {
			VkGraphicsPipelineCreateInfo info{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
			info.pMultisampleState = whole.pMultisampleState;
			info.pColorBlendState = whole.pColorBlendState;
			info.pDynamicState = whole.pDynamicState;
			info.renderPass = whole.renderPass;
			info.subpass = whole.subpass;
			return build(info, VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT, false);
		});
	}

	uint64 pixel_key(const LatteDecompilerShader* ps) { return ps->baseHash * 0x9E3779B97F4A7C15ull + ps->auxHash; }

	struct Typical
	{
		std::vector<uint8> entry;
		int seen = 0;
	};
	std::map<uint32, std::unordered_map<uint64, Typical>> s_typical;
}

void sheikah_parts_enable(bool on)
{
	s_on = on && !getenv("SHEIKAH_WHOLE_PIPELINES");
	logf("pipelines: %s", s_on ? "linked from the parts of each shader" : "built whole");
}

bool sheikah_parts_on() { return s_on; }

bool sheikah_parts_link(PipelineCompiler& c, const VkGraphicsPipelineCreateInfo& whole)
{
	if (!suits(c) || !VulkanRenderer::GetInstance()->UseDynamicVertexInput())
		return false;
	using Clock = std::chrono::steady_clock;
	const auto start = Clock::now();
	bool missed = false;
	const VkPipeline parts[] = { input_part(whole), vertex_part(c, whole), pixel_part(c, whole, &missed), output_part(c, whole) };
	for (const VkPipeline p : parts)
		if (!p)
			return false;
	const auto ready = Clock::now();
	VkPipelineLibraryCreateInfoKHR library{ VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR };
	library.libraryCount = (uint32)std::size(parts);
	library.pLibraries = parts;
	VkGraphicsPipelineCreateInfo info{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
	info.pNext = &library;
	info.layout = whole.layout;
	info.renderPass = whole.renderPass;
	info.subpass = whole.subpass;
	const VkPipeline linked = VulkanRenderer::GetInstance()->CreatePipelineWithCache(info);
	if (!linked)
		return false;
	c.m_vkrObjPipeline->SetPipeline(linked);
	static const bool s_list = getenv("SHEIKAH_LATE_LIST") != nullptr;
	if (s_list)
		logf("pipelines: linked in %.2f ms, its parts took %.2f ms%s", std::chrono::duration<double, std::milli>(Clock::now() - ready).count(),
			 std::chrono::duration<double, std::milli>(ready - start).count(), missed ? " (new pixel shader)" : "");
	return true;
}

void sheikah_parts_keep(PipelineCompiler& c, const VkGraphicsPipelineCreateInfo& whole)
{
	if (suits(c))
		pixel_part(c, whole);
}

void sheikah_parts_note(const LatteDecompilerShader* pixel, const VKRObjectRenderPass* pass, uint32 depth_control, std::span<const uint8> entry)
{
	if (!s_on)
		return;
	std::lock_guard lock(s_mutex);
	s_pixel_done.insert(pixel_key(pixel));
	Typical& t = s_typical[pixel->pixelColorOutputMask][pass->m_hashForPipeline * 31 + depth_control];
	if (!t.seen++)
		t.entry.assign(entry.begin(), entry.end());
}

std::vector<std::vector<uint8>> sheikah_parts_rest()
{
	std::vector<std::vector<uint8>> out;
	if (!s_on)
		return out;
	std::vector<const LatteDecompilerShader*> shaders;
	LatteSHRC_EachPixelShader([&](const LatteDecompilerShader* s) { shaders.push_back(s); });
	std::lock_guard lock(s_mutex);
	for (const LatteDecompilerShader* s : shaders)
	{
		const auto kinds = s_typical.find(s->pixelColorOutputMask);
		if (kinds == s_typical.end() || !s_pixel_done.insert(pixel_key(s)).second)
			continue;
		const auto most = std::max_element(kinds->second.begin(), kinds->second.end(), [](auto& a, auto& b) { return a.second.seen < b.second.seen; });
		std::vector<uint8> entry = most->second.entry;
		entry[0] = kPartOnly;
		add_tail(entry, s->baseHash, s->auxHash);
		out.push_back(std::move(entry));
	}
	s_typical.clear();
	return out;
}
