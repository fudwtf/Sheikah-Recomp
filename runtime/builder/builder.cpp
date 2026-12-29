#include <SDL3/SDL.h>
#include "imgui.h"
#include "menu/loading_ui.h"
#include "menu/ui_kit.h"
#include "game_check.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"
#include "os/os.h"
#include "run.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
namespace kit = sheikah_kit;

const char* tr(const char* text) { return text; }

void Lines::add(const char* text, size_t size)
{
	pending.append(text, size);
	size_t nl;
	while ((nl = pending.find('\n')) != std::string::npos)
	{
		std::string l = pending.substr(0, nl);
		if (!l.empty() && l.back() == '\r')
			l.pop_back();
		on_line(l);
		pending.erase(0, nl + 1);
	}
}

void Lines::end()
{
	if (!pending.empty())
		on_line(pending);
	pending.clear();
}

namespace {

#ifdef _WIN32
constexpr const char* kObject = ".obj";
constexpr const char* kPython = "python3.exe";
constexpr const char* kCompiler = "g++.exe";
constexpr const char* kProduct = "SheikahRecomp.exe";
constexpr const char* kBuilt = "SheikahRecomp.exe";
constexpr const char* kMade = "SheikahRecomp.exe on this PC";
constexpr char kSlash = '\\';
constexpr bool kLibrary = false;
#else
constexpr const char* kObject = ".o";
constexpr const char* kPython = "python3";
constexpr const char* kCompiler = "clang++";
#ifdef __APPLE__
constexpr const char* kProduct = "game.dylib";
#else
constexpr const char* kProduct = "game.so";
#endif
constexpr const char* kBuilt = "The game";
constexpr const char* kMade = "code for this computer";
constexpr char kSlash = '/';
constexpr bool kLibrary = true;
#endif

std::string text_of(const std::u8string& s) { return std::string(s.begin(), s.end()); }
std::string u8(const fs::path& p) { return text_of(p.u8string()); }
std::string u8_generic(const fs::path& p) { return text_of(p.generic_u8string()); }
fs::path from_u8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
fs::path in(const fs::path& dir, const char* rest) { return os::any_case((dir / rest).make_preferred()); }

std::map<std::string, std::string> load_ini(const fs::path& path)
{
	std::map<std::string, std::string> kv;
	std::ifstream f(path);
	std::string line;
	while (std::getline(f, line))
	{
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		size_t eq = line.find('=');
		if (eq != std::string::npos && line[0] != '#')
			kv[line.substr(0, eq)] = line.substr(eq + 1);
	}
	return kv;
}

std::string sha256_file(const fs::path& path)
{
	std::ifstream f(path, std::ios::binary);
	if (!f)
		return {};
	os::Sha256 sum;
	std::vector<char> buf(1 << 20);
	while (f)
	{
		f.read(buf.data(), (std::streamsize)buf.size());
		if (f.gcount() > 0)
			sum.add(buf.data(), (size_t)f.gcount());
	}
	return sum.hex();
}

fs::path find_rpx(const fs::path& dir)
{
	std::error_code ec;
	for (const fs::path& p : { in(dir, "code/U-King.rpx"), in(dir, "U-King.rpx") })
		if (fs::is_regular_file(p, ec))
			return p;
	return {};
}

constexpr const char* kSse42 = "-march=x86-64-v2";
constexpr const char* kTooOld = "This processor is too old: the game needs SSE 4.2";

enum class State { Idle, Running, Done, Failed, Cancelled };

enum Kind { Base, Update, Dlc, KindCount };
const char* const kKindName[KindCount] = { "Base game", "Update (v208)", "DLC (optional)" };

struct TitleInfo { std::string tid, version; };

TitleInfo read_meta(const fs::path& dir)
{
	std::ifstream f(in(dir, "meta/meta.xml"), std::ios::binary);
	std::string xml((std::istreambuf_iterator<char>(f)), {});
	auto field = [&](const char* tag) {
		std::string open = std::string("<") + tag;
		size_t a = xml.find(open);
		if (a == std::string::npos || (a = xml.find('>', a)) == std::string::npos)
			return std::string();
		size_t b = xml.find('<', a);
		return b == std::string::npos ? std::string() : xml.substr(a + 1, b - a - 1);
	};
	TitleInfo t{ field("title_id"), field("title_version") };
	for (auto& c : t.tid)
		c = (char)toupper((unsigned char)c);
	return t;
}

const char* region_of(const std::string& tid)
{
	if (tid.size() != 16 || tid.compare(8, 5, "101C9") != 0 || tid.compare(14, 2, "00") != 0)
		return nullptr;
	switch (tid[13])
	{
	case '3': return "JPN";
	case '4': return "USA";
	case '5': return "EUR";
	}
	return nullptr;
}

TitleInfo identify(const fs::path& dir)
{
	TitleInfo t = read_meta(dir);
	if (!t.tid.empty())
		return t;
	std::error_code ec;
	const bool program = !find_rpx(dir).empty(), dlc = fs::exists(in(dir, "content/0010/System/AocVersion.txt"), ec);
	if (!program && !dlc)
		return t;
	const struct { const char *pack, *tid; } regions[] = { { "Bootup_USen.pack", "101C9400" }, { "Bootup_EUen.pack", "101C9500" }, { "Bootup_JPja.pack", "101C9300" } };
	for (auto& r : regions)
		if (fs::exists(in(dir, (std::string("content/Pack/") + r.pack).c_str()), ec))
			t.tid = std::string(dlc && !program ? "0005000C" : "00050000") + r.tid;
	if (fs::exists(in(dir, "content/Actor/ActorInfo.product.sbyml"), ec) && !fs::exists(in(dir, "content/Layout/Horse.sblarc"), ec))
		t.version = "208";
	return t;
}

int kind_of(const TitleInfo& t)
{
	const std::string& tid = t.tid;
	if (!region_of(tid))
		return -1;
	if (tid.rfind("00050000", 0) == 0)
		return t.version.empty() || t.version == "0" ? Base : Update;
	if (tid.rfind("0005000E", 0) == 0)
		return Update;
	if (tid.rfind("0005000C", 0) == 0)
		return Dlc;
	return -1;
}

bool holds(const fs::path& dir, int kind)
{
	std::error_code ec;
	if (kind == Base)
		return fs::exists(in(dir, "content/Layout/Horse.sblarc"), ec) && fs::is_directory(in(dir, "content/Terrain/A"), ec);
	return kind == Dlc && fs::exists(in(dir, "content/0010/System/AocVersion.txt"), ec);
}

fs::path title_folder(const fs::path& picked, int kind)
{
	std::error_code ec;
	const auto fits = [&](const fs::path& p) { return kind_of(identify(p)) == kind || holds(p, kind); };
	fs::path up = picked;
	for (int i = 0; i < 3 && !up.empty(); i++, up = up.parent_path())
		if (fits(up))
			return up;
	fs::recursive_directory_iterator it(picked, fs::directory_options::skip_permission_denied, ec), end;
	for (; it != end && !ec; it.increment(ec))
	{
		if (it.depth() >= 3 || !it->is_directory(ec))
			it.disable_recursion_pending();
		else if (fits(it->path()))
			return it->path();
	}
	return picked;
}

struct Builder
{
	fs::path root, payload, work, output;
	std::map<std::string, std::string> ini;
	int jobs = 1, default_jobs = 1;
	double memory_gb = 0;
	bool preparing = false, dlss_frames = false;

	struct Slot { std::string dir, status, region; bool ok = false, checking = false; };

