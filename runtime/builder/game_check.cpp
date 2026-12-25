#include "game_check.h"
#include "os/os.h"

#include <algorithm>
#include <cstring>
#include <thread>

namespace fs = std::filesystem;

namespace {

uint16_t be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
bool magic(const uint8_t* d, size_t n, const char* m) { return n >= 4 && memcmp(d, m, 4) == 0; }

const char* const kCut = "the file is cut short";
const char* const kDamaged = "the file is damaged";

std::string check_yaz0(const uint8_t* d, size_t n)
{
	if (n < 16)
		return kCut;
	const uint32_t size = be32(d + 4);
	size_t in = 16, out = 0;
	while (out < size)
	{
		if (in >= n)
			return kCut;
		const uint8_t code = d[in++];
		if (code == 0xFF && in + 8 <= n && out + 8 <= size)
		{
			in += 8;
			out += 8;
			continue;
		}
		for (int bit = 7; bit >= 0 && out < size; bit--)
		{
			if (code >> bit & 1)
			{
				if (in >= n)
					return kCut;
				in++;
				out++;
				continue;
			}
			if (in + 2 > n)
				return kCut;
			const uint32_t v = be16(d + in);
			in += 2;
			size_t len = v >> 12;
			if (len)
				len += 2;
			else
			{
				if (in >= n)
					return kCut;
				len = (size_t)d[in++] + 0x12;
			}
			if ((v & 0xFFF) + 1 > out)
				return kDamaged;
			out += len;
		}
	}
	return {};
}

std::string check_sarc(const uint8_t* d, size_t n)
{
	if (n < 0x20)
		return kCut;
	const uint32_t size = be32(d + 8), data = be32(d + 12);
	if (size > n)
		return kCut;
	if (!magic(d + 0x14, n - 0x14, "SFAT") || data > n)
		return kDamaged;
	const uint32_t count = be16(d + 0x1A);
	if (0x20 + (size_t)count * 16 > n)
		return kDamaged;
	for (uint32_t i = 0; i < count; i++)
	{
		const uint8_t* e = d + 0x20 + (size_t)i * 16;
		const uint64_t a = (uint64_t)data + be32(e + 8), b = (uint64_t)data + be32(e + 12);
		if (b < a || b > n)
			return kCut;
		if (std::string why = check_game_data(d + a, (size_t)(b - a), {}); !why.empty())
			return "a file inside this archive is damaged";
	}
	return {};
}

std::string check_mp4(const uint8_t* d, size_t n)
{
	size_t at = 0;
	bool movie = false;
	while (at + 8 <= n)
	{
		uint64_t len = be32(d + at);
		if (len == 1 && at + 16 <= n)
			len = (uint64_t)be32(d + at + 8) << 32 | be32(d + at + 12);
		else if (len == 0)
			len = n - at;
		if (len < 8)
			return kDamaged;
		if (len > n - at)
			return kCut;
		movie |= memcmp(d + at + 4, "moov", 4) == 0;
		at += (size_t)len;
	}
	return movie ? std::string() : kDamaged;
}

struct Expected { int kind; const char* folder; uint32_t count; };
const Expected kExpected[] = {
	{ 0, "content/Map/MainField", 322 }, { 0, "content/Model", 2289 }, { 0, "content/Physics/TeraMeshRigidBody", 1280 },
	{ 0, "content/Terrain/A", 5755 }, { 0, "content/UI/MapTex", 2344 }, { 0, "content/Pack", 130 },
	{ 1, "content/Actor/Pack", 7203 }, { 1, "content/Effect", 866 }, { 1, "content/Event", 997 }, { 1, "content/Model", 5782 },
	{ 1, "content/NavMesh/MainField", 1280 }, { 1, "content/Physics/StaticCompound", 320 }, { 1, "content/Terrain/A", 2612 },
	{ 1, "content/UI/StockItem", 1559 },
	{ 2, "content/0010/Map", 1132 }, { 2, "content/0010/NavMesh", 1280 }, { 2, "content/0010/Physics", 1600 }, { 2, "content/0010/Pack", 20 },
};

const Expected kKeyFiles[] = {
	{ 0, "content/Pack/Bootup.pack", 1 }, { 0, "content/Pack/TitleBG.pack", 1 }, { 0, "content/Layout/Horse.sblarc", 1 },
	{ 1, "content/Pack/Bootup.pack", 1 }, { 1, "content/Pack/TitleBG.pack", 1 },
	{ 1, "content/Actor/ActorInfo.product.sbyml", 1 }, { 1, "content/System/Resource/ResourceSizeTable.product.srsizetable", 1 },
	{ 2, "content/0010/Pack/AocMainField.pack", 1 }, { 2, "content/0010/System/AocVersion.txt", 1 },
};

struct Mapped
{
	uint64_t size = 0;
	const uint8_t* data;
	explicit Mapped(const fs::path& p) : data(os::map_file(p, size)) {}
	~Mapped()
	{
		if (data)
			os::unmap_file(data, size);
	}
};

std::string lower_ext(const fs::path& p)
{
	const auto text = p.extension().u8string();
	std::string e;
	for (const char8_t c : text)
		e += c < 128 ? (char)tolower((int)c) : '?';
	return e;
}

std::string path_u8(const fs::path& p)
{
	const auto s = p.generic_u8string();
	return std::string(s.begin(), s.end());
}

}

