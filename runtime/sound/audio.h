#pragma once

#include <cstdint>

constexpr int kSheikahStereo = 0, kSheikahSurround = 1, kSheikahHeadphones = 2;

int sheikah_audio_layout();
void sheikah_audio_fold(const int16_t* six, int16_t* two, int frames);

class SheikahHeadphones
{
public:
	SheikahHeadphones();
	void mix(const int16_t* six, int16_t* two, int frames);

private:
	static constexpr int kLine = 4096;
	struct Path
	{
		float delay, gain, b0, b1, a1, x1 = 0, y1 = 0;
	};
	struct Speaker
	{
		float line[kLine]{};
		Path ear[2], wall[2];
		float back = 0, low = 0;
	};
	Speaker m_speakers[5];
	int m_at = 0;
};
