#include "camera.h"
#include "cemu/vk.h"

#include "Cafe/HW/Latte/Renderer/Vulkan/LatteTextureViewVk.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/LatteTextureVk.h"
#include "Cafe/HW/Latte/Core/LatteShader.h"

#include "core/bridge.h"

#include <chrono>
#include <cmath>
#include <string>
#include <vector>

using namespace sheikah_vk;

int g_sheikahAO = 0, g_sheikahContact = 0;
extern int g_sheikahTAA;
extern uint32 g_sheikahPresents;

void latte_grab(const std::string& path);

void sheikah_probe_pass(uint64 psHash, LatteTextureView* color)
{
	struct Probe
	{
		double at;
		uint64 hash;
		std::string name;
	};
	static std::vector<Probe> probes = [] {
		std::vector<Probe> v;
		if (const char* e = getenv("SHEIKAH_PASS"))
			for (const char* p = e; *p;)
			{
				double at = 0;
				unsigned long long hash = 0;
				char name[64] = {};
				if (sscanf(p, "%lf:%llx:%63[^;]", &at, &hash, name) == 3)
					v.push_back({ at, hash, name });
				p = strchr(p, ';');
				if (!p)
					break;
				p++;
			}
		return v;
	}();
	if (probes.empty() || !color)
		return;
	static const auto start = std::chrono::steady_clock::now();
	const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	for (size_t i = 0; i < probes.size(); i++)
		if (probes[i].hash == psHash && now >= probes[i].at)
		{
			logf("probe: %s after %016llx, %08X %dx%d format %x", probes[i].name.c_str(), (unsigned long long)psHash, color->baseTexture->physAddress,
				color->baseTexture->width, color->baseTexture->height, (uint32)color->baseTexture->format);
			latte_grab(probes[i].name + ".png");
			g_renderer->HandleScreenshotRequest(color, false);
			probes.erase(probes.begin() + i);
			return;
		}
}

