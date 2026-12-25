#include "input/motion/MotionHandler.h"
#include <SDL3/SDL_sensor.h>
#include <zlib.h>

#include "core/bridge.h"
#include "menu/ui.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "os/net.h"

extern std::atomic<bool> g_quit;

namespace
{
	using Clock = std::chrono::steady_clock;

	struct Vec { float x = 0, y = 0, z = 0; };
	Vec operator+(Vec a, Vec b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
	Vec operator*(Vec a, float k) { return { a.x * k, a.y * k, a.z * k }; }
	float dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
	Vec cross(Vec a, Vec b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
	bool unit(Vec& v)
	{
		const float n = std::sqrt(dot(v, v));
		if (n < 1e-3f)
			return false;
		v = v * (1 / n);
		return true;
	}

	enum { kNone, kPad, kDsu, kVirtual };
	std::mutex s_mtx;
	WiiUMotionHandler s_handler, s_aim;
	Vec s_aimUp;
	bool s_aiming = false;
	Clock::time_point s_last[4]{};
	int s_activeSource = kNone;

	bool fresh(int source) { return s_last[source] != Clock::time_point{} && Clock::now() - s_last[source] < std::chrono::milliseconds(500); }

	bool level_axes(Vec up, Vec& forward, Vec& right)
	{
		const Vec front{ 0, 0, 1 };
		forward = front + up * -dot(front, up);
		if (!unit(forward))
			return false;
		right = cross(forward, up);
		return true;
	}

	void feed_aim(float dt, Vec w, Vec down)
	{
		const Settings& st = settings();
		const bool changed = st.motion_sens != 100 || st.motion_sens_y != 100 || st.motion_invert || st.motion_lean;
		Vec up = down * -1, f, r, af, ar;
		if (!changed || (g_in_dungeon && !g_motion_aiming) || !unit(up))
		{
			s_aiming = false;
			return;
		}
		if (!s_aiming)
		{
			s_aiming = true;
			s_aim = s_handler;
			s_aimUp = up;
		}
		if (!level_axes(up, f, r) || !level_axes(s_aimUp, af, ar))
			return;
		float pitch = dot(w, r), lean = dot(w, f), yaw = dot(w, up);
		if (st.motion_lean)
		{
			yaw -= lean;
			lean = 0;
		}
		pitch *= st.motion_sens / 100.0f * st.motion_sens_y / 100.0f * (st.motion_invert & 1 ? -1 : 1);
		yaw *= st.motion_sens / 100.0f * (st.motion_invert & 2 ? -1 : 1);
		const Vec aim = ar * pitch + af * lean + s_aimUp * yaw;
		s_aimUp = s_aimUp + cross(aim, s_aimUp) * -dt;
		unit(s_aimUp);
		s_aim.processMotionSample(dt, aim.x, aim.y, aim.z, -s_aimUp.x, -s_aimUp.y, -s_aimUp.z);
	}

	struct SdlTracking
	{
		uint64_t tsGyro = 0, tsAcc = 0, tsIntegrate = 0;
		float gyro[3]{}, acc[3]{};
		bool hasGyro = false, hasAcc = false;
	} s_sdl;

	void feed(int source, float dt, float gx, float gy, float gz, float ax, float ay, float az)
	{
		std::lock_guard l(s_mtx);
		s_last[source] = Clock::now();
		for (int better = kPad; better < source; better++)
			if (source != kVirtual && fresh(better))
				return;
		if (source != kVirtual && fresh(kVirtual))
			return;
		if (s_activeSource != source)
		{
			s_handler = WiiUMotionHandler();
			s_activeSource = source;
			s_aiming = false;
		}
		s_handler.processMotionSample(dt, gx, gy, gz, ax, ay, az);
		feed_aim(dt, { gx, gy, gz }, { ax, ay, az });
	}

	void sdl_sensor(uint64_t ts, int sensor, const float* data)
	{
		if (settings().motion_from > 1)
			return;
		auto& t = s_sdl;
		if (sensor == SDL_SENSOR_ACCEL)
		{
			if (ts <= t.tsAcc)
				return;
			t.tsAcc = ts;
			for (int i = 0; i < 3; i++)
				t.acc[i] = -data[i] / 9.81f;
			t.hasAcc = true;
		}
		else if (sensor == SDL_SENSOR_GYRO)
		{
			if (ts <= t.tsGyro)
				return;
			t.tsGyro = ts;
			t.gyro[0] = data[0];
			t.gyro[1] = -data[1];
			t.gyro[2] = -data[2];
			t.hasGyro = true;
		}
		if (!t.hasAcc || !t.hasGyro)
			return;
		const uint64_t now = std::max(t.tsGyro, t.tsAcc);
		if (now <= t.tsIntegrate)
			return;
		const float dt = t.tsIntegrate ? std::min(1.0f, (float)(now - t.tsIntegrate) / 1e9f) : 1.0f / 200.0f;
		t.tsIntegrate = now;
		feed(kPad, dt, t.gyro[0], t.gyro[1], t.gyro[2], t.acc[0], -t.acc[1], -t.acc[2]);
	}

	void put_le32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }

	void dsu_loop()
	{
		if (!net::start())
			return;
		net::Socket sock = net::kNone;
		std::string server;
		sockaddr_storage addr{};
		socklen_t addrLen = 0;
		const uint32_t uid = (uint32_t)Clock::now().time_since_epoch().count();
		uint64_t lastTs = 0;
		auto lastRequest = Clock::time_point{};
		bool logged = false;
		while (!g_quit)
		{
			const Settings& st = settings();
			if (st.motion_from == 1 || st.motion_from == 3)
			{
				if (sock != net::kNone)
				{
					net::shut(sock);
					sock = net::kNone;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(250));
				continue;
			}
			if (sock == net::kNone || server != st.dsu_server)
			{
				if (sock != net::kNone)
					net::shut(sock);
				sock = net::kNone;
				server = st.dsu_server;
				std::string host = server, port = "26760";
				if (size_t c = server.rfind(':'); c != std::string::npos)
				{
					host = server.substr(0, c);
					port = server.substr(c + 1);
				}
				addrinfo hints{}, *res = nullptr;
				hints.ai_family = AF_INET;
				hints.ai_socktype = SOCK_DGRAM;
				if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res)
				{
					std::this_thread::sleep_for(std::chrono::seconds(2));
					continue;
				}
				memcpy(&addr, res->ai_addr, res->ai_addrlen);
				addrLen = (socklen_t)res->ai_addrlen;
				freeaddrinfo(res);
				sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
				if (sock == net::kNone)
				{
					std::this_thread::sleep_for(std::chrono::seconds(2));
					continue;
				}
				net::answer_within(sock, 100);
				lastRequest = {};
				lastTs = 0;
				logged = false;
			}
			if (Clock::now() - lastRequest > std::chrono::seconds(1))
			{
				uint8_t pkt[28]{};
				memcpy(pkt, "DSUC", 4);
				const uint16_t version = 1001, size = 12;
				memcpy(pkt + 4, &version, 2);
				memcpy(pkt + 6, &size, 2);
				put_le32(pkt + 12, uid);
				put_le32(pkt + 16, 0x100002);
				pkt[20] = 1;
				pkt[21] = 0;
				put_le32(pkt + 8, (uint32_t)crc32(0, pkt, sizeof pkt));
				sendto(sock, (const char*)pkt, sizeof pkt, 0, (const sockaddr*)&addr, addrLen);
				lastRequest = Clock::now();
			}
			uint8_t buf[256];
			const int n = (int)recv(sock, (char*)buf, sizeof buf, 0);
			if (n < 100 || memcmp(buf, "DSUS", 4) != 0)
				continue;
			uint32_t type;
			memcpy(&type, buf + 16, 4);
			if (type != 0x100002 || !buf[31])
				continue;
			uint64_t ts;
			float acc[3], gyro[3];
			memcpy(&ts, buf + 68, 8);
			memcpy(acc, buf + 76, 12);
			memcpy(gyro, buf + 88, 12);
			if (ts <= lastTs && lastTs - ts < 10000000)
				continue;
			const float dt = lastTs && ts > lastTs ? std::min(1.0f, (float)(ts - lastTs) / 1e6f) : 1.0f / 200.0f;
			lastTs = ts;
			if (!logged)
			{
				logf("motion: receiving from DSU server %s", server.c_str());
				logged = true;
			}
			constexpr float kDeg = 0.0174533f;
			feed(kDsu, dt, gyro[0] * kDeg, gyro[1] * kDeg, gyro[2] * kDeg, acc[0], -acc[1], -acc[2]);
		}
		if (sock != net::kNone)
			net::shut(sock);
	}