	std::mutex m;
	Slot slots[KindCount];
	std::string stage, failure;
	std::atomic<bool> detecting{ false };
	std::deque<std::string> log;
	std::atomic<State> state{ State::Idle };
	std::atomic<float> progress{ 0 };
	std::atomic<bool> cancel{ false };
	std::chrono::steady_clock::time_point started, finished;
	std::function<void(float, const std::string&)> on_progress;

	Processes procs;

	CheckProgress report;
	std::atomic<State> check_state{ State::Idle };
	std::atomic<bool> check_cancel{ false };

	double free_gb() const
	{
		std::error_code ec;
		fs::path at = work;
		while (at.has_relative_path() && !fs::exists(at, ec))
			at = at.parent_path();
		const auto s = fs::space(at, ec);
		return ec ? 1e9 : (double)s.available / 1e9;
	}

	bool check_files()
	{
		check_cancel = false;
		check_state = State::Running;
		report.bytes = report.total = 0;
		report.files = report.file_total = 0;
		std::vector<CheckRoot> roots;
		{
			std::lock_guard l(report.m);
			report.issues.clear();
		}
		{
			std::lock_guard l(m);
			const char* label[KindCount] = { "Base game", "Update", "DLC" };
			for (int k = 0; k < KindCount; k++)
				if (slots[k].ok)
					roots.push_back({ from_u8(slots[k].dir), label[k], k });
		}
		const bool done = check_game_files(roots, std::clamp((int)std::thread::hardware_concurrency() / 2, 2, 12), check_cancel, report);
		check_state = done ? State::Done : State::Cancelled;
		return done && report.issues.empty();
	}

	void add_log(const std::string& line)
	{
		std::lock_guard l(m);
		log.push_back(line);
		while (log.size() > 400)
			log.pop_front();
	}

	void set(float p, const std::string& s)
	{
		progress = p;
		{
			std::lock_guard l(m);
			stage = s;
		}
		if (on_progress)
			on_progress(p, s);
	}

	void check(int kind, const std::string& dir)
	{
		{
			std::lock_guard l(m);
			Slot& sl = slots[kind];
			sl.dir = dir;
			sl.ok = false;
			sl.region.clear();
			sl.checking = !dir.empty();
			sl.status = dir.empty() ? "" : "Checking...";
		}
		if (dir.empty())
			return;
		const fs::path path = title_folder(from_u8(dir), kind);
		const TitleInfo t = identify(path);
		const char* region = region_of(t.tid);
		std::string status;
		std::error_code ec;
		bool ok = false;
		const fs::path program = kind == Update ? find_rpx(path) : fs::path();
		const bool right_program = !program.empty() && sha256_file(program) == ini["rpx_sha256"];
		const bool fits = holds(path, kind) || right_program;
		if (t.tid.empty() && !fits)
			status = "No Breath of the Wild files were found here. Pick the folder that has code, content and meta in it.";
		else if (kind_of(t) != kind && !fits)
			status = kind_of(t) < 0 ? "This is not Breath of the Wild." :
				std::string("This is the ") + kKindName[kind_of(t)] + " folder, not the " + kKindName[kind] + " one.";
		else if (kind == Base && !fs::is_directory(in(path, "content"), ec))
			status = "The content folder is missing.";
		else if (kind == Update && kind_of(t) == Update && !t.version.empty() && t.version != "208")
			status = "This update is v" + t.version + "; Sheikah Recomp needs v208.";
		else if (kind == Update && !right_program)
			status = std::string("code") + kSlash + "U-King.rpx is missing or is not the v208 program.";
		else if (kind == Dlc && !fs::is_directory(in(path, "content"), ec))
			status = "The content folder is missing.";
		else
		{
			ok = true;
			status = std::string(kind == Base ? "Base game" : kind == Update ? "Update v208" : "DLC") + (region ? std::string(" (") + region + ")" : std::string()) + " found.";
		}
		std::lock_guard l(m);
		Slot& sl = slots[kind];
		if (sl.dir == dir)
		{
			sl.dir = ok ? u8(path) : dir;
			sl.ok = ok;
			sl.status = status;
			sl.region = ok && region ? region : "";
			sl.checking = false;
		}
	}

	std::string problem()
	{
		if (!os::has_sse42())
			return kTooOld;
		std::lock_guard l(m);
		for (int k = 0; k < KindCount; k++)
			if (slots[k].checking)
				return "Checking the game folders";
		if (!slots[Base].ok)
			return "Pick the base game folder";
		if (!slots[Update].ok)
			return "Pick the update (v208) folder";
		if (!slots[Dlc].dir.empty() && !slots[Dlc].ok)
			return "The DLC folder is not valid; clear it or pick another";
		for (int k : { Update, Dlc })
			if (slots[k].ok && !slots[k].region.empty() && !slots[Base].region.empty() && slots[k].region != slots[Base].region)
				return std::string("The ") + (k == Update ? "update" : "DLC") + " is " + slots[k].region + " but the base game is " +
					slots[Base].region;
		return {};
	}

	void save_paths()
	{
		const fs::path dir = os::user_root();
		if (dir.empty())
			return;
		std::error_code ec;
		fs::create_directories(dir, ec);
		std::vector<std::string> lines;
		{
			std::ifstream f(dir / "settings.ini");
			for (std::string line; std::getline(f, line);)
				if (line.rfind("base=", 0) != 0 && line.rfind("update=", 0) != 0 && line.rfind("dlc=", 0) != 0)
					lines.push_back(line);
		}
		std::lock_guard l(m);
		std::ofstream o(dir / "settings.ini", std::ios::trunc);
		o << "base=" << slots[Base].dir << "\nupdate=" << slots[Update].dir << "\ndlc=" << (slots[Dlc].ok ? slots[Dlc].dir : "") << "\n";
		for (auto& line : lines)
			o << line << "\n";
	}

	int run(const std::vector<std::string>& args, const fs::path& cwd, const std::function<void(const std::string&)>& on_line, const Processes::Settings& env = {})
	{
		return procs.run(args, cwd, env, cancel, on_line);
	}

	void stop()
	{
		cancel = true;
		procs.stop();
	}

	bool fail(const std::string& why)
	{
		{
			std::lock_guard l(m);
			failure = why;
		}
		add_log("error: " + why);
		state = cancel ? State::Cancelled : State::Failed;
		finished = std::chrono::steady_clock::now();
		return false;
	}

	std::string compile_stamp() const
	{
		std::vector<fs::path> files{ payload / "compile.rsp" };
		std::error_code ec;
		for (auto& e : fs::recursive_directory_iterator(payload / "include", ec))
			if (e.is_regular_file(ec))
				files.push_back(e.path());
		std::sort(files.begin(), files.end());
		std::string all;
		for (const fs::path& f : files)
			all += u8(f.filename()) + " " + sha256_file(f) + "\n";
		for (const char* key : { "version", "compiler" })
			if (const auto it = ini.find(key); it != ini.end())
				all += it->second + "\n";
		for (const fs::path& f : { payload / "toolchain" / "bin" / kCompiler, payload / "pgo" / "sheikah.profdata" })
		{
			const auto size = fs::file_size(f, ec);
			all += std::to_string(ec ? 0 : size) + "\n";
		}
		if (!os::has_avx2())
			all += kSse42;
		return os::sha256(all.data(), all.size());
	}

	std::string release_stamp() const
	{
		std::vector<fs::path> files{ payload / "link.rsp" };
		std::error_code ec;
		for (const char* folder : { "app", "recompiler" })
			for (auto& e : fs::recursive_directory_iterator(payload / folder, ec))
				if (e.is_regular_file(ec) && e.path().extension() != ".pyc")
					files.push_back(e.path());
		std::sort(files.begin(), files.end());
		std::string all = compile_stamp() + "\n";
		for (const fs::path& f : files)
			all += u8(f.filename()) + " " + sha256_file(f) + "\n";
		return os::sha256(all.data(), all.size());
	}

