// Starting again (30 December 2026): a setting that counts from the next start only can have that start at once ("Recomp Settings" asks). The new program is made while this one still has the window in front, so that Windows
// lets it come to the front as well. It gets the command line, the folder, the environment and the text file this one was started with, and before its first step it waits until this one is gone: the memory card, the log and the
// sound are free by then, and there are never two at work.
#include "dreamcomp/port.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

#pragma init_seg(lib)  // before every other object of the program: it waits here

namespace {

constexpr wchar_t kAfter[] = L"DREAMCOMP_AFTER";  // the handle of the program before this one
constexpr DWORD kPatience = 20000;                // ms

void say(HANDLE to, const char* text) {
    DWORD n = 0;
    if (to && to != INVALID_HANDLE_VALUE) WriteFile(to, text, static_cast<DWORD>(std::strlen(text)), &n, nullptr);
}

struct First {
    std::wstring folder;
    std::vector<wchar_t> env;  // as it was at the start: the program sets variables of its own later on
    First() {
        std::uintptr_t before = 0;
        if (wchar_t* const all = GetEnvironmentStringsW()) {
            const std::size_t name = std::wcslen(kAfter);
            for (const wchar_t* p = all; *p; p += std::wcslen(p) + 1)
                if (!_wcsnicmp(p, kAfter, name) && p[name] == L'=') before = static_cast<std::uintptr_t>(std::wcstoull(p + name + 1, nullptr, 10));
                else env.insert(env.end(), p, p + std::wcslen(p) + 1);
            FreeEnvironmentStringsW(all);
        }
        env.push_back(L'\0');
        std::vector<wchar_t> buf(32768);
        if (const DWORD n = GetCurrentDirectoryW(static_cast<DWORD>(buf.size()), buf.data()); n && n < buf.size()) folder.assign(buf.data(), n);
        if (!before) return;
        SetEnvironmentVariableW(kAfter, nullptr);
        const ULONGLONG from = GetTickCount64();
        const DWORD r = WaitForSingleObject(reinterpret_cast<HANDLE>(before), kPatience);
        if (r == WAIT_TIMEOUT) {  // never two at once
            say(GetStdHandle(STD_ERROR_HANDLE), "dreamcomp: started again, but the program before this one does not end: this one ends\n");
            ExitProcess(3);
        }
        if (r == WAIT_OBJECT_0) CloseHandle(reinterpret_cast<HANDLE>(before));
        char line[120];
        std::snprintf(line, sizeof line, "dreamcomp: started again; the program before this one was gone after %llu ms\n", static_cast<unsigned long long>(GetTickCount64() - from));
        say(GetStdHandle(STD_OUTPUT_HANDLE), line);
    }
};
First g_first;

}  // namespace

namespace dreamcomp {

bool start_again() {
    HANDLE me = nullptr;
    const HANDLE now = GetCurrentProcess();
    if (!DuplicateHandle(now, now, now, &me, SYNCHRONIZE, TRUE, 0)) return false;
    // The variables of the first start, and the handle to wait for in its place among them: they are kept in order.
    std::vector<wchar_t> env;
    const std::wstring after = std::wstring(kAfter) + L"=" + std::to_wstring(reinterpret_cast<std::uintptr_t>(me));
    const auto put = [&env](const wchar_t* s) { env.insert(env.end(), s, s + std::wcslen(s) + 1); };
    bool in = false;
    for (const wchar_t* p = g_first.env.data(); *p; p += std::wcslen(p) + 1) {
        if (!in && _wcsicmp(p, after.c_str()) > 0) put(after.c_str()), in = true;
        if (_wcsnicmp(p, L"DREAMCOMP_OVERLAY_KEYS=", 23)) put(p);  // a test's script is for the first of the two
    }
    if (!in) put(after.c_str());
    env.push_back(L'\0');
    // Handed on: that handle, and the file or pipe the text goes to, if there is one. Nothing else this program has open.
    HANDLE give[3] = {me};
    std::size_t many = 1;
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof si;
    const auto text = [&](DWORD which) -> HANDLE {
        const HANDLE h = GetStdHandle(which);
        if (!h || h == INVALID_HANDLE_VALUE) return nullptr;
        const DWORD type = GetFileType(h);
        if ((type != FILE_TYPE_DISK && type != FILE_TYPE_PIPE) || !SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) return nullptr;
        bool there = false;
        for (std::size_t i = 0; i < many; ++i) there |= give[i] == h;
        if (!there) give[many++] = h;
        si.StartupInfo.dwFlags |= STARTF_USESTDHANDLES;
        return h;
    };
    si.StartupInfo.hStdOutput = text(STD_OUTPUT_HANDLE), si.StartupInfo.hStdError = text(STD_ERROR_HANDLE);
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<std::uint64_t> room(size / 8 + 1);
    si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(room.data());
    std::vector<wchar_t> exe(32768);
    std::wstring line = GetCommandLineW();
    line.push_back(L'\0');
    PROCESS_INFORMATION pi{};
    const DWORD n = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
    bool ok = n && n < exe.size() && InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size);
    if (ok) {
        ok = UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, give, many * sizeof(HANDLE), nullptr, nullptr) &&
             CreateProcessW(exe.data(), line.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | (GetConsoleWindow() ? 0u : CREATE_NO_WINDOW), env.data(),
                            g_first.folder.empty() ? nullptr : g_first.folder.c_str(), &si.StartupInfo, &pi);
        const DWORD error = ok ? 0 : GetLastError();
        DeleteProcThreadAttributeList(si.lpAttributeList);
        if (!ok) std::fprintf(stderr, "dreamcomp: it could not start itself again: error %lu\n", error);
    }
    CloseHandle(me);
    if (!ok) return false;
    std::printf("dreamcomp: starting again\n");
    std::fflush(stdout);
    CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
    quit_game();
    return true;
}

}  // namespace dreamcomp
#else
namespace dreamcomp {
bool start_again() { return false; }
}  // namespace dreamcomp
#endif
