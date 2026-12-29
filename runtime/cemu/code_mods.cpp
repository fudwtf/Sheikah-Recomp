#include "Cafe/OS/RPL/rpl.h"
#include "Cafe/OS/RPL/rpl_structs.h"
#include "Cafe/OS/RPL/rpl_symbol_storage.h"
#include "Cafe/HW/Espresso/PPCState.h"
#include "Cafe/HW/Espresso/Debugger/Debugger.h"
#include "Cafe/HW/Espresso/Debugger/DebugSymbolStorage.h"
#include "Cafe/HW/Espresso/Recompiler/PPCRecompiler.h"
#include "Cafe/HW/MMU/MMU.h"
#include "Cafe/GraphicPack/GraphicPack2.h"
#include "Cafe/Filesystem/fsc.h"
#include "Cafe/CafeSystem.h"
#include "config/ActiveSettings.h"
#include "config/CemuConfig.h"
#include "Cemu/FileCache/FileCache.h"
#include "WindowSystem.h"

#include "core/bridge.h"

#include <atomic>
#include <fstream>
#include <map>
#include <mutex>
#include <set>

DebuggerDispatcher g_debuggerDispatcher;
FSpinlock DebugSymbolStorage::s_lock;
std::unordered_map<MPTR, DEBUG_SYMBOL_TYPE> DebugSymbolStorage::s_typeStorage;

RPLStoredSymbol* rplSymbolStorage_store(const char*, const char*, MPTR, uint32) { return nullptr; }
void rplSymbolStorage_removeRange(MPTR, sint32, uint32) {}

void fscDeviceRedirect_map() {}
void fscDeviceRedirect_add(std::string_view virtualPath, size_t, const fs::path& hostPath, sint32 priority)
{
	std::string host = _pathToUtf8(hostPath);
	std::string pack;
	for (const char* marker : { "/content/", "/aoc/" })
	{
		size_t at = host.find(marker);
		if (at == std::string::npos)
			continue;
		size_t start = host.rfind('/', at - 1);
		pack = host.substr(start == std::string::npos ? 0 : start + 1, at - (start == std::string::npos ? 0 : start + 1));
		break;
	}
	mods_add_pack_file(std::string(virtualPath), host, priority, pack.empty() ? "code mod" : pack);
}
std::string CafeSystem::GetInternalVirtualCodeFolder() { return "/internal/current_title/code/"; }

void PPCInterpreter_virtualHLE(PPCInterpreter_t* hCPU, unsigned int opcode)
{
	logf("mods: unexpected HLE opcode %08X at %08X", opcode, hCPU->instructionPointer);
	hCPU->instructionPointer += 4;
}
void debugger_enterTW(PPCInterpreter_t* hCPU, bool) { hCPU->instructionPointer += 4; }
void PPCRecompiler_attemptEnter(PPCInterpreter_t*, uint32) {}

namespace coreinit { void codeGenHandleICBI(uint32) {} }
#include "Cafe/HW/Espresso/Interpreter/PPCInterpreterInternal.h"
#ifdef __APPLE__
#define LINK_NAME(name) __asm__("_" name)
#else
#define LINK_NAME(name) __asm__(name)
#endif
void* g_gdbstub_null LINK_NAME("g_gdbstub") = nullptr;
extern "C" void gdb_handle_trap(void*, PPCInterpreter_t* hCPU) LINK_NAME("_ZN9GDBServer21HandleTrapInstructionEP16PPCInterpreter_t");
extern "C" void gdb_handle_trap(void*, PPCInterpreter_t* hCPU) { hCPU->instructionPointer += 4; }
void cemuLog_writeLineToLog(std::string_view text, bool, bool) { logf("%.*s", (int)text.size(), text.data()); }
void PPCInterpreter_nextInstruction(PPCInterpreter_t* hCPU) { hCPU->instructionPointer += 4; }
void PPCInterpreter_jumpToInstruction(PPCInterpreter_t* hCPU, uint32 ip) { hCPU->instructionPointer = ip; }
void PPCInterpreter_setDEC(PPCInterpreter_t* hCPU, uint32 v) { hCPU->sprExtended.DEC = v; }
uint32 PPCInterpreter_getXER(PPCInterpreter_t* hCPU)
{
	uint32 v = hCPU->spr.XER & ~((1u << XER_BIT_CA) | (1u << XER_BIT_SO) | (1u << XER_BIT_OV));
	return v | (hCPU->xer_ca << XER_BIT_CA) | (hCPU->xer_so << XER_BIT_SO) | (hCPU->xer_ov << XER_BIT_OV);
}
void PPCInterpreter_setXER(PPCInterpreter_t* hCPU, uint32 v)
{
	hCPU->spr.XER = v & 0xE0FFFFFF;
	hCPU->xer_ca = (v >> XER_BIT_CA) & 1;
	hCPU->xer_so = (v >> XER_BIT_SO) & 1;
	hCPU->xer_ov = (v >> XER_BIT_OV) & 1;
}

