#ifdef _WIN32
#include "run.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>

namespace fs = std::filesystem;

namespace {

std::wstring widen(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())).wstring(); }

std::wstring quoted(const std::wstring& s)
{
	if (!s.empty() && s.find_first_of(L" \t\"") == std::wstring::npos)
		return s;
	std::wstring out = L"\"";
	size_t slashes = 0;
	for (wchar_t c : s)
	{
		if (c == L'"')
			out.append(slashes + 1, L'\\');
		slashes = c == L'\\' ? slashes + 1 : 0;
		out += c;
	}
	out.append(slashes, L'\\');
	return out + L"\"";
}

std::vector<wchar_t> environment(const Processes::Settings& env)
{
	std::vector<wchar_t> out;
	wchar_t* all = GetEnvironmentStringsW();
	for (const wchar_t* one = all; one && *one; one += wcslen(one) + 1)
	{
		const std::wstring entry = one;
		if (std::none_of(env.begin(), env.end(), [&](auto& e) {
				const std::wstring name = widen(e.first) + L"=";
				return _wcsnicmp(entry.c_str(), name.c_str(), name.size()) == 0;
			}))
			out.insert(out.end(), one, one + entry.size() + 1);
	}
	if (all)
		FreeEnvironmentStringsW(all);
	for (auto& [name, value] : env)
	{
		const std::wstring entry = widen(name) + L"=" + widen(value);
		out.insert(out.end(), entry.c_str(), entry.c_str() + entry.size() + 1);
	}
	out.push_back(0);
	return out;
}

}

int Processes::run(const std::vector<std::string>& args, const fs::path& folder, const Settings& env, const std::atomic<bool>& cancel, const Line& on_line)
{
	SECURITY_ATTRIBUTES sa{ sizeof sa, nullptr, TRUE };
	HANDLE rd = nullptr, wr = nullptr;
	if (!CreatePipe(&rd, &wr, &sa, 0))
		return -1;
	SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
	STARTUPINFOW si{ sizeof si };
	si.dwFlags = STARTF_USESTDHANDLES;
	si.hStdOutput = si.hStdError = wr;
	const HANDLE nothing = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
	si.hStdInput = nothing;
	PROCESS_INFORMATION pi{};
	std::wstring line;
	for (const std::string& a : args)
		line += (line.empty() ? L"" : L" ") + quoted(widen(a));
	std::vector<wchar_t> own = env.empty() ? std::vector<wchar_t>() : environment(env);
	const BOOL ok = CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | CREATE_UNICODE_ENVIRONMENT,
		own.empty() ? nullptr : own.data(), folder.wstring().c_str(), &si, &pi);
	CloseHandle(wr);
	CloseHandle(nothing);
	if (!ok)
	{
		CloseHandle(rd);
		return -1;
	}
	{
		std::lock_guard l(m);
		running.push_back((intptr_t)pi.hProcess);
		if (cancel)
			TerminateProcess(pi.hProcess, 1);
	}
	Lines lines{ on_line, {} };
	char buf[4096];
	DWORD n = 0;
	while (ReadFile(rd, buf, sizeof buf, &n, nullptr) && n)
		lines.add(buf, n);
	lines.end();
	CloseHandle(rd);
	WaitForSingleObject(pi.hProcess, INFINITE);
	DWORD code = 1;
	GetExitCodeProcess(pi.hProcess, &code);
	{
		std::lock_guard l(m);
		std::erase(running, (intptr_t)pi.hProcess);
	}
	CloseHandle(pi.hProcess);
	CloseHandle(pi.hThread);
	return cancel ? -1 : (int)code;
}

void Processes::stop()
{
	std::lock_guard l(m);
	for (intptr_t p : running)
		TerminateProcess((HANDLE)p, 1);
}

bool replace_file(const fs::path& from, const fs::path& to)
{
	return MoveFileExW(from.wstring().c_str(), to.wstring().c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED);
}

void open_folder(const fs::path& folder) { ShellExecuteW(nullptr, L"open", folder.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL); }

void start_game(const fs::path& program, const fs::path& folder)
{
	ShellExecuteW(nullptr, L"open", program.wstring().c_str(), nullptr, folder.wstring().c_str(), SW_SHOWNORMAL);
}

bool shortcut_possible() { return true; }

bool make_shortcut(const fs::path& program, const fs::path& folder, const fs::path&)
{
	wchar_t* p = nullptr;
	if (FAILED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &p)))
		return false;
	const fs::path link = fs::path(p) / "Sheikah Recomp.lnk";
	CoTaskMemFree(p);
	bool ok = false;
	const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
	IShellLinkW* sl = nullptr;
	if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void**)&sl)))
	{
		sl->SetPath(program.wstring().c_str());
		sl->SetWorkingDirectory(folder.wstring().c_str());
		IPersistFile* pf = nullptr;
		if (SUCCEEDED(sl->QueryInterface(IID_IPersistFile, (void**)&pf)))
		{
			ok = SUCCEEDED(pf->Save(link.wstring().c_str(), TRUE));
			pf->Release();
		}
		sl->Release();
	}
	if (com)
		CoUninitialize();
	return ok;
}
#endif
