#include "motion.h"

#include "core/bridge.h"

#include <cstring>

using namespace sheikah_vk;

namespace
{
	const char* kLuma = R"(#version 450
layout(set = 0, binding = 0) uniform sampler2D curTex;
layout(push_constant) uniform P { vec4 a; } pc;
layout(location = 0) out vec4 o;
void main()
{
	vec2 p = gl_FragCoord.xy * 4.0 + pc.a.xy;
	vec3 c = vec3(0.0);
	for (int y = -1; y <= 1; y += 2)
		for (int x = -1; x <= 1; x += 2)
			c += textureLod(curTex, (p + vec2(x, y)) * pc.a.zw, 0.0).rgb;
	o = vec4(dot(c, vec3(0.0747, 0.1467, 0.0286)));
}
)";

	const char* kSearch = R"(#version 450
layout(set = 0, binding = 0) uniform sampler2D curLuma;
layout(set = 0, binding = 1) uniform sampler2D prevLuma;
layout(set = 0, binding = 2) uniform sampler2D depthTex;
layout(set = 0, binding = 3) uniform sampler2D prevMotion;
layout(push_constant) uniform P { mat4 reproj; vec4 size; vec4 more; } pc;
layout(location = 0) out vec4 o;

vec2 qs;
vec2 mid;
float ref[16];

float cost(vec2 mv)
{
	vec2 at = mid + mv * 0.25;
	if (any(lessThan(at, vec2(0.0))) || any(greaterThan(at, qs)))
		return 1.0;
	float s = 0.0;
	for (int i = 0; i < 16; i++)
	{
		vec2 p = at + vec2(i & 3, i >> 2) - 1.5;
		s += min(abs(textureLod(prevLuma, p / qs, 0.0).r - ref[i]), 0.25);
	}
	return s / 16.0;
}

void main()
{
	qs = vec2(textureSize(curLuma, 0));
	vec2 centre = gl_FragCoord.xy * 8.0;
	mid = centre * 0.25;
	float lo = 1.0, hi = 0.0;
	for (int i = 0; i < 16; i++)
	{
		ref[i] = textureLod(curLuma, (mid + vec2(i & 3, i >> 2) - 1.5) / qs, 0.0).r;
		lo = min(lo, ref[i]);
		hi = max(hi, ref[i]);
	}
	float d = 1.0;
	for (int y = -1; y <= 1; y += 2)
		for (int x = -1; x <= 1; x += 2)
		{
			vec4 g = textureGather(depthTex, (centre + vec2(x, y) * 2.0 + pc.more.xy) * pc.size.zw, 0);
			d = min(d, min(min(g.x, g.y), min(g.z, g.w)));
		}
	vec2 uv = centre * pc.size.zw;
	vec4 clip = pc.reproj * vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, d * 2.0 - 1.0, 1.0);
	vec2 cam = clip.w > 1e-6 ? (vec2(clip.x / clip.w * 0.5 + 0.5, 0.5 - clip.y / clip.w * 0.5) - uv) * pc.size.xy : vec2(0.0);
	if (pc.more.z > 0.5)
	{
		o = vec4(cam, 0.0, 0.0);
		return;
	}
	float camCost = cost(cam), best = camCost;
	vec2 mv = cam;
	vec2 grid = 1.0 / vec2(textureSize(prevMotion, 0));
	const vec2 around[5] = vec2[](vec2(0.0), vec2(1.0, 0.0), vec2(-1.0, 0.0), vec2(0.0, 1.0), vec2(0.0, -1.0));
	float fair = 0.004 + 0.06 * (hi - lo);
	if (camCost > fair)
	{
		float z = cost(vec2(0.0));
		if (z < best * 0.9)
		{
			best = z;
			mv = vec2(0.0);
		}
		for (int i = 0; i < 5; i++)
		{
			vec2 c = textureLod(prevMotion, (gl_FragCoord.xy + around[i] * 2.0) * grid, 0.0).xy;
			float k = cost(c);
			if (k < best * 0.9)
			{
				best = k;
				mv = c;
			}
		}
		float stepSize = best > fair ? 16.0 : 4.0;
		for (int round = 0; round < 6 && stepSize > 0.75; round++)
		{
			vec2 from = mv;
			for (int i = 0; i < 8; i++)
			{
				float a = float(i) * 0.785398;
				vec2 c = from + vec2(cos(a), sin(a)) * stepSize;
				float k = cost(c) + 0.0002;
				if (k < best)
				{
					best = k;
					mv = c;
				}
			}
			stepSize *= 0.5;
		}
		if (best > camCost * 0.8)
		{
			mv = cam;
			best = camCost;
		}
	}
	o = vec4(mv, best, length(mv - cam));
}
)";

	const char* kFilter = R"(#version 450