namespace
{
	std::mutex s_mtx;
	std::vector<std::string> s_libs;
	std::set<std::pair<uint32, uint32>> s_patched;
	struct StubTable
	{
		static constexpr uint32 kSize = 4096;
		std::atomic<uint32> keys[kSize]{};
		uint32 values[kSize]{};
		static uint32 slot(uint32 k) { return ((k >> 2) * 2654435761u) >> 20; }
		uint32 find(uint32 k) const
		{
			for (uint32 i = slot(k);; i = (i + 1) & (kSize - 1))
			{
				uint32 v = keys[i].load(std::memory_order_acquire);
				if (v == k)
					return values[i];
				if (!v)
					return 0;
			}
		}
		uint32 resolve(uint32 ip) const
		{
			uint32 t = find(ip);
			return t ? t : ip;
		}
		uint32 stub_for(uint32 thunk) const
		{
			for (uint32 i = 0; i < kSize; i++)
				if (uint32 k = keys[i].load(std::memory_order_acquire); k && values[i] == thunk)
					return k;
			return 0;
		}
		void insert(uint32 k, uint32 v)
		{
			for (uint32 i = slot(k);; i = (i + 1) & (kSize - 1))
				if (!keys[i].load(std::memory_order_relaxed))
				{
					values[i] = v;
					keys[i].store(k, std::memory_order_release);
					return;
				}
		}
	};
	StubTable s_importStubs;
	std::unordered_map<uint32, uint32> s_farBranches;
	uint32 s_caveTop = MEMORY_CODECAVEAREA_ADDR;
	PPCInterpreterGlobal_t s_itpGlobal{};
	uint32 s_textStart = 0, s_textEnd = 0;

	enum : uint8_t { kKnown = 1, kCallsOut = 2, kFarBranch = 4, kHooked = 8 };
	uint8_t* s_codeInfo = nullptr;

	uint8_t* code_info(uint32 ip)
	{
		return s_codeInfo && ip >= s_textStart && ip < s_textEnd ? &s_codeInfo[(ip - s_textStart) >> 2] : nullptr;
	}

	bool calls_out(uint32 ip)
	{
		uint32 target = s_importStubs.resolve(ip);
		return ppc_native_entry(target) || hle_is_dispatch_addr(target);
	}

	PPCInterpreter_t* acquire_interpreter(int depth)
	{
		thread_local std::vector<std::unique_ptr<PPCInterpreter_t>> pool;
		while ((int)pool.size() <= depth)
		{
			auto cpu = std::make_unique<PPCInterpreter_t>();
			memset(cpu.get(), 0, sizeof(PPCInterpreter_t));
			cpu->global = &s_itpGlobal;
			cpu->sprExtended.msr = 0x2000 | 0x8000;
			cpu->LSQE = 1;
			cpu->PSE = 1;
			pool.push_back(std::move(cpu));
		}
		return pool[depth].get();
	}