std::string check_game_data(const uint8_t* d, size_t n, const std::string& ext)
{
	if (magic(d, n, "Yaz0"))
		return check_yaz0(d, n);
	if (magic(d, n, "SARC"))
		return check_sarc(d, n);
	if (magic(d, n, "FSTM") || magic(d, n, "FWAV") || magic(d, n, "FSAR") || magic(d, n, "FRES"))
		return n < 16 || be32(d + 12) > n ? kCut : std::string();
	if (magic(d, n, "BARS"))
		return n < 8 || be32(d + 4) > n ? kCut : std::string();
	if (ext == ".mp4")
		return check_mp4(d, n);
	if (ext == ".jpg")
		return n < 4 || be16(d) != 0xFFD8 ? kDamaged : std::string();
	if ((ext.size() > 2 && ext[1] == 's' && ext != ".sarc" && ext != ".stera") || ext == ".pack" || ext == ".bfstm" || ext == ".bars")
		return kDamaged;
	return {};
}

bool check_game_files(const std::vector<CheckRoot>& roots, int threads, const std::atomic<bool>& cancel, CheckProgress& out)
{
	struct Item { fs::path path; std::string name; uint64_t size; };
	std::vector<Item> items;
	auto issue = [&](const std::string& file, const std::string& why) {
		std::lock_guard l(out.m);
		out.issues.push_back({ file, why });
	};
	for (const CheckRoot& r : roots)
	{
		std::error_code ec;
		for (const Expected& k : kKeyFiles)
			if (k.kind == r.kind && !fs::is_regular_file(os::any_case(r.dir / k.folder), ec))
				issue(r.label + ": " + k.folder, "the file is missing");
		std::vector<uint32_t> count(std::size(kExpected));
		uint64_t total = 0;
		const fs::path content = os::any_case(r.dir / "content");
		fs::recursive_directory_iterator it(content, fs::directory_options::skip_permission_denied, ec), end;
		for (; it != end && !ec && !cancel; it.increment(ec))
		{
			std::error_code e2;
			if (!it->is_regular_file(e2))
				continue;
			const std::string rel = "content/" + path_u8(it->path().lexically_relative(content));
			for (size_t i = 0; i < std::size(kExpected); i++)
				if (kExpected[i].kind == r.kind && rel.size() > strlen(kExpected[i].folder) && os::starts_with(rel, kExpected[i].folder) &&
					rel[strlen(kExpected[i].folder)] == '/')
					count[i]++;
			const uint64_t size = it->file_size(e2);
			total += size;
			items.push_back({ it->path(), r.label + ": " + rel, size });
		}
		if (ec)
			issue(r.label, "a folder could not be read");
		out.total += total;
		for (size_t i = 0; i < std::size(kExpected) && !cancel; i++)
			if (kExpected[i].kind == r.kind && count[i] < kExpected[i].count)
				issue(r.label + ": " + kExpected[i].folder, std::to_string(kExpected[i].count - count[i]) + " of " +
					std::to_string(kExpected[i].count) + " files are missing");
	}
	out.file_total = (uint32_t)items.size();
	std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.size > b.size; });
	std::atomic<size_t> next{ 0 };
	auto worker = [&] {
		for (size_t i; !cancel && (i = next++) < items.size();)
		{
			const Item& it = items[i];
			std::string why;
			if (!it.size)
				why = "the file is empty";
			else if (Mapped m(it.path); !m.data)
				why = "the file could not be read";
			else
				why = check_game_data(m.data, (size_t)m.size, lower_ext(it.path));
			if (!why.empty())
				issue(it.name, why);
			out.bytes += it.size;
			out.files++;
		}
	};
	std::vector<std::thread> pool;
	for (int i = 0; i < std::max(1, threads); i++)
		pool.emplace_back(worker);
	for (auto& t : pool)
		t.join();
	std::lock_guard l(out.m);
	std::sort(out.issues.begin(), out.issues.end(), [](const CheckIssue& a, const CheckIssue& b) { return a.file < b.file; });
	return !cancel;
}
