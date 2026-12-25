#include "Cafe/OS/common/OSCommon.h"
#include "audio/IAudioAPI.h"
#include "Cafe/OS/libs/snd_core/ax.h"
#include "Cafe/OS/libs/h264_avc/h264dec.h"
#include "Cafe/OS/libs/nn_nfp/nn_nfp.h"

#include "core/bridge.h"
#include "menu/ui.h"

#include <SDL3/SDL_audio.h>

#include "config/ActiveSettings.h"
#include "config/CemuConfig.h"
#include "sound/audio.h"
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_keyboard.h>

#include <algorithm>
#include <atomic>
#include <fstream>
#include <thread>

bool sheikah_audio_movie_silent();
void sheikah_audio_heard(const int16_t* data, int channels, int frames);

std::shared_mutex g_audioMutex;
AudioAPIPtr g_tvAudio;
AudioAPIPtr g_padAudio;
AudioAPIPtr g_portalAudio;
std::atomic_int32_t g_padVolume = 0;
uint32 IAudioAPI::s_audioDelay = 2;
std::array<bool, IAudioAPI::AudioAPIEnd> IAudioAPI::s_availableApis{};

IAudioAPI::IAudioAPI(uint32 samplerate, uint32 channels, uint32 samples_per_block, uint32 bits_per_sample)
	: m_samplerate(samplerate), m_channels(channels), m_samplesPerBlock(samples_per_block), m_bitsPerSample(bits_per_sample)
{
	m_bytesPerBlock = samples_per_block * channels * (bits_per_sample / 8);
}

void IAudioAPI::InitWFX(sint32, sint32, sint32) {}
void IAudioAPI::SetAudioDelayOverride(uint32 delay) { m_audioDelayOverride = delay; }
uint32 IAudioAPI::GetAudioDelay() const { return m_audioDelayOverride > 0 ? m_audioDelayOverride : s_audioDelay; }

namespace
{
	class SdlAudio : public IAudioAPI
	{
	public:
		SdlAudio(uint32 rate, uint32 channels, uint32 samplesPerBlock)
			: IAudioAPI(rate, channels, samplesPerBlock, 16)
		{
			if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO))
				throw std::runtime_error(SDL_GetError());
			if (!open())
				throw std::runtime_error(SDL_GetError());
		}

		bool open()
		{
			if (m_stream)
				SDL_DestroyAudioStream(m_stream);
			m_layout = sheikah_audio_layout();
			m_out = m_layout == kSheikahSurround ? (int)m_channels : 2;
			SDL_AudioSpec spec{ SDL_AUDIO_S16, m_out, (int)m_samplerate };
			m_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
			m_gain = -1.0f;
			SDL_AudioSpec device{};
			if (m_stream)
				SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(m_stream), &device, nullptr);
			logf("audio: %u Hz, %u channels from the game, %d sent, the device has %d, %u samples per block", m_samplerate, m_channels, m_out, device.channels, m_samplesPerBlock);
			return m_stream != nullptr;
		}

		~SdlAudio() override
		{
			if (m_stream)
				SDL_DestroyAudioStream(m_stream);
		}

		AudioAPI GetType() const override { return Cubeb; }

		bool NeedAdditionalBlocks() const override
		{
			return SDL_GetAudioStreamQueued(m_stream) < (int)(sent_bytes() * GetAudioDelay());
		}

		bool FeedBlock(sint16* data) override
		{
			const Settings& s = settings();
			if (m_layout != sheikah_audio_layout())
			{
				if (!open())
					return false;
				if (m_playing)
					SDL_ResumeAudioStreamDevice(m_stream);
			}
			float gain = s.master_volume / 100.0f;
			if ((s.mute_unfocused && !SDL_GetKeyboardFocus()) || sheikah_audio_movie_silent())
				gain = 0.0f;
			if (gain != m_gain)
			{
				SDL_SetAudioStreamGain(m_stream, gain);
				m_gain = gain;
			}
			if (SDL_GetAudioStreamQueued(m_stream) > (int)(sent_bytes() * kBlockCount))
				return false;
			if (m_layout != kSheikahSurround)
			{
				m_mixed.resize(m_samplesPerBlock * 2);
				if (m_layout == kSheikahHeadphones)
					m_headphones.mix(data, m_mixed.data(), (int)m_samplesPerBlock);
				else
					sheikah_audio_fold(data, m_mixed.data(), (int)m_samplesPerBlock);
				data = m_mixed.data();
			}
			sheikah_audio_heard(data, m_out, (int)m_samplesPerBlock);
			return SDL_PutAudioStreamData(m_stream, data, (int)sent_bytes());
		}

		bool Play() override
		{
			if (!m_playing)
				m_playing = SDL_ResumeAudioStreamDevice(m_stream);
			return m_playing;
		}

		bool Stop() override
		{
			if (m_playing)
				SDL_PauseAudioStreamDevice(m_stream);
			m_playing = false;
			return true;
		}

	private:
		uint32 sent_bytes() const { return m_samplesPerBlock * m_out * sizeof(sint16); }

		SDL_AudioStream* m_stream = nullptr;
		float m_gain = -1.0f;
		int m_layout = 0, m_out = 2;
		SheikahHeadphones m_headphones;
		std::vector<sint16> m_mixed;
	};

	std::atomic<bool> s_pumpRunning{false};
}

std::unique_ptr<IAudioAPI> IAudioAPI::CreateDeviceFromConfig(AudioType type, sint32 rate, sint32 channels, sint32 samples_per_block, sint32 bits_per_sample)
{
	if (type != TV)
		return {};
	return std::make_unique<SdlAudio>(rate, channels, samples_per_block);
}

