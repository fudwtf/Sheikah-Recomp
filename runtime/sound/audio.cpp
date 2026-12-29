#include "audio.h"

#include "core/bridge.h"
#include "menu/ui.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace
{
	constexpr float kRate = 48000.0f, kPi = 3.14159265f;
	constexpr size_t kChunk = 32;
	constexpr uint64_t kMusicMask = (1u << 20) - 1;

	constexpr uint64_t kSensorMask = (1u << 14) - 1;

	std::atomic<uint32_t> s_music[kMusicMask + 1];
	std::atomic<uint32_t> s_speech[kMusicMask + 1];
	std::atomic<uint32_t> s_sensor[kSensorMask + 1];
	std::atomic<double> s_movie{ -1e9 };
	enum Kind { kOther, kMusic, kSensor, kSpeech };

	struct Voice
	{
		uint32_t block = 0, low = 0, high = 0;
		int age = 0, missed = 0;
		Kind kind = kOther;
		float gain = 1.0f;
	};
	Voice s_voices[128];

	uint64_t fingerprint(const uint8_t* p)
	{
		uint64_t w[4];
		memcpy(w, p, sizeof w);
		if (w[0] == w[1] || w[2] == w[3])
			return 0;
		uint64_t h = 0;
		for (uint64_t x : w)
			h = (std::rotl(h, 23) ^ x) * 0x9E3779B97F4A7C15ull;
		return h ^ (h >> 29);
	}

	Kind kind_of(uint32_t addr, Kind before)
	{
		int seen = 0;
		for (uint32_t at = addr & ~31u; at >> 12 == addr >> 12 && seen < 4; at += kChunk)
			if (const uint64_t h = fingerprint(g_mem + at))
			{
				if (s_music[h & kMusicMask].load(std::memory_order_relaxed) == (uint32_t)(h >> 32))
					return kMusic;
				if (s_speech[h & kMusicMask].load(std::memory_order_relaxed) == (uint32_t)(h >> 32))
					return kSpeech;
				if (s_sensor[h & kSensorMask].load(std::memory_order_relaxed) == (uint32_t)(h >> 32))
					return kSensor;
				seen++;
			}
		return seen ? kOther : before;
	}

	struct
	{
		double music = 0, other = 0, sensor = 0, speech = 0, out[6]{};
		uint32_t sensor_n = 0, speech_n = 0, music_n = 0, other_n = 0, out_n = 0;
		std::chrono::steady_clock::time_point at{};
	} s_heard;

	float volume_of(Kind k)
	{
		const Settings& set = settings();
		return (k == kMusic ? set.music_volume : k == kSensor ? set.sensor_volume : k == kSpeech ? set.voice_volume : set.effects_volume) / 100.0f;
	}

	bool all_full()
	{
		const Settings& set = settings();
		return set.music_volume == 100 && set.sensor_volume == 100 && set.voice_volume == 100 && set.effects_volume == 100;
	}

	const bool s_listen = getenv("SHEIKAH_SOUND_LOG") != nullptr;

	double level(double sum, uint32_t n) { return n ? 20.0 * std::log10(std::sqrt(sum / n) + 1e-3) : -60.0; }
}

bool sheikah_audio_reverb() { return settings().reverb; }

