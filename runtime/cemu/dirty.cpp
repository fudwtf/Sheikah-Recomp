#include "dirty.h"

#include <bit>
#include <cstdlib>

namespace dirty
{
	std::atomic<uint32_t> epoch{ 1 };
	std::atomic<uint32_t> page_gen[1u << (32 - kPageShift)];
	std::atomic<uint32_t> block_gen[1u << (32 - kBlockShift)];
	Stats stats{};

	static bool flag(const char* name, bool fallback)
	{
		const char* v = getenv(name);
		return v ? *v != '0' : fallback;
	}
	const bool enabled = flag("SHEIKAH_DIRTY", true);
	const bool verify = flag("SHEIKAH_DIRTY_VERIFY", false);

	static std::atomic<uint64_t> s_level0[1u << 16];
	static std::atomic<uint64_t> s_level1[1u << 10];
	static std::atomic<uint64_t> s_level2[1u << 4];

	static void set_bits(std::atomic<uint64_t>& word, uint64_t mask)
	{
		if ((word.load() & mask) != mask)
			word.fetch_or(mask);
	}

	static void raise(std::atomic<uint32_t>& gen, uint32_t e)
	{
		uint32_t old = gen.load(std::memory_order_relaxed);
		while ((int32_t)(old - e) < 0 && !gen.compare_exchange_weak(old, e)) {}
	}

	void note_write(uint32_t addr, uint32_t size)
	{
		if (!addr || !size || size == 0xFFFFFFFFu)
			return;
		uint32_t last = addr + size - 1;
		if (last < addr)
			last = 0xFFFFFFFFu;
		std::atomic_thread_fence(std::memory_order_seq_cst);
		const uint32_t e = epoch.load();
		const uint32_t first_page = addr >> kPageShift, last_page = last >> kPageShift;
		for (uint32_t p = first_page; p <= last_page; p++)
			raise(page_gen[p], e);
		for (uint32_t b = addr >> kBlockShift; b <= last >> kBlockShift; b++)
			raise(block_gen[b], e);
		for (uint32_t w = first_page >> 6; w <= last_page >> 6; w++)
		{
			const uint32_t lo = w == first_page >> 6 ? first_page & 63 : 0;
			const uint32_t hi = w == last_page >> 6 ? last_page & 63 : 63;
			set_bits(s_level0[w], (~0ull >> (63 - hi)) & (~0ull << lo));
			set_bits(s_level1[w >> 6], 1ull << (w & 63));
			set_bits(s_level2[w >> 12], 1ull << (w >> 6 & 63));
		}
	}

	void note_line(uint32_t addr)
	{
		std::atomic_thread_fence(std::memory_order_seq_cst);
		const uint32_t e = epoch.load();
		const uint32_t page = addr >> kPageShift, w = page >> 6;
		raise(page_gen[page], e);
		raise(block_gen[addr >> kBlockShift], e);
		set_bits(s_level0[w], 1ull << (page & 63));
		set_bits(s_level1[w >> 6], 1ull << (w & 63));
		set_bits(s_level2[w >> 12], 1ull << (w >> 6 & 63));
	}

	void drain(void (*fn)(uint32_t addr, uint32_t size))
	{
		uint32_t run = 0, len = 0;
		for (uint32_t i = 0; i < 16; i++)
		{
			if (!s_level2[i].load(std::memory_order_relaxed))
				continue;
			for (uint64_t l2 = s_level2[i].exchange(0); l2; l2 &= l2 - 1)
			{
				const uint32_t j = i << 6 | std::countr_zero(l2);
				for (uint64_t l1 = s_level1[j].exchange(0); l1; l1 &= l1 - 1)
				{
					const uint32_t k = j << 6 | std::countr_zero(l1);
					uint64_t l0 = s_level0[k].exchange(0);
					while (l0)
					{
						const uint32_t start = std::countr_zero(l0);
						const uint32_t count = std::countr_one(l0 >> start);
						l0 = start + count >= 64 ? 0 : l0 & (~0ull << (start + count));
						const uint32_t page = k << 6 | start;
						stats.drained_pages += count;
						if (len && run + len == page)
						{
							len += count;
							continue;
						}
						if (len)
							fn(run << kPageShift, len << kPageShift);
						run = page;
						len = count;
					}
				}
			}
		}
		if (len)
			fn(run << kPageShift, len << kPageShift);
	}
}