layout(set = 0, binding = 0) uniform sampler2D raw;
layout(location = 0) out vec4 o;
void main()
{
	ivec2 last = textureSize(raw, 0) - 1;
	vec4 v[9];
	for (int i = 0; i < 9; i++)
		v[i] = texelFetch(raw, clamp(ivec2(gl_FragCoord.xy) + ivec2(i % 3, i / 3) - 1, ivec2(0), last), 0);
	float best = 1e9;
	o = v[4];
	for (int i = 0; i < 9; i++)
	{
		float s = i == 4 ? -2.0 : 0.0;
		for (int j = 0; j < 9; j++)
			s += min(distance(v[i].xy, v[j].xy), 24.0);
		if (s < best)
		{
			best = s;
			o = v[i];
		}
	}
}
)";

	struct
	{
		bool ready = false, failed = false, valid = false;
		uint32 w = 0, h = 0;
		int cur = 0;
		Layout luma, search, filter;
		VkShaderModule vs, fs[3];
		VkSampler linear, nearest;
		VkRenderPass passes[3]{};
		VkPipeline pipes[3]{};
		Image lum[2], raw, mv[2];
		VkFramebuffer lumFb[2]{}, rawFb = VK_NULL_HANDLE, mvFb[2]{};
	} m;

	bool init()
	{
		const char* src[3] = { kLuma, kSearch, kFilter };
		m.vs = compile(RendererShader::ShaderType::kVertex, kVertex);
		for (int i = 0; i < 3; i++)
			if (!(m.fs[i] = compile(RendererShader::ShaderType::kFragment, src[i])))
				return false;
		m.linear = make_sampler(VK_FILTER_LINEAR);
		m.nearest = make_sampler(VK_FILTER_NEAREST);
		if (!m.vs || !m.luma.make(1, 16) || !m.search.make(4, 96) || !m.filter.make(1, 0))
			return false;
		const VkFormat formats[3] = { VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT };
		const VkPipelineLayout layouts[3] = { m.luma.pipe, m.search.pipe, m.filter.pipe };
		for (int i = 0; i < 3; i++)
		{
			m.passes[i] = make_pass({ formats[i] }, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			m.pipes[i] = make_pipeline(m.passes[i], layouts[i], m.vs, m.fs[i]);
			if (!m.pipes[i])
				return false;
		}
		return true;
	}

	void release()
	{
		for (auto* f : { &m.lumFb[0], &m.lumFb[1], &m.rawFb, &m.mvFb[0], &m.mvFb[1] })
		{
			if (*f)
				vkDestroyFramebuffer(device(), *f, nullptr);
			*f = VK_NULL_HANDLE;
		}
		for (auto* i : { &m.lum[0], &m.lum[1], &m.raw, &m.mv[0], &m.mv[1] })
			destroy(*i);
	}

	bool resize(uint32 w, uint32 h)
	{
		vkDeviceWaitIdle(device());
		release();
		m.w = w;
		m.h = h;
		m.valid = false;
		const VkImageUsageFlags use = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
		const uint32 qw = (w + 3) / 4, qh = (h + 3) / 4, bw = (w + 7) / 8, bh = (h + 7) / 8;
		for (int i = 0; i < 2; i++)
			if (!make_image(m.lum[i], qw, qh, VK_FORMAT_R16_SFLOAT, use) || !make_image(m.mv[i], bw, bh, VK_FORMAT_R16G16B16A16_SFLOAT, use) ||
				!(m.lumFb[i] = make_framebuffer(m.passes[0], { m.lum[i].view }, qw, qh)) || !(m.mvFb[i] = make_framebuffer(m.passes[2], { m.mv[i].view }, bw, bh)))
				return false;
		return make_image(m.raw, bw, bh, VK_FORMAT_R16G16B16A16_SFLOAT, use) && (m.rawFb = make_framebuffer(m.passes[1], { m.raw.view }, bw, bh));
	}
}

bool sheikah_motion_update(VkCommandBuffer cmd, const SheikahMotionIn& in, SheikahMotion& out)
{
	if (m.failed)
		return false;
	if (!m.ready)
	{
		if (!init())
		{
			logf("motion: the shaders could not be built");
			m.failed = true;
			return false;
		}
		m.ready = true;
	}
	if ((in.w != m.w || in.h != m.h) && !resize(in.w, in.h))
	{
		logf("motion: could not create the %ux%u buffers", in.w, in.h);
		release();
		m.failed = true;
		return false;
	}
	const int cur = m.cur, prev = cur ^ 1;
	const bool reset = in.reset || !m.valid;
	const VkImageLayout ro = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	if (!m.valid)
	{
		change_layout(cmd, m.lum[prev].image, VK_IMAGE_LAYOUT_UNDEFINED, ro);
		change_layout(cmd, m.mv[prev].image, VK_IMAGE_LAYOUT_UNDEFINED, ro);
	}
	const float a[4] = { in.jx, in.jy, 1.0f / in.w, 1.0f / in.h };
	m.luma.draw(cmd, m.passes[0], m.pipes[0], m.lumFb[cur], m.lum[cur].w, m.lum[cur].h, { { m.linear, in.cur.view, in.cur.layout } }, a);
	struct
	{
		float reproj[16], size[4], more[4];
	} pc;
	memcpy(pc.reproj, in.reproj, sizeof pc.reproj);
	const float size[4] = { (float)in.w, (float)in.h, 1.0f / in.w, 1.0f / in.h };
	memcpy(pc.size, size, sizeof size);
	pc.more[0] = in.jx;
	pc.more[1] = in.jy;
	pc.more[2] = reset ? 1.0f : 0.0f;
	pc.more[3] = 0.0f;
	m.search.draw(cmd, m.passes[1], m.pipes[1], m.rawFb, m.raw.w, m.raw.h,
		{ { m.nearest, m.lum[cur].view, ro }, { m.linear, m.lum[prev].view, ro }, { m.nearest, in.depth.view, in.depth.layout }, { m.nearest, m.mv[prev].view, ro } }, &pc);
	m.filter.draw(cmd, m.passes[2], m.pipes[2], m.mvFb[cur], m.mv[cur].w, m.mv[cur].h, { { m.nearest, m.raw.view, ro } }, nullptr);
	out.view = m.mv[cur].view;
	out.w = m.mv[cur].w;
	out.h = m.mv[cur].h;
	m.cur = prev;
	m.valid = true;
	return true;
}