namespace
{
	const char* kGather = R"(#version 450
layout(set = 0, binding = 0) uniform sampler2D depthTex;
layout(push_constant) uniform P { vec4 lens; vec4 size; vec4 sun; vec4 more; } pc;
layout(location = 0) out vec4 o;

const float kPi = 3.14159265;

float lin(vec2 uv)
{
	float k = textureLod(depthTex, uv, 0.0).r * 2.0 - 1.0 + pc.lens.z;
	return k < -1e-6 ? min(pc.lens.w / k, 60000.0) : 60000.0;
}
vec3 place(vec2 uv, float z) { return vec3((uv.x * 2.0 - 1.0) * z / pc.lens.x, (1.0 - uv.y * 2.0) * z / pc.lens.y, -z); }
vec2 snap(vec2 uv) { return (floor(uv * pc.size.xy * pc.more.w) + 0.5) * pc.size.zw / pc.more.w; }
vec3 at(vec2 uv) { uv = snap(uv); return place(uv, lin(uv)); }
vec2 project(vec3 p) { return vec2(p.x * pc.lens.x / -p.z * 0.5 + 0.5, 0.5 - p.y * pc.lens.y / -p.z * 0.5); }
float noise(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }

vec3 normal(vec2 uv, vec3 p)
{
	vec2 t = pc.size.zw / pc.more.w;
	vec3 r = at(uv + vec2(t.x, 0.0)) - p, l = p - at(uv - vec2(t.x, 0.0));
	vec3 d = at(uv + vec2(0.0, t.y)) - p, u = p - at(uv - vec2(0.0, t.y));
	vec3 dx = abs(r.z) < abs(l.z) ? r : l, dy = abs(d.z) < abs(u.z) ? d : u;
	return normalize(cross(dy, dx));
}

float occlusion(vec2 uv, vec3 p, vec3 n, float turn, float shift)
{
	float reach = min(pc.more.z * pc.lens.y * 0.5 * pc.size.y / -p.z, 90.0);
	if (reach < 1.5)
		return 1.0;
	vec3 v = normalize(-p);
	float open = 0.0;
	const int kSlices = 3, kSteps = 5;
	for (int s = 0; s < kSlices; s++)
	{
		float phi = (float(s) + turn) * kPi / float(kSlices);
		vec2 dir = vec2(cos(phi), sin(phi));
		vec3 d3 = vec3(dir.x, -dir.y, 0.0);
		vec3 ortho = d3 - dot(d3, v) * v;
		vec3 axis = normalize(cross(d3, v));
		vec3 pn = n - axis * dot(n, axis);
		float len = max(length(pn), 1e-4);
		float tilt = (dot(ortho, pn) < 0.0 ? -1.0 : 1.0) * acos(clamp(dot(pn, v) / len, -1.0, 1.0));
		float lean = dot(axis, n);
		vec3 along = (axis - n * lean) / max(1.0 - lean * lean, 0.02);
		vec2 hc = vec2(cos(tilt - kPi * 0.5), cos(tilt + kPi * 0.5));
		vec2 low = hc;
		for (int i = 0; i < kSteps; i++)
		{
			float t = (float(i) + shift) / float(kSteps);
			vec2 off = dir * max(t * t * reach, 1.0 + float(i)) * pc.size.zw;
			for (int side = 0; side < 2; side++)
			{
				vec3 d = at(side == 0 ? uv - off : uv + off) - p;
				d -= along * dot(d, axis);
				float dist = length(d);
				float fade = clamp(1.0 - dist * dist / (pc.more.z * pc.more.z), 0.0, 1.0);
				float c = mix(low[side], dot(d, v) / max(dist, 1e-4), fade);
				hc[side] = max(hc[side], c);
			}
		}
		float h0 = tilt + max(-acos(clamp(hc.x, -1.0, 1.0)) - tilt, -kPi * 0.5);
		float h1 = tilt + min(acos(clamp(hc.y, -1.0, 1.0)) - tilt, kPi * 0.5);
		float sn = sin(tilt), cn = cos(tilt);
		open += len * 0.25 * ((cn + 2.0 * h0 * sn - cos(2.0 * h0 - tilt)) + (cn + 2.0 * h1 * sn - cos(2.0 * h1 - tilt)));
	}
	return clamp(open / float(kSlices), 0.0, 1.0);
}

float contact(vec3 p, vec3 n, float shift)
{
	float z = -p.z;
	float reach = clamp(z * 0.04, 0.12, 0.5);
	if (dot(n, pc.sun.xyz) <= 0.02)
		return 1.0;
	vec3 from = p + n * (0.004 + z * 0.0025);
	const int kSteps = 14;
	for (int i = 0; i < kSteps; i++)
	{
		float t = (float(i) + shift) / float(kSteps);
		vec3 q = from + pc.sun.xyz * reach * t;
		if (q.z > -0.05)
			break;
		vec2 uv = project(q);
		if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
			break;
		float behind = -q.z - lin(uv);
		if (behind > 0.004 + z * 0.002 && behind < 0.05 + z * 0.012)
			return mix(0.5, 1.0, smoothstep(0.35, 1.0, t));
	}
	return 1.0;
}

void main()
{
	vec2 uv = (floor(gl_FragCoord.xy) * pc.more.w + 0.5) * pc.size.zw / pc.more.w;
	float z = lin(uv);
	float ao = 1.0, sun = 1.0;
	if (z < 400.0 && all(lessThan(uv, vec2(1.0))))
	{
		vec3 p = place(uv, z);
		vec3 n = normal(uv, p);
		float a = noise(gl_FragCoord.xy + 5.588238 * pc.more.y), b = noise(gl_FragCoord.yx + vec2(17.0, 43.0) + 5.588238 * pc.more.y);
		if (pc.more.x > 0.5)
			ao = mix(occlusion(uv, p, n, a, b), 1.0, smoothstep(150.0, 400.0, z));
		if (pc.sun.w > 0.5)
			sun = mix(contact(p, n, a), 1.0, smoothstep(40.0, 80.0, z));
	}
	o = vec4(ao, sun, z, 1.0);
}
)";

	const char* kApply = R"(#version 450