	void write_stamp(const std::string& release)
	{
		std::lock_guard l(m);
		std::ofstream o(work / "build.stamp");
		o << "version=" << ini["version"] << "\nrelease=" << release << "\navx2=" << os::has_avx2() << "\nbase=" << slots[Base].dir << "\nupdate=" << slots[Update].dir
		  << "\ndlc=" << slots[Dlc].dir << "\n";
	}

	bool work_is_apart() const { return work.parent_path() != payload; }

	std::string response(const char* name) const
	{
		if (kLibrary || !work_is_apart())
			return "@" + u8(payload / name);
		const std::string home = u8_generic(payload) + "/";
		std::ifstream in(payload / name);
		std::ofstream out(work / name, std::ios::binary);
		std::string word;
		bool quoted = false;
		const auto finish = [&] {
			const size_t at = word.rfind("-I../", 0) == 0 ? 2 : 0;
			if (word.compare(at, 3, "../") == 0)
				word.replace(at, 3, home);
			if (!word.empty())
				out << '"' << word << "\"\n";
			word.clear();
		};
		for (char c; in.get(c);)
		{
			if (c == '"')
				quoted = !quoted;
			else if (!quoted && isspace((unsigned char)c))
				finish();
			else
				word += c;
		}
		finish();
		return "@" + u8(work / name);
	}

	void drop_old_objects(const fs::path& objects)
	{
		const std::string now = compile_stamp();
		std::string before;
		{
			std::ifstream f(work / "compile.stamp");
			std::getline(f, before);
		}
		if (now == before)
			return;
		std::error_code ec;
		std::vector<fs::path> old;
		for (auto& e : fs::directory_iterator(objects, ec))
			if (e.path().extension() == kObject)
				old.push_back(e.path());
		for (const fs::path& p : old)
			fs::remove(p, ec);
		std::ofstream(work / "compile.stamp") << now << "\n";
	}

	bool build()
	{
		cancel = false;
		started = std::chrono::steady_clock::now();
		state = State::Running;
		{
			std::lock_guard l(m);
			failure.clear();
			log.clear();
		}
		if (std::string why = problem(); !why.empty())
			return fail(why);
		std::string dir;
		{
			std::lock_guard l(m);
			dir = slots[Update].dir;
		}
		fs::path rpx = find_rpx(from_u8(dir));
		if (rpx.empty())
			return fail("U-King.rpx not found in " + dir);
		std::error_code ec;
		const fs::path gen = work / "generated", objdir = work / "CMakeFiles" / "sheikah_guest.dir" / "generated";
		fs::create_directories(gen, ec);
		fs::create_directories(objdir, ec);

		if (!fs::is_directory(objdir, ec))
			return fail("could not write to " + u8(work));
		const std::string release = release_stamp();
		if (preparing)
			fs::remove(work / "build.stamp", ec);
		std::vector<fs::path> partial;
		for (auto& e : fs::directory_iterator(objdir, ec))
			if (e.path().extension() == ".tmp")
				partial.push_back(e.path());
		for (const fs::path& p : partial)
			fs::remove(p, ec);
		drop_old_objects(objdir);

		set(0.0f, "Checking the game files");
		if (sha256_file(rpx) != ini["rpx_sha256"])
			return fail("U-King.rpx is not Breath of the Wild v208");

		set(0.0f, "Recompiling the game code");
		const std::vector<std::string> recompile{ u8(payload / "python" / "bin" / kPython), "-X", "utf8", "-u", "-B",
			u8(payload / "recompiler" / "recompile.py"), u8(rpx), u8(gen), "--progress" };
		Processes::Settings python_home;
		if (kLibrary)
			python_home = { { "PYTHONHOME", u8(payload / "python") }, { "PYTHONPATH", "" } };
		int rc = run(recompile, payload, [&](const std::string& l) {
			float f;
			if (sscanf(l.c_str(), "progress %f", &f) == 1)
				set(0.15f * f, "Recompiling the game code");
			else
				add_log(l);
		}, python_home);
		if (rc != 0)
			return fail(cancel ? "cancelled" : "the recompiler failed (exit code " + std::to_string(rc) + ")");

		struct Unit { fs::path src, obj; uintmax_t size; };
		std::vector<Unit> units;
		uintmax_t total = 0;
		for (auto& e : fs::directory_iterator(gen, ec))
			if (e.path().extension() == ".cpp")
			{
				Unit u{ e.path(), objdir / from_u8(u8(e.path().filename()) + kObject), e.file_size(ec) };
				total += u.size;
				units.push_back(u);
			}
		const bool generated = !units.empty();
		if (const fs::path extra = payload / "include" / "game_library.cpp"; kLibrary && fs::exists(extra, ec))
		{
			units.push_back({ extra, objdir / (std::string("game_library.cpp") + kObject), fs::file_size(extra, ec) });
			total += units.back().size;
		}
		std::sort(units.begin(), units.end(), [](const Unit& a, const Unit& b) { return a.size > b.size; });
		if (!generated)
			return fail("the recompiler wrote no code");

		std::vector<std::string> pgo;
		const fs::path shipped = payload / "pgo";
		if (fs::exists(shipped / "sheikah.profdata", ec))
		{
			pgo = { "-fprofile-use=" + u8(shipped / "sheikah.profdata"), "-Wno-profile-instr-unprofiled", "-Wno-profile-instr-out-of-date",
				"-Wno-backend-plugin", "-mllvm", "-pgso=false" };
		}
		else if (fs::is_directory(shipped, ec))
		{
			std::string mangled = u8(work);
			std::replace(mangled.begin(), mangled.end(), ':', '~');
			mangled.erase(0, mangled.find_first_not_of('/'));
			const fs::path pgo_root = work / "p";
			const fs::path dest = pgo_root / from_u8(mangled);
			fs::create_directories(dest, ec);
			for (auto& e : fs::directory_iterator(shipped, ec))
				fs::copy_file(e.path(), dest / e.path().filename(), fs::copy_options::update_existing, ec);
			pgo = { "-fprofile-use=" + u8(pgo_root), "-fprofile-partial-training", "-fprofile-correction", "-Wno-missing-profile", "-Wno-coverage-mismatch" };
		}

		const fs::path gxx = payload / "toolchain" / "bin" / (ini["compiler"].empty() ? kCompiler : ini["compiler"]);
		std::vector<std::string> compile{ u8(gxx), response("compile.rsp") };
		compile.insert(compile.end(), pgo.begin(), pgo.end());
		if (!os::has_avx2())
		{
			add_log("This processor has no AVX2: compiling for SSE 4.2");
			compile.push_back(kSse42);
		}
		if (kLibrary)
			compile.insert(compile.end(), { "-I" + u8(payload / "include"), "-isystem", u8(payload / "include" / "alone"), "-Igenerated" });
		struct Turn { size_t unit; int tries; };
		std::deque<Turn> waiting;
		for (size_t i = 0; i < units.size(); i++)
			waiting.push_back({ i, 0 });
		int working = jobs, compiling = 0;
		size_t ready = 0;
		std::deque<std::chrono::steady_clock::time_point> begun;
		std::atomic<uintmax_t> done{ 0 };
		std::atomic<bool> failed{ false };
		std::mutex fm;
		std::string first_error;
		auto room = [&] {
			std::lock_guard l(fm);
			const auto now = std::chrono::steady_clock::now();
			while (!begun.empty() && now - begun.front() > std::chrono::seconds(15))
				begun.pop_front();
			if (compiling && (double)os::memory_free() / (1u << 30) < 0.5 + 0.4 * (begun.size() + 1))
				return false;
			begun.push_back(now);
			compiling++;
			return true;
		};
		auto worker = [&] {
			for (;;)
			{
				Turn turn;
				{
					std::lock_guard l(fm);
					if (waiting.empty() || failed || cancel)
					{
						working--;
						return;
					}
					turn = waiting.front();
					waiting.pop_front();
				}
				const Unit& u = units[turn.unit];
				std::error_code e2;
				const bool fresh = fs::exists(u.obj, e2) && fs::last_write_time(u.obj, e2) >= fs::last_write_time(u.src, e2);
				if (!fresh)
				{
					while (!room())
					{
						if (failed || cancel)
						{
							std::lock_guard l(fm);
							working--;
							return;
						}
						std::this_thread::sleep_for(std::chrono::milliseconds(250));
					}
					std::vector<std::string> c = compile;
					const bool own = u.src.parent_path() == gen;
					c.insert(c.end(), { "-c", own ? u8_generic(fs::relative(u.src, work, e2)) : u8(u.src), "-o", u8_generic(fs::relative(u.obj, work, e2)) });
					std::string out;
					int r = run(c, work, [&](const std::string& l) { out += l + "\n"; });
					{
						std::lock_guard l(fm);
						compiling--;
					}
					if (r != 0)
					{
						fs::remove(u.obj, e2);
						std::lock_guard l(fm);
						if (cancel || failed)
						{
							working--;
							return;
						}
						if (working == 1 && turn.tries >= 2)
						{
							failed = true;
							first_error = u8(u.src.filename()) + " (exit code " + std::to_string(r) + "):\n" + out.substr(0, 4000);
							working--;
							return;
						}
						waiting.push_front({ turn.unit, turn.tries + 1 });
						if (working > 1)
						{
							working--;
							return;
						}
						continue;
					}
				}
				done += u.size;
				size_t made;
				{
					std::lock_guard l(fm);
					made = ++ready;
				}
				set(0.15f + 0.8f * (float)done / (float)total, "Compiling the game code (" +
					std::to_string(made) + " of " + std::to_string(units.size()) + " files)");
			}
		};
		set(0.15f, "Compiling the game code");
		std::vector<std::thread> pool;
		for (int i = 0; i < jobs; i++)
			pool.emplace_back(worker);
		for (auto& t : pool)
			t.join();
		if (cancel)
			return fail("cancelled");
		if (failed)
		{
			add_log(first_error);
			return fail("the compiler failed, see the log");
		}

		set(0.95f, kLibrary ? "Linking the game" : "Linking SheikahRecomp.exe");
		{
			std::ofstream o(work / "objects.rsp");
			for (const Unit& u : units)
				o << "\"" << u8_generic(fs::relative(u.obj, work, ec)) << "\"\n";
		}
		const fs::path tmp = work / kProduct;
		std::vector<std::string> link{ u8(gxx), response("link.rsp") };
		if (kLibrary)
			link.push_back("@objects.rsp");
		if (const fs::path system = payload / "toolchain" / "lib" / "libSystem.tbd"; fs::exists(system, ec))
			link.push_back(u8(system));
		link.insert(link.end(), { "-o", u8(tmp) });
		rc = run(link, work, [&](const std::string& l) { add_log(l); });
		if (rc != 0)
			return fail(cancel ? "cancelled" : "linking failed, see the log");
		if (!replace_file(tmp, output))
			return fail("could not write " + u8(output) + " (is the game still running?)");
		save_paths();
		write_stamp(release);
		finished = std::chrono::steady_clock::now();
		set(1.0f, "Ready");
		state = State::Done;
		return true;
	}

