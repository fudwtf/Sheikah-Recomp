#include "matrix.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/VulkanRenderer.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/LatteTextureViewVk.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/LatteTextureVk.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/RendererShaderVk.h"
#include "Cafe/HW/Latte/Core/Latte.h"
#include "Cafe/HW/Latte/Core/LatteShader.h"
#include "Cafe/HW/Latte/ISA/RegDefines.h"
#include "Cafe/HW/MMU/MMU.h"

#include "camera.h"
#include "color.h"
#include "vendor.h"
#include "gen.h"
#include "dynamic.h"
#include "scene.h"
#include "core/bridge.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

using namespace sheikah_vk;

int g_sheikahTAA = 0;
bool sheikah_upscale_wants();
bool sheikah_upscale(VkCommandBuffer cmd, LatteTextureView* color, LatteTextureView* scene);
uint32 g_sheikahPresents = 0;
extern VkCommandBuffer g_sheikahViewportOf;
extern VkViewport g_sheikahViewport;
int g_sheikahFullW = 0, g_sheikahFullH = 0, g_sheikahLodBias = 0;

namespace
{
	constexpr uint64 kFxaaHash = 0xf14bb57cd5c9cb77ull;
	constexpr uint32 kScanBytes = 4096;
	constexpr uint32 kCameraBlocks = 64;
	struct CameraRows
	{
		uint32 at[4], w[4];
	};
	constexpr CameraRows kSceneRows = { { 48, 64, 112, 128 }, { 96, 96, 160, 160 } };
	constexpr CameraRows kEffectRows = { { 128, 144, 64, 80 }, { 176, 176, 112, 112 } };
	constexpr uint32 kEffectBlock = 320;

	const char* kFragment = R"(
layout(set = 0, binding = 0) uniform sampler2D curTex;
layout(set = 0, binding = 1) uniform sampler2D histTex;
layout(set = 0, binding = 2) uniform sampler2D depthTex;
layout(set = 0, binding = 3) uniform sampler2D motionTex;
layout(push_constant) uniform P { mat4 reproj; vec4 jit; vec4 inSize; vec4 outSize; vec4 lens; } pc;
layout(location = 0) out vec4 oHist;
layout(location = 1) out vec4 oOut;

vec3 toY(vec3 c) { return vec3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b, -0.25 * c.r + 0.5 * c.g - 0.25 * c.b); }
vec3 fromY(vec3 y) { return vec3(y.x + y.y - y.z, y.x + y.z, y.x - y.y - y.z); }

vec3 history(vec2 uv)
{
	vec2 pos = uv * pc.outSize.xy;
	vec2 c = floor(pos - 0.5) + 0.5;
	vec2 f = pos - c;
	vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
	vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
	vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
	vec2 w3 = f * f * (-0.5 + 0.5 * f);
	vec2 w12 = w1 + w2;
	vec2 t12 = (c + w2 / w12) * pc.outSize.zw;
	vec2 t0 = (c - 1.0) * pc.outSize.zw;
	vec2 t3 = (c + 2.0) * pc.outSize.zw;
	vec3 r = textureLod(histTex, vec2(t12.x, t0.y), 0.0).rgb * (w12.x * w0.y)
		+ textureLod(histTex, vec2(t0.x, t12.y), 0.0).rgb * (w0.x * w12.y)
		+ textureLod(histTex, t12, 0.0).rgb * (w12.x * w12.y)
		+ textureLod(histTex, vec2(t3.x, t12.y), 0.0).rgb * (w3.x * w12.y)
		+ textureLod(histTex, vec2(t12.x, t3.y), 0.0).rgb * (w12.x * w3.y);
	float ws = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
	return max(r / ws, vec3(0.0));
}

vec3 clipBox(vec3 lo, vec3 hi, vec3 h)
{
	vec3 c = 0.5 * (hi + lo);
	vec3 e = 0.5 * (hi - lo) + 1e-5;
	vec3 v = h - c;
	vec3 u = abs(v / e);
	float m = max(u.x, max(u.y, u.z));
	return m > 1.0 ? c + v / m : h;
}

const vec2 at[9] = vec2[](vec2(0.0), vec2(1.5, 0.5), vec2(-1.5, -0.5), vec2(-0.5, 1.5), vec2(0.5, -1.5), vec2(4.0, 3.0), vec2(-3.0, 4.0), vec2(3.0, -4.0), vec2(-4.0, -3.0));

float lin(float d)
{
	float k = d * 2.0 - 1.0 + pc.lens.x;
	return k < -1e-6 ? min(pc.lens.y / k, 60000.0) : 60000.0;
}

bool other(vec2 uv, float z)
{
	float r = textureLod(histTex, uv, 0.0).a / z;
	return r < 0.85 || r > 1.18;
}

float mismatch(vec2 uv, vec2 vel, float want[9])
{
	float s = 0.0;
	for (int i = 0; i < 9; i++)
		s += abs(toY(textureLod(histTex, uv + vel + at[i] * pc.inSize.zw, 0.0).rgb).x - want[i]);
	return s;
}