layout(set = 0, binding = 0) uniform sampler2D madeTex;
layout(set = 0, binding = 1) uniform sampler2D gameTex;
layout(push_constant) uniform P { vec4 more; } pc;
layout(location = 0) out vec4 o;
void main()
{
	ivec2 at = ivec2(gl_FragCoord.xy), last = ivec2(pc.more.zw) - 1;
	vec4 g = texelFetch(gameTex, at, 0);
	at = min(at, last);
	float z = texelFetch(madeTex, at, 0).b;
	vec2 sum = vec2(0.0);
	float w = 0.0;
	for (int y = -2; y <= 2; y++)
		for (int x = -2; x <= 2; x++)
		{
			vec3 m = texelFetch(madeTex, clamp(at + ivec2(x, y), ivec2(0), last), 0).rgb;
			float k = exp(-float(x * x + y * y) * 0.22) * exp(-abs(m.b - z) / (0.02 * z + 0.01));
			sum += m.rg * k;
			w += k;
		}
	sum /= w;
	if (pc.more.x > 0.5)
		g.b = pow(sum.x, 1.25);
	if (pc.more.y > 0.5)
		g.r *= sum.y;
	o = g;
}
)";

	constexpr uint64 kLightHash = 0x69f82ef2aff45bf3ull;

	struct
	{
		bool ready = false, failed = false;
		VkSampler nearest = VK_NULL_HANDLE;
		VkShaderModule vs = VK_NULL_HANDLE, gatherFs = VK_NULL_HANDLE, applyFs = VK_NULL_HANDLE;
		Layout gather, apply;
		VkRenderPass gatherPass = VK_NULL_HANDLE, applyPass = VK_NULL_HANDLE;
		VkPipeline gatherPipe = VK_NULL_HANDLE, applyPipe = VK_NULL_HANDLE;
		Image made, out;
		VkFramebuffer madeFb = VK_NULL_HANDLE, outFb = VK_NULL_HANDLE;
	} l;

	void release()
	{
		for (VkFramebuffer* f : { &l.madeFb, &l.outFb })
			if (*f)
				vkDestroyFramebuffer(device(), *f, nullptr), *f = VK_NULL_HANDLE;
		destroy(l.made);
		destroy(l.out);
	}

	bool prepare(uint32 w, uint32 h, VkFormat format)
	{
		if (l.failed)
			return false;
		if (!l.ready)
		{
			l.nearest = make_sampler(VK_FILTER_NEAREST);
			l.vs = compile(RendererShader::ShaderType::kVertex, kVertex);
			l.gatherFs = compile(RendererShader::ShaderType::kFragment, kGather);
			l.applyFs = compile(RendererShader::ShaderType::kFragment, kApply);
			l.gatherPass = make_pass({ VK_FORMAT_R16G16B16A16_SFLOAT }, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			l.applyPass = make_pass({ format }, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
			l.ready = l.vs && l.gatherFs && l.applyFs && l.gather.make(1, 64) && l.apply.make(2, 16) &&
				(l.gatherPipe = make_pipeline(l.gatherPass, l.gather.pipe, l.vs, l.gatherFs)) &&
				(l.applyPipe = make_pipeline(l.applyPass, l.apply.pipe, l.vs, l.applyFs));
			l.failed = !l.ready;
			logf(l.ready ? "light: ready" : "light: shaders could not be built, the game's own shading stays");
			if (!l.ready)
				return false;
		}
		if (l.out.w == w && l.out.h == h && l.out.format == format)
			return true;
		vkDeviceWaitIdle(device());
		const bool other = l.out.format != VK_FORMAT_UNDEFINED && l.out.format != format;
		release();
		if (!other && make_image(l.made, w, h, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT) &&
			make_image(l.out, w, h, format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT) &&
			(l.madeFb = make_framebuffer(l.gatherPass, { l.made.view }, w, h)) && (l.outFb = make_framebuffer(l.applyPass, { l.out.view }, w, h)))
			return true;
		release();
		l.failed = true;
		logf("light: %ux%u targets could not be made, the game's own shading stays", w, h);
		return false;
	}
}

bool sheikah_light_wants(uint64 psHash) { return psHash == kLightHash && (g_sheikahAO || g_sheikahContact) && !l.failed; }

bool sheikah_light_apply(VkCommandBuffer cmd, LatteTextureView* color)
{
	SheikahCamera cam;
	if (!color || !sheikah_scene_camera(cam))
		return false;
	auto* tex = static_cast<LatteTextureVk*>(color->baseTexture);
	sint32 w, h, dw, dh;
	tex->GetEffectiveSize(w, h, color->firstMip);
	cam.depth->baseTexture->GetEffectiveSize(dw, dh, cam.depth->firstMip);
	if (w < dw / 2 || h < dh / 2 || !prepare(w, h, tex->GetFormat()))
		return false;
	auto* dtex = static_cast<LatteTextureVk*>(cam.depth->baseTexture);
	auto* dview = static_cast<LatteTextureViewVk*>(cam.depth)->GetViewRGBA();
	auto* cview = static_cast<LatteTextureViewVk*>(color)->GetViewRGBA();
	const float ratio = w * 3 < dw * 2 ? 2.0f : 1.0f, hw = dw / ratio, hh = dh / ratio;
	float pc[16] = { cam.block[28], cam.block[33], cam.block[38], cam.block[39], hw, hh, 1.0f / hw, 1.0f / hh, 0, 0, 0, 0, (float)g_sheikahAO,
		(g_sheikahTAA ? (float)(g_sheikahPresents & 7) : 0.0f), 1.6f, ratio };
	if (g_sheikahContact && cam.haveSun)
	{
		for (int r = 0; r < 3; r++)
			pc[8 + r] = cam.block[r * 4] * cam.sun[0] + cam.block[r * 4 + 1] * cam.sun[1] + cam.block[r * 4 + 2] * cam.sun[2];
		pc[11] = 1.0f;
	}
	barrier_all(cmd);
	l.gather.draw(cmd, l.gatherPass, l.gatherPipe, l.madeFb, w, h, { { l.nearest, dview->m_textureImageView, dtex->GetDefaultLayout() } }, pc);
	const float more[4] = { pc[12], pc[11], std::floor(hw), std::floor(hh) };
	l.apply.draw(cmd, l.applyPass, l.applyPipe, l.outFb, w, h,
		{ { l.nearest, l.made.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL }, { l.nearest, cview->m_textureImageView, tex->GetDefaultLayout() } }, more);
	const VkImage to = tex->GetImageObj()->m_image;
	change_layout(cmd, to, tex->GetDefaultLayout(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, color->firstMip, color->firstSlice);
	VkImageCopy region{};
	region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
	region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, (uint32)color->firstMip, (uint32)color->firstSlice, 1 };
	region.extent = { (uint32)w, (uint32)h, 1 };
	vkCmdCopyImage(cmd, l.out.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
	change_layout(cmd, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, tex->GetDefaultLayout(), color->firstMip, color->firstSlice);
	dview->flagForCurrentCommandBuffer();
	cview->flagForCurrentCommandBuffer();
	dtex->GetImageObj()->flagForCurrentCommandBuffer();
	tex->GetImageObj()->flagForCurrentCommandBuffer();
	static float last[3]{};
	static uint32 told = 0;
	if (g_sheikahContact && told < 12 && std::abs(last[0] - cam.sun[0]) + std::abs(last[1] - cam.sun[1]) + std::abs(last[2] - cam.sun[2]) > 0.05f)
		memcpy(last, cam.sun, sizeof last), told++;
	else if (told)
		return true;
	else
		told++;
		logf("light: %dx%d, sun %s %.2f %.2f %.2f", (int)hw, (int)hh, cam.haveSun ? "at" : "not found", cam.sun[0], cam.sun[1], cam.sun[2]);
	return true;
}
