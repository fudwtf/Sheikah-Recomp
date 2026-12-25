#include "matrix.h"
#include "gen.h"

#include "Cafe/HW/Latte/Renderer/Vulkan/LatteTextureViewVk.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/LatteTextureVk.h"

#include "core/bridge.h"

#include <cmath>
#include <cstring>
#include <utility>

using namespace sheikah_vk;

int g_sheikahGen = 0, g_sheikahGenTimes = 2;
std::atomic<uint32> g_sheikahGenerated{ 0 };
extern uint32 g_sheikahPresents;

namespace
{
	const char* kVelocity = R"(#version 450
layout(set = 0, binding = 0) uniform sampler2D curTex;
layout(set = 0, binding = 1) uniform sampler2D prevTex;
layout(set = 0, binding = 2) uniform sampler2D depthTex;
layout(set = 0, binding = 3) uniform sampler2D motionTex;
layout(push_constant) uniform P { mat4 reproj; vec4 jit; vec4 size; } pc;
layout(location = 0) out vec4 o;
layout(location = 1) out float depth;

const vec2 at[9] = vec2[](vec2(0.0), vec2(1.5, 0.5), vec2(-1.5, -0.5), vec2(-0.5, 1.5), vec2(0.5, -1.5), vec2(4.0, 3.0), vec2(-3.0, 4.0), vec2(3.0, -4.0), vec2(-4.0, -3.0));
const vec3 kL = vec3(0.25, 0.5, 0.25);

float mismatch(vec2 uv, vec2 vel, float want[9])
{
	float s = 0.0;
	for (int i = 0; i < 9; i++)
		s += abs(dot(textureLod(prevTex, uv + vel + at[i] * pc.size.zw, 0.0).rgb, kL) - want[i]);
	return s;
}

void main()
{
	ivec2 ip = ivec2(gl_FragCoord.xy), last = ivec2(pc.size.xy) - 1, dp = ip;
	vec2 uv = gl_FragCoord.xy * pc.size.zw;
	float dmin = 2.0;
	for (int y = -1; y <= 1; y++)
		for (int x = -1; x <= 1; x++)
		{
			ivec2 q = clamp(ip + ivec2(x, y), ivec2(0), last);
			float d = texelFetch(depthTex, q, 0).r;
			if (d < dmin)
			{
				dmin = d;
				dp = q;
			}
		}
	vec2 uvu = (vec2(dp) + 0.5 - pc.jit.xy) * pc.size.zw;
	vec4 clip = pc.reproj * vec4(uvu.x * 2.0 - 1.0, 1.0 - uvu.y * 2.0, dmin * 2.0 - 1.0, 1.0);
	vec2 vel = clip.w > 1e-6 ? vec2(clip.x / clip.w * 0.5 + 0.5, 0.5 - clip.y / clip.w * 0.5) - uvu : vec2(0.0);
	float own = 0.0;
	if (pc.jit.z > 0.5)
	{
		ivec2 grid = textureSize(motionTex, 0) - 1;
		ivec2 b0 = ivec2(floor(gl_FragCoord.xy / 8.0 - 0.5));
		vec2 cand[4];
		bool any1 = false;
		for (int i = 0; i < 4; i++)
		{
			vec4 m = texelFetch(motionTex, clamp(b0 + ivec2(i & 1, i >> 1), ivec2(0), grid), 0);
			cand[i] = m.xy * pc.size.zw;
			any1 = any1 || m.w > 0.4;
		}
		if (any1)
		{
			float want[9];
			for (int i = 0; i < 9; i++)
				want[i] = dot(textureLod(curTex, uv + at[i] * pc.size.zw, 0.0).rgb, kL);
			float best = mismatch(uv, vel, want) * 0.8 - 0.03;
			for (int i = 0; i < 4; i++)
			{
				float k = mismatch(uv, cand[i], want);
				if (k < best)
				{
					best = k;
					vel = cand[i];
					own = 1.0;
				}
			}
		}
	}
	o = vec4(vel, 0.0, own);
	depth = texelFetch(depthTex, ip, 0).r;
}
)";

	const char* kBetween = R"(
layout(set = 0, binding = 0) uniform sampler2D finalTex;
layout(set = 0, binding = 1) uniform sampler2D curTex;
layout(set = 0, binding = 2) uniform sampler2D madeTex;
layout(push_constant) uniform P { vec4 outSize; vec4 flip; } pc;
layout(location = 0) out vec4 o;