void main()
{
	vec2 uv = gl_FragCoord.xy * pc.outSize.zw;
	vec2 pos = uv * pc.inSize.xy;
	ivec2 last = ivec2(pc.inSize.xy) - 1;
	ivec2 ip = clamp(ivec2(floor(pos + pc.jit.xy)), ivec2(0), last);
#if UPSCALE == 0
	ip = ivec2(gl_FragCoord.xy);
#endif
	vec4 cur = texelFetch(curTex, ip, 0);
	vec3 m1 = vec3(0.0), m2 = vec3(0.0), lo = vec3(1e9), hi = vec3(-1e9);
	vec3 sum = vec3(0.0), soft = vec3(0.0);
	float wsum = 0.0, softSum = 0.0, near = 0.0;
	float dmin = 2.0;
	ivec2 dp = ip;
	for (int y = -1; y <= 1; y++)
		for (int x = -1; x <= 1; x++)
		{
			ivec2 q = clamp(ip + ivec2(x, y), ivec2(0), last);
			vec3 c = toY(texelFetch(curTex, q, 0).rgb);
			m1 += c;
			m2 += c * c;
			lo = min(lo, c);
			hi = max(hi, c);
#if UPSCALE == 1
			vec2 far = vec2(q) + 0.5 - pc.jit.xy - pos;
			vec2 off = far * pc.outSize.xy * pc.inSize.zw;
			float w2 = exp(-dot(far, far) * 2.0);
			soft += c * w2;
			softSum += w2;
			float w = exp(-dot(off, off) * 1.1);
			sum += c * w;
			wsum += w;
			near = max(near, w);
#endif
			float d = texelFetch(depthTex, q, 0).r;
#if MOTION == 1
			if (q == ip)
#else
			if (d < dmin)
#endif
			{
				dmin = d;
				dp = q;
			}
		}
	vec3 mu = m1 / 9.0;
	vec3 sig = sqrt(max(m2 / 9.0 - mu * mu, vec3(0.0)));

	vec2 uvu = (vec2(dp) + 0.5 - pc.jit.xy) * pc.inSize.zw;
	vec4 clip = pc.reproj * vec4(uvu.x * 2.0 - 1.0, 1.0 - uvu.y * 2.0, dmin * 2.0 - 1.0, 1.0);
	vec2 prev = vec2(clip.x / clip.w * 0.5 + 0.5, 0.5 - clip.y / clip.w * 0.5);
	vec2 vel = prev - uvu;
	bool behind = !(clip.w > 1e-6);
	float own = 0.0, doubt = 0.0;
	float z = lin(dmin);
	if (pc.jit.w > 0.5)
	{
		ivec2 grid = textureSize(motionTex, 0) - 1;
		vec2 bp = pos / 8.0 - 0.5;
		ivec2 b0 = ivec2(floor(bp));
		vec2 cand[4];
		bool any1 = false;
		for (int i = 0; i < 4; i++)
		{
			vec4 m = texelFetch(motionTex, clamp(b0 + ivec2(i & 1, i >> 1), ivec2(0), grid), 0);
			cand[i] = m.xy * pc.inSize.zw;
			any1 = any1 || m.w > 0.4;
		}
		if (any1)
		{
					float want[9];
			for (int i = 0; i < 9; i++)
				want[i] = toY(textureLod(curTex, (pos + pc.jit.xy + at[i]) * pc.inSize.zw, 0.0).rgb).x;
			bool stale = other(uv + vel, clip.w * z);
			float left = mismatch(uv, vel, want) + (stale ? 1.0 : 0.0);
			float best = left * 0.8 - 0.03;
			for (int i = 0; i < 4; i++)
			{
				bool wrong = other(uv + cand[i], z);
				float k = mismatch(uv, cand[i], want) + (wrong ? 1.0 : 0.0);
				if (k < best)
				{
					best = left = k;
					vel = cand[i];
					stale = wrong;
					behind = false;
					own = 1.0;
				}
			}
			doubt = stale ? 0.9 : clamp(left * 0.8 - 0.12, 0.0, 0.7);
		}
	}
	vec2 huv = uv + vel;

	float calm = 0.0;
#if UPSCALE == 0 && MOTION == 0
	calm = clamp(1.0 - length(vel * pc.outSize.xy) * 2.0, 0.0, 1.0) * smoothstep(20.0, 80.0, z);
#endif
	float reach = mix(1.25, 3.0, calm);
	lo = max(lo, mu - reach * sig);
	hi = min(hi, mu + reach * sig);
	float a = max(pc.jit.z * mix(1.0, 1.5 * exp(-dot(pc.jit.xy, pc.jit.xy) * 6.0), calm), doubt);
	vec3 cy = toY(cur.rgb);
#if UPSCALE == 1
	cy = clamp(sum / max(wsum, 1e-4), lo, hi);
	a *= mix(0.25, 1.4, near);
#endif
	if (behind || any(lessThan(huv, vec2(0.0))) || any(greaterThan(huv, vec2(1.0))) || pc.jit.z > 0.99)
		a = 1.0;
	vec3 hraw = history(huv);
	vec3 h = clipBox(lo, hi, toY(hraw));
#if UPSCALE == 1
	float lost = a > 0.99 ? 1.0 : clamp(max(distance(toY(hraw), h) * 6.0 - 0.1, doubt * 1.5), 0.0, 1.0);
	a = max(a, 0.5 * lost);
	cy = mix(cy, soft / softSum, lost);
#endif
	float wc = a / (1.0 + cy.x), wh = (1.0 - a) / (1.0 + h.x);
	vec3 o = fromY((cy * wc + h * wh) / (wc + wh));
	vec3 shown = o;
#if DEBUG == 1
	vec2 v = vel * pc.outSize.xy;
	shown = vec3(0.5 + v.x * 0.05, 0.5 + v.y * 0.05, a < 1.0 ? 0.5 : 0.0);
#elif DEBUG == 2
	shown = a < 1.0 ? hraw : vec3(1.0, 0.0, 1.0);
#elif DEBUG == 3
	if (gl_FragCoord.x < pc.outSize.x * 0.5)
		shown = cur.rgb;
#elif DEBUG == 4
	shown = mix(vec3(o.g * 0.5), vec3(1.0, 0.2, 0.1), own * 0.6);
#endif
	oHist = vec4(o, z);
#if MOTION == 1
	oOut = vec4(behind ? vec2(0.0) : vel * pc.inSize.xy, 0.0, 0.0);
#else
	oOut = vec4(shown, cur.a);
#endif
}
)";

	struct CamHit
	{
		VkImage depthImage;
		LatteTextureView* depthView;
		uint32 camAddr;
		uint32 count;
		float block[48];
	};

	struct State
	{
		bool failed = false;
		bool ready = false;
		VkSampler linear = VK_NULL_HANDLE, nearest = VK_NULL_HANDLE;
		Layout layout;
		VkShaderModule vs = VK_NULL_HANDLE, fs[3]{};
		int debug = 0;

		uint32 inW = 0, inH = 0, width = 0, height = 0;
		VkFormat outFormat = VK_FORMAT_UNDEFINED;
		VkRenderPass pass = VK_NULL_HANDLE;
		VkPipeline pipe = VK_NULL_HANDLE;
		Image hist[2], out, full, plain;
		int vendor = 0;
		std::chrono::steady_clock::time_point last;
		VkFramebuffer fb[2]{};
		int cur = 0;
		bool histValid = false;

		struct Known
		{
			uint32 addr, frame;
			sint32 off;
		} known[4096]{};
		uint32 scanFrame = 1;
		LatteDecompilerShader* rowsVs = nullptr;
		uint32 rowsCam = 0;
		uint32 mainCam = 0, mainCamDraws = 0;
		float shiftX = 0.0f, shiftY = 0.0f;
		struct Rows
		{
			LatteDecompilerShader* vs;
			uint64 hash;
			uint32 index, off;
			const CameraRows* layout;
			sint16 at[4];
		} rows[1024]{};
		struct Block
		{
			uint32 addr;
			float shiftX, shiftY;
			uint8 camera[192];
		} blocks[kCameraBlocks]{};
		uint32 blockFrame = 0, blockPresent = 0, blockCount = 0;
		CamHit* lastHit = nullptr;
		uint32 sunFrame = 0;
		float sun[3]{};
		std::vector<CamHit> hits;
		VkImage mainDepth = VK_NULL_HANDLE;
		uint32 phase = 0, phases = 8;
		float jx = 0.0f, jy = 0.0f;
		uint32 lastResolve = 0;
		bool resolvedOnce = false;
		bool viewValid = false;
		double prevVP[16]{};
		double prevBack[3]{};
		bool loggedMismatch = false;
	} s;

	uint32 rd(uint32 addr) { return *(uint32*)(memory_base + addr); }
	float rdf(uint32 addr)
	{
		uint32 v = rd(addr);
		float f;
		memcpy(&f, &v, 4);
		return f;
	}

	float halton(uint32 i, uint32 b)
	{
		float f = 1.0f, r = 0.0f;
		while (i > 0)
		{
			f /= (float)b;
			r += f * (float)(i % b);
			i /= b;
		}
		return r;
	}

	bool close_to(float a, float b, float eps) { return std::fabs(a - b) <= eps; }

	bool is_camera(const float* q)
	{
		for (int i = 0; i < 12; i++)
			if (!std::isfinite(q[i]))
				return false;
		for (int r = 0; r < 3; r++)
			if (!close_to(q[r * 4] * q[r * 4] + q[r * 4 + 1] * q[r * 4 + 1] + q[r * 4 + 2] * q[r * 4 + 2], 1.0f, 2e-3f))
				return false;
		if (!close_to(q[0] * q[4] + q[1] * q[5] + q[2] * q[6], 0.0f, 2e-3f) || !close_to(q[0] * q[8] + q[1] * q[9] + q[2] * q[10], 0.0f, 2e-3f) ||
			!close_to(q[4] * q[8] + q[5] * q[9] + q[6] * q[10], 0.0f, 2e-3f))
			return false;
		const float* p = q + 28;
		return p[0] > 0.05f && p[0] < 50.0f && p[5] > 0.05f && p[5] < 50.0f && p[1] == 0.0f && p[3] == 0.0f && p[4] == 0.0f &&
			p[7] == 0.0f && p[8] == 0.0f && p[9] == 0.0f && p[12] == 0.0f && p[13] == 0.0f && p[15] == 0.0f && p[14] == -1.0f &&
			p[10] < -0.9f && p[10] > -1.1f && p[11] < 0.0f;
	}

	sint32 scan_ubo(uint32 addr, uint32 size)
	{
		const uint32 limit = std::min(size, kScanBytes);
		for (uint32 off = 0; off + 176 <= limit; off += 16)
		{
			const uint32 a = addr + off;
			if (rd(a + 168) != 0xBF800000u || rd(a + 172) != 0)
				continue;
			float q[44];
			for (int i = 0; i < 44; i++)
				q[i] = rdf(a + i * 4);
			if (is_camera(q))
				return (sint32)off;
		}
		return -1;
	}

	bool find_camera(LatteDecompilerShader* vs, uint32& index, uint32& block, uint32& off)
	{
		for (const auto& buf : vs->list_quickBufferList)
		{
			const uint32 reg = mmSQ_VTX_UNIFORM_BLOCK_START + buf.index * 7;
			const uint32 addr = LatteGPUState.contextRegister[reg];
			if (addr < 0x10000000u || addr >= g_mem2_end)
				continue;
			const uint32 size = LatteGPUState.contextRegister[reg + 1] + 1;
			State::Known& k = s.known[(addr >> 8 ^ addr >> 20) & 4095];
			if (k.addr != addr || k.frame != s.scanFrame)
				k = { addr, s.scanFrame, scan_ubo(addr, size) };
			if (k.off >= 0)
			{
				index = buf.index;
				block = addr;
				off = k.off;
				return true;
			}
		}
		return false;
	}

	void jittered_row(uint32 camAddr, const CameraRows& rows, int row, float* out)
	{
		const float by = row & 1 ? s.shiftY : s.shiftX;
		for (uint32 i = 0; i < 16; i += 4)
			out[i / 4] = rdf(camAddr + rows.at[row] + i) + by * rdf(camAddr + rows.w[row] + i);
	}

	bool find_effect_camera(LatteDecompilerShader* vs, uint32& index, uint32& block)
	{
		if (!s.mainCam)
			return false;
		for (const auto& buf : vs->list_quickBufferList)
		{
			const uint32 reg = mmSQ_VTX_UNIFORM_BLOCK_START + buf.index * 7;
			const uint32 addr = LatteGPUState.contextRegister[reg];
			if (LatteGPUState.contextRegister[reg + 1] + 1 != kEffectBlock || addr < 0x10000000u || addr >= g_mem2_end)
				continue;
			if (memcmp(memory_base + addr + 64, memory_base + s.mainCam + 112, 64) != 0 || memcmp(memory_base + addr + 128, memory_base + s.mainCam + 48, 48) != 0)
				continue;
			index = buf.index;
			block = addr;
			return true;
		}
		return false;
	}

	void find_sun(LatteDecompilerShader* vs)
	{
		for (const auto& buf : vs->list_quickBufferList)
		{
			const uint32 reg = mmSQ_VTX_UNIFORM_BLOCK_START + buf.index * 7;
			const uint32 addr = LatteGPUState.contextRegister[reg];
			if (addr < 0x10000000u || addr >= g_mem2_end)
				continue;
			const uint32 limit = std::min(LatteGPUState.contextRegister[reg + 1] + 1, kScanBytes);
			for (uint32 off = 0; off + 176 <= limit; off += 16)
			{
				const uint32 a = addr + off;
				if (rd(a + 168) != 0 || rd(a + 172) != 0x3F800000u || rd(a + 160) != 0 || rd(a + 164) != 0)
					continue;
				float q[12];
				bool good = true;
				for (int i = 0; i < 12; i++)
				{
					q[i] = rdf(a + i * 4);
					good = good && std::isfinite(q[i]);
				}
				for (int r = 0; r < 3 && good; r++)
					good = close_to(q[r * 4] * q[r * 4] + q[r * 4 + 1] * q[r * 4 + 1] + q[r * 4 + 2] * q[r * 4 + 2], 1.0f, 2e-3f);
				if (!good || !close_to(q[0] * q[8] + q[1] * q[9] + q[2] * q[10], 0.0f, 2e-3f))
					continue;
				for (int i = 0; i < 3; i++)
					s.sun[i] = q[8 + i];
				s.sunFrame = s.scanFrame;
				return;
			}
		}
	}

	void tally(VkImage img, LatteTextureView* view, uint32 camAddr)
	{
		if (s.lastHit && s.lastHit->depthImage == img && s.lastHit->camAddr == camAddr)
		{
			s.lastHit->count++;
			if (img == s.mainDepth && s.lastHit->count > s.mainCamDraws)
				s.mainCam = camAddr, s.mainCamDraws = s.lastHit->count;
			s.lastHit->depthView = view;
			return;
		}
		for (auto& h : s.hits)
		{
			if (h.depthImage == img && h.camAddr == camAddr)
			{
				h.count++;
				h.depthView = view;
				s.lastHit = &h;
				return;
			}
		}
		if (s.hits.size() >= 64)
			return;
		CamHit h{ img, view, camAddr, 1 };
		for (int i = 0; i < 44; i++)
			h.block[i] = rdf(camAddr + i * 4);
		s.lastHit = nullptr;
		s.hits.push_back(h);
	}

	bool jitter_active()
	{
		return g_sheikahTAA && !s.failed && s.mainDepth != VK_NULL_HANDLE && g_sheikahPresents - s.lastResolve <= 2;
	}

	void next_jitter()
	{
		s.phase = (s.phase + 1) % s.phases;
		s.jx = halton(s.phase + 1, 2) - 0.5f;
		s.jy = halton(s.phase + 1, 3) - 0.5f;
	}

	bool init()
	{
		if (const char* e = getenv("SHEIKAH_TAA_DEBUG"))
			s.debug = atoi(e);
		s.linear = make_sampler(VK_FILTER_LINEAR);
		s.nearest = make_sampler(VK_FILTER_NEAREST);
		s.vs = compile(RendererShader::ShaderType::kVertex, kVertex);
		for (int i = 0; i < 3; i++)
			s.fs[i] = compile(RendererShader::ShaderType::kFragment, "#version 450\n#define DEBUG " + std::to_string(s.debug) + "\n#define UPSCALE " +
				std::to_string(i == 1) + "\n#define MOTION " + std::to_string(i == 2) + "\n" + kFragment);
		if (!s.vs || !s.fs[0] || !s.fs[1] || !s.fs[2] || !s.layout.make(4, 128))
		{
			logf("taa: shader compilation failed, TAA is unavailable");
			return false;
		}
		logf("taa: ready");
		return true;
	}

	void release_targets()
	{
		for (auto& f : s.fb)
			if (f)
				vkDestroyFramebuffer(device(), f, nullptr), f = VK_NULL_HANDLE;
		for (auto& h : s.hist)
			destroy(h);
		destroy(s.out);
		destroy(s.full);
		destroy(s.plain);
		sheikah_vendor_stop();
		if (s.pipe)
			vkDestroyPipeline(device(), s.pipe, nullptr), s.pipe = VK_NULL_HANDLE;
		if (s.pass)
			vkDestroyRenderPass(device(), s.pass, nullptr), s.pass = VK_NULL_HANDLE;
	}

	bool resize(VkCommandBuffer cmd, uint32 inW, uint32 inH, uint32 w, uint32 h, VkFormat outFormat)
	{
		vkDeviceWaitIdle(device());
		release_targets();
		s.inW = inW;
		s.inH = inH;
		s.width = w;
		s.height = h;
		s.outFormat = outFormat;
		s.histValid = false;
		const float ratio = (float)h / inH;
		s.phases = std::clamp((uint32)std::lround(8 * ratio * ratio), 8u, 32u);
		const VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
		const VkFormat wide = VK_FORMAT_R16G16B16A16_SFLOAT;
		s.vendor = sheikah_vendor_start(cmd, inW, inH, w, h) ? g_sheikahVendor : 0;
		if (s.vendor)
		{
			if (!make_image(s.full, w, h, wide, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
				VK_IMAGE_USAGE_TRANSFER_DST_BIT))
				return false;
			change_layout(cmd, s.full.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
			w = inW;
			h = inH;
			outFormat = VK_FORMAT_R16G16_SFLOAT;
		}
		if (!make_image(s.hist[0], w, h, wide, usage) || !make_image(s.hist[1], w, h, wide, usage) ||
			!make_image(s.out, w, h, outFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (s.vendor ? VK_IMAGE_USAGE_SAMPLED_BIT : VK_IMAGE_USAGE_TRANSFER_SRC_BIT)))
			return false;
		s.pass = make_pass({ wide, outFormat }, VK_IMAGE_LAYOUT_GENERAL);
		s.pipe = s.pass ? make_pipeline(s.pass, s.layout.pipe, s.vs, s.fs[s.vendor ? 2 : inW != w || inH != h], 2) : VK_NULL_HANDLE;
		if (!s.pipe)
			return false;
		for (int i = 0; i < 2; i++)
			if (!(s.fb[i] = make_framebuffer(s.pass, { s.hist[i].view, s.out.view }, w, h)))
				return false;
		logf("taa: %ux%u to %ux%u, format %d%s", inW, inH, s.width, s.height, (int)s.outFormat, s.vendor == kVendorDlss ? ", with DLSS" : s.vendor == kVendorFsr ? ", with FSR 3" : s.vendor ? ", with XeSS" : "");
		return true;
	}

	void reset_frame()
	{
		s.hits.clear();
		s.lastHit = nullptr;
		s.scanFrame++;
		s.rowsVs = nullptr;
		s.mainCam = s.mainCamDraws = 0;
	}
}

