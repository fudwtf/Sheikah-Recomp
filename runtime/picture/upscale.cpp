#include "cemu/vk.h"

#include "Cafe/HW/Latte/Renderer/RendererOuputShader.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/LatteTextureViewVk.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/LatteTextureVk.h"

#include "core/bridge.h"
#include "menu/ui.h"

using namespace sheikah_vk;

extern int g_sheikahFullW, g_sheikahFullH, g_sheikahTAA, g_sheikahUpscaler;
bool sheikah_smaa(VkCommandBuffer cmd, LatteTextureViewVk* in, VkImageView& outView, VkSampler& linear, VkSampler& nearest, uint32& generation);

namespace
{
	const char* kHead = R"(#version 450
layout(set = 0, binding = 0) uniform sampler2D textureSrc;
layout(push_constant) uniform P { vec4 size; } pc;
layout(location = 0) out vec4 colorOut0;
#define textureSrcResolution pc.size.xy
#define outputResolution pc.size.zw
#define passUV (gl_FragCoord.xy / pc.size.zw)
const float sharpness = 0.0;
)";

	const char* kSmooth = R"(
float light(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
void outputShader()
{
	vec2 px = 1.0 / textureSrcResolution;
	vec3 here = textureLod(textureSrc, passUV, 0.0).rgb;
	float m = light(here);
	float a = light(textureLod(textureSrc, passUV + vec2(-0.5, -0.5) * px, 0.0).rgb), b = light(textureLod(textureSrc, passUV + vec2(0.5, -0.5) * px, 0.0).rgb);
	float c = light(textureLod(textureSrc, passUV + vec2(-0.5, 0.5) * px, 0.0).rgb), d = light(textureLod(textureSrc, passUV + vec2(0.5, 0.5) * px, 0.0).rgb);
	float low = min(m, min(min(a, b), min(c, d))), high = max(m, max(max(a, b), max(c, d)));
	colorOut0 = vec4(here, 1.0);
	if (high - low < max(0.03, high * 0.08))
		return;
	vec2 along = vec2((c + d) - (a + b), (a + c) - (b + d));
	along = clamp(along / (min(abs(along.x), abs(along.y)) + max((a + b + c + d) * 0.03125, 0.0078125)), -8.0, 8.0) * px;
	vec3 inner = 0.5 * (textureLod(textureSrc, passUV - along / 6.0, 0.0).rgb + textureLod(textureSrc, passUV + along / 6.0, 0.0).rgb);
	vec3 outer = 0.5 * inner + 0.25 * (textureLod(textureSrc, passUV - along * 0.5, 0.0).rgb + textureLod(textureSrc, passUV + along * 0.5, 0.0).rgb);
	float l = light(outer);
	colorOut0 = vec4(l < low || l > high ? inner : outer, 1.0);
}
)";

	const char* kTail = "\nvoid main() { outputShader(); }\n";

	struct Step
	{
		VkShaderModule fs = VK_NULL_HANDLE;
		VkRenderPass pass = VK_NULL_HANDLE;
		VkPipeline pipe = VK_NULL_HANDLE;
		VkFramebuffer fb = VK_NULL_HANDLE;
		Image out;
	};

	struct
	{
		bool ready = false, failed = false;
		VkSampler linear = VK_NULL_HANDLE;
		VkShaderModule vs = VK_NULL_HANDLE, sharp = VK_NULL_HANDLE, plain = VK_NULL_HANDLE;
		Layout layout;
		Step smooth, enlarge;
	} u;

	bool init()
	{
		auto shader = [](const std::string& body) { return compile(RendererShader::ShaderType::kFragment, kHead + body + kTail); };
		u.linear = make_sampler(VK_FILTER_LINEAR);
		u.vs = compile(RendererShader::ShaderType::kVertex, kVertex);
		u.sharp = shader(RendererOutputShader::s_fsr_shader_source);
		u.plain = shader(RendererOutputShader::s_fit_shader_source);
		u.smooth.fs = shader(kSmooth);
		return u.linear && u.vs && u.sharp && u.plain && u.smooth.fs && u.layout.make(1, 16);
	}

	void release(Step& s)
	{
		if (s.fb)
			vkDestroyFramebuffer(device(), s.fb, nullptr);
		if (s.pipe)
			vkDestroyPipeline(device(), s.pipe, nullptr);
		if (s.pass)
			vkDestroyRenderPass(device(), s.pass, nullptr);
		destroy(s.out);
		s = { s.fs };
	}

	bool prepare(Step& s, uint32 w, uint32 h, VkFormat format, VkShaderModule fs, VkImageLayout after)
	{
		if (s.pipe && s.fs == fs && s.out.w == w && s.out.h == h && s.out.format == format)
			return true;
		vkDeviceWaitIdle(device());
		release(s);
		s.fs = fs;
		return make_image(s.out, w, h, format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT) &&
			(s.pass = make_pass({ format }, after)) && (s.fb = make_framebuffer(s.pass, { s.out.view }, w, h)) && (s.pipe = make_pipeline(s.pass, u.layout.pipe, u.vs, fs));
	}

	bool give_up(const char* why)
	{
		vkDeviceWaitIdle(device());
		release(u.smooth);
		release(u.enlarge);
		u.failed = true;
		logf("upscale: %s, the picture is enlarged without it", why);
		return false;
	}
}

