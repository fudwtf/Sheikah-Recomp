#include "Cafe/HW/Latte/Renderer/Vulkan/LatteTextureViewVk.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/LatteTextureVk.h"
#include "cemu/vk.h"

#include "AreaTex.h"
#include "SearchTex.h"

#include "core/bridge.h"

#include <array>
#include <string>

int g_sheikahPostAA = 0;
extern uint32 g_sheikahPresents;

namespace
{
	const unsigned char kSmaaSource[] = {
#include "smaa_hlsl.inc"
	};

	const char* kHead = R"(#version 450
layout(push_constant) uniform P { vec4 metrics; } pc;
#define SMAA_RT_METRICS pc.metrics
#define SMAA_GLSL_4
#define SMAA_PRESET_HIGH
)";

	const char* kMains[3] = {
		R"(
layout(set = 0, binding = 0) uniform sampler2D t0;
layout(location = 0) out vec4 o;
void main()
{
	vec2 uv = gl_FragCoord.xy * SMAA_RT_METRICS.xy;
	vec4 off[3];
	SMAAEdgeDetectionVS(uv, off);
	o = vec4(SMAALumaEdgeDetectionPS(uv, off, t0), 0.0, 0.0);
}
)",
		R"(
layout(set = 0, binding = 0) uniform sampler2D t0;
layout(set = 0, binding = 1) uniform sampler2D t1;
layout(set = 0, binding = 2) uniform sampler2D t2;
layout(location = 0) out vec4 o;
void main()
{
	vec2 uv = gl_FragCoord.xy * SMAA_RT_METRICS.xy, pix;
	vec4 off[3];
	SMAABlendingWeightCalculationVS(uv, pix, off);
	o = SMAABlendingWeightCalculationPS(uv, pix, off, t0, t1, t2, vec4(0.0));
}
)",
		R"(