static const CameraRows* rows_wanted(LatteDecompilerShader* vs, LatteTextureView* depth, const VkViewport& vp, uint32& index, uint32& block, uint32& off)
{
	s.rowsVs = nullptr;
	if (!jitter_active() || LatteSHRC_GetActiveGeometryShader())
		return nullptr;
	if (!find_camera(vs, index, block, off))
	{
		off = 0;
		return find_effect_camera(vs, index, block) ? &kEffectRows : nullptr;
	}
	if (!depth || static_cast<LatteTextureVk*>(depth->baseTexture)->GetImageObj()->m_image != s.mainDepth)
		return block + off == s.mainCam ? &kSceneRows : nullptr;
	s.shiftX = 2.0f * s.jx / vp.width;
	s.shiftY = 2.0f * s.jy / vp.height;
	return &kSceneRows;
}

void sheikah_taa_rows(LatteDecompilerShader* vs, LatteTextureView* depth, const VkViewport& vp, float* uniforms)
{
	uint32 index, block, off;
	const CameraRows* layout = rows_wanted(vs, depth, vp, index, block, off);
	if (!layout)
		return;
	State::Rows& r = s.rows[((uintptr_t)vs >> 6 ^ (uintptr_t)vs >> 16) & 1023];
	if (r.vs != vs || r.hash != vs->baseHash || r.index != index || r.off != off || r.layout != layout)
	{
		r = { vs, vs->baseHash, index, off, layout, { -1, -1, -1, -1 } };
		for (const auto& group : vs->list_remappedUniformEntries_bufferGroups)
			if (group.bufferId == index)
				for (const auto& e : group.entries)
					for (int i = 0; i < 4; i++)
						if (e.indexOffset == off + layout->at[i])
							r.at[i] = (sint16)(e.mappedIndexOffset / 4);
	}
	bool any = false;
	for (int i = 0; i < 4; i++)
	{
		if (r.at[i] < 0)
			continue;
		jittered_row(block + off, *layout, i, uniforms + r.at[i]);
		any = true;
	}
	if (any)
		s.rowsVs = vs, s.rowsCam = layout == &kSceneRows ? block + off : 0;
}

