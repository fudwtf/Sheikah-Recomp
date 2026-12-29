#ifndef _WIN32
#include "run.h"

#include "os/os.h"

#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_misc.h>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <spawn.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace fs = std::filesystem;

namespace {

bool closed_pipe(int (&ends)[2])
{
#ifdef __linux__
	return pipe2(ends, O_CLOEXEC) == 0;
#else
	if (pipe(ends))
		return false;
	for (int e : ends)
		fcntl(e, F_SETFD, FD_CLOEXEC);
	return true;
#endif
}

std::vector<std::string> environment(const Processes::Settings& env)
{
	std::vector<std::string> out;
	for (char** e = environ; e && *e; e++)
		if (std::none_of(env.begin(), env.end(), [&](auto& s) { return !strncmp(*e, s.first.c_str(), s.first.size()) && (*e)[s.first.size()] == '='; }))
			out.emplace_back(*e);
	for (auto& [name, value] : env)
		out.push_back(name + "=" + value);
	return out;
}

std::vector<char*> pointers(const std::vector<std::string>& texts)
{
	std::vector<char*> out;
	for (const std::string& t : texts)
		out.push_back(const_cast<char*>(t.c_str()));
	out.push_back(nullptr);
	return out;
}

fs::path game_program() { return os::beside("SheikahRecomp"); }

#ifdef __linux__
std::string exec_text(const std::string& path)
{
	std::string out = "\"";
	for (char c : path)
	{
		if (c == '\\')
			out += "\\\\\\\\";
		else if (c == '"' || c == '`' || c == '$')
			out += std::string("\\\\") + c;
		else if (c == '%')
			out += "%%";
		else
			out += c;
	}
	return out + "\"";
}

std::string value_text(const std::string& text)
{
	std::string out;
	for (char c : text)
		out += c == '\\' ? std::string("\\\\") : std::string(1, c);
	return out;
}
#endif

}

int Processes::run(const std::vector<std::string>& args, const fs::path& folder, const Settings& env, const std::atomic<bool>& cancel, const Line& on_line)
{
	int ends[2];
	if (args.empty() || !closed_pipe(ends))
		return -1;
	posix_spawn_file_actions_t files;
	posix_spawn_file_actions_init(&files);
	posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
	posix_spawn_file_actions_adddup2(&files, ends[1], 1);
	posix_spawn_file_actions_adddup2(&files, ends[1], 2);
	posix_spawn_file_actions_addchdir_np(&files, folder.c_str());
	posix_spawnattr_t how;
	posix_spawnattr_init(&how);
	short flags = POSIX_SPAWN_SETPGROUP;
#ifdef __APPLE__
	flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
	posix_spawnattr_setflags(&how, flags);
	posix_spawnattr_setpgroup(&how, 0);
	const std::vector<std::string> settings = environment(env);
	pid_t pid = 0;
	const int failed = posix_spawn(&pid, args[0].c_str(), &files, &how, pointers(args).data(), pointers(settings).data());
	posix_spawnattr_destroy(&how);
	posix_spawn_file_actions_destroy(&files);
	close(ends[1]);
	if (failed)
	{
		close(ends[0]);
		on_line(args[0] + ": " + strerror(failed));
		return -1;
	}
	setpriority(PRIO_PROCESS, (id_t)pid, 10);
	{
		std::lock_guard l(m);
		running.push_back(pid);
		if (cancel)
			kill(-pid, SIGKILL);
	}
	Lines lines{ on_line, {} };
	char buf[4096];
	for (ssize_t n; (n = read(ends[0], buf, sizeof buf)) != 0;)
	{
		if (n > 0)
			lines.add(buf, (size_t)n);
		else if (errno != EINTR)
			break;
	}
	lines.end();
	close(ends[0]);
	siginfo_t info{};
	while (waitid(P_PID, (id_t)pid, &info, WEXITED | WNOWAIT) < 0 && errno == EINTR) {}
	{
		std::lock_guard l(m);
		std::erase(running, (intptr_t)pid);
	}
	int status = 0;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
	return cancel ? -1 : WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

void Processes::stop()
{
	std::lock_guard l(m);
	for (intptr_t p : running)
		kill(-(pid_t)p, SIGKILL);
}

bool replace_file(const fs::path& from, const fs::path& to)
{
	std::error_code ec;
	fs::rename(from, to, ec);
	return !ec;
}

void open_folder(const fs::path& folder)
{
	const fs::path outer = os::outer_program();
	const bool own = folder == os::program().parent_path() || folder.extension() == ".app" || folder.filename() == "Resources";
	SDL_OpenURL(os::file_url(own && !outer.empty() ? outer.parent_path() : folder).c_str());
}

void start_game(const fs::path&, const fs::path&)
{
	const std::string program = game_program().string();
	char* args[] = { const_cast<char*>(program.c_str()), nullptr };
	execv(program.c_str(), args);
	os::message("The game could not be started: " + program, true);
}

#ifdef __linux__
bool shortcut_possible() { return true; }

bool make_shortcut(const fs::path&, const fs::path& folder, const fs::path& user)
{
	const fs::path outer = os::outer_program();
	const fs::path target = outer.empty() || outer == os::program() ? game_program() : outer;
	std::error_code ec;
	fs::path icon;
	if (fs::is_regular_file(folder / "icon.png", ec))
	{
		fs::create_directories(user, ec);
		icon = user / "icon.png";
		fs::copy_file(folder / "icon.png", icon, fs::copy_options::overwrite_existing, ec);
		if (ec)
			icon.clear();
	}
	const std::string text = "[Desktop Entry]\nType=Application\nName=Sheikah Recomp\nExec=" + exec_text(target.string()) + "\n" +
		(icon.empty() ? std::string() : "Icon=" + value_text(icon.string()) + "\n") + "Categories=Game;\nTerminal=false\n";
	const auto write = [&](const fs::path& where) {
		fs::create_directories(where, ec);
		const fs::path file = where / "sheikah-recomp.desktop";
		{
			std::ofstream o(file, std::ios::trunc);
			o << text;
			if (!o.flush())
				return false;
		}
		fs::permissions(file, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec | fs::perms::others_read | fs::perms::others_exec, ec);
		return !ec;
	};
	const bool listed = write(os::data_home() / "applications");
	const char* desktop = SDL_GetUserFolder(SDL_FOLDER_DESKTOP);
	return desktop && *desktop ? write(desktop) : listed;
}
#else
bool shortcut_possible() { return false; }
bool make_shortcut(const fs::path&, const fs::path&, const fs::path&) { return false; }
#endif
#endif
