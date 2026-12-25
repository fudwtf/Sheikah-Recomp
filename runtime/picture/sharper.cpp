#include "enlarge.h"
#include "menu/glyphs.h"
#include "core/bridge.h"
#include "menu/ui.h"
#include "game/world_data.h"
#include "Cafe/HW/MMU/MMU.h"
#include "Cafe/HW/Latte/Core/Latte.h"
#include "Cafe/HW/Latte/Core/LatteTexture.h"
#include "Cafe/HW/Latte/Renderer/Renderer.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <string_view>
#include <thread>
#include <unordered_set>

namespace
{
	using namespace enlarge;
	using Format = Latte::E_GX2SURFFMT;

	constexpr uint32 kGuestStart = 0x10000000;
	constexpr uint32 kAtOnce = 128 * 128, kKeepFrames = 300;

	struct Origin
	{
		bool text = false, menu = false;
		Cells cells;
		int icon = 0;
	};

	Origin origin_of(uint32 addr, Format format, uint32 w, uint32 h)
	{
		const uint32 bytes = format == Format::BC4_UNORM ? w * h / 2 : format == Format::R8_G8_UNORM ? w * h * 2 : w * h;
		const uint32 search = bytes * 2 + 0x800;
		Origin o;
		if (addr < kGuestStart || uint64(addr) + bytes + search + 0x100 >= g_mem2_end)
			return o;
		const uint8* at = memory_getPointerFromPhysicalOffset(addr);
		o.icon = glyphs::picture_of(at, g_mem2_end - addr, format == Format::BC4_UNORM, w, h);
		if (format == Format::R8_G8_UNORM)
			return o;
		static const std::vector<FontSheet> sheets = font_sheets();
		const auto sheet = std::find_if(sheets.begin(), sheets.end(), [&](const FontSheet& s) {
			return s.width == w && s.height == h && s.first.size() == bytes && std::equal(s.first.begin(), s.first.end(), at);
		});
		if (sheet != sheets.end())
		{
			o.text = true;
			o.cells = { sheet->cell_w, sheet->cell_h };
			return o;
		}
		const std::string_view after((const char*)at + bytes, search + 0x28);
		for (size_t found = after.find("FLIM"); found != after.npos && found <= search && !o.menu; found = after.find("FLIM", found + 1))
			o.menu = found % 4 == 0 && _swapEndianU32(*(const uint32*)(after.data() + found + 0x24)) == bytes + found;
		return o;
	}

	bool pad_picture(int icon) { return icon >= glyphs::kDevice && icon < glyphs::kDevice + glyphs::kDeviceParts; }

	Plane unpack_bc4(const uint8* block, uint32 w, uint32 h)
	{
		Plane out(w, h);
		for (uint32 top = 0; top < h; top += 4)
			for (uint32 left = 0; left < w; left += 4, block += 8)
			{
				uint64 code;
				memcpy(&code, block, sizeof code);
				const uint32 first = code & 255, second = code >> 8 & 255, inner = first > second ? 6 : 4;
				std::array<uint8, 8> level{ uint8(first), uint8(second) };
				for (uint32 i = 1; i <= inner; i++)
					level[1 + i] = uint8((first * (inner + 1 - i) + second * i + (inner + 1) / 2) / (inner + 1));
				if (inner == 4)
					level[6] = 0, level[7] = 255;
				code >>= 16;
				for (uint32 i = 0; i < 16; i++, code >>= 3)
					if (const uint32 x = left + i % 4, y = top + i / 4; x < w && y < h)
						out.row(y)[x] = level[code & 7];
			}
		return out;
	}

	struct Order
	{
		Plane in, out;
		uint32 scale = 1;
		Cells cells;
		Way way = Way::Smooth;
		std::atomic<bool> ready{ false };
		std::vector<LatteTexture*> wanted_by;
		uint32 last_used = 0;
	};

	class Workshop
	{
	  public:
		std::shared_ptr<Order> order(Plane in, uint32 scale, Cells cells, Way way)
		{
			const uint64 shape = uint64(in.w) | uint64(in.h) << 16 | uint64(scale) << 32 | uint64(cells.w) << 40 | uint64(cells.h) << 48 | uint64(way) << 60;
			const uint64 key = std::hash<std::string_view>{}({ (const char*)in.v.data(), in.v.size() }) ^ shape * 0x9E3779B97F4A7C15ull;
			auto& known = m_orders[key];
			if (!known)
			{
				known = std::make_shared<Order>();
				known->in = std::move(in);
				known->scale = scale;
				known->cells = cells;
				known->way = way;
				{
					std::lock_guard lock(m_mutex);
					m_waiting.push_back(known);
				}
				if (!m_running)
					m_running = true, std::thread([this] { work(); }).detach();
				m_wake.notify_one();
			}
			known->last_used = m_frame;
			return known;
		}

