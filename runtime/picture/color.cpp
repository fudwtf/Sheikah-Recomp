#include "color.h"
#include "grade.h"
#include "present.h"
#include "tone.h"
#include "cemu/vk.h"

#include "Cafe/HW/Latte/Core/LatteConst.h"
#include "Cafe/HW/Latte/Core/LatteShader.h"
#include "Cafe/HW/Latte/ISA/RegDefines.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/LatteTextureViewVk.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/LatteTextureVk.h"

#include "game/play.h"
#include "core/bridge.h"
#include "menu/ui.h"

#include <algorithm>
#include <cmath>
#include <cstring>

using namespace sheikah_vk;

namespace
{
	constexpr uint64 kCompose = 0x37040a485a29d54eull;
	constexpr uint32 kPicture = 0x19;

	struct GradeBlock
	{
		float gain[3], bend;
		float saturation, table, side, spare;
		float low[4], span[4];
	};

	const char* const kGrade = R"(#version 450
layout(set = 0, binding = 0) uniform sampler2D picture;
layout(set = 0, binding = 1) uniform sampler3D table;
layout(push_constant) uniform Values
{
	vec3 gain;
	float bend, saturation, strength, side, spare;
	vec4 low, span;
} v;
layout(location = 0) out vec4 result;
vec3 coded(vec3 c) { return mix(1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, c * 12.92, lessThan(c, vec3(0.0031308))); }
vec3 linear(vec3 c) { return mix(pow((c + 0.055) / 1.055, vec3(2.4)), c / 12.92, lessThan(c, vec3(0.04045))); }
vec3 bent(vec3 c)
{
	vec3 away = c - 0.5;
	if (v.bend < 0.0)
		return 0.5 + away * (1.0 + 0.7 * v.bend);
	float k = 3.6 * v.bend;
	return k < 0.01 ? c : 0.5 + 0.5 * tanh(k * away) / tanh(0.5 * k);
}
void main()
{
	vec4 source = texelFetch(picture, ivec2(gl_FragCoord.xy), 0);
	vec3 c = source.rgb * v.gain;
	float grey = dot(c, vec3(0.2126, 0.7152, 0.0722));
	c = max(grey + (c - grey) * v.saturation, 0.0);
	vec3 low = min(c, 1.0), rest = c - low;
	vec3 code = bent(coded(low));
	if (v.strength > 0.0)
	{
		vec3 cell = clamp((code - v.low.xyz) * v.span.xyz, 0.0, 1.0) * (v.side - 1.0) + 0.5;
		code = mix(code, clamp(texture(table, cell / v.side).rgb, 0.0, 1.0), v.strength);
	}
	result = vec4(linear(max(code, 0.0)) + rest, source.a);
}
)";

	struct Pass
	{
		const char* name;
		bool ready = false, failed = false;
		uint32 inputs = 0, push = 0;
		VkShaderModule fs = VK_NULL_HANDLE;
		Layout layout;
		VkRenderPass pass = VK_NULL_HANDLE;
		VkPipeline pipe = VK_NULL_HANDLE;
		Image out;
		VkFramebuffer fb = VK_NULL_HANDLE;

		bool broke(const char* what)
		{
			failed = true;
			logf("colour: %s %s, the game's own picture stays", name, what);
			return false;
		}

		bool prepare(const std::string& source, uint32 w, uint32 h, VkFormat format)
		{
			static VkShaderModule s_vs = compile(RendererShader::ShaderType::kVertex, kVertex);
			if (failed)
				return false;
			if (!ready)
			{
				fs = compile(RendererShader::ShaderType::kFragment, source);
				if (!s_vs || !fs || !layout.make(inputs, push))
					return broke("could not be built");
				ready = true;
			}
			if (out.w == w && out.h == h && out.format == format)
				return true;
			vkDeviceWaitIdle(device());
			if (fb)
				vkDestroyFramebuffer(device(), fb, nullptr), fb = VK_NULL_HANDLE;
			if (out.format != format)
			{
				if (pipe)
					vkDestroyPipeline(device(), pipe, nullptr);
				if (pass)
					vkDestroyRenderPass(device(), pass, nullptr);
				pass = make_pass({ format }, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
				pipe = pass ? make_pipeline(pass, layout.pipe, s_vs, fs) : VK_NULL_HANDLE;
				if (!pipe)
					return broke("could not be built");
			}
			destroy(out);
			if (!make_image(out, w, h, format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT) || !(fb = make_framebuffer(pass, { out.view }, w, h)))
				return broke("ran out of memory");
			return true;
		}

		void run(VkCommandBuffer cmd, LatteTextureView* color, std::initializer_list<Bind> binds, const void* values)
		{
			layout.draw(cmd, pass, pipe, fb, out.w, out.h, binds, values);
			auto* tex = static_cast<LatteTextureVk*>(color->baseTexture);
			const VkImage to = tex->GetImageObj()->m_image;
			change_layout(cmd, to, tex->GetDefaultLayout(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, color->firstMip, color->firstSlice);
			VkImageCopy region{};
			region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
			region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, (uint32)color->firstMip, (uint32)color->firstSlice, 1 };
			region.extent = { out.w, out.h, 1 };
			vkCmdCopyImage(cmd, out.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
			change_layout(cmd, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, tex->GetDefaultLayout(), color->firstMip, color->firstSlice);
			tex->GetImageObj()->flagForCurrentCommandBuffer();
		}
	};
	Pass s_compose{ "tone mapping" }, s_grade{ "colour grading" };

	VkSampler linear()
	{
		static VkSampler s = make_sampler(VK_FILTER_LINEAR);
		return s;
	}

	Bind bind(LatteTextureViewVk* v)
	{
		auto* view = v->GetViewRGBA();
		auto* tex = static_cast<LatteTextureVk*>(v->baseTexture);
		view->flagForCurrentCommandBuffer();
		tex->GetImageObj()->flagForCurrentCommandBuffer();
		return { linear(), view->m_textureImageView, tex->GetDefaultLayout() };
	}

	bool grade_uniform(const LatteDecompilerShader* ps, float out[2])
	{
		for (auto& e : ps->list_remappedUniformEntries_register)
			if (e.mappedIndexOffset == 0)
			{
				memcpy(out, LatteGPUState.contextRegister + mmSQ_ALU_CONSTANT0_0 + e.indexOffset / 4, 8);
				return true;
			}
		for (auto& g : ps->list_remappedUniformEntries_bufferGroups)
			if (const MPTR at = LatteGPUState.contextRegister[mmSQ_PS_UNIFORM_BLOCK_START + g.kcacheBankIdOffset / 4])
				for (auto& e : g.entries)
					if (e.mappedIndexOffset == 0)
					{
						memcpy(out, memory_base + at + e.indexOffset, 8);
						return true;
					}
		return false;
	}

	ToneBlock tone_values(bool hdr)
	{
		const Settings& s = settings();
		auto part = [](int percent) { return percent / 100.0f; };
		auto around = [](int percent) { return percent / 50.0f; };
		const float peak = std::max(s.hdr_peak, 80), world = std::clamp((float)s.hdr_game, 80.0f, peak);
		ToneBlock b{};
		b.paper = hdr ? world / std::max(s.hdr_ui, 80) : 1.0f;
		b.top = peak / world;
		b.knee = part(s.hdr_sdr_blend);
		b.mode = !s.tone_mapper ? -1.0f : s.hdr_tonemapper ? 1.0f : 0.0f;
		b.open = hdr;
		b.clip = s.hdr_gamut == 1;
		b.exposure = part(s.hdr_exposure);
		b.contrast = std::max(around(s.hdr_contrast), 0.05f);
		b.highlights = around(s.hdr_highlights);
		b.shadows = around(s.hdr_shadows);
		b.saturation = around(s.hdr_saturation);
		b.bright_saturation = around(s.hdr_highlight_saturation);
		b.hue = part(s.hdr_hue);
		b.fade = part(s.hdr_blowout);
		b.glow = hdr ? part(s.hdr_bloom) : 1.0f;
		b.tint = part(s.hdr_vanilla_saturation);
		b.haze = 0.03f * part(s.hdr_flare) * part(s.hdr_flare);
		b.gamma = (float)s.hdr_gamma;
		return b;
	}

	struct Lut
	{
		std::string id;
		SheikahLut data;
		Image image;
		VkBuffer buffer = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		bool filled = false;

		void release()
		{
			if (image.image || buffer)
				vkDeviceWaitIdle(device());
			destroy(image);
			if (buffer)
				vkDestroyBuffer(device(), buffer, nullptr);
			if (memory)
				vkFreeMemory(device(), memory, nullptr);
			buffer = VK_NULL_HANDLE;
			memory = VK_NULL_HANDLE;
			filled = false;
		}

		bool allocate(const VkMemoryRequirements& need, VkMemoryPropertyFlags want, VkDeviceMemory& to)
		{
			VkPhysicalDeviceMemoryProperties props;
			vkGetPhysicalDeviceMemoryProperties(VulkanRenderer::GetInstance()->GetPhysicalDevice(), &props);
			for (uint32 i = 0; i < props.memoryTypeCount; i++)
				if ((need.memoryTypeBits >> i & 1) && (props.memoryTypes[i].propertyFlags & want) == want)
				{
					VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, need.size, i };
					return vkAllocateMemory(device(), &ai, nullptr, &to) == VK_SUCCESS;
				}
			return false;
		}

		bool make(int n, const std::vector<float>& rgb)
		{
			VkImageCreateInfo ci{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
			ci.imageType = VK_IMAGE_TYPE_3D;
			ci.format = VK_FORMAT_R16G16B16A16_SFLOAT;
			ci.extent = { (uint32)n, (uint32)n, (uint32)n };
			ci.mipLevels = ci.arrayLayers = 1;
			ci.samples = VK_SAMPLE_COUNT_1_BIT;
			ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
			if (vkCreateImage(device(), &ci, nullptr, &image.image) != VK_SUCCESS)
				return false;
			VkMemoryRequirements need;
			vkGetImageMemoryRequirements(device(), image.image, &need);
			if (!allocate(need, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, image.memory))
				return false;
			vkBindImageMemory(device(), image.image, image.memory, 0);
			VkImageViewCreateInfo vi{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
			vi.image = image.image;
			vi.viewType = VK_IMAGE_VIEW_TYPE_3D;
			vi.format = ci.format;
			vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
			if (vkCreateImageView(device(), &vi, nullptr, &image.view) != VK_SUCCESS)
				return false;
			image.w = image.h = (uint32)n;
			std::vector<uint16> half(rgb.size() / 3 * 4, 0x3C00);
			for (size_t i = 0; i < rgb.size() / 3; i++)
				for (int k = 0; k < 3; k++)
					half[i * 4 + k] = to_half(rgb[i * 3 + k]);
			VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
			bi.size = half.size() * 2;
			bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
			if (vkCreateBuffer(device(), &bi, nullptr, &buffer) != VK_SUCCESS)
				return false;
			vkGetBufferMemoryRequirements(device(), buffer, &need);
			void* at = nullptr;
			if (!allocate(need, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, memory) ||
				vkBindBufferMemory(device(), buffer, memory, 0) != VK_SUCCESS || vkMapMemory(device(), memory, 0, VK_WHOLE_SIZE, 0, &at) != VK_SUCCESS)
				return false;
			memcpy(at, half.data(), half.size() * 2);
			vkUnmapMemory(device(), memory);
			return true;
		}

		static uint16 to_half(float f)
		{
			f = std::clamp(f, 0.0f, 65504.0f);
			uint32 u;
			memcpy(&u, &f, 4);
			const int e = (int)(u >> 23) - 112;
			if (e <= 0)
				return e < -10 ? 0 : (uint16)(((u & 0x7FFFFF) | 0x800000) >> (14 - e));
			return (uint16)(e << 10 | (u >> 13 & 0x3FF));
		}

		bool pick(const std::string& want)
		{
			if (want == id)
				return image.view != VK_NULL_HANDLE;
			release();
			id = want;
			data = {};
			if (want.empty())
				return false;
			if (!sheikah_lut_load(want, data) || !make(data.n, data.rgb))
			{
				logf("colour: look \"%s\" could not be used", want.c_str());
				release();
				return false;
			}
			logf("colour: look \"%s\", %d steps", want.c_str(), data.n);
			return true;
		}

		void fill(VkCommandBuffer cmd)
		{
			if (std::exchange(filled, true))
				return;
			change_layout(cmd, image.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
			VkBufferImageCopy r{};
			r.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
			r.imageExtent = { image.w, image.w, image.w };
			vkCmdCopyBufferToImage(cmd, buffer, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
			change_layout(cmd, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		}
	} s_lut, s_none;

	struct Look
	{
		int exposure, contrast, saturation, temperature, tint;
		float strength;
	};

	Look look()
	{
		const Settings& s = settings();
		if (const PhotoFilter* f = play_photo_filter())
			return { f->exposure, f->contrast, f->saturation, f->temperature, 0, 0.0f };
		return { s.color_exposure, s.color_contrast, s.color_saturation, s.color_temperature, s.color_tint, s.color_lut.empty() ? 0.0f : s.color_lut_strength / 100.0f };
	}

	std::pair<uint32, uint32> size_of(LatteTextureView* v)
	{
		sint32 w, h;
		v->baseTexture->GetEffectiveSize(w, h, v->firstMip);
		return { (uint32)w, (uint32)h };
	}
}

bool sheikah_color_float(bool isDepth, uint32 format, uint32 width, uint32 height)
{
	return !isDepth && format == kPicture && width == 1280 && height == 720 && sheikah_hdr_state() > 0;
}

bool sheikah_compose_wants(const LatteDecompilerShader* ps, LatteTextureView* color)
{
	if (ps->baseHash != kCompose || !color || s_compose.failed)
		return false;
	const bool hdr = sheikah_hdr_state() > 0, wide = static_cast<LatteTextureVk*>(color->baseTexture)->GetFormat() == VK_FORMAT_R16G16B16A16_SFLOAT;
	if (hdr != wide)
		sheikah_texture_renew(color->baseTexture);
	return hdr || !settings().tone_mapper;
}

void sheikah_compose_apply(VkCommandBuffer cmd, const LatteDecompilerShader* ps, LatteTextureView* color, LatteTextureViewVk* const* bound)
{
	float game[2];
	if (!bound[0] || !bound[1] || !grade_uniform(ps, game))
		return;
	const auto [w, h] = size_of(color);
	s_compose.inputs = 2;
	s_compose.push = sizeof(ToneBlock);
	if (!s_compose.prepare(kTone, w, h, static_cast<LatteTextureVk*>(color->baseTexture)->GetFormat()))
		return;
	ToneBlock block = tone_values(sheikah_hdr_state() > 0);
	block.base = game[0];
	block.amount = game[1];
	block.step_x = 1.0f / w;
	block.step_y = 1.0f / h;
	static bool s_told = false;
	if (!std::exchange(s_told, true))
		logf("colour: own tone mapping at %ux%u, grade %.3f %.3f", w, h, game[0], game[1]);
	barrier_all(cmd);
	s_compose.run(cmd, color, { bind(bound[0]), bind(bound[1]) }, &block);
}

bool sheikah_grade_wants()
{
	const Look l = look();
	return !s_grade.failed && (l.exposure || l.contrast || l.saturation || l.temperature || l.tint || l.strength > 0.0f);
}

void sheikah_grade_apply(VkCommandBuffer cmd, LatteTextureView* color)
{
	const auto [w, h] = size_of(color);
	s_grade.inputs = 2;
	s_grade.push = sizeof(GradeBlock);
	if (!s_grade.prepare(kGrade, w, h, static_cast<LatteTextureVk*>(color->baseTexture)->GetFormat()))
		return;
	const Look l = look();
	const bool lut = l.strength > 0.0f && s_lut.pick(settings().color_lut);
	if (!lut && !s_none.image.view && !s_none.make(2, std::vector<float>(24, 0.0f)))
	{
		s_grade.broke("ran out of memory");
		return;
	}
	Lut& used = lut ? s_lut : s_none;
	const float warm = l.temperature * 0.004f, green = l.tint * -0.003f;
	const float red = std::exp2(warm), lime = std::exp2(green), blue = std::exp2(-warm);
	const float level = std::exp2(l.exposure * 0.1f) * 3.0f / (red + lime + blue);
	GradeBlock block{ { level * red, level * lime, level * blue }, l.contrast * 0.01f, 1.0f + l.saturation * 0.01f, lut ? l.strength : 0.0f, lut ? (float)used.data.n : 2.0f };
	for (int i = 0; i < 3; i++)
	{
		block.low[i] = used.data.lo[i];
		block.span[i] = 1.0f / (used.data.hi[i] - used.data.lo[i]);
	}
	barrier_all(cmd);
	used.fill(cmd);
	s_grade.run(cmd, color, { bind(static_cast<LatteTextureViewVk*>(color)), { linear(), used.image.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL } }, &block);
}
