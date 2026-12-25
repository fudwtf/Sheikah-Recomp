#include "cemu/vk.h"

#include "Cafe/HW/Latte/LegacyShaderDecompiler/LatteDecompiler.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/LatteTextureViewVk.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/LatteTextureVk.h"

#include "core/bridge.h"
#include "menu/ui.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

using namespace sheikah_vk;

namespace
{
	constexpr uint64 kShadeFirst = 0x1a114b3ba8645bddull, kShadeBlur = 0x21d36c075c0b4769ull, kShadeLast = 0x21db11b7940c4ae9ull;
	constexpr uint64 kMapBlur = 0x370f7b0e19ce8a61ull, kStarPoint = 0x01ba1a725afa0b96ull, kShaftBeam = 0xad58cfb9eba3d35full;
	constexpr uint32 kHalfDepth = 0x80e, kNormals = 0x1a, kLight = 0x816;

	enum Effect : uint8 { None, Flare, Shafts, Grass, Cover, Star, Count };

	constexpr uint64 kFlare[] = {
		0x035410186abbfc65, 0x31ad25f79fd68452, 0x450a6dc3c317dcc4, 0x49e2b69d3eb8b2cd, 0x4c81bcb14de8cdbd, 0x4c9bd6c55f01724e, 0x4d333f7fc525f24c, 0x4d691fa5f3175e17,
		0x62e1539a55539f96, 0x638c505c2f6fc466, 0x7669640a27329251, 0x83c191bf230b33a9, 0xa76456cabd640ce2, 0xaeacc08c72853145, 0xcbe3e6b1e1ecbec5, 0xfdc5d9efcb0d590e,
	};
	constexpr uint64 kShafts[] = { 0x3cc1ced62ffd776b, 0xb4da573c1339610a };
	constexpr uint64 kStars[] = { 0x5307d14d02d44d61, 0x5307d14d03e44d61 };
	constexpr uint64 kCover[] = { 0x0b91bdba699b1eac, 0x4ff91f28135a84ad, 0x9fb35f044c5089e4 };
	constexpr uint64 kGrass[] = {
		0x019c32305b2a5e43, 0x2652ca8b434b19eb, 0x272ff9db7b862947, 0x29ffad075a23bb34, 0x3b5c92f6137f387f, 0x7142fe3b8ace585b, 0xc4b376889fd85d49, 0xcb3727b2061ecbf4, 0xd220c22dc261bf68, 0xe7b0f8370f6d8be9, 0xf0214132085cc15b, 0xf0985dc758fddfbb,
	};

	template <size_t N> bool listed(const uint64 (&list)[N], uint64 key) { return std::binary_search(std::begin(list), std::end(list), key); }

	bool seen_first(uint8 effect)
	{
		static bool s_seen[Count]{};
		return !std::exchange(s_seen[effect], true);
	}

	std::mutex s_testLock;
	std::vector<uint64> s_test;

	uint32 format_of(const LatteTextureView* v) { return v ? (uint32)v->baseTexture->format : 0; }

	bool lamp_light(const LatteTextureView* color, LatteTextureViewVk* const* bound)
	{
		return format_of(color) == kLight && color->baseTexture->width < 1000 && format_of(bound[0]) == kHalfDepth && format_of(bound[1]) == kNormals && bound[0]->baseTexture->width < 1000 &&
			bound[1]->baseTexture->width >= 1000;
	}
}

void sheikah_effects_test(const std::string& list)
{
	std::lock_guard lk(s_testLock);
	s_test.clear();
	for (size_t i = 0; i < list.size(); i += 17)
		s_test.push_back(strtoull(list.substr(i, 16).c_str(), nullptr, 16));
}

uint8 sheikah_effect_of(const uint8* program, uint32 size, bool vertex)
{
	uint64 a = 0, b = 0;
	for (uint32 i = 0; i + 4 <= size; i += 4)
	{
		uint32 word;
		memcpy(&word, program + i, 4);
		a = std::rotl(a + word, 3);
		b = std::rotr(b ^ word, 7);
	}
	const uint64 key = a + b;
	if (vertex)
		return listed(kCover, key) ? Cover : listed(kGrass, key) ? Grass : None;
	return listed(kFlare, key) ? Flare : listed(kShafts, key) ? Shafts : listed(kStars, key) ? Star : None;
}