	void ctx_to_itp(const PPCContext& c, PPCInterpreter_t& h)
	{
		memcpy(h.gpr, c.r, sizeof(h.gpr));
		for (int i = 0; i < 32; i++)
		{
			h.fpr[i].fp0 = c.f[i].ps0;
			h.fpr[i].fp1 = c.f[i].ps1;
		}
		memcpy(h.cr, c.crb, 32);
		h.xer_ca = c.ca;
		h.xer_so = c.so;
		h.xer_ov = c.ov;
		h.fpscr = c.fpscr;
		h.spr.LR = c.lr;
		h.spr.CTR = c.ctr;
		memcpy(h.spr.UGQR, c.gqr, sizeof(h.spr.UGQR));
		h.reservedMemAddr = c.reserve_addr;
		h.reservedMemValue = c.reserve_val;
	}

	void itp_to_ctx(const PPCInterpreter_t& h, PPCContext& c)
	{
		memcpy(c.r, h.gpr, sizeof(c.r));
		for (int i = 0; i < 32; i++)
		{
			c.f[i].ps0 = h.fpr[i].fp0;
			c.f[i].ps1 = h.fpr[i].fp1;
		}
		memcpy(c.crb, h.cr, 32);
		c.ca = h.xer_ca;
		c.so = h.xer_so;
		c.ov = h.xer_ov;
		c.fpscr = h.fpscr;
		c.lr = h.spr.LR;
		c.ctr = h.spr.CTR;
		memcpy(c.gqr, h.spr.UGQR, sizeof(c.gqr));
		c.reserve_addr = h.reservedMemAddr;
		c.reserve_val = h.reservedMemValue;
	}

	constexpr uint32 kRegisterHelpers = 0x04212120, kRegisterHelpersEnd = 0x042124A8;

	void call_native(PPCFunc native, uint32 target, PPCContext& ctx)
	{
		if (target >= kRegisterHelpers && target < kRegisterHelpersEnd)
			return native(ctx);
		const PPCContext before = ctx;
		native(ctx);
		std::copy(before.r + 13, before.r + 32, ctx.r + 13);
		std::copy(before.f + 14, before.f + 32, ctx.f + 14);
		std::copy(before.crb + 8, before.crb + 20, ctx.crb + 8);
	}

	bool interpret(PPCContext& ctx, uint32_t entry, uint32_t caller = 0)
	{
		thread_local int depth = 0;
		struct Nest
		{
			Nest() { depth++; }
			~Nest() { depth--; }
		} nest;
		PPCInterpreter_t* cpu = acquire_interpreter(depth - 1);
		ctx_to_itp(ctx, *cpu);
		const uint32 ret = ctx.lr;
		const uint32 sp = ctx.r[1];
		cpu->instructionPointer = entry;
		uint32 last = entry - 4;
		bool returned = false;
		for (;;)
		{
			uint32 ip = cpu->instructionPointer;
			uint8_t* info = code_info(ip);
			if (ip != last + 4) [[unlikely]]
			{
				if (ip == ret && cpu->gpr[1] >= sp)
					break;
				if (caller && ip == caller && cpu->gpr[1] >= sp)
				{
					returned = true;
					break;
				}
				bool may_call_out = ip != entry;
				if (info && may_call_out)
				{
					uint8_t v = __atomic_load_n(info, __ATOMIC_RELAXED);
					if (!(v & kKnown))
					{
						v |= kKnown | (calls_out(ip) ? kCallsOut : 0);
						__atomic_fetch_or(info, v, __ATOMIC_RELAXED);
					}
					may_call_out = v & kCallsOut;
				}
				if (may_call_out)
				{
					uint32 target = s_importStubs.resolve(ip);
					PPCFunc native = ppc_native_entry(target);
					if (native || hle_is_dispatch_addr(target))
					{
						itp_to_ctx(*cpu, ctx);
						if (native)
							call_native(native, target, ctx);
						else
							hle_dispatch_addr(ctx, target);
						ctx_to_itp(ctx, *cpu);
						cpu->instructionPointer = ctx.lr;
						last = 0;
						continue;
					}
				}
				bool inCode = info || (ip >= MEMORY_CODECAVEAREA_ADDR && ip < MEMORY_CODECAVEAREA_ADDR + MEMORY_CODECAVEAREA_SIZE);
				if (!inCode)
				{
					static std::atomic<int> logs{0};
					if (logs++ < 8)
						logf("mods: interpreter left code: fn %08X ip %08X after %08X (lr %08X ret %08X sp %08X/%08X)", entry, ip, last, cpu->spr.LR, ret, cpu->gpr[1], sp);
				}
			}
			last = ip;
			if (info && (*info & kHooked) && ppc_slot_active(ip)) [[unlikely]]
			{
				itp_to_ctx(*cpu, ctx);
				const PPCSlotResult done = ppc_slot_interpret(ctx, ip);
				ctx_to_itp(ctx, *cpu);
				if (done != PPCSlotResult::InMemory)
				{
					cpu->instructionPointer = done == PPCSlotResult::Leave ? ctx.lr : ip + 4;
					if (done == PPCSlotResult::Leave)
						last = 0;
					continue;
				}
			}
			if (!info || (*info & kFarBranch)) [[unlikely]]
			{
				uint32 op = _swapEndianU32(*(uint32*)(memory_base + ip));
				auto fb = (op >> 26) == 18 ? s_farBranches.find(ip) : s_farBranches.end();
				if (fb != s_farBranches.end())
				{
					if (op & 1)
						cpu->spr.LR = ip + 4;
					cpu->instructionPointer = fb->second;
					continue;
				}
			}
			PPCInterpreterSlim_executeInstruction(cpu);
		}
		itp_to_ctx(*cpu, ctx);
		return returned;
	}