bool sheikah_upscale_wants() { return g_sheikahFullW && g_sheikahUpscaler < 2 && !g_sheikahTAA && !u.failed; }

bool sheikah_upscale(VkCommandBuffer cmd, LatteTextureView* color, LatteTextureView* scene)
{
	auto size_of = [](LatteTextureView* v) {
		sint32 w, h;
		v->baseTexture->GetEffectiveSize(w, h, v->firstMip);
		return std::pair<uint32, uint32>(w, h);
	};
	const auto [outW, outH] = size_of(color);
	const auto [w, h] = size_of(scene);
	if (outW != (uint32)g_sheikahFullW || outH != (uint32)g_sheikahFullH || (w >= outW && h >= outH))
		return false;
	if (!u.ready && !(u.ready = init()))
		return give_up("the shaders could not be built");
	auto* to = static_cast<LatteTextureVk*>(color->baseTexture);
	auto* from = static_cast<LatteTextureVk*>(scene->baseTexture);
	auto* view = static_cast<LatteTextureViewVk*>(scene)->GetViewRGBA();
	const VkFormat format = to->GetFormat();
	barrier_all(cmd);
	Bind in{ u.linear, view->m_textureImageView, from->GetDefaultLayout() };
	const int aa = settings().anti_aliasing;
	VkSampler linear, nearest;
	uint32 generation;
	if (aa == 2)
	{
		if (VkImageView done; sheikah_smaa(cmd, static_cast<LatteTextureViewVk*>(scene), done, linear, nearest, generation))
			in = { u.linear, done, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
	}
	else if (aa == 1)
	{
		if (!prepare(u.smooth, w, h, format, u.smooth.fs, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL))
			return give_up("the first target could not be made");
		const float same[4] = { (float)w, (float)h, (float)w, (float)h };
		u.layout.draw(cmd, u.smooth.pass, u.smooth.pipe, u.smooth.fb, w, h, { in }, same);
		in = { u.linear, u.smooth.out.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
	}
	if (!prepare(u.enlarge, outW, outH, format, g_sheikahUpscaler == 1 ? u.sharp : u.plain, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL))
		return give_up("the full-size target could not be made");
	const float sizes[4] = { (float)w, (float)h, (float)outW, (float)outH };
	u.layout.draw(cmd, u.enlarge.pass, u.enlarge.pipe, u.enlarge.fb, outW, outH, { in }, sizes);
	const VkImage image = to->GetImageObj()->m_image;
	change_layout(cmd, image, to->GetDefaultLayout(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, color->firstMip, color->firstSlice);
	VkImageCopy region{};
	region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
	region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, (uint32)color->firstMip, (uint32)color->firstSlice, 1 };
	region.extent = { outW, outH, 1 };
	vkCmdCopyImage(cmd, u.enlarge.out.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
	change_layout(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, to->GetDefaultLayout(), color->firstMip, color->firstSlice);
	view->flagForCurrentCommandBuffer();
	from->GetImageObj()->flagForCurrentCommandBuffer();
	to->GetImageObj()->flagForCurrentCommandBuffer();
	return true;
}