bool sheikah_taa_block(VulkanRenderer* renderer, LatteDecompilerShader* vs, LatteTextureView* depth, const VkViewport& vp, uint32& index, uint32& offset)
{
	uint32 block, off;
	const CameraRows* layout = rows_wanted(vs, depth, vp, index, block, off);
	if (!layout)
		return false;
	const uint32 size = LatteGPUState.contextRegister[mmSQ_VTX_UNIFORM_BLOCK_START + index * 7 + 1] + 1;
	if (size > SHEIKAH_CAMERA_BLOCK_SIZE)
		return false;
	if (s.blockFrame != s.scanFrame || s.blockPresent != g_sheikahPresents)
		s.blockFrame = s.scanFrame, s.blockPresent = g_sheikahPresents, s.blockCount = 0;
	uint32 i = 0;
	while (i < s.blockCount && s.blocks[i].addr != block)
		i++;
	if (i == kCameraBlocks)
		return false;
	offset = g_sheikahCameraBlocks + i * SHEIKAH_CAMERA_BLOCK_SIZE;
	State::Block& b = s.blocks[i];
	const uint8* camera = memory_base + block + off;
	if (i == s.blockCount || b.shiftX != s.shiftX || b.shiftY != s.shiftY || memcmp(b.camera, camera, sizeof b.camera) != 0)
	{
		s.blockCount = std::max(s.blockCount, i + 1);
		b.addr = block;
		b.shiftX = s.shiftX;
		b.shiftY = s.shiftY;
		memcpy(b.camera, camera, sizeof b.camera);
		alignas(16) uint8 copy[SHEIKAH_CAMERA_BLOCK_SIZE];
		memcpy(copy, memory_base + block, size);
		for (int row = 0; row < 4; row++)
			jittered_row(block + off, *layout, row, (float*)(copy + off + layout->at[row]));
		renderer->bufferCache_upload(copy, (size + 15) & ~15u, offset);
	}
	s.rowsVs = vs, s.rowsCam = layout == &kSceneRows ? block + off : 0;
	return true;
}