layout(set = 0, binding = 0) uniform sampler2D t0;
layout(set = 0, binding = 1) uniform sampler2D t1;
layout(location = 0) out vec4 o;
void main()
{
	vec2 uv = gl_FragCoord.xy * SMAA_RT_METRICS.xy;
	vec4 off;
	SMAANeighborhoodBlendingVS(uv, off);
	o = vec4(SMAANeighborhoodBlendingPS(uv, off, t0, t1).rgb, 1.0);
#ifdef SPLIT
	if (gl_FragCoord.x < SMAA_RT_METRICS.z * 0.5)
		o = vec4(textureLod(t0, uv, 0.0).rgb, 1.0);
#endif
}
)" };

	struct Target : sheikah_vk::Image
	{
		VkFramebuffer fb = VK_NULL_HANDLE;
	};

	constexpr int kRing = 8;

	struct State
	{
		bool failed = false;
		bool ready = false;
		VkDevice dev = VK_NULL_HANDLE;
		VkSampler linear = VK_NULL_HANDLE, nearest = VK_NULL_HANDLE;
		VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
		VkPipelineLayout layout = VK_NULL_HANDLE;
		VkShaderModule vs = VK_NULL_HANDLE;
		VkShaderModule fs[3]{};
		Target area, search;
		bool lutUploaded = false;
		VkBuffer staging = VK_NULL_HANDLE;
		VkDeviceMemory stagingMem = VK_NULL_HANDLE;

		uint32 width = 0, height = 0;
		VkFormat outFormat = VK_FORMAT_UNDEFINED;
		VkRenderPass passes[3]{};
		VkPipeline pipes[3]{};
		Target targets[3];
		VkDescriptorSet weightSet = VK_NULL_HANDLE;
		std::array<VkDescriptorSet, kRing> edgeSets{}, blendSets{};
		int ring = 0;
		uint32 generation = 0;
	} s;

	VulkanRenderer* vk() { return VulkanRenderer::GetInstance(); }

	bool alloc_memory(VkMemoryRequirements req, VkMemoryPropertyFlags props, VkDeviceMemory& out)
	{
		uint32 index;
		if (!vk()->GetMemoryManager()->FindMemoryType(req.memoryTypeBits, props, index))
			return false;
		VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
		ai.allocationSize = req.size;
		ai.memoryTypeIndex = index;
		return vkAllocateMemory(s.dev, &ai, nullptr, &out) == VK_SUCCESS;
	}

	void destroy_target(Target& t)
	{
		if (t.fb)
			vkDestroyFramebuffer(s.dev, t.fb, nullptr);
		t.fb = VK_NULL_HANDLE;
		sheikah_vk::destroy(t);
	}

	VkRenderPass make_pass(VkFormat format, bool clear)
	{
		VkAttachmentDescription a{};
		a.format = format;
		a.samples = VK_SAMPLE_COUNT_1_BIT;
		a.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		a.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		a.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		VkAttachmentReference ref{ 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
		VkSubpassDescription sub{};
		sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
		sub.colorAttachmentCount = 1;
		sub.pColorAttachments = &ref;
		VkSubpassDependency deps[2]{};
		deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
		deps[0].dstSubpass = 0;
		deps[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
		deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
		deps[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
		deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
		deps[1].srcSubpass = 0;
		deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
		deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
		deps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
		deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		VkRenderPassCreateInfo ci{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
		ci.attachmentCount = 1;
		ci.pAttachments = &a;
		ci.subpassCount = 1;
		ci.pSubpasses = &sub;
		ci.dependencyCount = 2;
		ci.pDependencies = deps;
		VkRenderPass rp = VK_NULL_HANDLE;
		vkCreateRenderPass(s.dev, &ci, nullptr, &rp);
		return rp;
	}

	VkDescriptorSet alloc_set()
	{
		VkDescriptorSetAllocateInfo ai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
		ai.descriptorPool = vk()->GetDescriptorPool();
		ai.descriptorSetCount = 1;
		ai.pSetLayouts = &s.setLayout;
		VkDescriptorSet set = VK_NULL_HANDLE;
		vkAllocateDescriptorSets(s.dev, &ai, &set);
		return set;
	}

	void write_set(VkDescriptorSet set, std::initializer_list<std::pair<VkImageView, VkImageLayout>> views)
	{
		VkDescriptorImageInfo info[3]{};
		VkWriteDescriptorSet w[3]{};
		uint32 n = 0;
		for (auto& [view, layout] : views)
		{
			info[n] = { s.linear, view, layout };
			w[n] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
			w[n].dstSet = set;
			w[n].dstBinding = n;
			w[n].descriptorCount = 1;
			w[n].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			w[n].pImageInfo = &info[n];
			n++;
		}
		vkUpdateDescriptorSets(s.dev, n, w, 0, nullptr);
	}

	bool init()
	{
		s.dev = vk()->GetLogicalDevice();
		VkSamplerCreateInfo sci{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
		sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
		sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
		sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		sci.maxLod = 0.0f;
		vkCreateSampler(s.dev, &sci, nullptr, &s.linear);
		sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
		vkCreateSampler(s.dev, &sci, nullptr, &s.nearest);

		VkDescriptorSetLayoutBinding b[3]{};
		for (uint32 i = 0; i < 3; i++)
			b[i] = { i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
		VkDescriptorSetLayoutCreateInfo lci{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
		lci.bindingCount = 3;
		lci.pBindings = b;
		vkCreateDescriptorSetLayout(s.dev, &lci, nullptr, &s.setLayout);
		VkPushConstantRange pcr{ VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16 };
		VkPipelineLayoutCreateInfo pli{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
		pli.setLayoutCount = 1;
		pli.pSetLayouts = &s.setLayout;
		pli.pushConstantRangeCount = 1;
		pli.pPushConstantRanges = &pcr;
		vkCreatePipelineLayout(s.dev, &pli, nullptr, &s.layout);

		std::string smaa((const char*)kSmaaSource);
		s.vs = sheikah_vk::compile(RendererShader::ShaderType::kVertex, sheikah_vk::kVertex);
		for (int i = 0; i < 3; i++)
			s.fs[i] = sheikah_vk::compile(RendererShader::ShaderType::kFragment,
				std::string(kHead) + (getenv("SHEIKAH_SMAA_SPLIT") ? "#define SPLIT\n" : "") + smaa + kMains[i]);
		if (!s.vs || !s.fs[0] || !s.fs[1] || !s.fs[2])
		{
			logf("smaa: shader compilation failed, SMAA is unavailable");
			return false;
		}

		if (!sheikah_vk::make_image(s.area, AREATEX_WIDTH, AREATEX_HEIGHT, VK_FORMAT_R8G8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
			!sheikah_vk::make_image(s.search, SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT))
			return false;
		VkBufferCreateInfo bci{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
		bci.size = sizeof(areaTexBytes) + sizeof(searchTexBytes);
		bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
		if (vkCreateBuffer(s.dev, &bci, nullptr, &s.staging) != VK_SUCCESS)
			return false;
		VkMemoryRequirements req;
		vkGetBufferMemoryRequirements(s.dev, s.staging, &req);
		if (!alloc_memory(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, s.stagingMem))
			return false;
		vkBindBufferMemory(s.dev, s.staging, s.stagingMem, 0);
		void* p = nullptr;
		vkMapMemory(s.dev, s.stagingMem, 0, bci.size, 0, &p);
		memcpy(p, areaTexBytes, sizeof(areaTexBytes));
		memcpy((uint8*)p + sizeof(areaTexBytes), searchTexBytes, sizeof(searchTexBytes));
		vkUnmapMemory(s.dev, s.stagingMem);
		logf("smaa: ready");
		return true;
	}

	void upload_luts(VkCommandBuffer cmd)
	{
		VkImageMemoryBarrier b[2]{};
		for (int i = 0; i < 2; i++)
		{
			b[i] = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
			b[i].srcQueueFamilyIndex = b[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			b[i].image = i ? s.search.image : s.area.image;
			b[i].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
			b[i].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
			b[i].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			b[i].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		}
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, b);
		VkBufferImageCopy c{};
		c.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
		c.imageExtent = { AREATEX_WIDTH, AREATEX_HEIGHT, 1 };
		vkCmdCopyBufferToImage(cmd, s.staging, s.area.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
		c.bufferOffset = sizeof(areaTexBytes);
		c.imageExtent = { SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, 1 };
		vkCmdCopyBufferToImage(cmd, s.staging, s.search.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
		for (auto& x : b)
		{
			x.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			x.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			x.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			x.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		}
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 2, b);
		s.lutUploaded = true;
	}

	void release_targets()
	{
		for (auto& t : s.targets)
			destroy_target(t);
		for (auto& p : s.pipes)
			if (p)
				vkDestroyPipeline(s.dev, p, nullptr), p = VK_NULL_HANDLE;
		for (auto& p : s.passes)
			if (p)
				vkDestroyRenderPass(s.dev, p, nullptr), p = VK_NULL_HANDLE;
	}

	bool resize(uint32 w, uint32 h, VkFormat outFormat)
	{
		vkDeviceWaitIdle(s.dev);
		release_targets();
		s.width = w;
		s.height = h;
		s.outFormat = outFormat;
		s.generation++;
		const VkFormat formats[3] = { VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, outFormat };
		for (int i = 0; i < 3; i++)
		{
			if (!sheikah_vk::make_image(s.targets[i], w, h, formats[i], VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT))
				return false;
			s.passes[i] = make_pass(formats[i], i < 2);
			s.pipes[i] = sheikah_vk::make_pipeline(s.passes[i], s.layout, s.vs, s.fs[i]);
			if (!s.passes[i] || !s.pipes[i])
				return false;
			VkFramebufferCreateInfo fci{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
			fci.renderPass = s.passes[i];
			fci.attachmentCount = 1;
			fci.pAttachments = &s.targets[i].view;
			fci.width = w;
			fci.height = h;
			fci.layers = 1;
			if (vkCreateFramebuffer(s.dev, &fci, nullptr, &s.targets[i].fb) != VK_SUCCESS)
				return false;
		}
		if (!s.weightSet)
		{
			s.weightSet = alloc_set();
			for (auto& set : s.edgeSets)
				set = alloc_set();
			for (auto& set : s.blendSets)
				set = alloc_set();
		}
		write_set(s.weightSet, { { s.targets[0].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
			{ s.area.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL }, { s.search.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL } });
		logf("smaa: %ux%u targets, format %d", w, h, (int)outFormat);
		return true;
	}

	void run_pass(VkCommandBuffer cmd, int i, VkDescriptorSet set)
	{
		VkClearValue clear{};
		VkRenderPassBeginInfo bi{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
		bi.renderPass = s.passes[i];
		bi.framebuffer = s.targets[i].fb;
		bi.renderArea.extent = { s.width, s.height };
		bi.clearValueCount = 1;
		bi.pClearValues = &clear;
		vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.pipes[i]);
		VkViewport vp{ 0.0f, 0.0f, (float)s.width, (float)s.height, 0.0f, 1.0f };
		VkRect2D sc{ { 0, 0 }, { s.width, s.height } };
		vkCmdSetViewport(cmd, 0, 1, &vp);
		vkCmdSetScissor(cmd, 0, 1, &sc);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.layout, 0, 1, &set, 0, nullptr);
		const float metrics[4] = { 1.0f / s.width, 1.0f / s.height, (float)s.width, (float)s.height };
		vkCmdPushConstants(cmd, s.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof metrics, metrics);
		vkCmdDraw(cmd, 3, 1, 0, 0);
		vkCmdEndRenderPass(cmd);
	}
}

bool sheikah_smaa(VkCommandBuffer cmd, LatteTextureViewVk* in, VkImageView& outView, VkSampler& linear, VkSampler& nearest, uint32& generation)
{
	if (s.failed)
		return false;
	if (!s.ready)
	{
		if (!init())
		{
			s.failed = true;
			return false;
		}
		s.ready = true;
	}
	LatteTexture* base = in->baseTexture;
	sint32 ew, eh;
	base->GetEffectiveSize(ew, eh, in->firstMip);
	const uint32 w = (uint32)ew, h = (uint32)eh;
	VkFormat outFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
	if (in->GetFormat() == VK_FORMAT_R8G8B8A8_UNORM || in->GetFormat() == VK_FORMAT_R8G8B8A8_SRGB ||
		in->GetFormat() == VK_FORMAT_B8G8R8A8_UNORM || in->GetFormat() == VK_FORMAT_A2B10G10R10_UNORM_PACK32)
		outFormat = in->GetFormat();
	if (w != s.width || h != s.height || outFormat != s.outFormat)
	{
		if (!resize(w, h, outFormat))
		{
			logf("smaa: could not create %ux%u targets, SMAA is unavailable", w, h);
			release_targets();
			s.failed = true;
			return false;
		}
	}
	if (!s.lutUploaded)
		upload_luts(cmd);

	const VkImageView input = in->GetViewRGBA()->m_textureImageView;
	const VkImageLayout inputLayout = static_cast<LatteTextureVk*>(base)->GetDefaultLayout();
	s.ring = (s.ring + 1) % kRing;
	VkDescriptorSet edgeSet = s.edgeSets[s.ring], blendSet = s.blendSets[s.ring];
	write_set(edgeSet, { { input, inputLayout } });
	write_set(blendSet, { { input, inputLayout }, { s.targets[1].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL } });

	run_pass(cmd, 0, edgeSet);
	run_pass(cmd, 1, s.weightSet);
	run_pass(cmd, 2, blendSet);

	outView = s.targets[2].view;
	linear = s.linear;
	nearest = s.nearest;
	generation = s.generation;
	return true;
}

bool sheikah_post_aa(VkCommandBuffer cmd, LatteTextureViewVk* in, VkImageView& outView, VkSampler& linear, VkSampler& nearest, uint32& generation)
{
	g_sheikahPresents++;
	return g_sheikahPostAA == 1 && sheikah_smaa(cmd, in, outView, linear, nearest, generation);
}