const vec2 axis[4] = vec2[](vec2(1.0, 0.0), vec2(0.0, 1.0), vec2(0.7, 0.7), vec2(0.7, -0.7));
const float reach[3] = float[](2.0, 5.0, 10.0);

float covered(ivec2 p)
{
	p = clamp(p, ivec2(0), ivec2(pc.outSize.xy) - 1);
	ivec2 q = pc.flip.x > 0.0 ? ivec2(int(pc.outSize.x) - 1 - p.x, p.y) : p;
	vec3 d = abs(texelFetch(finalTex, p, 0).rgb - texelFetch(curTex, q, 0).rgb);
	return smoothstep(0.0, 0.004, max(d.r, max(d.g, d.b)));
}

void main()
{
	vec4 F = texelFetch(finalTex, ivec2(gl_FragCoord.xy), 0);
	float hud = covered(ivec2(gl_FragCoord.xy));
	if (hud < 1.0)
	{
		float unit = pc.outSize.y / 1080.0;
		for (int i = 0; i < 4; i++)
		{
			float ahead = 0.0, behind = 0.0;
			for (int k = 0; k < 3; k++)
			{
				ivec2 step = ivec2(round(axis[i] * reach[k] * unit));
				ahead = max(ahead, covered(ivec2(gl_FragCoord.xy) + step));
				behind = max(behind, covered(ivec2(gl_FragCoord.xy) - step));
			}
			hud = max(hud, min(ahead, behind));
		}
	}
	ivec2 q = ivec2(gl_FragCoord.xy);
	if (pc.flip.x > 0.0)
		q.x = int(pc.outSize.x) - 1 - q.x;
	o = vec4(mix(texelFetch(madeTex, q, 0).rgb, F.rgb, hud), F.a);
}
)";

	struct
	{
		bool ready = false, failed = false;
		bool debug = false;
		uint64 id = 0;
		bool restart = true;
		VkSampler linear = VK_NULL_HANDLE, nearest = VK_NULL_HANDLE;
		VkShaderModule vs = VK_NULL_HANDLE, velFs = VK_NULL_HANDLE, midFs = VK_NULL_HANDLE;
		Layout velLayout, midLayout;
		VkRenderPass velPass = VK_NULL_HANDLE, midPass = VK_NULL_HANDLE;
		VkPipeline velPipe = VK_NULL_HANDLE, midPipe = VK_NULL_HANDLE;
		Image scene[2], vel, depth, made[kSheikahFramesMax], mid[kSheikahFramesMax];
		VkFramebuffer velFb = VK_NULL_HANDLE, midFb[kSheikahFramesMax]{};
		SheikahGenIn in;
		bool dlss = false;
		int count = 0;
		int cur = 0;
		uint32 frame = ~0u, before = ~0u, generation = 0;
		LatteTexture* of = nullptr;
	} g;

	bool init()
	{
		if (g.ready || g.failed)
			return g.ready;
		if (const char* e = getenv("SHEIKAH_GEN_DEBUG"))
			g.debug = atoi(e) != 0;
		g.linear = make_sampler(VK_FILTER_LINEAR);
		g.nearest = make_sampler(VK_FILTER_NEAREST);
		g.vs = compile(RendererShader::ShaderType::kVertex, kVertex);
		g.velFs = compile(RendererShader::ShaderType::kFragment, kVelocity);
		g.midFs = compile(RendererShader::ShaderType::kFragment, std::string("#version 450\n") + kBetween);
		g.velPass = make_pass({ VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R32_SFLOAT }, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		g.ready = g.vs && g.velFs && g.midFs && g.velPass && g.velLayout.make(4, 96) && g.midLayout.make(3, 32) &&
			(g.velPipe = make_pipeline(g.velPass, g.velLayout.pipe, g.vs, g.velFs, 2));
		g.failed = !g.ready;
		logf(g.ready ? "frame gen: ready" : "frame gen: shaders could not be built, generated frames are unavailable");
		return g.ready;
	}

	bool size_velocity(uint32 w, uint32 h)
	{
		if (g.vel.w == w && g.vel.h == h)
			return true;
		vkDeviceWaitIdle(device());
		g.before = g.frame = ~0u;
		if (g.velFb)
			vkDestroyFramebuffer(device(), g.velFb, nullptr), g.velFb = VK_NULL_HANDLE;
		destroy(g.vel);
		destroy(g.depth);
		return make_image(g.vel, w, h, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT) &&
			make_image(g.depth, w, h, VK_FORMAT_R32_SFLOAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT) &&
			(g.velFb = make_framebuffer(g.velPass, { g.vel.view, g.depth.view }, w, h));
	}

	bool size_between(uint32 w, uint32 h, VkFormat format, int count)
	{
		if (g.mid[0].w == w && g.mid[0].h == h && g.mid[0].format == format && g.count == count)
			return true;
		vkDeviceWaitIdle(device());
		for (auto& fb : g.midFb)
			if (fb)
				vkDestroyFramebuffer(device(), fb, nullptr), fb = VK_NULL_HANDLE;
		if (g.midPipe)
			vkDestroyPipeline(device(), g.midPipe, nullptr), g.midPipe = VK_NULL_HANDLE;
		if (g.midPass)
			vkDestroyRenderPass(device(), g.midPass, nullptr), g.midPass = VK_NULL_HANDLE;
		for (int i = 0; i < kSheikahFramesMax; i++)
		{
			destroy(g.mid[i]);
			destroy(g.made[i]);
		}
		g.generation++;
		g.count = count;
		logf("frame gen: %ux%u pictures, %d between", w, h, count);
		if (!(g.midPass = make_pass({ format }, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)) || !(g.midPipe = make_pipeline(g.midPass, g.midLayout.pipe, g.vs, g.midFs)))
			return false;
		for (int i = 0; i < count; i++)
			if (!make_image(g.made[i], w, h, g.scene[g.cur].format, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
				!make_image(g.mid[i], w, h, format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
				!(g.midFb[i] = make_framebuffer(g.midPass, { g.mid[i].view }, w, h)))
				return false;
		return true;
	}

	void turned(const double* m, float o[4][4])
	{
		for (int r = 0; r < 4; r++)
			for (int c = 0; c < 4; c++)
				o[r][c] = (float)m[c * 4 + r];
	}

	void eye(const float* v, float* place, float* up, float* right, float* forward)
	{
		for (int i = 0; i < 3; i++)
		{
			right[i] = v[i];
			up[i] = v[4 + i];
			forward[i] = -v[8 + i];
			place[i] = -(v[i] * v[3] + v[4 + i] * v[7] + v[8 + i] * v[11]);
		}
	}

	bool dlss_make(VkCommandBuffer cmd, const SheikahDlssImage& shown, bool reset, int count)
	{
		const double half[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0.5, 0.5, 0, 0, 0, 1 }, back[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 2, -1, 0, 0, 0, 1 };
		const SheikahGenIn& in = g.in;
		double move[16], proj[16], t[16], m[16], inverse[16];
		for (int r = 0; r < 4; r++)
			for (int c = 0; c < 4; c++)
			{
				move[r * 4 + c] = in.reproj[c * 4 + r];
				proj[r * 4 + c] = in.proj[r * 4 + c];
			}
		SheikahFramesIn f;
		sheikah_product(half, move, t);
		sheikah_product(t, back, m);
		if (!sheikah_inverse(m, inverse))
			return false;
		turned(m, f.clipToPrev);
		turned(inverse, f.prevToClip);
		sheikah_product(half, proj, m);
		if (!sheikah_inverse(m, inverse))
			return false;
		turned(m, f.viewToClip);
		turned(inverse, f.clipToView);
		const VkImageSubresourceRange whole{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		f.color = shown;
		f.depth = { g.depth.image, g.depth.view, g.depth.format, whole, g.depth.w, g.depth.h };
		f.motion = { g.vel.image, g.vel.view, g.vel.format, whole, g.vel.w, g.vel.h };
		for (int i = 0; i < count; i++)
			f.out[i] = { g.made[i].image, g.made[i].view, g.made[i].format, whole, g.made[i].w, g.made[i].h };
		eye(in.view, f.place, f.up, f.right, f.forward);
		f.jx = in.jx;
		f.jy = in.jy;
		f.near_ = in.near_;
		f.far_ = in.far_;
		f.fov = in.fov;
		f.count = count;
		f.reset = reset;
		return sheikah_dlss_frames_make(cmd, f);
	}

	void give_up()
	{
		logf("frame gen: not enough video memory, generated frames are unavailable");
		g.ready = false;
		g.failed = true;
	}
}

bool sheikah_copy_picture(VkCommandBuffer cmd, LatteTextureView* color, Image& to, bool halfFloat)
{
	auto* tex = static_cast<LatteTextureVk*>(color->baseTexture);
	sint32 w, h;
	tex->GetEffectiveSize(w, h, color->firstMip);
	const VkFormat format = halfFloat && tex->GetFormat() == VK_FORMAT_R16G16B16A16_UNORM ? VK_FORMAT_R16G16B16A16_SFLOAT : tex->GetFormat();
	if (to.w != (uint32)w || to.h != (uint32)h || to.format != format)
	{
		vkDeviceWaitIdle(device());
		destroy(to);
		if (!make_image(to, w, h, format, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
		{
			destroy(to);
			return false;
		}
	}
	const VkImage from = tex->GetImageObj()->m_image;
	change_layout(cmd, from, tex->GetDefaultLayout(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, color->firstMip, color->firstSlice);
	change_layout(cmd, to.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	VkImageCopy region{};
	region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, (uint32)color->firstMip, (uint32)color->firstSlice, 1 };
	region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
	region.extent = { (uint32)w, (uint32)h, 1 };
	if (format == tex->GetFormat())
		vkCmdCopyImage(cmd, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
	else
	{
		VkImageBlit blit{ region.srcSubresource, {}, region.dstSubresource, {} };
		blit.srcOffsets[1] = blit.dstOffsets[1] = { w, h, 1 };
		vkCmdBlitImage(cmd, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
	}
	change_layout(cmd, to.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
	change_layout(cmd, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, tex->GetDefaultLayout(), color->firstMip, color->firstSlice);
	tex->GetImageObj()->flagForCurrentCommandBuffer();
	return true;
}

int sheikah_gen_times()
{
	return !g_sheikahGen ? 1 : g_sheikahGen == 2 && sheikah_dlss_frames_ready() ? std::min(g_sheikahGenTimes, sheikah_dlss_frames_max() + 1) : 2;
}

void sheikah_gen_motion(VkCommandBuffer cmd, LatteTextureView* color, const SheikahGenIn& in)
{
	const bool dlss = g_sheikahGen == 2 && sheikah_dlss_frames_ready();
	if ((!dlss && !sheikah_fsr_offered()) || !init())
		return;
	if (std::exchange(g.dlss, dlss) != dlss)
	{
		dlss ? sheikah_fsr_frames_stop() : sheikah_dlss_frames_stop();
		g.frame = ~0u;
	}
	g.in = in;
	g.cur ^= 1;
	const int now = g.cur, old = now ^ 1;
	if (!size_velocity(in.w, in.h) || !sheikah_copy_picture(cmd, color, g.scene[now], true))
	{
		give_up();
		return;
	}
	const bool follows = g.frame != ~0u && g.frame + 1 == g_sheikahPresents && g.of == color->baseTexture && !in.reset && g.scene[old].w == g.scene[now].w &&
		g.scene[old].h == g.scene[now].h;
	g.id += follows ? 1 : 2;
	g.restart = !follows;
	g.before = follows ? g.frame : ~0u;
	g.frame = g_sheikahPresents;
	g.of = color->baseTexture;
	struct
	{
		float reproj[16], jit[4], size[4];
	} pc{};
	memcpy(pc.reproj, in.reproj, sizeof pc.reproj);
	pc.jit[0] = in.jx;
	pc.jit[1] = in.jy;
	pc.jit[2] = in.moved && follows ? 1.0f : 0.0f;
	pc.size[0] = (float)in.w;
	pc.size[1] = (float)in.h;
	pc.size[2] = 1.0f / in.w;
	pc.size[3] = 1.0f / in.h;
	const Bind cur{ g.linear, g.scene[now].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
	const Bind prev = follows ? Bind{ g.linear, g.scene[old].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL } : cur;
	barrier_all(cmd);
	g.velLayout.draw(cmd, g.velPass, g.velPipe, g.velFb, in.w, in.h,
		{ cur, prev, in.depth, in.moved ? Bind{ g.nearest, in.motion.view, in.motion.layout } : in.depth }, &pc);
	sint32 outW = (sint32)g.scene[now].w, outH = (sint32)g.scene[now].h;
	if (dlss)
	{
		if (!sheikah_dlss_frames_start(cmd, in.w, in.h, outW, outH, g.scene[now].format))
			g.frame = g.before = ~0u;
		return;
	}
	if (!sheikah_fsr_frames_start(in.w, in.h, outW, outH, g.scene[now].format) || sheikah_fsr_frames_broken())
	{
		g.before = ~0u;
		return;
	}
	SheikahFrameIn f;
	f.depth = in.image;
	f.motion = { g.vel.image, g.vel.view, g.vel.format, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }, in.w, in.h };
	f.jx = in.jx;
	f.jy = in.jy;
	f.scaleX = (float)in.w;
	f.scaleY = (float)in.h;
	f.near_ = in.near_;
	f.fov = in.fov;
	f.ms = in.ms;
	f.id = g.id;
	eye(in.view, f.place, f.up, f.right, f.forward);
	const VkImageLayout read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	barrier_all(cmd);
	change_layout(cmd, in.image.image, in.depth.layout, read, in.image.range.baseMipLevel, in.image.range.baseArrayLayer, in.parts);
	sheikah_fsr_frames_prepare(cmd, f);
	change_layout(cmd, in.image.image, read, in.depth.layout, in.image.range.baseMipLevel, in.image.range.baseArrayLayer, in.parts);
}

extern bool g_sheikahMirror;

int sheikah_gen_frame(VkCommandBuffer cmd, LatteTextureViewVk* final, VkImageView* views, VkSampler& linear, VkSampler& nearest, uint32& generation)
{
	if (!g_sheikahGen || !g.ready || g.frame == ~0u || (g.before == ~0u && !g.dlss) || g.frame + 1 != g_sheikahPresents || final->baseTexture != g.of)
		return 0;
	auto* tex = static_cast<LatteTextureVk*>(final->baseTexture);
	const Image& cur = g.scene[g.cur];
	const int count = g.dlss ? sheikah_gen_times() - 1 : 1, had = g.count;
	if (count < 1)
		return 0;
	if (!size_between(cur.w, cur.h, tex->GetFormat(), count))
	{
		give_up();
		return 0;
	}
	const float pc[8] = { (float)cur.w, (float)cur.h, 1.0f / cur.w, 1.0f / cur.h, g_sheikahMirror ? 1.0f : 0.0f };
	const VkImageLayout ro = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	auto* fin = final->GetViewRGBA();
	barrier_all(cmd);
	for (int i = 0; i < count; i++)
		change_layout(cmd, g.made[i].image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
	const VkImageSubresourceRange whole{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
	const SheikahDlssImage plain{ cur.image, cur.view, cur.format, whole, cur.w, cur.h }, to{ g.made[0].image, g.made[0].view, g.made[0].format, whole, cur.w, cur.h };
	const bool reset = g.before == ~0u || had != count;
	if (!g.dlss)
		sheikah_fsr_frames_make(cmd, plain, plain, to, g.id, g.restart);
	else if (!dlss_make(cmd, plain, reset, count))
	{
		g.frame = ~0u;
		return 0;
	}
	for (int i = 0; i < count; i++)
		change_layout(cmd, g.made[i].image, VK_IMAGE_LAYOUT_GENERAL, ro);
	barrier_all(cmd);
	if (g.dlss && reset)
		return 0;
	for (int i = 0; i < count; i++)
		g.midLayout.draw(cmd, g.midPass, g.midPipe, g.midFb[i], cur.w, cur.h,
			{ { g.nearest, fin->m_textureImageView, tex->GetDefaultLayout() }, { g.nearest, cur.view, ro }, { g.nearest, g.made[i].view, ro } }, pc);
	fin->flagForCurrentCommandBuffer();
	tex->GetImageObj()->flagForCurrentCommandBuffer();
	if (g.debug)
	{
		const VkImage to = tex->GetImageObj()->m_image;
		change_layout(cmd, g.mid[0].image, ro, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		change_layout(cmd, to, tex->GetDefaultLayout(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, final->firstMip, final->firstSlice);
		VkImageCopy region{};
		region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
		region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, (uint32)final->firstMip, (uint32)final->firstSlice, 1 };
		region.extent = { cur.w, cur.h, 1 };
		vkCmdCopyImage(cmd, g.mid[0].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
		change_layout(cmd, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, tex->GetDefaultLayout(), final->firstMip, final->firstSlice);
		change_layout(cmd, g.mid[0].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, ro);
	}
	for (int i = 0; i < count; i++)
		views[i] = g.mid[i].view;
	linear = g.linear;
	nearest = g.nearest;
	generation = 0x40000000u + g.generation;
	g_sheikahGenerated.fetch_add(count, std::memory_order_relaxed);
	return count;
}