	bool slot_call(PPCContext& ctx, uint32_t target, uint32_t caller)
	{
		target = s_importStubs.resolve(target);
		if (PPCFunc native = ppc_native_entry(target))
			native(ctx);
		else if (!hle_dispatch_addr(ctx, target))
			return interpret(ctx, target, caller);
		return false;
	}

	uint32 cave_alloc(uint32 alignment, uint32 size)
	{
		const uint32 a = (s_caveTop + alignment - 1) & ~(alignment - 1);
		if (a + size > MEMORY_CODECAVEAREA_ADDR + MEMORY_CODECAVEAREA_SIZE)
			return 0;
		mem_commit(a, size);
		memset(memory_base + a, 0, size);
		s_caveTop = a + size;
		return a;
	}

	RPLModule* make_module(const GameModule& m)
	{
		auto* rpl = new RPLModule();
		rpl->moduleName = "U-King";
		rpl->patchCRC = m.crc;
		rpl->fileInfo.flags = 2;
		rpl->sectionTable.resize(m.count);
		rpl->sectionAddressTable.resize(m.count);
		for (uint32 i = 0; i < m.count; i++)
		{
			RPLFileSectionEntry& s = rpl->sectionTable[i];
			memset(&s, 0, sizeof(s));
			s.type = m.sections[i].type;
			s.flags = m.sections[i].flags;
			s.virtualAddress = m.sections[i].addr;
			s.sectionSize = m.sections[i].size;
			bool mapped = (m.sections[i].flags & 2) && m.sections[i].addr && m.sections[i].addr < 0xC0000000u;
			rpl->sectionAddressTable[i].ptr = mapped ? memory_base + m.sections[i].addr : nullptr;
		}
		return rpl;
	}
}

uint32 RPLLoader_GetHandleByModuleName(const char* name)
{
	std::lock_guard l(s_mtx);
	std::string n = name;
	if (n.size() > 4 && n.compare(n.size() - 4, 4, ".rpl") == 0)
		n.resize(n.size() - 4);
	for (size_t i = 0; i < s_libs.size(); i++)
		if (s_libs[i] == n)
			return (uint32)i;
	s_libs.push_back(n);
	return (uint32)s_libs.size() - 1;
}