bool sheikah_effect_edit(uint8 effect, uint64 baseHash, std::string& source)
{
	static const int level = std::clamp(settings().stars, 0, 3);
	static constexpr float kGain[] = { 1.0f, 4.0f, 6.0f, 8.0f }, kSize[] = { 1.0f, 2.0f, 2.5f, 3.0f };
	if (!level || (effect != Star && baseHash != kStarPoint))
		return false;
	if (effect == Star)
	{
		const std::string coord = "gl_PointCoord.xyxy;";
		const size_t at = source.find(coord), end = source.rfind('}');
		if (at == std::string::npos || end == std::string::npos)
			return false;
		source.insert(end, fmt::format("float starSize = 1.0 / max(abs(dFdx(gl_PointCoord.x)), 1e-4);\n"
									   "float starEdge = clamp(max((starSize - 2.0) * 0.45, 0.5) + 0.5 - length(gl_PointCoord - vec2(0.5)) * starSize, 0.0, 1.0);\n"
									   "passPixelColor0 = vec4(passPixelColor0.rgb * {0:.1f}, min(passPixelColor0.a * {0:.1f}, 1.0) * starEdge);\n",
									   kGain[level]));
		source.replace(at, coord.size(), "vec4(0.5);");
		return true;
	}
	const std::string point = "gl_PointSize = ";
	const size_t at = source.find(point);
	const size_t end = at == std::string::npos ? at : source.find(';', at);
	if (end == std::string::npos)
		return false;
	const std::string value = source.substr(at + point.size(), end - at - point.size());
	source.replace(at, end - at, fmt::format("gl_PointSize = max(({}) * {:.1f} + 2.0, 1.0)", value, kSize[level]));
	return true;
}

bool sheikah_effect_skip(LatteDecompilerShader* vertex, LatteDecompilerShader* pixel, LatteTextureView* color, LatteTextureViewVk* const* bound)
{
	const Settings& s = settings();
	const uint64 ps = pixel->baseHash;
	const uint8 effect = pixel->sheikahEffect ? pixel->sheikahEffect : vertex ? vertex->sheikahEffect : (uint8)None;
	if (effect && seen_first(effect))
		cemuLog_log(LogType::Force, "effects: first {} draw", effect == Flare ? "lens flare" : effect == Shafts ? "light shaft" : effect == Grass ? "grass" : effect == Cover ? "ground cover" : "star");
	if ((effect == Flare && !s.lens_flare) || (effect == Shafts && !s.light_shafts) || ((effect == Grass || effect == Cover) && !s.grass_on) || (effect == Cover && !s.ground_cover))
		return true;
	if (!s.light_shafts && ps == kShaftBeam)
		return true;
	if (!s.map_blur && ps == kMapBlur)
		return true;
	if (!s.ambient_occlusion && (ps == kShadeFirst || ps == kShadeBlur))
		return true;
	if (!s.local_lights && lamp_light(color, bound))
		return true;
	static const bool testing = getenv("SHEIKAH_PASS") != nullptr;
	if (testing)
	{
		std::lock_guard lk(s_testLock);
		return std::find(s_test.begin(), s_test.end(), ps) != s_test.end();
	}
	return false;
}

bool sheikah_effect_clears(uint64 ps) { return ps == kShadeLast && !settings().ambient_occlusion; }

void sheikah_effect_clear(VkCommandBuffer cmd, LatteTextureView* color)
{
	auto* tex = static_cast<LatteTextureVk*>(color->baseTexture);
	const VkImage image = tex->GetImageObj()->m_image;
	const VkClearColorValue white{ { 1.0f, 1.0f, 1.0f, 1.0f } };
	const VkImageSubresourceRange all{ VK_IMAGE_ASPECT_COLOR_BIT, (uint32)color->firstMip, 1, (uint32)color->firstSlice, 1 };
	barrier_all(cmd);
	change_layout(cmd, image, tex->GetDefaultLayout(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, color->firstMip, color->firstSlice);
	vkCmdClearColorImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &white, 1, &all);
	change_layout(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, tex->GetDefaultLayout(), color->firstMip, color->firstSlice);
	barrier_all(cmd);
	tex->GetImageObj()->flagForCurrentCommandBuffer();
}