std::unique_ptr<IAudioAPI> IAudioAPI::CreateDeviceFromConfig(AudioType type, sint32 rate, sint32 samples_per_block, sint32 bits_per_sample)
{
	return CreateDeviceFromConfig(type, rate, 6, samples_per_block, bits_per_sample);
}

void AES128_init();

namespace
{
	std::mutex s_readerMutex;
	std::string s_reader;

	fs::path figure_root()
	{
		return ActiveSettings::GetUserDataPath() / "amiibo";
	}

	fs::path figure_data(const AmiiboFigure& f)
	{
		std::string n;
		for (uint8 b : f.id)
			n += fmt::format("{:02x}", b);
		n += "-";
		for (uint8 b : f.uid)
			n += fmt::format("{:02x}", b);
		return ActiveSettings::GetUserDataPath() / "amiibo_data" / (n + ".bin");
	}

	void place_figure()
	{
		std::string key;
		{
			std::unique_lock lock(s_readerMutex);
			key = s_reader;
		}
		if (key.empty())
			return;
		for (const AmiiboFigure& f : amiibo_figures())
		{
			if (f.key != key)
				continue;
			std::error_code ec;
			const fs::path data = figure_data(f);
			fs::create_directories(data.parent_path(), ec);
			uint32 err = 0;
			bool ok = false;
			if (fs::exists(data, ec))
				ok = nnNfp_touchNfcTagFromFile(data, data, &err);
			if (!ok)
				ok = nnNfp_touchNfcTagFromFile(_utf8ToPath(f.path), data, &err);
			logf("amiibo: %s %s", f.key.c_str(), ok ? "read" : "could not be read");
			if (!ok)
				overlay_notify("This amiibo dump could not be read", 4000);
			return;
		}
		logf("amiibo: %s is gone from the folder or not a dump", key.c_str());
		overlay_notify("This amiibo dump could not be read", 4000);
	}

	void reader_update()
	{
		static uint32 seen = 0;
		static std::chrono::steady_clock::time_point since;
		static bool waiting = false;
		const auto now = std::chrono::steady_clock::now();
		if (const uint32 n = nnNfp_detections(); n != seen)
		{
			seen = n;
			since = now;
			waiting = true;
		}
		if (!waiting || now - since < std::chrono::milliseconds(400))
			return;
		waiting = false;
		if (nnNfp_isDetecting())
			std::thread(place_figure).detach();
	}
}

void cafe_libs_init()
{
	amiibo_choose(settings().amiibo_reader);
	if (getenv("SHEIKAH_NO_CAFE_LIBS"))
		return;
	AES128_init();
	std::vector<COSModule*> mods;
	if (!getenv("SHEIKAH_NO_SND"))
		mods.insert(mods.end(), { snd_core::GetModuleSndCore1(), snd_core::GetModuleSndCore2() });
	if (!getenv("SHEIKAH_NO_H264"))
		mods.push_back(H264::GetModule());
	if (!getenv("SHEIKAH_NO_NFP"))
		mods.push_back(nn::nfp::GetModule());
	for (COSModule* m : mods)
	{
		m->RPLMapped();
		m->rpl_entry(0, coreinit::RplEntryReason::Loaded);
	}
	GetConfig().tv_channels = kSurround;
	try
	{
		snd_core::AXOut_init();
	}
	catch (const std::exception& e)
	{
		logf("audio: no output device (%s)", e.what());
	}
	if (!s_pumpRunning.exchange(true))
		std::thread([] {
			while (s_pumpRunning)
			{
				snd_core::AXOut_update();
				nnNfp_update();
				reader_update();
				std::this_thread::sleep_for(std::chrono::microseconds(500));
			}
		}).detach();
}

std::string amiibo_folder()
{
	return _pathToUtf8(figure_root());
}

std::vector<AmiiboFigure> amiibo_figures()
{
	std::vector<AmiiboFigure> all;
	std::error_code ec;
	const fs::path root = figure_root();
	fs::create_directories(root, ec);
	for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
	{
		std::string ext = _pathToUtf8(it->path().extension());
		for (char& c : ext)
			c = (char)tolower((uint8)c);
		if (ext != ".bin" || !it->is_regular_file(ec))
			continue;
		const uintmax_t size = it->file_size(ec);
		uint8 d[0x60];
		std::ifstream f(it->path(), std::ios::binary);
		if ((size != 532 && size != 540 && size != 572) || !f.read((char*)d, sizeof d) || d[0] != 0x04 || d[0x5B] != 0x02)
			continue;
		AmiiboFigure a;
		const fs::path in = fs::relative(it->path().parent_path(), root, ec);
		a.series = in.empty() || in == "." ? "" : _pathToUtf8(*in.begin());
		a.name = _pathToUtf8(it->path().stem());
		a.key = a.series.empty() ? a.name : a.series + "/" + a.name;
		a.path = _pathToUtf8(it->path());
		memcpy(a.id, d + 0x54, 8);
		memcpy(a.uid, d, 3);
		memcpy(a.uid + 3, d + 4, 4);
		if (std::none_of(all.begin(), all.end(), [&](const AmiiboFigure& b) { return !memcmp(a.id, b.id, 8) && !memcmp(a.uid, b.uid, 7); }))
			all.push_back(std::move(a));
	}
	std::sort(all.begin(), all.end(), [](const AmiiboFigure& a, const AmiiboFigure& b) { return std::tie(a.series, a.name) < std::tie(b.series, b.name); });
	return all;
}

void amiibo_choose(const std::string& key)
{
	std::unique_lock lock(s_readerMutex);
	s_reader = key;
}

bool amiibo_saved(const AmiiboFigure& f)
{
	std::error_code ec;
	return fs::exists(figure_data(f), ec);
}

bool amiibo_reset(const AmiiboFigure& f)
{
	std::error_code ec;
	return fs::remove(figure_data(f), ec);
}
