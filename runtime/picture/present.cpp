#include "present.h"
#include "gen.h"
#include "cemu/vk.h"

#include "Cafe/HW/Latte/Renderer/Vulkan/LatteTextureViewVk.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/LatteTextureVk.h"

#include "core/bridge.h"

#include <cstring>

using namespace sheikah_vk;

int g_sheikahHdr = 0;
float g_sheikahHdrPaper = 200.0f, g_sheikahHdrPeak = 1000.0f;
extern uint32 g_sheikahPresents;

namespace
{
	const char* kEncode = R"(
layout(set = 0, binding = 0) uniform sampler2D drawn;
layout(push_constant) uniform P { vec4 level; ivec4 mode; } pc;
layout(location = 0) out vec4 o;

vec3 pq(vec3 nits)
{
	vec3 y = pow(clamp(nits / 10000.0, 0.0, 1.0), vec3(0.1593017578125));
	return pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), vec3(78.84375));
}

float noise(vec2 p, float t)
{
	p += 5.588238 * t;
	return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

void main()
{
	vec3 c = max(texelFetch(drawn, ivec2(gl_FragCoord.xy), 0).rgb, vec3(0.0));
	float n = noise(gl_FragCoord.xy, float(pc.mode.y & 63)) - 0.5;
	vec3 lin = mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(0.04045, c)) * pc.level.x;
	vec3 wide = min(vec3(dot(lin, vec3(0.627404, 0.329283, 0.043313)), dot(lin, vec3(0.069097, 0.919540, 0.011362)), dot(lin, vec3(0.016391, 0.088013, 0.895595))), vec3(pc.level.y));
	if (pc.mode.x == 0)
		o = vec4(vec3(dot(wide, vec3(1.660491, -0.587641, -0.072850)), dot(wide, vec3(-0.124550, 1.132900, -0.008349)), dot(wide, vec3(-0.018151, -0.100579, 1.118730))) / 80.0, 1.0);
	else if (pc.mode.x == 1)
		o = vec4(pq(wide) + n / 1023.0, 1.0);
	else if (pc.mode.x == 2)
		o = vec4(vec3(max(wide.r, max(wide.g, wide.b)) / pc.level.y), 1.0);
	else if (pc.mode.x == 3)
		o = vec4(pow(lin / pc.level.y, vec3(1.0 / 2.2)), 1.0);
	else
		o = vec4(c, 1.0);
}
)";

	struct
	{
		bool active = false, failed = false, haveLayout = false;
		int mode = 0;
		VkSurfaceFormatKHR format{};
		VkExtent2D extent{};
		Image drawn;
		Layout layout;
		VkSampler linear = VK_NULL_HANDLE;
		VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
		VkRenderPass pass = VK_NULL_HANDLE;
		VkPipeline pipe = VK_NULL_HANDLE;
		std::vector<VkFramebuffer> targets;
		std::atomic<int> state{ 0 };
	} h;

	bool init_encoder()
	{
		if (h.haveLayout)
			return true;
		h.linear = make_sampler(VK_FILTER_LINEAR);
		h.vs = compile(RendererShader::ShaderType::kVertex, kVertex);
		h.fs = compile(RendererShader::ShaderType::kFragment, std::string("#version 450\n") + kEncode);
		h.haveLayout = h.vs && h.fs && h.layout.make(1, 32);
		return h.haveLayout;
	}
}

int sheikah_hdr_state() { return h.state.load(std::memory_order_relaxed); }

bool sheikah_hdr_pick(const std::vector<VkSurfaceFormatKHR>& formats, VkSurfaceFormatKHR& out)
{
	h.state = 0;
	if (!g_sheikahHdr || h.failed)
		return false;
	const VkSurfaceFormatKHR* wide = nullptr;
	const VkSurfaceFormatKHR* pq = nullptr;
	const VkSurfaceFormatKHR* plain = nullptr;
	for (auto& f : formats)
	{
		if (f.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT && (f.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || f.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32))
			pq = &f;
		else if (f.colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT && f.format == VK_FORMAT_R16G16B16A16_SFLOAT)
			wide = &f;
		else if (f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR && f.format == VK_FORMAT_B8G8R8A8_UNORM)
			plain = &f;
	}
	const char* preview = getenv("SHEIKAH_HDR_PREVIEW");
	if (preview && plain)
	{
		out = *plain;
		h.mode = atoi(preview);
	}
	else if (pq)
	{
		out = *pq;
		h.mode = 1;
	}
	else if (wide)
	{
		out = *wide;
		h.mode = 0;
	}
	else
	{
		logf("hdr: the display offers no HDR format, %zu formats seen", formats.size());
		h.state = -1;
		return false;
	}
	return true;
}

bool sheikah_hdr_attach(VkSurfaceFormatKHR format, VkExtent2D extent, const std::vector<VkImageView>& targets, VkImage& drawImage, VkImageView& drawView)
{
	h.format = format;
	h.extent = extent;
	if (!make_image(h.drawn, extent.width, extent.height, kSheikahDrawFormat,
			VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT))
		return false;
	h.pass = make_pass({ format.format }, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	for (VkImageView v : targets)
		h.targets.push_back(make_framebuffer(h.pass, { v }, extent.width, extent.height));
	drawImage = h.drawn.image;
	drawView = h.drawn.view;
	h.active = true;
	h.state = h.mode == 1 ? 1 : 2;
	logf("hdr: on, %s, %ux%u, paper white %.0f nits, peak %.0f nits", h.mode == 1 ? "HDR10" : h.mode == 0 ? "scRGB" : "preview", extent.width, extent.height,
		g_sheikahHdrPaper, g_sheikahHdrPeak);
	return true;
}

void sheikah_hdr_detach()
{
	for (auto fb : h.targets)
		vkDestroyFramebuffer(device(), fb, nullptr);
	h.targets.clear();
	if (h.pipe)
		vkDestroyPipeline(device(), h.pipe, nullptr);
	if (h.pass)
		vkDestroyRenderPass(device(), h.pass, nullptr);
	h.pipe = VK_NULL_HANDLE;
	h.pass = VK_NULL_HANDLE;
	destroy(h.drawn);
	h.active = false;
}

void sheikah_hdr_encode(VkCommandBuffer cmd, uint32 target)
{
	if (!h.active || target >= h.targets.size())
		return;
	if (!h.pipe)
	{
		if (init_encoder())
			h.pipe = make_pipeline(h.pass, h.layout.pipe, h.vs, h.fs);
		if (!h.pipe)
		{
			if (!h.failed)
				logf("hdr: the output shader could not be built");
			h.failed = true;
			return;
		}
	}
	barrier_all(cmd);
	struct
	{
		float level[4];
		int mode[4];
	} pc{ { g_sheikahHdrPaper, g_sheikahHdrPeak }, { h.mode, (int)(g_sheikahPresents & 63) } };
	h.layout.draw(cmd, h.pass, h.pipe, h.targets[target], h.extent.width, h.extent.height, { { h.linear, h.drawn.view, kSheikahDrawLayout } }, &pc);
}
