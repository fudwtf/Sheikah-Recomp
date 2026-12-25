#pragma once

class LatteTextureView;

struct SheikahCamera
{
	LatteTextureView* depth = nullptr;
	float block[44]{};
	bool haveSun = false;
	float sun[3]{};
};

extern int g_sheikahAO, g_sheikahContact;

bool sheikah_scene_camera(SheikahCamera& out);
