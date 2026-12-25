#pragma once

#include "Cafe/HW/Latte/Renderer/Vulkan/VulkanRenderer.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/RendererShaderVk.h"

#include <initializer_list>
#include <string>

namespace sheikah_vk
{
	struct Image
	{
		VkImage image = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		VkImageView view = VK_NULL_HANDLE;
		uint32 w = 0, h = 0;
		VkFormat format = VK_FORMAT_UNDEFINED;
	};

	inline const char* kVertex = R"(#version 450
void main()
{
	vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
	gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

	inline VkDevice device() { return VulkanRenderer::GetInstance()->GetLogicalDevice(); }

	inline void destroy(Image& t)
	{
		if (t.view)
			vkDestroyImageView(device(), t.view, nullptr);
		if (t.image)
			vkDestroyImage(device(), t.image, nullptr);
		if (t.memory)
			vkFreeMemory(device(), t.memory, nullptr);
		t = {};
	}

	inline bool make_image(Image& t, uint32 w, uint32 h, VkFormat format, VkImageUsageFlags usage)
	{
		VkImageCreateInfo ci{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
		ci.imageType = VK_IMAGE_TYPE_2D;
		ci.format = format;
		ci.extent = { w, h, 1 };
		ci.mipLevels = 1;
		ci.arrayLayers = 1;
		ci.samples = VK_SAMPLE_COUNT_1_BIT;
		ci.tiling = VK_IMAGE_TILING_OPTIMAL;
		ci.usage = usage;
		if (vkCreateImage(device(), &ci, nullptr, &t.image) != VK_SUCCESS)
			return false;
		VkMemoryRequirements req;
		vkGetImageMemoryRequirements(device(), t.image, &req);
		VkPhysicalDeviceMemoryProperties props;
		vkGetPhysicalDeviceMemoryProperties(VulkanRenderer::GetInstance()->GetPhysicalDevice(), &props);
		VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
		ai.allocationSize = req.size;
		ai.memoryTypeIndex = ~0u;
		for (uint32 i = 0; i < props.memoryTypeCount && ai.memoryTypeIndex == ~0u; i++)
			if ((req.memoryTypeBits >> i & 1) && (props.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
				ai.memoryTypeIndex = i;
		if (ai.memoryTypeIndex == ~0u || vkAllocateMemory(device(), &ai, nullptr, &t.memory) != VK_SUCCESS)
			return false;
		vkBindImageMemory(device(), t.image, t.memory, 0);
		VkImageViewCreateInfo vi{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
		vi.image = t.image;
		vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
		vi.format = format;
		vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		t.w = w;
		t.h = h;
		t.format = format;
		return vkCreateImageView(device(), &vi, nullptr, &t.view) == VK_SUCCESS;
	}

	inline VkShaderModule compile(RendererShader::ShaderType type, const std::string& src)
	{
		RendererShader* sh = g_renderer->shader_create(type, 0, 0, src, false, false);
		sh->PreponeCompilation(true);
		return sh->WaitForCompiled() ? static_cast<RendererShaderVk*>(sh)->GetShaderModule() : VK_NULL_HANDLE;
	}

	inline VkSampler make_sampler(VkFilter filter)
	{
		VkSamplerCreateInfo ci{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
		ci.magFilter = ci.minFilter = filter;
		ci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
		ci.addressModeU = ci.addressModeV = ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		VkSampler s = VK_NULL_HANDLE;
		vkCreateSampler(device(), &ci, nullptr, &s);
		return s;
	}

	inline VkRenderPass make_pass(std::initializer_list<VkFormat> formats, VkImageLayout finalLayout)
	{
		VkAttachmentDescription a[4]{};
		VkAttachmentReference refs[4]{};
		uint32 n = 0;
		for (VkFormat f : formats)
		{
			a[n].format = f;
			a[n].samples = VK_SAMPLE_COUNT_1_BIT;
			a[n].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
			a[n].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
			a[n].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
			a[n].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
			a[n].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
			a[n].finalLayout = finalLayout;
			refs[n] = { n, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
			n++;
		}
		VkSubpassDescription sub{};
		sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
		sub.colorAttachmentCount = n;
		sub.pColorAttachments = refs;
		VkSubpassDependency deps[2]{};
		deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
		deps[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
		deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
		deps[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
		deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
		deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
		deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
		deps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
		deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
		VkRenderPassCreateInfo ci{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
		ci.attachmentCount = n;
		ci.pAttachments = a;
		ci.subpassCount = 1;
		ci.pSubpasses = &sub;
		ci.dependencyCount = 2;
		ci.pDependencies = deps;
		VkRenderPass rp = VK_NULL_HANDLE;
		vkCreateRenderPass(device(), &ci, nullptr, &rp);
		return rp;
	}

	inline VkFramebuffer make_framebuffer(VkRenderPass pass, std::initializer_list<VkImageView> views, uint32 w, uint32 h)
	{
		VkFramebufferCreateInfo ci{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
		ci.renderPass = pass;
		ci.attachmentCount = (uint32)views.size();
		ci.pAttachments = views.begin();
		ci.width = w;
		ci.height = h;
		ci.layers = 1;
		VkFramebuffer fb = VK_NULL_HANDLE;
		vkCreateFramebuffer(device(), &ci, nullptr, &fb);
		return fb;
	}

	inline VkPipeline make_pipeline(VkRenderPass pass, VkPipelineLayout layout, VkShaderModule vs, VkShaderModule fs, uint32 targets = 1)
	{
		VkPipelineShaderStageCreateInfo stages[2]{};
		stages[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main" };
		stages[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main" };
		VkPipelineVertexInputStateCreateInfo vin{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
		VkPipelineInputAssemblyStateCreateInfo ia{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
		ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
		VkPipelineViewportStateCreateInfo vp{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
		vp.viewportCount = vp.scissorCount = 1;
		VkDynamicState dyn[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
		VkPipelineDynamicStateCreateInfo ds{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
		ds.dynamicStateCount = 2;
		ds.pDynamicStates = dyn;
		VkPipelineRasterizationStateCreateInfo rs{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
		rs.polygonMode = VK_POLYGON_MODE_FILL;
		rs.lineWidth = 1.0f;
		VkPipelineMultisampleStateCreateInfo ms{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
		ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
		VkPipelineColorBlendAttachmentState cba[4]{};
		for (auto& c : cba)
			c.colorWriteMask = 0xF;
		VkPipelineColorBlendStateCreateInfo cb{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
		cb.attachmentCount = targets;
		cb.pAttachments = cba;
		VkGraphicsPipelineCreateInfo ci{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
		ci.stageCount = 2;
		ci.pStages = stages;
		ci.pVertexInputState = &vin;
		ci.pInputAssemblyState = &ia;
		ci.pViewportState = &vp;
		ci.pRasterizationState = &rs;
		ci.pMultisampleState = &ms;
		ci.pColorBlendState = &cb;
		ci.pDynamicState = &ds;
		ci.layout = layout;
		ci.renderPass = pass;
		VkPipeline p = VK_NULL_HANDLE;
		vkCreateGraphicsPipelines(device(), VK_NULL_HANDLE, 1, &ci, nullptr, &p);
		return p;
	}

	struct Bind
	{
		VkSampler sampler;
		VkImageView view;
		VkImageLayout layout;
	};

	struct Layout
	{
		static constexpr int kRing = 16;
		uint32 inputs = 0, pushSize = 0;
		VkDescriptorSetLayout set = VK_NULL_HANDLE;
		VkPipelineLayout pipe = VK_NULL_HANDLE;
		VkDescriptorSet sets[kRing]{};
		int at = 0;

		bool make(uint32 n, uint32 push)
		{
			inputs = n;
			pushSize = push;
			VkDescriptorSetLayoutBinding b[8]{};
			for (uint32 i = 0; i < n; i++)
				b[i] = { i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
			VkDescriptorSetLayoutCreateInfo lci{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
			lci.bindingCount = n;
			lci.pBindings = b;
			vkCreateDescriptorSetLayout(device(), &lci, nullptr, &set);
			VkPushConstantRange range{ VK_SHADER_STAGE_FRAGMENT_BIT, 0, push };
			VkPipelineLayoutCreateInfo pli{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
			pli.setLayoutCount = 1;
			pli.pSetLayouts = &set;
			pli.pushConstantRangeCount = push ? 1 : 0;
			pli.pPushConstantRanges = &range;
			vkCreatePipelineLayout(device(), &pli, nullptr, &pipe);
			VkDescriptorSetAllocateInfo ai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
			ai.descriptorPool = VulkanRenderer::GetInstance()->GetDescriptorPool();
			ai.descriptorSetCount = 1;
			ai.pSetLayouts = &set;
			for (auto& s : sets)
				if (vkAllocateDescriptorSets(device(), &ai, &s) != VK_SUCCESS)
					return false;
			return pipe != VK_NULL_HANDLE;
		}

		void draw(VkCommandBuffer cmd, VkRenderPass pass, VkPipeline pipeline, VkFramebuffer fb, uint32 w, uint32 h, std::initializer_list<Bind> binds,
			const void* push)
		{
			at = (at + 1) % kRing;
			VkDescriptorImageInfo info[8]{};
			VkWriteDescriptorSet wr[8]{};
			uint32 n = 0;
			for (auto& b : binds)
			{
				info[n] = { b.sampler, b.view, b.layout };
				wr[n] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
				wr[n].dstSet = sets[at];
				wr[n].dstBinding = n;
				wr[n].descriptorCount = 1;
				wr[n].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
				wr[n].pImageInfo = &info[n];
				n++;
			}
			vkUpdateDescriptorSets(device(), n, wr, 0, nullptr);
			VkRenderPassBeginInfo bi{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
			bi.renderPass = pass;
			bi.framebuffer = fb;
			bi.renderArea.extent = { w, h };
			vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
			VkViewport vp{ 0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f };
			VkRect2D sc{ { 0, 0 }, { w, h } };
			vkCmdSetViewport(cmd, 0, 1, &vp);
			vkCmdSetScissor(cmd, 0, 1, &sc);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe, 0, 1, &sets[at], 0, nullptr);
			if (pushSize)
				vkCmdPushConstants(cmd, pipe, VK_SHADER_STAGE_FRAGMENT_BIT, 0, pushSize, push);
			vkCmdDraw(cmd, 3, 1, 0, 0);
			vkCmdEndRenderPass(cmd);
		}
	};

	inline void barrier_all(VkCommandBuffer cmd)
	{
		VkMemoryBarrier mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
		mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
		mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
	}

	inline void change_layout(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to, uint32 mip = 0, uint32 slice = 0,
		VkImageAspectFlags parts = VK_IMAGE_ASPECT_COLOR_BIT)
	{
		VkImageMemoryBarrier b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
		b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image = image;
		b.subresourceRange = { parts, mip, 1, slice, 1 };
		b.oldLayout = from;
		b.newLayout = to;
		b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
		b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
	}
}