	bool built() const
	{
		std::error_code ec;
		if (!fs::exists(output, ec))
			return false;
		auto stamp = load_ini(work / "build.stamp");
		auto it = ini.find("version");
		return it != ini.end() && stamp["version"] == it->second && (stamp["avx2"] != "0") == os::has_avx2();
	}

	void auto_detect(bool again = false)
	{
		detecting = true;
		struct Done { std::atomic<bool>& f; ~Done() { f = false; } } done{ detecting };
		std::error_code ec;
		auto stamp = load_ini(work / "build.stamp");
		bool found[KindCount] = {};
		const char* keys[KindCount] = { "base", "update", "dlc" };
		for (int k = 0; k < KindCount; k++)
			if (!again && !stamp[keys[k]].empty() && fs::is_directory(from_u8(stamp[keys[k]]), ec))
			{
				check(k, stamp[keys[k]]);
				found[k] = true;
			}
		if (again)
		{
			std::lock_guard l(m);
			for (int k = 0; k < KindCount; k++)
				found[k] = slots[k].ok;
		}
		if (found[Base] && found[Update] && !again)
			return;
		for (const fs::path& top : os::game_places())
		{
			if (found[Base] && found[Update] && found[Dlc])
				return;
			ec.clear();
			fs::recursive_directory_iterator it(top, fs::directory_options::skip_permission_denied, ec), end;
			for (; it != end && !ec; it.increment(ec))
			{
				if (it.depth() > 4 || !it->is_directory(ec))
				{
					it.disable_recursion_pending();
					continue;
				}
				if (!fs::exists(in(it->path(), "meta/meta.xml"), ec))
					continue;
				it.disable_recursion_pending();
				const int k = kind_of(read_meta(it->path()));
				if (k >= 0 && !found[k])
				{
					check(k, u8(it->path()));
					{
						std::lock_guard l(m);
						found[k] = slots[k].ok;
					}
					if (k == Update && !found[Base] && holds(it->path(), Base))
					{
						check(Base, u8(it->path()));
						std::lock_guard l(m);
						found[Base] = slots[Base].ok;
					}
				}
			}
		}
	}
};

std::string duration(double s)
{
	char b[32];
	int m = (int)(s / 60);
	snprintf(b, sizeof b, m ? "%d min %02d s" : "%d s", m ? m : (int)s, (int)s % 60);
	return b;
}

int wrong_input(Builder& b)
{
	constexpr const char* kInputs[KindCount] = { "game", "update", "dlc" };
	const std::string why = b.problem();
	int k = Base;
	if (!b.slots[Base].ok)
		k = Base;
	else if (!b.slots[Update].ok)
		k = Update;
	else if (!b.slots[Dlc].dir.empty() && !b.slots[Dlc].ok)
		k = Dlc;
	else
		k = !b.slots[Update].region.empty() && b.slots[Update].region != b.slots[Base].region ? Update : Dlc;
	const Builder::Slot& slot = b.slots[k];
	printf("wrong-input %s %s\n", kInputs[k], slot.ok || slot.status.empty() ? (why + ".").c_str() : slot.status.c_str());
	return 1;
}

#ifdef _WIN32
constexpr const char* kDlssFrames = "nvngx_dlssg.dll";
constexpr const char* kDlssFramesFrom = "https://raw.githubusercontent.com/NVIDIA/DLSS/9981c6350dc58c0ce21f024fd65e31e851c31689/lib/Windows_x86_64/rel/nvngx_dlssg.dll";
constexpr const char* kDlssFramesSum = "8d59d49b36410dd6b62fef2503a5871d347415bd85d943fa0848563a95dd50c7";

bool fetch_dlss_frames(Builder& b)
{
	const fs::path to = b.root / kDlssFrames, part = b.root / "nvngx_dlssg.part";
	if (sha256_file(to) == kDlssFramesSum)
		return true;
	printf("progress 0 Downloading NVIDIA's frame generation\n");
	fflush(stdout);
	const char* windows = getenv("SystemRoot");
	const fs::path curl = fs::path(windows ? windows : "C:\\Windows") / "System32" / "curl.exe";
	std::string said;
	b.run({ u8(curl), "-fsSL", "--retry", "2", "--connect-timeout", "20", "-o", u8(part), kDlssFramesFrom }, b.root, [&](const std::string& line) { said = line; });
	const bool whole = sha256_file(part) == kDlssFramesSum, kept = whole && replace_file(part, to);
	std::error_code ec;
	fs::remove(part, ec);
	if (!kept)
		printf("NVIDIA's frame generation could not be %s. Try again, or set the game up without it. %s\n", whole ? "saved" : "downloaded", said.c_str());
	return kept;
}
#endif

int run_console(Builder& b, const std::string (&dirs)[KindCount], bool check_only)
{
	os::use_terminal();
	if (b.preparing)
	{
		printf("progress 0 Checking the game folders\n");
		fflush(stdout);
	}
	for (int k = 0; k < KindCount; k++)
		b.check(k, dirs[k]);
	if (!os::has_sse42())
	{
		printf("%s.\n", kTooOld);
		return 1;
	}
	if (b.preparing)
	{
		if (!b.problem().empty())
			return wrong_input(b);
#ifdef _WIN32
		if (b.dlss_frames && !fetch_dlss_frames(b))
			return 1;
#endif
		std::error_code ec;
		fs::create_directories(os::user_root() / "mods", ec);
		const std::string release = b.release_stamp();
		if (b.built() && load_ini(b.work / "build.stamp")["release"] == release)
		{
			b.save_paths();
			b.write_stamp(release);
			printf("progress 1 Already built\n");
			return 0;
		}
		if (!fs::exists(b.work / "compile.stamp", ec) && b.free_gb() < 3)
		{
			printf("There is not enough free space. The build needs about 3 GB on this drive.\n");
			return 1;
		}
	}
	for (int k = 0; k < KindCount; k++)
		if (!b.slots[k].dir.empty() && !b.slots[k].ok)
		{
			printf("error: %s: %s\n", kKindName[k], b.slots[k].status.c_str());
			return 1;
		}
	if (std::string why = b.problem(); !why.empty())
	{
		printf("error: %s\n", why.c_str());
		return 1;
	}
	if (check_only)
	{
		const bool ok = b.check_files();
		for (auto& i : b.report.issues)
			printf("%s: %s\n", i.file.c_str(), i.why.c_str());
		printf("%u files checked, %zu problems\n", b.report.files.load(), b.report.issues.size());
		return ok ? 0 : 1;
	}
	std::string last;
	b.on_progress = [&](float p, const std::string& s) {
		static std::mutex pm;
		std::lock_guard l(pm);
		char line[512];
		snprintf(line, sizeof line, "progress %.3f %s", p, s.c_str());
		if (last != line)
		{
			printf("%s\n", line);
			fflush(stdout);
			last = line;
		}
	};
	const bool ok = b.build();
	if (!ok)
	{
		for (auto& l : b.log)
			printf("%s\n", l.c_str());
		return 1;
	}
	printf("built %s in %s\n", u8(b.output).c_str(),
		duration(std::chrono::duration<double>(b.finished - b.started).count()).c_str());
	return 0;
}

SDL_Texture* load_texture(SDL_Renderer* r, const fs::path& p, int* w, int* h)
{
	SDL_Surface* s = SDL_LoadPNG(u8(p).c_str());
	if (!s)
		s = SDL_LoadBMP(u8(p).c_str());
	if (!s)
		return nullptr;
	*w = s->w;
	*h = s->h;
	SDL_Texture* t = SDL_CreateTextureFromSurface(r, s);
	SDL_DestroySurface(s);
	return t;
}

struct Pick { Builder* b; int kind; };
Pick g_picks[KindCount];

void SDLCALL folder_picked(void* user, const char* const* list, int)
{
	auto* pk = static_cast<Pick*>(user);
	if (list && list[0])
	{
		std::string dir = list[0];
		Builder* b = pk->b;
		const int kind = pk->kind;
		std::thread([b, kind, dir] { b->check(kind, dir); }).detach();
	}
}

std::string elide(const std::string& s, float maxw)
{
	if (ImGui::CalcTextSize(s.c_str()).x <= maxw)
		return s;
	size_t head = s.find(kSlash);
	head = head == std::string::npos ? 0 : s.find(kSlash, head + 1);
	head = head == std::string::npos ? 0 : head + 1;
	for (size_t t = head; t < s.size(); t++)
		if (s[t] == kSlash)
		{
			std::string r = s.substr(0, head) + "..." + s.substr(t);
			if (ImGui::CalcTextSize(r.c_str()).x <= maxw)
				return r;
		}
	return kit::fit(s, maxw);
}

enum Step { StepFiles, StepCheck, StepBuild, StepPlay, StepCount };
const char* const kStepName[StepCount] = { "Game files", "Check", "Build", "Play" };
enum class Mark { None, Good, Bad, Busy };

void draw_mark(ImDrawList* dl, ImVec2 c, float r, Mark m, double now)
{
	const float t = std::max(1.5f, r * 0.26f);
	if (m == Mark::Good)
	{
		const ImVec2 p[3] = { ImVec2(c.x - r * 0.75f, c.y), ImVec2(c.x - r * 0.15f, c.y + r * 0.6f), ImVec2(c.x + r * 0.8f, c.y - r * 0.6f) };
		dl->AddPolyline(p, 3, kit::col(kit::good_v()), 0, t);
	}
	else if (m == Mark::Bad)
	{
		dl->AddLine(ImVec2(c.x, c.y - r * 0.8f), ImVec2(c.x, c.y + r * 0.2f), kit::col(kit::warn_v()), t);
		dl->AddCircleFilled(ImVec2(c.x, c.y + r * 0.75f), t * 0.6f, kit::col(kit::warn_v()), 12);
	}
	else if (m == Mark::Busy)
	{
		const float a = (float)std::fmod(now * 5.0, 6.2831853);
		dl->PathArcTo(c, r * 0.8f, a, a + 4.2f, 24);
		dl->PathStroke(kit::col(kit::accent_v()), 0, t);
	}
}

void progress_bar(float v, float w)
{
	const float h = std::max(6.0f, std::round(ImGui::GetTextLineHeight() * 0.36f));
	const ImVec2 p = ImGui::GetCursorScreenPos();
	ImDrawList* dl = ImGui::GetWindowDrawList();
	dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kit::col(kit::text_v(0.12f)), h / 2);
	if (v > 0)
		dl->AddRectFilled(p, ImVec2(p.x + std::max(h, w * std::min(v, 1.0f)), p.y + h), kit::col(kit::accent_v()), h / 2);
	ImGui::Dummy(ImVec2(w, h));
}