uint32 RPLLoader_FindModuleOrHLEExport(uint32 moduleHandle, bool isData, const char* exportName)
{
	std::string lib;
	{
		std::lock_guard l(s_mtx);
		if (moduleHandle >= s_libs.size())
			return 0;
		lib = s_libs[moduleHandle];
	}
	uint32 a = hle_thunk_for(lib.c_str(), exportName);
	if (!a)
	{
		logf("mods: import %s.%s is not available", lib.c_str(), exportName);
		return 0;
	}
	std::lock_guard l(s_mtx);
	if (uint32 stub = s_importStubs.stub_for(a))
		return stub;
	uint32 stub = cave_alloc(4, 4);
	if (!stub)
		return 0;
	*(uint32be*)(memory_base + stub) = 0x4E800020;
	s_importStubs.insert(stub, a);
	return stub;
}

MEMPTR<void> RPLLoader_AllocateCodeCaveMem(uint32 alignment, uint32 size)
{
	std::lock_guard l(s_mtx);
	uint32 a = cave_alloc(alignment, size);
	if (!a)
		return nullptr;
	return MEMPTR<void>(a);
}

void RPLLoader_ReleaseCodeCaveMem(MEMPTR<void>) {}

void PPCRecompiler_invalidateRange(uint32 startAddr, uint32 endAddr)
{
	std::lock_guard l(s_mtx);
	s_patched.emplace(startAddr, endAddr);
}

uint32 LatteShaderCache_getShaderCacheExtraVersion(uint64 titleId);
uint32 LatteShaderCache_getPipelineCacheExtraVersion(uint64 titleId);

static void shadercache_remove_community()
{
	std::error_code ec;
	fs::path dir = ActiveSettings::GetUserDataPath("shader_import");
	if (!fs::is_directory(dir, ec))
		return;
	bool imported = false;
	for (auto& it : fs::directory_iterator(dir, ec))
	{
		std::string name = _pathToUtf8(it.path().filename());
		if (name.ends_with(".downloaded") || name.ends_with(".imported"))
			imported = true;
	}
	if (imported)
	{
		const uint64 tid = CafeSystem::GetForegroundTitleId();
		for (const char* f : { "shaderCache/transferable/{:016x}_shaders.bin", "shaderCache/transferable/{:016x}_vkpipeline.bin",
				"shaderCache/precompiled/{:016x}_spirv.bin", "shaderCache/precompiled/{:016x}_vkpipeline.bin" })
			fs::remove(ActiveSettings::GetCachePath(f, tid), ec);
		logf("shader cache: removed the community cache entries, the cache is rebuilt from the seed");
	}
	fs::remove_all(dir, ec);
}

void scene_start();
void scene_open();

namespace
{
	void load_packs()
	{
		const auto packs = mods_code_packs();
		auto& entries = GetConfig().graphic_pack_entries;
		entries.clear();
		for (auto& p : packs)
		{
			auto& chosen = entries[_utf8ToPath(p.rules_path).lexically_normal()];
			for (auto& [category, name] : p.choices)
				chosen[category] = name;
		}
		for (auto& p : packs)
		{
			const size_t before = GraphicPack2::GetGraphicPacks().size();
			GraphicPack2::LoadGraphicPack(_utf8ToPath(p.rules_path).parent_path());
			const auto& all = GraphicPack2::GetGraphicPacks();
			if (all.size() == before)
				logf("mods: %s: rules.txt could not be read", p.name.c_str());
			else if (!all.back()->ContainsTitleId(CafeSystem::GetForegroundTitleId()))
				logf("mods: %s: rules.txt does not list this game's title id, its patches are skipped", p.name.c_str());
		}
	}

	void extend_memory()
	{
		uint32 mem2End = 0, overlayEnd = 0;
		for (auto& [start, end] : GraphicPack2::GetActiveRAMMappings())
		{
			if (start <= 0x10000000 && end > 0x10000000)
				mem2End = std::max(mem2End, end);
			else if (start == 0xA0000000)
				overlayEnd = std::max(overlayEnd, end);
		}
		if (!mem2End && !overlayEnd)
			return;
		mem_set_ram_mappings(mem2End, overlayEnd);
		logf("mods: more memory (MEM2 to %08X, overlay arena to %08X)", mem2End, overlayEnd);
	}