		void frame()
		{
			m_frame++;
			for (auto& [key, order] : m_orders)
				if (order->ready && !order->wanted_by.empty())
				{
					order->last_used = m_frame;
					for (LatteTexture* t : std::exchange(order->wanted_by, {}))
						m_fresh.push_back(t);
				}
			for (LatteTexture* t : std::exchange(m_fresh, {}))
				reload(t);
			std::erase_if(m_orders, [&](const auto& entry) { return entry.second->ready && m_frame - entry.second->last_used > kKeepFrames; });
		}

		static bool reload(LatteTexture* t)
		{
			const auto& all = LatteTexture::GetAllTextures();
			if (std::find(all.begin(), all.end(), t) == all.end() || !t->overwriteInfo.enlarged)
				return false;
			LatteTexture_ReloadData(t);
			return true;
		}

	  private:
		void work()
		{
			for (;;)
			{
				std::unique_lock lock(m_mutex);
				m_wake.wait(lock, [this] { return !m_waiting.empty(); });
				const std::shared_ptr<Order> next = std::move(m_waiting.front());
				m_waiting.pop_front();
				lock.unlock();
				next->out = apply(next->in, next->scale, next->cells, next->way);
				next->ready = true;
			}
		}

		std::unordered_map<uint64, std::shared_ptr<Order>> m_orders;
		std::vector<LatteTexture*> m_fresh;
		std::deque<std::shared_ptr<Order>> m_waiting;
		std::mutex m_mutex;
		std::condition_variable m_wake;
		uint32 m_frame = 0;
		bool m_running = false;
	};

	Workshop& workshop()
	{
		static Workshop* const w = new Workshop;
		return *w;
	}
	std::vector<LatteTexture*> s_with_icons;

	void resize(LatteTexture* tex, uint32 scale, Format format, uint32 mips)
	{
		auto& o = tex->overwriteInfo;
		o.hasResolutionOverwrite = o.hasFormatOverwrite = true;
		o.width = tex->width * scale;
		o.height = tex->height * scale;
		o.depth = tex->depth;
		o.format = (sint32)format;
		o.enlarged = (uint8)scale;
		o.extraMips = (uint8)mips;
	}

	void upload_pad_picture(LatteTexture* tex, uint32 slice, const uint8* data, int icon)
	{
		constexpr uint32 scale = 2;
		const uint32 w = tex->width * scale, h = tex->height * scale;
		std::vector<uint8> pixels(size_t(w) * h * 2);
		if (!pad_picture(icon) || !glyphs::draw_device(glyphs::device(), icon - glyphs::kDevice, w, h, pixels.data()))
			for (uint32 channel = 0; channel < 2; channel++)
			{
				Plane plane(tex->width, tex->height);
				for (size_t i = 0; i < plane.v.size(); i++)
					plane.v[i] = data[i * 2 + channel];
				const Plane big = apply(plane, scale, {}, Way::Smooth);
				for (size_t i = 0; i < big.v.size(); i++)
					pixels[i * 2 + channel] = big.v[i];
			}
		g_renderer->texture_loadSlice(tex, w, h, tex->depth, pixels.data(), slice, 0, w * h * 2);
		cemuLog_log(LogType::Force, "controller drawing {} for device {}", icon - glyphs::kDevice, glyphs::device());
	}
}

void sheikah_sharper_setup(LatteTexture* tex, uint32 addr)
{
	const int for_text = settings().sharper_text, for_menus = settings().sharper_menus;
	const bool letters = tex->format == Format::BC4_UNORM || tex->format == Format::R8_UNORM, pad = tex->format == Format::R8_G8_UNORM;
	if (!(letters || pad) || tex->isDepth || tex->Is3DTexture() || tex->mipLevels != 1 || std::min(tex->width, tex->height) < 16 || tex->overwriteInfo.hasResolutionOverwrite)
		return;
	const Origin o = origin_of(addr, tex->format, tex->width, tex->height);
	if (pad)
	{
		if (pad_picture(o.icon))
			s_with_icons.push_back(tex), resize(tex, 2, Format::R8_G8_UNORM, 0);
		return;
	}
	const int scale = std::max(o.text ? for_text : o.menu ? for_menus : 0, o.icon ? 1 : 0);
	if (o.icon)
		s_with_icons.push_back(tex);
	if (o.icon || scale > 1)
		resize(tex, scale, Format::R8_UNORM, scale / 2);
	if (scale > 1)
	{
		static int menus = 0;
		if (o.text)
			cemuLog_log(LogType::Force, "sharper text: {}x{} enlarged {}x", (int)tex->width, (int)tex->height, scale);
		else if (menus++ % 100 == 0)
			cemuLog_log(LogType::Force, "sharper menus: {} pictures enlarged {}x", menus, scale);
	}
}