static bool wants_jitter(LatteDecompilerShader* vs, LatteTextureView* depth)
{
	if (!(g_sheikahTAA || g_sheikahGen || g_sheikahAO || g_sheikahContact) || s.failed || !vs || !depth)
		return false;
	if (g_sheikahContact && s.sunFrame != s.scanFrame && depth->baseTexture->width == 768 && depth->baseTexture->height == 720)
	{
		find_sun(vs);
		return false;
	}
	uint32 camAddr = s.rowsCam;
	if (s.rowsVs == vs && !camAddr)
		return false;
	if (s.rowsVs != vs)
	{
		uint32 index, block, off;
		if (!find_camera(vs, index, block, off))
			return false;
		camAddr = block + off;
	}
	VkImage img = static_cast<LatteTextureVk*>(depth->baseTexture)->GetImageObj()->m_image;
	tally(img, depth, camAddr);
	return img == s.mainDepth && jitter_active();
}

void sheikah_taa_jitter(VkCommandBuffer cmd, LatteDecompilerShader* vs, LatteTextureView* depth, const VkViewport& vp)
{
	static bool moved = false;
	const bool move = wants_jitter(vs, depth) && s.rowsVs != vs;
	if (!move && !moved)
		return;
	VkViewport j = vp;
	if (move)
	{
		j.x += s.jx;
		j.y += s.jy;
	}
	moved = move;
	if (g_sheikahViewportOf != cmd || memcmp(&g_sheikahViewport, &j, sizeof j) != 0)
		vkCmdSetViewport(cmd, 0, 1, &j);
}