	std::set<uint32> forced_functions(const GameModule& game)
	{
		std::set<uint32> out;
		const char* path = getenv("SHEIKAH_INTERPRET");
		if (!path)
			return out;
		std::ifstream in(path);
		for (std::string line; std::getline(in, line);)
			if (uint32 a = (uint32)strtoul(line.c_str(), nullptr, 16); a >= game.text_start && a < game.text_end)
				out.insert(a);
		logf("mods: %zu functions forced into the interpreter", out.size());
		return out;
	}

	void use_patches(const GameModule& game, const std::vector<uint8_t>& original)
	{
		std::set<uint32> sites;
		for (auto& [s, e] : s_patched)
		{
			if (s < game.text_start || s >= game.text_end)
				continue;
			for (uint32 a = s & ~3u; a < e && a < game.text_end; a += 4)
				if (memcmp(memory_base + a, original.data() + (a - game.text_start), 4) != 0)
					sites.insert(a);
		}
		for (uint32 a : sites)
		{
			uint32* now = (uint32*)(memory_base + a);
			const uint32 before = _swapEndianU32(*(const uint32*)(original.data() + (a - game.text_start)));
			if (before >> 26 == 13 && _swapEndianU32(*now) == 0x60000000)
				*now = _swapEndianU32(0x2C000000 | (before >> 21 & 31) << 16);
		}
		std::map<uint32, std::vector<uint32>> functions;
		for (uint32 a : sites)
			if (const PPCFuncEntry* f = ppc_func_containing(a))
				functions[f->addr].push_back(a);
		ppc_set_slot_call(slot_call);
		const bool noSlots = getenv("SHEIKAH_NO_PATCH_SLOTS") != nullptr;
		std::set<uint32> interpreted = forced_functions(game);
		for (auto& [f, at] : functions)
			for (uint32 a : at)
				if (noSlots || !ppc_slot_patch(a, _swapEndianU32(*(uint32*)(memory_base + a))))
				{
					interpreted.insert(f);
					break;
				}
		if (sites.empty() && interpreted.empty())
			return;
		s_codeInfo = (uint8_t*)calloc((game.text_end - game.text_start) / 4 + 1, 1);
		for (auto& [site, target] : s_farBranches)
			if (uint8_t* info = code_info(site); info && !sites.count(site))
				*info |= kFarBranch;
		for (uint32 i = 0; i < g_ppc_slot_count; i++)
			if (uint8_t* info = code_info(g_ppc_slot_addrs[i]))
				*info |= kHooked;
		for (uint32 f : interpreted)
			ppc_override_function(f, [](PPCContext& ctx, uint32_t entry) { interpret(ctx, entry); });
		logf("mods: %zu patched places in %zu functions, %zu functions run through the interpreter, %u bytes of added code",
			sites.size(), functions.size(), interpreted.size(), s_caveTop - MEMORY_CODECAVEAREA_ADDR);
	}
}

void game_code_ready(const GameModule& game)
{
	shadercache_remove_community();
	s_textStart = game.text_start;
	s_textEnd = game.text_end;
	for (uint32 i = 0; i < game.far_count; i++)
		s_farBranches[game.far_branches[i].first] = game.far_branches[i].second;
	scene_start();
	load_packs();
	const std::vector<uint8_t> original(memory_base + game.text_start, memory_base + game.text_end);
	GraphicPack2::NotifyModuleLoaded(make_module(game));
	GraphicPack2::ActivateForCurrentTitle();
	for (auto& gp : GraphicPack2::GetActiveGraphicPacks())
		logf("mods: active %s", gp->GetVirtualPath().c_str());
	extend_memory();
	use_patches(game, original);
	scene_open();
}