void sheikah_sharper_upload(LatteTexture* tex, uint32 slice, const uint8* data)
{
	const uint32 w = tex->width, h = tex->height, scale = tex->overwriteInfo.enlarged;
	const Origin o = origin_of(tex->physAddress, tex->format, w, h);
	if (tex->format == Format::R8_G8_UNORM)
		return upload_pad_picture(tex, slice, data, o.icon);
	Plane plain;
	if (tex->format == Format::BC4_UNORM)
		plain = unpack_bc4(data, w, h);
	else
		plain = Plane(w, h), memcpy(plain.v.data(), data, plain.v.size());
	const bool stencil = !o.text && std::max(w, h) <= 64 && std::all_of(plain.v.begin(), plain.v.end(), [](uint8 v) { return v == 0 || v == 255; });
	const Way way = stencil ? Way::Blocks : o.text && tex->format == Format::BC4_UNORM ? Way::Letters : Way::Smooth;
	Plane big;
	if (o.icon)
	{
		const Plane base = apply(plain, scale, o.cells, way);
		big = Plane(base.w, base.h);
		if (o.icon == glyphs::kSheet)
			glyphs::draw_sheet(plain.v.data(), base.v.data(), w, h, scale, big.v.data());
		else if (!glyphs::draw_picture(o.icon, plain.v.data(), w, h, scale, big.v.data()))
			big = base;
	}
	else if (way == Way::Blocks || plain.v.size() < kAtOnce)
		big = apply(plain, scale, o.cells, way);
	else
	{
		big = apply(plain, scale, o.cells, Way::Blocks);
		const auto order = workshop().order(std::move(plain), scale, o.cells, way);
		if (order->ready)
			big = order->out;
		else if (std::find(order->wanted_by.begin(), order->wanted_by.end(), tex) == order->wanted_by.end())
			order->wanted_by.push_back(tex);
	}
	for (uint32 mip = 0; mip <= tex->overwriteInfo.extraMips; mip++)
	{
		if (mip)
			big = half(big);
		g_renderer->texture_loadSlice(tex, big.w, big.h, tex->depth, big.v.data(), slice, mip, (uint32)big.v.size());
	}
}

static void follow_settings()
{
	static int text = settings().sharper_text, menus = settings().sharper_menus;
	const bool other_text = std::exchange(text, settings().sharper_text) != text, other_menus = std::exchange(menus, settings().sharper_menus) != menus;
	if (!other_text && !other_menus)
		return;
	std::unordered_set<LatteTexture*> old;
	for (LatteTexture* t : LatteTexture::GetAllTextures())
		if (t && !t->isDepth && !t->isUpdatedOnGPU && t->mipLevels == 1 && (t->format == Format::BC4_UNORM || t->format == Format::R8_UNORM))
			if (const Origin o = origin_of(t->physAddress, t->format, t->width, t->height); o.text ? other_text : o.menu && other_menus)
				old.insert(t);
	const size_t count = old.size();
	while (!old.empty())
	{
		const auto& all = LatteTexture::GetAllTextures();
		const auto next = std::find_if(all.begin(), all.end(), [&](LatteTexture* t) { return old.contains(t); });
		if (next == all.end())
			break;
		LatteTexture* const t = *next;
		old.erase(t);
		LatteTexture_Delete(t);
	}
	cemuLog_log(LogType::Force, "sharper: {} pictures made again", count);
}

void sheikah_sharper_frame()
{
	follow_settings();
	static uint32 drawn = 0;
	if (!s_with_icons.empty() && std::exchange(drawn, glyphs::generation()) != glyphs::generation())
		std::erase_if(s_with_icons, [](LatteTexture* t) { return !Workshop::reload(t); });
	workshop().frame();
}