namespace
{
	LatteTexture* s_hudTarget = nullptr;
	uint32 s_hudFrame = 0;
}
std::atomic<bool> g_sheikahHideHud{false};

bool sheikah_hud_hidden(LatteTextureView* color)
{
	return g_sheikahHideHud.load(std::memory_order_relaxed) && color && color->baseTexture == s_hudTarget && s_hudFrame == g_sheikahPresents;
}

bool sheikah_hud_starts(uint64 psHash, LatteTextureView* color)
{
	if (psHash != kFxaaHash || !color)
		return false;
	s_hudTarget = color->baseTexture;
	s_hudFrame = g_sheikahPresents;
	return true;
}

namespace
{
	uint32 s_fullAddr = 0;
	std::vector<LatteTexture*> s_renew;
	constexpr uint32 kFinalFormat = 0x19;
}

bool sheikah_full_size(uint32 addr, uint32 format, uint32 width, uint32 height, sint32& w, sint32& h)
{
	if (!g_sheikahFullW || addr != s_fullAddr || format != kFinalFormat || width != 1280 || height != 720)
		return false;
	w = g_sheikahFullW;
	h = g_sheikahFullH;
	return true;
}

void sheikah_texture_renew(LatteTexture* tex)
{
	if (std::find(s_renew.begin(), s_renew.end(), tex) == s_renew.end())
		s_renew.push_back(tex);
}

void sheikah_final_picture(LatteTexture* tex)
{
	if (!g_sheikahFullW || s_fullAddr || (uint32)tex->format != kFinalFormat || tex->width != 1280 || tex->height != 720)
		return;
	s_fullAddr = tex->physAddress;
	logf("upscale: final picture at %08X", s_fullAddr);
	sheikah_texture_renew(tex);
}

void LatteTexture_GatherTextureRelations(LatteTexture* texture);

bool sheikah_keep_picture(LatteTexture* tex)
{
	if (tex->isDepth || !tex->isUpdatedOnGPU || tex->mipLevels != 1 || tex->depth != 1 || Latte::IsCompressedFormat(tex->format) || (uint32)tex->format & 0x100)
		return false;
	LatteTexture* const now = LatteTexture_CreateTexture(tex->dim, tex->physAddress, tex->physMipAddress, tex->format, tex->width, tex->height, tex->depth, tex->pitch, tex->mipLevels, tex->swizzle, tex->tileMode, tex->isDepth)->baseTexture;
	VulkanRenderer::GetInstance()->texture_stretch(tex, now);
	const uint64 drawn = tex->sliceMipInfo[0].lastDynamicUpdate;
	LatteTexture_Delete(tex);
	LatteTexture_GatherTextureRelations(now);
	LatteTexture_TrackTextureGPUWrite(now, 0, 0, drawn);
	return true;
}

void sheikah_sharper_frame();
void sheikah_frame_rates(double& fps, double& made);

void sheikah_after_present()
{
	double fps, made;
	sheikah_frame_rates(fps, made);
	sheikah_dynamic_present(fps, made);
	sheikah_sharper_frame();
	for (LatteTexture* t : std::exchange(s_renew, {}))
		LatteTexture_Delete(t);
}

void sheikah_view_gone(LatteTextureView* view)
{
	s.lastHit = nullptr;
	std::erase_if(s.hits, [&](const CamHit& h) { return h.depthView == view; });
}

void sheikah_texture_gone(LatteTexture* tex)
{
	std::erase(s_renew, tex);
	if (s_hudTarget == tex)
		s_hudTarget = nullptr;
}

void sheikah_taa_forget_scene()
{
	s_hudTarget = nullptr;
	reset_frame();
}

static const CamHit* scene_hit()
{
	const CamHit* best = nullptr;
	for (auto& h : s.hits)
		if ((!best || h.count > best->count) && h.depthView->baseTexture->width == 1280 && h.depthView->baseTexture->height == 720)
			best = &h;
	return best;
}

bool sheikah_scene_camera(SheikahCamera& out)
{
	const CamHit* best = scene_hit();
	if (!best)
		return false;
	out.depth = best->depthView;
	memcpy(out.block, best->block, sizeof out.block);
	out.haveSun = s.sunFrame == s.scanFrame;
	memcpy(out.sun, s.sun, sizeof out.sun);
	return true;
}

bool sheikah_taa_wants(uint64 psHash)
{
	if (!(g_sheikahTAA || g_sheikahGen) && (g_sheikahAO || g_sheikahContact) && psHash == kFxaaHash)
		reset_frame();
	return ((g_sheikahTAA || g_sheikahGen) && !s.failed || sheikah_upscale_wants()) && psHash == kFxaaHash;
}

static void want_full_size(LatteTextureView* color)
{
	sint32 w, h;
	color->baseTexture->GetEffectiveSize(w, h, color->firstMip);
	if (!g_sheikahFullW || (w == g_sheikahFullW && h == g_sheikahFullH) || (uint32)color->baseTexture->format != kFinalFormat)
		return;
	if (s_fullAddr != color->baseTexture->physAddress)
		logf("upscale: final picture at %08X is %dx%d, making it %dx%d", color->baseTexture->physAddress, w, h, g_sheikahFullW, g_sheikahFullH);
	s_fullAddr = color->baseTexture->physAddress;
	sheikah_texture_renew(color->baseTexture);
}

static bool follow_motion(VkCommandBuffer cmd, LatteTextureView* color, LatteTextureView* scene);

bool sheikah_taa_resolve(VkCommandBuffer cmd, LatteTextureView* color, LatteTextureView* scene)
{
	bool drawn = false;
	if (color && scene && sheikah_upscale_wants())
	{
		want_full_size(color);
		drawn = sheikah_upscale(cmd, color, scene);
	}
	return ((g_sheikahTAA || g_sheikahGen) && !s.failed && follow_motion(cmd, color, scene)) || drawn;
}

