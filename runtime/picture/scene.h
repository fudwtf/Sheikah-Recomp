#pragma once
#include <string>
#include <tuple>
#include <vector>

class LatteTexture;

struct SceneShaderId
{
	uint64 base, aux;
	bool vertex;
	bool operator==(const SceneShaderId&) const = default;
};

struct SceneSize
{
	bool resized = false;
	int w = 0, h = 0, format = -1, anisotropy = -1;
	bool operator==(const SceneSize&) const = default;
};

void scene_wait();
SceneSize scene_texture(int w, int h, int depth, uint32 format, int tile);
bool scene_shader(uint64 base, uint64 aux, bool vertex, std::string& source);

bool scene_next_size(int& w, int& h);
bool scene_due();
bool scene_whole();
size_t scene_apply();

double scene_target_fps();
bool scene_more_memory();
bool scene_memory_changed();
void scene_update(bool editing);