	float s_pitch = 0, s_roll = 0, s_yaw = 0;

	void virtual_tick()
	{
		static Clock::time_point last = Clock::now(), used{};
		static Vec before[3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
		const auto now = Clock::now();
		const float dt = std::clamp(std::chrono::duration<float>(now - last).count(), 0.001f, 0.1f);
		last = now;
		const GyroInput in = input_gyro();
		constexpr float kTurn = 1.7453f, kPixel = 0.0034907f, kMost = 1.4835f;
		const bool turning = in.pitch || in.roll || in.yaw || in.mouse_x || in.mouse_y;
		if (turning || in.held)
			used = now;
		if (in.level)
			s_pitch = s_roll = 0;
		s_pitch = std::clamp(s_pitch + in.pitch * kTurn * dt - in.mouse_y * kPixel, -kMost, kMost);
		s_roll = std::clamp(s_roll - in.roll * kTurn * dt - in.mouse_x * kPixel, -kMost, kMost);
		s_yaw -= in.yaw * kTurn * dt;
		if (!g_in_dungeon && !in.held && !turning)
		{
			const float back = std::exp(-dt * 8);
			s_pitch *= back;
			s_roll *= back;
		}
		const bool tilted = std::abs(s_pitch) + std::abs(s_roll) > 0.01f;
		if (used == Clock::time_point{} || (!tilted && now - used > std::chrono::seconds(2)))
			return;
		const float sp = std::sin(s_pitch), cp = std::cos(s_pitch), sr = std::sin(s_roll), cr = std::cos(s_roll), sy = std::sin(s_yaw), cy = std::cos(s_yaw);
		const Vec axes[3] = { { cy * cr + sy * sp * sr, cp * sr, -sy * cr + cy * sp * sr }, { -cy * sr + sy * sp * cr, cp * cr, sy * sr + cy * sp * cr },
			{ sy * cp, -sp, cy * cp } };
		Vec turn;
		for (int i = 0; i < 3; i++)
			turn = turn + cross(before[i], axes[i]) * 0.5f;
		for (int i = 0; i < 3; i++)
			before[i] = axes[i];
		const Vec w{ dot(turn, axes[0]) / dt, dot(turn, axes[1]) / dt, dot(turn, axes[2]) / dt };
		feed(kVirtual, dt, w.x, -w.y, -w.z, -axes[0].y, axes[1].y, axes[2].y);
	}

	bool vpad_motion(VpadMotion& m)
	{
		static std::once_flag dsu;
		std::call_once(dsu, [] { std::thread(dsu_loop).detach(); });
		virtual_tick();
		std::lock_guard l(s_mtx);
		if (s_activeSource == kNone || !fresh(s_activeSource))
			return false;
		MotionSample sample = (s_aiming ? s_aim : s_handler).getMotionSample();
		sample.getVPADAccelerometer(m.acc);
		m.acc_mag = sample.getVPADAccMagnitude();
		m.acc_accel = sample.getVPADAccAcceleration();
		sample.getVPADAccXY(m.acc_xy);
		sample.getVPADGyroChange(m.gyro);
		sample.getVPADOrientation(m.angle);
		sample.getVPADAttitudeMatrix(m.dir);
		return true;
	}

	struct Register
	{
		Register()
		{
			g_vpad_motion = vpad_motion;
			g_motion_sensor = sdl_sensor;
		}
	} s_register;
}

std::string sheikah_motion_status()
{
	std::lock_guard l(s_mtx);
	return fresh(kVirtual) ? "Keys and mouse" : fresh(kPad) ? "The controller's gyro" : fresh(kDsu) ? "The DSU server"
		: "None";
}