static bool follow_motion(VkCommandBuffer cmd, LatteTextureView* color, LatteTextureView* scene)
{
	const float usedJx = jitter_active() ? s.jx : 0.0f, usedJy = jitter_active() ? s.jy : 0.0f;
	const bool gap = !s.resolvedOnce || g_sheikahPresents - s.lastResolve > 3;
	s.lastResolve = g_sheikahPresents;
	s.resolvedOnce = true;

	const CamHit* best = scene_hit();
	const VkImage sceneDepth = best ? best->depthImage : VK_NULL_HANDLE;
	if (sceneDepth != s.mainDepth && sceneDepth)
		logf("taa: scene depth buffer changed, %u camera draws", best->count);
	s.mainDepth = sceneDepth;
	next_jitter();
	if (!best || !color || !scene)
	{
		s.viewValid = false;
		s.histValid = false;
		reset_frame();
		return false;
	}

	auto size_of = [](LatteTextureView* v) {
		sint32 w, h;
		v->baseTexture->GetEffectiveSize(w, h, v->firstMip);
		return std::pair<uint32, uint32>(w, h);
	};
	const auto [outW, outH] = size_of(color);
	want_full_size(color);
	const auto [w, h] = size_of(scene);
	const auto [dw, dh] = size_of(best->depthView);
	if (w != dw || h != dh)
	{
		if (!s.loggedMismatch)
			logf("taa: scene colour %ux%u does not match depth %ux%u, skipping", w, h, dw, dh);
		s.loggedMismatch = true;
		s.viewValid = false;
		s.histValid = false;
		reset_frame();
		return false;
	}
	if (!s.ready)
	{
		if (!init())
		{
			s.failed = true;
			reset_frame();
			return false;
		}
		s.ready = true;
	}
	auto* rtex = static_cast<LatteTextureVk*>(color->baseTexture);
	auto* ctex = static_cast<LatteTextureVk*>(scene->baseTexture);
	auto* dtex = static_cast<LatteTextureVk*>(best->depthView->baseTexture);
	const VkFormat outFormat = rtex->GetFormat();
	if (g_sheikahTAA && scene_whole() && s.inW && w != s.inW)
	{
		s.viewValid = false;
		s.histValid = false;
		reset_frame();
		return false;
	}
	if (g_sheikahTAA && (w != s.inW || h != s.inH || outW != s.width || outH != s.height || outFormat != s.outFormat ||
		s.vendor != (sheikah_vendor_ready() ? g_sheikahVendor : 0) || (s.vendor == kVendorDlss && sheikah_dlss_stale())))
	{
		if (!resize(cmd, w, h, outW, outH, outFormat))
		{
			logf("taa: could not create %ux%u targets, TAA is unavailable", outW, outH);
			release_targets();
			s.failed = true;
			reset_frame();
			return false;
		}
	}

	const float* q = best->block;
	double V[16], P[16], VP[16];
	for (int i = 0; i < 12; i++)
		V[i] = q[i];
	V[12] = V[13] = V[14] = 0.0;
	V[15] = 1.0;
	for (int i = 0; i < 16; i++)
		P[i] = q[28 + i];
	sheikah_product(P, V, VP);
	const double back[3] = { V[8], V[9], V[10] };
	bool reset = gap || !s.viewValid || back[0] * s.prevBack[0] + back[1] * s.prevBack[1] + back[2] * s.prevBack[2] < 0.9;
	double inv[16], M[16];
	if (!reset && sheikah_inverse(VP, inv))
		sheikah_product(s.prevVP, inv, M);
	else
	{
		reset = true;
		for (int i = 0; i < 16; i++)
			M[i] = (i % 5) == 0 ? 1.0 : 0.0;
	}
	s.viewValid = true;
	memcpy(s.prevVP, VP, sizeof VP);
	memcpy(s.prevBack, back, sizeof back);

	struct
	{
		float reproj[16], jit[4], inSize[4], outSize[4], lens[4];
	} pc;
	for (int r = 0; r < 4; r++)
		for (int c = 0; c < 4; c++)
			pc.reproj[c * 4 + r] = (float)M[r * 4 + c];

	barrier_all(cmd);
	VKRObjectTextureView* cview = static_cast<LatteTextureViewVk*>(scene)->GetViewRGBA();
	VKRObjectTextureView* dview = static_cast<LatteTextureViewVk*>(best->depthView)->GetViewRGBA();
	SheikahMotionIn in;
	in.cur = { s.linear, cview->m_textureImageView, ctex->GetDefaultLayout() };
	in.depth = { s.nearest, dview->m_textureImageView, dtex->GetDefaultLayout() };
	in.w = w;
	in.h = h;
	memcpy(in.reproj, pc.reproj, sizeof in.reproj);
	in.jx = usedJx;
	in.jy = usedJy;
	in.reset = reset;
	const auto at = std::chrono::steady_clock::now();
	const float ms = (float)std::clamp(std::chrono::duration<double, std::milli>(at - s.last).count(), 1.0, 100.0);
	s.last = at;
	const float nearPlane = (float)std::clamp(std::abs(P[11] / (P[10] - 1.0)), 0.01, 10.0), fov = P[5] != 0.0 ? (float)(2.0 * std::atan(1.0 / std::abs(P[5]))) : 1.0f;
	SheikahMotion motion;
	const bool moved = sheikah_motion_update(cmd, in, motion);
	auto finish = [&] {
		cview->flagForCurrentCommandBuffer();
		dview->flagForCurrentCommandBuffer();
		rtex->GetImageObj()->flagForCurrentCommandBuffer();
		ctex->GetImageObj()->flagForCurrentCommandBuffer();
		dtex->GetImageObj()->flagForCurrentCommandBuffer();
		if (g_sheikahGen)
		{
			SheikahGenIn gen;
			gen.depth = in.depth;
			gen.motion = motion;
			gen.w = w;
			gen.h = h;
			memcpy(gen.reproj, in.reproj, sizeof gen.reproj);
			gen.jx = usedJx;
			gen.jy = usedJy;
			const LatteTextureView* dv = best->depthView;
			gen.image = { dtex->GetImageObj()->m_image, dview->m_textureImageView, dtex->GetFormat(), { VK_IMAGE_ASPECT_DEPTH_BIT, (uint32)dv->firstMip, 1, (uint32)dv->firstSlice, 1 }, w, h };
			gen.parts = dtex->GetImageAspect();
			memcpy(gen.view, q, sizeof gen.view);
			for (int i = 0; i < 16; i++)
				gen.proj[i] = (float)P[i];
			gen.near_ = nearPlane;
			gen.far_ = P[10] < -1.0 ? (float)std::clamp(P[11] / (P[10] + 1.0), 1000.0, 1e6) : 1e6f;
			gen.fov = fov;
			gen.ms = ms;
			gen.moved = moved;
			gen.reset = reset;
			sheikah_gen_motion(cmd, color, gen);
		}
		reset_frame();
	};
	if (!g_sheikahTAA)
	{
		s.histValid = false;
		finish();
		return true;
	}
	const bool restart = reset || !s.histValid;

	const uint32 drawW = s.vendor ? w : outW, drawH = s.vendor ? h : outH;
	const float ins[4] = { (float)w, (float)h, 1.0f / w, 1.0f / h }, outs[4] = { (float)drawW, (float)drawH, 1.0f / drawW, 1.0f / drawH };
	memcpy(pc.inSize, ins, sizeof ins);
	memcpy(pc.outSize, outs, sizeof outs);
	pc.lens[0] = (float)P[10];
	pc.lens[1] = (float)P[11];
	pc.lens[2] = pc.lens[3] = 0.0f;
	pc.jit[0] = usedJx;
	pc.jit[1] = usedJy;
	pc.jit[2] = restart ? 1.0f : 0.1f;
	pc.jit[3] = moved && !restart ? 1.0f : 0.0f;
	const int dst = s.cur, src = s.cur ^ 1;
	if (!s.histValid)
		change_layout(cmd, s.hist[src].image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
	const Bind none = in.cur;
	s.layout.draw(cmd, s.pass, s.pipe, s.fb[dst], drawW, drawH,
		{ in.cur, { s.linear, s.hist[src].view, VK_IMAGE_LAYOUT_GENERAL }, in.depth, moved ? Bind{ s.nearest, motion.view, motion.layout } : none }, &pc);

	const VkImage rt = rtex->GetImageObj()->m_image;
	if (s.vendor)
	{
		const VkImage cimg = ctex->GetImageObj()->m_image, dimg = dtex->GetImageObj()->m_image;
		const LatteTextureView* dv = best->depthView;
		const VkImageAspectFlags dparts = dtex->GetImageAspect();
		const VkImageLayout read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		SheikahDlssIn up;
		up.color = { cimg, cview->m_textureImageView, ctex->GetFormat(), { VK_IMAGE_ASPECT_COLOR_BIT, (uint32)scene->firstMip, 1, (uint32)scene->firstSlice, 1 }, w, h };
		up.depth = { dimg, dview->m_textureImageView, dtex->GetFormat(), { VK_IMAGE_ASPECT_DEPTH_BIT, (uint32)dv->firstMip, 1, (uint32)dv->firstSlice, 1 }, w, h };
		up.motion = { s.out.image, s.out.view, s.out.format, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }, w, h };
		up.out = { s.full.image, s.full.view, s.full.format, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }, outW, outH };
		up.jx = usedJx;
		up.jy = usedJy;
		up.near_ = nearPlane;
		up.fov = fov;
		up.ms = ms;
		up.reset = restart;
		if (!sheikah_vendor_reads(ctex->GetFormat()))
		{
			if (!s.plain.image)
			{
				if (!make_image(s.plain, w, h, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT))
				{
					s.failed = true;
					finish();
					return false;
				}
				change_layout(cmd, s.plain.image, VK_IMAGE_LAYOUT_UNDEFINED, read);
			}
			change_layout(cmd, cimg, ctex->GetDefaultLayout(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, scene->firstMip, scene->firstSlice);
			change_layout(cmd, s.plain.image, read, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
			VkImageBlit blit{};
			blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, (uint32)scene->firstMip, (uint32)scene->firstSlice, 1 };
			blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
			blit.srcOffsets[1] = blit.dstOffsets[1] = { (sint32)w, (sint32)h, 1 };
			vkCmdBlitImage(cmd, cimg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s.plain.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
			change_layout(cmd, s.plain.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, read);
			change_layout(cmd, cimg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, read, scene->firstMip, scene->firstSlice);
			up.color = { s.plain.image, s.plain.view, s.plain.format, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }, w, h };
		}
		else
			change_layout(cmd, cimg, ctex->GetDefaultLayout(), read, scene->firstMip, scene->firstSlice);
		change_layout(cmd, dimg, dtex->GetDefaultLayout(), read, dv->firstMip, dv->firstSlice, dparts);
		change_layout(cmd, s.out.image, VK_IMAGE_LAYOUT_GENERAL, read);
		const bool done = sheikah_vendor_run(cmd, up);
		change_layout(cmd, cimg, read, ctex->GetDefaultLayout(), scene->firstMip, scene->firstSlice);
		change_layout(cmd, dimg, read, dtex->GetDefaultLayout(), dv->firstMip, dv->firstSlice, dparts);
		if (!done)
		{
			s.inW = 0;
			s.histValid = false;
			finish();
			return false;
		}
	}
	const VkImage made = s.vendor ? s.full.image : s.out.image;
	change_layout(cmd, made, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	change_layout(cmd, rt, rtex->GetDefaultLayout(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, color->firstMip, color->firstSlice);
	if (s.vendor)
	{
		VkImageBlit blit{};
		blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
		blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, (uint32)color->firstMip, (uint32)color->firstSlice, 1 };
		blit.srcOffsets[1] = blit.dstOffsets[1] = { (sint32)outW, (sint32)outH, 1 };
		vkCmdBlitImage(cmd, made, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rt, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
		change_layout(cmd, made, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
	}
	VkImageCopy region{};
	region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
	region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, (uint32)color->firstMip, (uint32)color->firstSlice, 1 };
	region.extent = { outW, outH, 1 };
	if (!s.vendor)
		vkCmdCopyImage(cmd, made, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rt, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
	change_layout(cmd, rt, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, rtex->GetDefaultLayout(), color->firstMip, color->firstSlice);

	s.cur = src;
	s.histValid = true;
	finish();
	return true;
}