void space(float lines) { ImGui::Dummy(ImVec2(0, ImGui::GetTextLineHeight() * lines)); }

int run_gui(Builder& b)
{
	namespace ld = sheikah_loading;
	if (!SDL_Init(SDL_INIT_VIDEO))
		return 1;
	SDL_InitSubSystem(SDL_INIT_GAMEPAD);
	const float dpi = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
	const float scale = dpi > 0 ? dpi : 1.0f;
	SDL_Window* win = SDL_CreateWindow("Sheikah Builder", (int)(1120 * scale), (int)(700 * scale),
		SDL_WINDOW_RESIZABLE | (getenv("SHEIKAH_HIDDEN") ? SDL_WINDOW_HIDDEN : 0));
	SDL_Renderer* ren = win ? SDL_CreateRenderer(win, nullptr) : nullptr;
	if (!win || !ren)
		return 1;
	SDL_SetWindowMinimumSize(win, (int)(820 * scale), (int)(560 * scale));
	SDL_SetRenderVSync(ren, 1);
	os::window_icon(win);

	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
	ImFontConfig cfg;
	cfg.OversampleH = 2;
	const float font_px = std::round(17.0f * scale);
	ImFont* body = nullptr;
	std::error_code ec;
	for (const std::string& f : os::fonts(os::Letters::Plain))
		if (fs::exists(from_u8(f), ec) && (body = kit::font_file(io.Fonts, f, font_px, &cfg)))
			break;
	if (!body)
		body = io.Fonts->AddFontDefault();
	ImFont* title = body;
	for (auto& e : fs::directory_iterator(b.root / "fonts", ec))
		if (e.path().extension() == ".otf" || e.path().extension() == ".ttf")
		{
			if (ImFont* f = kit::font_file(io.Fonts, u8(e.path()), std::round(29.0f * scale), &cfg))
				title = f;
			break;
		}
	kit::style(scale * 0.85f);
	ImGui_ImplSDL3_InitForSDLRenderer(win, ren);
	ImGui_ImplSDLRenderer3_Init(ren);

	std::vector<ld::Slide> slides;
	std::vector<fs::path> images;
	for (auto& e : fs::directory_iterator(b.root / "images", ec))
	{
		const std::string x = u8(e.path().extension());
		if (os::same_text(x, ".png") || os::same_text(x, ".bmp"))
			images.push_back(e.path());
	}
	std::sort(images.begin(), images.end());
	for (auto& p : images)
	{
		int w = 0, h = 0;
		if (SDL_Texture* t = load_texture(ren, p, &w, &h))
			slides.push_back({ (ImTextureID)(intptr_t)t, w, h });
	}

	std::thread([&b] { b.auto_detect(); }).detach();
	std::thread worker, checker;
	bool quit = false, play = false, show_log = false;
	int step = b.built() ? StepPlay : StepFiles, shortcut = 0;
	State before = State::Idle;
	const Uint64 t0 = SDL_GetTicksNS();
	const char* shot = getenv("SHEIKAH_BUILDER_SHOT");
	const double shot_at = getenv("SHEIKAH_BUILDER_SHOT_AT") ? atof(getenv("SHEIKAH_BUILDER_SHOT_AT")) : 2.0;
	const char* auto_run = getenv("SHEIKAH_BUILDER_RUN");
	if (const char* l = getenv("SHEIKAH_BUILDER_SHOW_LOG"))
		show_log = *l == '1';
	if (const char* s = getenv("SHEIKAH_BUILDER_STEP"))
		step = std::clamp(atoi(s), 0, StepCount - 1);
	auto start_check = [&] {
		if (checker.joinable())
			checker.join();
		b.check_state = State::Running;
		checker = std::thread([&b] { b.check_files(); });
	};
	auto start_build = [&] {
		if (worker.joinable())
			worker.join();
		b.state = State::Running;
		worker = std::thread([&b] { b.build(); });
	};
	while (!quit)
	{
		SDL_Event ev;
		while (SDL_PollEvent(&ev))
		{
			ImGui_ImplSDL3_ProcessEvent(&ev);
			if (ev.type == SDL_EVENT_QUIT)
				quit = true;
		}
		ImGui_ImplSDLRenderer3_NewFrame();
		ImGui_ImplSDL3_NewFrame();
		ImGui::NewFrame();

		const double now = (double)(SDL_GetTicksNS() - t0) / 1e9;
		const ImVec2 size = io.DisplaySize;
		ImDrawList* bg = ImGui::GetBackgroundDrawList();
		bg->AddRectFilled(ImVec2(0, 0), size, IM_COL32(0, 0, 0, 255));
		ld::draw_slideshow(bg, slides.data(), slides.size(), size, 1.0f, now, 6.0);

		const State st = b.state, cs = b.check_state;
		const bool running = st == State::Running, checking = cs == State::Running;
		Builder::Slot slots[KindCount];
		std::string stage, failure;
		{
			std::lock_guard l(b.m);
			for (int k = 0; k < KindCount; k++)
				slots[k] = b.slots[k];
			stage = b.stage;
			failure = b.failure;
		}
		const std::string problem = b.problem();
		const bool ready = problem.empty(), built = b.built();
		size_t issues = 0;
		{
			std::lock_guard l(b.report.m);
			issues = b.report.issues.size();
		}
		if (st == State::Done && before == State::Running)
			step = StepPlay;
		before = st;
		if (auto_run && ready)
		{
			if (std::string(auto_run) == "check")
				start_check();
			else if (std::string(auto_run) == "build")
				start_build();
			auto_run = nullptr;
		}

		const ImGuiStyle& gs = ImGui::GetStyle();
		const float em = ImGui::GetTextLineHeight();
		const float edge = std::round(std::min(size.x, size.y) * 0.045f);
		const ImVec2 panel(std::min(size.x - edge * 2, em * 52), std::min(size.y - edge * 2, em * 32));
		ImGui::SetNextWindowPos(ImVec2((size.x - panel.x) / 2, (size.y - panel.y) / 2));
		ImGui::SetNextWindowSize(panel);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
		ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.035f, 0.055f, 0.07f, 0.94f));
		ImGui::Begin("##builder", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		ImGui::PopStyleColor();
		ImGui::PopStyleVar();
		ImDrawList* dl = ImGui::GetWindowDrawList();
		const ImVec2 o = ImGui::GetWindowPos();
		const float side = std::round(em * 13.5f), pad = std::round(em * 1.3f);
		dl->AddRectFilled(o, ImVec2(o.x + side, o.y + panel.y), kit::col(ImVec4(0, 0, 0, 0.22f)), gs.WindowRounding, ImDrawFlags_RoundCornersLeft);
		dl->AddText(title, title->FontSize * 0.86f, ImVec2(o.x + pad, o.y + pad), kit::col(kit::text_v()), "Sheikah Builder");
		ImGui::SetCursorPos(ImVec2(pad, pad + title->FontSize));
		ImGui::TextDisabled("Version %s", b.ini["version"].c_str());

		const Mark marks[StepCount] = {
			ready ? Mark::Good : b.detecting || slots[Base].checking || slots[Update].checking ? Mark::Busy : Mark::Bad,
			checking ? Mark::Busy : cs != State::Done ? Mark::None : issues ? Mark::Bad : Mark::Good,
			running ? Mark::Busy : st == State::Failed ? Mark::Bad : built ? Mark::Good : Mark::None,
			Mark::None };
		const float item_h = std::round(em * 2.1f);
		for (int i = 0; i < StepCount; i++)
		{
			ImGui::SetCursorPos(ImVec2(pad * 0.5f, pad + title->FontSize + em * 2.4f + i * (item_h + em * 0.2f)));
			const ImVec2 p = ImGui::GetCursorScreenPos();
			if (kit::nav_item(kStepName[i], step == i, side - pad, item_h))
				step = i;
			draw_mark(dl, ImVec2(p.x + side - pad - em * 1.0f, p.y + item_h / 2), em * 0.36f, marks[i], now);
		}

		const float foot = std::round(em * 3.6f);
		ImGui::SetCursorPos(ImVec2(side + pad * 1.2f, pad));
		ImGui::BeginChild("##page", ImVec2(panel.x - side - pad * 2.4f, panel.y - pad - foot), ImGuiChildFlags_NavFlattened);
		const float w = ImGui::GetContentRegionAvail().x;
		auto heading = [&](const char* h, const char* text) {
			ImGui::SetWindowFontScale(1.35f);
			ImGui::TextUnformatted(h);
			ImGui::SetWindowFontScale(1.0f);
			kit::wrapped(text, kit::text_v(0.68f));
			space(0.6f);
		};
		if (step == StepFiles)
		{
			heading("Game files", "Pick the three folders of your own copy of Breath of the Wild for Wii U. They are only read, never changed.");
			for (int k = 0; k < KindCount; k++)
			{
				ImGui::PushID(k);
				const float bw = ImGui::CalcTextSize("Browse...").x + gs.FramePadding.x * 2, cw = ImGui::CalcTextSize("Clear").x + gs.FramePadding.x * 2;
				const bool clear = k == Dlc && !slots[k].dir.empty();
				const ImVec2 p = ImGui::GetCursorScreenPos();
				const float card = em * 4.3f, bh = ImGui::GetFrameHeight(), tx = p.x + em * 2.6f;
				ImDrawList* cl = ImGui::GetWindowDrawList();
				cl->AddRectFilled(p, ImVec2(p.x + w, p.y + card), kit::col(kit::text_v(0.05f)), gs.FrameRounding);
				const Mark m = slots[k].checking || (b.detecting && slots[k].dir.empty()) ? Mark::Busy : slots[k].ok ? Mark::Good :
					slots[k].dir.empty() && k == Dlc ? Mark::None : Mark::Bad;
				draw_mark(cl, ImVec2(p.x + em * 1.3f, p.y + card / 2), em * 0.45f, m, now);
				const float right = p.x + w - em * 0.8f - bw - (clear ? cw + gs.ItemSpacing.x : 0), tw = right - tx - em * 0.6f;
				cl->AddText(ImVec2(tx, p.y + em * 0.45f), kit::col(kit::text_v()), kKindName[k]);
				const std::string dir = slots[k].dir.empty() ? (b.detecting ? "Searching your drives..." : "No folder picked") : elide(slots[k].dir, tw);
				cl->AddText(ImVec2(tx, p.y + em * 1.6f), kit::col(kit::text_v(0.62f)), dir.c_str());
				const std::string note = !slots[k].status.empty() ? slots[k].status : k == Dlc ? "You can play without it." : "";
				cl->AddText(ImVec2(tx, p.y + em * 2.75f), kit::col(slots[k].ok ? kit::good_v() : slots[k].checking || slots[k].dir.empty() ? kit::text_v(0.62f) : kit::warn_v()),
					kit::fit(note, tw).c_str());
				ImGui::SetCursorScreenPos(ImVec2(tx, p.y));
				ImGui::Dummy(ImVec2(tw, card));
				if (ImGui::IsItemHovered() && (dir != slots[k].dir || kit::fit(note, tw) != note) && !slots[k].dir.empty())
					ImGui::SetTooltip("%s\n%s", slots[k].dir.c_str(), note.c_str());
				ImGui::BeginDisabled(running || checking);
				ImGui::SetCursorScreenPos(ImVec2(right, p.y + (card - bh) / 2));
				if (kit::button("Browse...", ImVec2(bw, 0)))
				{
					g_picks[k] = { &b, k };
					SDL_ShowOpenFolderDialog(folder_picked, &g_picks[k], win, slots[k].dir.empty() ? nullptr : slots[k].dir.c_str(), false);
				}
				if (clear)
				{
					ImGui::SameLine();
					if (kit::button("Clear", ImVec2(cw, 0)))
						b.check(k, "");
				}
				ImGui::EndDisabled();
				ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + card));
				ImGui::Dummy(ImVec2(w, em * 0.15f));
				ImGui::PopID();
			}
			if (!ready && !b.detecting)
				kit::wrapped(problem.c_str(), kit::warn_v());
			ImGui::BeginDisabled(running || checking || b.detecting);
			if (kit::button("Search again"))
				std::thread([&b] { b.auto_detect(true); }).detach();
			ImGui::EndDisabled();
		}
		else if (step == StepCheck)
		{
			heading("Check", "Reads every game file and looks for missing, empty, cut short or damaged ones, which cause crashes later. "
				"It takes a minute or two and is optional.");
			if (checking || cs == State::Done || cs == State::Cancelled)
			{
				const double tot = (double)b.report.total.load(), done = (double)b.report.bytes.load();
				char line[128];
				snprintf(line, sizeof line, "%u of %u files, %.1f of %.1f GB", b.report.files.load(), b.report.file_total.load(), done / 1e9, tot / 1e9);
				progress_bar(tot > 0 ? (float)(done / tot) : 0, w);
				ImGui::TextDisabled("%s", checking && !b.report.file_total ? "Listing the files" : line);
				space(0.4f);
			}
			if (cs == State::Done && !issues)
				ImGui::TextColored(kit::good_v(), "All files look good.");
			else if (issues)
			{
				ImGui::TextColored(kit::warn_v(), "%zu problem%s found. Dump the game again or copy these files again.", issues, issues == 1 ? "" : "s");
				ImGui::BeginChild("##issues", ImVec2(0, 0), ImGuiChildFlags_NavFlattened);
				std::lock_guard l(b.report.m);
				ImGuiListClipper clip;
				clip.Begin((int)b.report.issues.size());
				while (clip.Step())
					for (int i = clip.DisplayStart; i < clip.DisplayEnd; i++)
					{
						const CheckIssue& is = b.report.issues[i];
						const float ww = ImGui::CalcTextSize(is.why.c_str()).x;
						ImGui::TextUnformatted(kit::fit(is.file, w - ww - em * 1.6f).c_str());
						ImGui::SameLine(w - ww - em * 0.8f);
						ImGui::TextDisabled("%s", is.why.c_str());
					}
				ImGui::EndChild();
			}
			else if (cs == State::Cancelled)
				ImGui::TextDisabled("The check was stopped.");
		}
		else if (step == StepBuild)
		{
			heading("Build", (std::string("Turns the game's program into ") + kMade + ". The first build takes 15 to 30 minutes. "
				"Files that did not change are not built again.").c_str());
			if (!show_log)
			{
				ImGui::BeginDisabled(running);
				float jobs = (float)b.jobs;
				const kit::Row r = kit::row_begin("##jobs", "CPU threads", !running, b.jobs != b.default_jobs, w * 0.46f);
				if (kit::row_range(r, jobs, 1, (float)std::max(1u, std::thread::hardware_concurrency()), 1, "%.0f"))
					b.jobs = (int)jobs;
				if (r.reset)
					b.jobs = b.default_jobs;
				ImGui::EndDisabled();
				ImGui::TextDisabled("Needs about %d GB of memory. This PC has %.0f GB.", b.jobs, b.memory_gb);
				if (b.jobs > b.memory_gb * 0.85f)
					kit::wrapped("Too many threads for the memory of this PC. The build may fail or become very slow.", kit::warn_v());
				if (const double left = b.free_gb(); left < 3 && !built)
					ImGui::TextColored(kit::warn_v(), "Only %.1f GB free on this drive. The build needs about 3 GB.", left);
				space(0.8f);
			}
			if (running)
			{
				const float v = b.progress;
				const double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - b.started).count();
				ImGui::Text("%s", stage.empty() ? "Starting" : stage.c_str());
				char pct[16];
				snprintf(pct, sizeof pct, "%d%%", (int)(v * 100));
				ImGui::SameLine(w - ImGui::CalcTextSize(pct).x);
				ImGui::TextColored(kit::accent_v(), "%s", pct);
				progress_bar(v, w);
				ImGui::TextDisabled("%s", (duration(el) + " so far" + (v > 0.2f ? ", about " + duration(el / v * (1 - v)) + " left" : "")).c_str());
			}
			else if (st == State::Failed)
				kit::wrapped(("The build failed: " + failure).c_str(), kit::bad_v());
			else if (st == State::Cancelled)
				ImGui::TextDisabled("The build was stopped. Building again continues where it stopped.");
			else if (!ready)
				kit::wrapped((problem + ".").c_str(), kit::warn_v());
			else if (built)
				ImGui::TextColored(kit::good_v(), "%s is built and up to date.", kBuilt);
			space(0.4f);
			if (kit::button(show_log ? "Hide log" : "Show log"))
				show_log = !show_log;
			if (show_log)
			{
				ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0.25f));
				ImGui::BeginChild("##log", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding);
				{
					std::lock_guard l(b.m);
					if (b.log.empty())
						ImGui::TextDisabled("Nothing logged yet.");
					for (auto& line : b.log)
						ImGui::TextUnformatted(line.c_str());
				}
				if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY())
					ImGui::SetScrollHereY(1.0f);
				ImGui::EndChild();
				ImGui::PopStyleColor();
			}
		}
		else
		{
			heading("Play", built ? (std::string(kBuilt) + " is ready. Press F1 or both sticks in the game to open its menu.").c_str() :
				"The game is not built yet. Finish the Build step first.");
			ImGui::BeginDisabled(!built);
			if (shortcut_possible() && kit::button("Create a desktop shortcut"))
				shortcut = make_shortcut(b.output, b.root, os::user_root()) ? 1 : 2;
			if (shortcut)
			{
				ImGui::SameLine();
				ImGui::AlignTextToFramePadding();
				ImGui::TextColored(shortcut == 1 ? kit::good_v() : kit::warn_v(), shortcut == 1 ? "Done" : "Could not write to the desktop");
			}
			ImGui::EndDisabled();
			if (kit::button("Open the program folder"))
				open_folder(b.root);
			if (kit::button("Open the settings and saves folder"))
			{
				std::error_code e2;
				fs::create_directories(os::user_root(), e2);
				open_folder(os::user_root());
			}
			space(0.6f);
			kit::wrapped(kLibrary ? "What is built here contains code from your copy of the game. Do not share it." :
				"SheikahRecomp.exe contains code from your copy of the game. Do not share it.", kit::text_v(0.55f));
		}
		ImGui::EndChild();

		ImGui::PushID("actions");
		const float bh = std::round(em * 2.0f), bw = std::round(em * 9.0f), by = panel.y - foot + (foot - bh) / 2;
		auto right_button = [&](int n, const char* label, bool primary, bool enabled) {
			ImGui::SetCursorPos(ImVec2(panel.x - pad * 1.2f - bw * (n + 1) - gs.ItemSpacing.x * n, by));
			ImGui::BeginDisabled(!enabled);
			const bool r = kit::button(label, ImVec2(bw, bh), primary && enabled);
			ImGui::EndDisabled();
			return r;
		};
		if (step == StepFiles)
		{
			if (right_button(0, "Next", true, ready))
				step = built ? StepPlay : StepCheck;
		}
		else if (step == StepCheck)
		{
			if (right_button(0, cs == State::Done ? "Next" : "Skip", cs == State::Done, !checking))
				step = StepBuild;
			if (checking ? right_button(1, "Stop", false, true) : right_button(1, cs == State::Done ? "Check again" : "Check files", cs != State::Done, ready && !running))
			{
				if (checking)
					b.check_cancel = true;
				else
					start_check();
			}
		}
		else if (step == StepBuild)
		{
			if (running ? right_button(0, "Stop", false, true) : right_button(0, built ? "Build again" : "Build", !built, ready && !checking))
			{
				if (running)
					b.stop();
				else
					start_build();
			}
		}
		else if (right_button(0, "Play", true, built && !running))
			play = quit = true;
		ImGui::PopID();
		ImGui::End();

		ImGui::Render();
		SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
		SDL_RenderClear(ren);
		ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), ren);
		if (shot && now >= shot_at)
		{
			if (SDL_Surface* px = SDL_RenderReadPixels(ren, nullptr))
			{
				SDL_SavePNG(px, shot);
				SDL_DestroySurface(px);
			}
			quit = true;
		}
		SDL_RenderPresent(ren);
	}
	b.check_cancel = true;
	if (b.state == State::Running)
		b.stop();
	if (worker.joinable())
		worker.join();
	if (checker.joinable())
		checker.join();
	ImGui_ImplSDLRenderer3_Shutdown();
	ImGui_ImplSDL3_Shutdown();
	ImGui::DestroyContext();
	for (auto& sl : slides)
		SDL_DestroyTexture((SDL_Texture*)(intptr_t)sl.tex);
	SDL_DestroyRenderer(ren);
	SDL_DestroyWindow(win);
	SDL_Quit();
	if (play)
		start_game(b.output, b.root);
	return 0;
}

}