void sheikah_audio_movie_frame()
{
	s_movie = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool sheikah_audio_movie_silent()
{
	return !settings().movie_audio && std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count() - s_movie < 0.4;
}

template <class F> static void read_bank(const uint8_t* data, size_t size, const char* name, F&& mark)
{
	auto u32 = [&](size_t at) { return at + 4 <= size ? (uint32_t)data[at] << 24 | data[at + 1] << 16 | data[at + 2] << 8 | data[at + 3] : 0u; };
	if (size < 32)
		return;
	if (!memcmp(data, "SARC", 4))
	{
		const size_t nodes = u32(4) >> 16, body = u32(12), count = u32(nodes + 4) & 0xFFFF;
		for (size_t i = 0; i < count; i++)
		{
			const size_t at = body + u32(nodes + 12 + 16 * i + 8), end = body + u32(nodes + 12 + 16 * i + 12);
			if (at + 32 < end && end <= size && !memcmp(data + at, "BARS", 4))
				read_bank(data + at, end - at, name, mark);
		}
		return;
	}
	if (memcmp(data, "BARS", 4))
		return;
	const std::string_view wanted(name);
	const uint32_t n = std::min(u32(12), 4096u);
	for (uint32_t i = 0; i < n; i++)
	{
		const size_t entry = 16 + 4 * n + 8 * i, info = u32(entry), wave = u32(entry + 4);
		if (info + 0x40 >= size || wave + 0x40 >= size)
			continue;
		const uint8_t* end = data + std::min(size, info + 0x400);
		const uint8_t* text = std::search(data + info, end, "STRG", "STRG" + 4);
		if (text + 9 + wanted.size() > end || memcmp(text + 8, name, wanted.size() + 1))
			continue;
		const size_t length = std::min<size_t>(u32(wave + 12), size - wave);
		int kept = 0;
		for (size_t at = 0x100; at + kChunk <= length; at += kChunk)
			if (const uint64_t h = fingerprint(data + wave + at))
			{
				mark(h);
				kept++;
			}
		logf("audio: %s has %d marks", name, kept);
	}
}

void sheikah_audio_sensor_bank(const uint8_t* data, size_t size)
{
	read_bank(data, size, "Sys_Item_SheikSensor", [](uint64_t h) { s_sensor[h & kSensorMask].store((uint32_t)(h >> 32), std::memory_order_relaxed); });
}

int sheikah_audio_layout()
{
	return std::clamp(settings().audio_output, kSheikahStereo, kSheikahHeadphones);
}

void sheikah_audio_fold(const int16_t* six, int16_t* two, int frames)
{
	constexpr float kShared = 0.7071f;
	for (int n = 0; n < frames; n++, six += 6, two += 2)
		for (int e = 0; e < 2; e++)
			two[e] = (int16_t)std::clamp(std::lround(six[e] + kShared * (six[2] + six[4 + e])), -32768l, 32767l);
}

void sheikah_audio_stream_data(const uint8_t* data, size_t size, bool speech)
{
	auto& marks = speech ? s_speech : s_music;
	for (size_t i = 0; i + kChunk <= size; i += kChunk)
		if (const uint64_t h = fingerprint(data + i))
			marks[h & kMusicMask].store((uint32_t)(h >> 32), std::memory_order_relaxed);
}

void sheikah_audio_voice(uint32_t index, uint32_t addr, float* samples, int count)
{
	if (index >= std::size(s_voices) || addr < 0x10000000 || (all_full() && !s_listen))
		return;
	Voice& v = s_voices[index];
	if (v.block != addr >> 12 || ++v.age > 8)
	{
		v.block = addr >> 12;
		v.age = 0;
		const bool near_by = v.kind && v.block + 4 >= v.low && v.block <= v.high + 4;
		if (const Kind k = kind_of(addr, near_by ? v.kind : kOther))
		{
			v.low = near_by ? std::min(v.low, v.block) : v.block;
			v.high = near_by ? std::max(v.high, v.block) : v.block;
			v.missed = 0;
			if (v.kind != k)
				v.gain = volume_of(k);
			v.kind = k;
		}
		else if (!near_by || ++v.missed > 120)
		{
			if (v.kind != kOther)
				v.gain = volume_of(kOther);
			v.kind = kOther;
		}
	}
	const Kind kind = v.kind;
	if (s_listen)
	{
		double sum = 0;
		for (int i = 0; i < count; i++)
			sum += (double)samples[i] * samples[i] / 65536.0;
		(kind == kMusic ? s_heard.music : kind == kSensor ? s_heard.sensor : kind == kSpeech ? s_heard.speech : s_heard.other) += sum;
		(kind == kMusic ? s_heard.music_n : kind == kSensor ? s_heard.sensor_n : kind == kSpeech ? s_heard.speech_n : s_heard.other_n) += count;
	}
	const float want = volume_of(kind);
	if (want == 1.0f && v.gain == 1.0f)
		return;
	const float step = std::clamp(want - v.gain, -0.05f, 0.05f) / count;
	for (int i = 0; i < count; i++)
		samples[i] *= v.gain += step;
}

void sheikah_audio_heard(const int16_t* data, int channels, int frames)
{
	if (!s_listen)
		return;
	for (int i = 0; i < frames; i++)
		for (int c = 0; c < std::min(channels, 6); c++)
			s_heard.out[c] += (double)data[i * channels + c] * data[i * channels + c];
	s_heard.out_n += frames;
	const auto now = std::chrono::steady_clock::now();
	if (now - s_heard.at < std::chrono::seconds(1))
		return;
	logf("audio: music %.0f dB (%u) sensor %.0f dB (%u) speech %.0f dB (%u) other %.0f dB (%u) out %.0f %.0f %.0f %.0f %.0f %.0f dB", level(s_heard.music, s_heard.music_n), s_heard.music_n, level(s_heard.sensor, s_heard.sensor_n), s_heard.sensor_n, level(s_heard.speech, s_heard.speech_n), s_heard.speech_n,
		level(s_heard.other, s_heard.other_n), s_heard.other_n, level(s_heard.out[0], s_heard.out_n), level(s_heard.out[1], s_heard.out_n),
		level(s_heard.out[2], s_heard.out_n), level(s_heard.out[3], s_heard.out_n), level(s_heard.out[4], s_heard.out_n), level(s_heard.out[5], s_heard.out_n));
	s_heard = {};
	s_heard.at = now;
}

SheikahHeadphones::SheikahHeadphones()
{
	constexpr float angles[5] = { -30, 30, 0, -115, 115 };
	constexpr float head = 0.0875f / 343.0f;
	auto path = [&](float angle, float ear, float gain, float extra) {
		const float off = std::acos(std::clamp(std::cos((angle - ear) * kPi / 180.0f), -1.0f, 1.0f));
		const float wait = off < kPi / 2 ? head * (1 - std::cos(off)) : head * (1 + off - kPi / 2);
		const float alpha = 1.05f + 0.95f * std::cos(off / (150.0f * kPi / 180.0f) * kPi);
		const float t = 1.0f / (2.0f * (1.0f / head)) * 2.0f * kRate;
		Path p{};
		p.delay = (wait + extra) * kRate;
		p.gain = gain;
		p.b0 = (1 + alpha * t) / (1 + t);
		p.b1 = (1 - alpha * t) / (1 + t);
		p.a1 = (1 - t) / (1 + t);
		return p;
	};
	for (int i = 0; i < 5; i++)
	{
		const float a = angles[i];
		const float wall = a == 0 ? 0.0131f : std::fabs(a) > 90 ? 0.0173f : 0.0097f;
		const float side = a == 0 ? 0 : a > 0 ? 65.0f : -65.0f;
		for (int e = 0; e < 2; e++)
		{
			const float ear = e ? 90.0f : -90.0f;
			m_speakers[i].ear[e] = path(a, ear, i == 2 ? 0.62f : 0.66f, 0);
			m_speakers[i].wall[e] = path(a == 0 ? ear : a > 0 ? a + side : a + side, ear, 0.13f, wall + (e ? 0.0011f : 0));
		}
		m_speakers[i].back = std::fabs(a) > 90 ? 0.55f : 0.0f;
	}
}

void SheikahHeadphones::mix(const int16_t* six, int16_t* two, int frames)
{
	constexpr int from[5] = { 0, 1, 2, 4, 5 };
	for (int n = 0; n < frames; n++, six += 6, two += 2)
	{
		float out[2]{};
		m_at = (m_at + 1) & (kLine - 1);
		for (int i = 0; i < 5; i++)
		{
			Speaker& s = m_speakers[i];
			float x = six[from[i]];
			s.low += 0.32f * (x - s.low);
			x += s.back * (s.low - x);
			s.line[m_at] = x;
			for (int e = 0; e < 2; e++)
				for (Path* p : { &s.ear[e], &s.wall[e] })
				{
					const int whole = (int)p->delay;
					const float part = p->delay - whole;
					const float a = s.line[(m_at - whole) & (kLine - 1)], b = s.line[(m_at - whole - 1) & (kLine - 1)];
					const float in = a + (b - a) * part;
					const float y = p->b0 * in + p->b1 * p->x1 - p->a1 * p->y1;
					p->x1 = in;
					p->y1 = y;
					out[e] += y * p->gain;
				}
		}
		for (int e = 0; e < 2; e++)
		{
			float v = (out[e] + six[3] * 0.5f) / 32768.0f;
			const float m = std::fabs(v);
			if (m > 0.8f)
				v = std::copysign(0.8f + 0.2f * std::tanh((m - 0.8f) * 5.0f), v);
			two[e] = (int16_t)std::lround(v * 32767.0f);
		}
	}
}