int main(int argc, char** argv)
{
	Builder b;
	b.root = os::program().parent_path();
#ifdef __APPLE__
	if (const char* base = SDL_GetBasePath())
		b.root = from_u8(base);
	if (!b.root.has_filename())
		b.root = b.root.parent_path();
#endif
	b.payload = b.root / "builder";
	const fs::path made = os::user_root() / "game";
	b.work = kLibrary || !os::launcher_data().empty() ? made / "work" : b.payload / "work";
	b.output = (kLibrary ? made : b.root) / kProduct;
	b.ini = load_ini(b.payload / "build.ini");
	b.memory_gb = (double)os::memory_total() / (1u << 30);
	b.jobs = b.default_jobs = std::clamp((int)std::thread::hardware_concurrency(), 1, std::max(1, (int)(b.memory_gb * 0.75)));

	std::string dirs[KindCount];
	bool console = false, check_only = false, accepted = false;
	std::vector<std::string> args;
	for (const std::string& a : os::arguments(argc, argv))
	{
		const size_t eq = a.rfind("--", 0) == 0 ? a.find('=') : std::string::npos;
		args.push_back(a.substr(0, eq));
		if (eq != std::string::npos)
			args.push_back(a.substr(eq + 1));
	}
	for (size_t i = 0; i < args.size(); i++)
	{
		const std::string& a = args[i];
		if ((a == "--update" || a == "--game") && i + 1 < args.size())
			dirs[Update] = args[++i], console = true;
		else if (a == "--base" && i + 1 < args.size())
			dirs[Base] = args[++i], console = true;
		else if (a == "--dlc" && i + 1 < args.size())
			dirs[Dlc] = args[++i], console = true;
		else if (a == "--prepare")
			b.preparing = console = true;
		else if (a == "--check")
			check_only = console = true;
		else if (a == "--fetch-dlss-frames")
			b.dlss_frames = true;
		else if (a == "--accept-nvidia-license")
			accepted = true;
		else if (a == "--jobs" && i + 1 < args.size())
			b.jobs = std::max(1, atoi(args[++i].c_str()));
	}

	if (b.dlss_frames && !accepted)
	{
		os::use_terminal();
		printf("NVIDIA's license was not accepted: https://github.com/NVIDIA/DLSS/blob/main/LICENSE.txt\n");
		return 1;
	}
	if (b.ini.empty())
	{
		constexpr const char* kMissing = "The builder folder next to this program is missing or incomplete.";
		if (console)
		{
			os::use_terminal();
			printf("%s\n", kMissing);
		}
		else
			SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Sheikah Builder", kMissing, nullptr);
		return 1;
	}
	return console ? run_console(b, dirs, check_only) : run_gui(b);
}
