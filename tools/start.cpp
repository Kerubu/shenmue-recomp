// "Shenmue.exe": starts the game that step 2 built (game\shenmue-recompiled.exe) with the discs of discs.ini, without a text window, and writes its log to game\last-run.log.
// It stays in the background until the game ends, because the log runs through it: the folder with your Windows user name is written as (you) in there.
// Before that it lets tools\update.ps1 ask GitHub whether there is a newer release (auto_update = off in game\data\settings.ini: never) and, if there is one, says so and hands over to it.
// It changes nothing outside the folder it lies in.
// Hidden tests: DREAM_NO_DIALOGS writes what it would say to game\start-said.txt instead of a box; DREAM_WINDOW_OFFSCREEN goes through to the game.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#include <fstream>
#include <string>
#include <vector>
#pragma comment(lib, "user32.lib")
#pragma comment(linker, "/SUBSYSTEM:WINDOWS")

static std::wstring g_base, g_game;
static bool there(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
static int say(const std::wstring& t) {
    if (GetEnvironmentVariableW(L"DREAM_NO_DIALOGS", nullptr, 0)) {
        std::ofstream f(there(g_game) ? g_game + L"start-said.txt" : g_base + L"start-said.txt", std::ios::app);
        for (const wchar_t c : t) f.put(c < 128 ? static_cast<char>(c) : '?');
        f << "\n";
    } else {
        MessageBoxW(nullptr, t.c_str(), L"Shenmue Recompiled", MB_OK | MB_ICONINFORMATION);
    }
    return 1;
}
static std::string utf8(const std::wstring& w) {
    std::string s(static_cast<std::size_t>(WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), static_cast<int>(s.size()), nullptr, nullptr);
    return s;
}
static std::string ansi(const std::wstring& w) {
    std::string s(static_cast<std::size_t>(WideCharToMultiByte(CP_ACP, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_ACP, 0, w.data(), static_cast<int>(w.size()), s.data(), static_cast<int>(s.size()), nullptr, nullptr);
    return s;
}
static std::wstring wide(const std::string& u) {
    std::wstring w(static_cast<std::size_t>(MultiByteToWideChar(CP_UTF8, 0, u.data(), static_cast<int>(u.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, u.data(), static_cast<int>(u.size()), w.data(), static_cast<int>(w.size()));
    return w;
}
// An open program that is this game or another Shenmue: two at once would take each other's time and write over each other's memory card.
static std::wstring open_already() {
    const HANDLE h = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W e{};
    e.dwSize = sizeof(e);
    std::wstring found;
    for (BOOL ok = Process32FirstW(h, &e); ok && found.empty(); ok = Process32NextW(h, &e)) {
        std::wstring n = e.szExeFile;
        for (auto& c : n) c = static_cast<wchar_t>(towlower(c));
        if (e.th32ProcessID == GetCurrentProcessId()) continue;  // this one is Shenmue.exe itself
        for (const wchar_t* w : {L"shenmue-recompiled.exe", L"shenmue.exe", L"shenmue-recomp.exe", L"shenmue-60.exe"})
            if (n == w) found = e.szExeFile;
    }
    CloseHandle(h);
    return found;
}
// disc 1 out of discs.ini: the GDI= line that follows Disc=1
static std::wstring disc1() {
    std::ifstream in(g_base + L"discs.ini");
    int disc = 0;
    for (std::string l; std::getline(in, l);) {
        while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
        if (l.rfind("Disc=", 0) == 0) disc = std::atoi(l.c_str() + 5);
        if (disc == 1 && l.rfind("GDI=", 0) == 0) {
            const std::wstring p = wide(l.substr(4));
            const bool rooted = p.size() > 1 && (p[1] == L':' || p[0] == L'\\');
            return rooted ? p : L"..\\" + p;  // as seen from the folder `game`, where the program runs
        }
    }
    return L"";
}
static bool low(char a, char b) { return std::tolower(static_cast<unsigned char>(a == '/' ? '\\' : a)) == std::tolower(static_cast<unsigned char>(b == '/' ? '\\' : b)); }
static void hide(std::string& s, const std::string& what, const char* with) {
    if (what.size() < 4) return;
    for (std::size_t at = 0; at + what.size() <= s.size();) {
        std::size_t k = 0;
        while (k < what.size() && low(s[at + k], what[k])) ++k;
        if (k == what.size()) s.replace(at, k, with), at += std::strlen(with); else ++at;
    }
}
// "auto_update = off" in the settings
static bool update_off() {
    if (GetEnvironmentVariableW(L"SHENMUE_NO_UPDATE", nullptr, 0)) return true;
    std::ifstream in(g_game + L"data\\settings.ini");
    for (std::string l; std::getline(in, l);) {
        std::string s;
        for (const char c : l) if (c != ' ' && c != '\t' && c != '\r') s += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (s == "auto_update=off") return true;
    }
    return false;
}
// tools\update.ps1 with Windows' own PowerShell. `ms` > 0: unseen, waits so long, and gives what it ended with; else in a window of its own, without waiting.
static DWORD update(const wchar_t* what, DWORD ms) {
    wchar_t sys[MAX_PATH] = {};
    GetSystemDirectoryW(sys, MAX_PATH);
    const std::wstring ps = std::wstring(sys) + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
    std::wstring cmd = L"\"" + ps + L"\" -NoProfile -ExecutionPolicy Bypass -File \"" + g_base + L"tools\\update.ps1\" " + what;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const bool unseen = ms || GetEnvironmentVariableW(L"DREAM_NO_DIALOGS", nullptr, 0);
    if (!CreateProcessW(ps.c_str(), cmd.data(), nullptr, nullptr, FALSE, unseen ? CREATE_NO_WINDOW : CREATE_NEW_CONSOLE, nullptr, g_base.c_str(), &si, &pi)) return 0;
    DWORD code = 1;
    if (ms) {
        if (WaitForSingleObject(pi.hProcess, ms) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 0), code = 0;
        else GetExitCodeProcess(pi.hProcess, &code);
    }
    CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
    return code;
}
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    wchar_t buf[MAX_PATH * 4];
    GetModuleFileNameW(nullptr, buf, MAX_PATH * 4);
    g_base = buf;
    g_base = g_base.substr(0, g_base.find_last_of(L"\\/") + 1);
    g_game = g_base + L"game\\";
    const std::wstring exe = g_game + L"shenmue-recompiled.exe";
    // "Shenmue.exe" --debug-keys : the keys for looking closely at a picture, for this start only (else: debug_keys = on in the settings)
    if (std::wstring(GetCommandLineW()).find(L" --debug-keys") != std::wstring::npos) SetEnvironmentVariableW(L"DREAM_S1_DEBUG_KEYS", L"on");
    // Two double-clicks right after each other: the second waits until the first has started the game, and then sees it.
    const HANDLE one = CreateMutexW(nullptr, FALSE, L"Local\\ShenmueRecompiledStart");
    if (one) WaitForSingleObject(one, 5000);
    if (const HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\ShenmueRecompiledUpdate")) {
        const DWORD w = WaitForSingleObject(h, 1500);
        if (w == WAIT_OBJECT_0 || w == WAIT_ABANDONED) ReleaseMutex(h);
        CloseHandle(h);
        if (w == WAIT_TIMEOUT) return say(L"The update is still going on. The game starts by itself when it is done.");
    }
    if (!there(exe)) return say(L"The game is not built yet. Please start \"2 Build the game\" first.");
    for (const auto& f : {g_game + L"SDL3.dll", g_game + L"config\\shenmue1.toml", g_game + L"frontend", g_game + L"data"})
        if (!there(f)) return say(L"Something of the game is missing:\n" + f + L"\nPlease start \"2 Build the game\" again.");
    const std::wstring disc = disc1();
    if (disc.empty()) return say(L"I don't know yet where your disc is. Please start \"1 Check my disc\" first.");
    if (!there(disc.rfind(L"..\\", 0) == 0 ? g_base + disc.substr(3) : disc)) return say(L"Your disc is not where it was. Please start \"1 Check my disc\" again.");
    if (const auto name = open_already(); !name.empty()) return say(L"Another Shenmue program is open (" + name + L").\nPlease close it first, then start this again.");
    if (there(g_base + L"tools\\update.ps1") && !update_off() && update(L"-Check", 7000) == 10) {
        say(L"A new update is available, I will now update myself.");
        if (update(L"-Go", 0)) return 0;  // it starts this again when it is done
    }
    // What the last start left behind (its log, the pictures of F12) goes into a folder of its own, named after the time it ended.
    WIN32_FILE_ATTRIBUTE_DATA old{};
    if (GetFileAttributesExW((g_game + L"last-run.log").c_str(), GetFileExInfoStandard, &old)) {
        FILETIME lt{};
        SYSTEMTIME t{};
        FileTimeToLocalFileTime(&old.ftLastWriteTime, &lt), FileTimeToSystemTime(&lt, &t);
        wchar_t name[64];
        swprintf_s(name, L"earlier starts\\%04u-%02u-%02u_%02u-%02u-%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        const std::wstring to = g_game + name + L"\\";
        CreateDirectoryW((g_game + L"earlier starts").c_str(), nullptr), CreateDirectoryW(to.c_str(), nullptr);
        MoveFileW((g_game + L"last-run.log").c_str(), (to + L"last-run.log").c_str());
        WIN32_FIND_DATAW d{};
        if (const HANDLE h = FindFirstFileW((g_game + L"screenshot-*.ppm").c_str(), &d); h != INVALID_HANDLE_VALUE) {
            do MoveFileW((g_game + d.cFileName).c_str(), (to + d.cFileName).c_str());
            while (FindNextFileW(h, &d));
            FindClose(h);
        }
    }
    // Everything it uses lies in this folder and is named as seen from `game`: settings, card and recordings in game\data, your own soundtrack files, if you have any, in `soundtrack`.
    SetEnvironmentVariableW(L"DREAM_S1_ICON_FILE", (g_base + L"Shenmue.ico").c_str());  // the window's icon: made once out of your own disc, never written over, so you can put your own there
    SetEnvironmentVariableW(L"DREAM_DATA_DIR", L"data");
    SetEnvironmentVariableW(L"DREAM_RECORD_INPUT_DIR", L"data\\recordings");
    SetEnvironmentVariableW(L"DREAM_DEVINTERP_HANDOVER", L"0c03a080,0c0efe40");
    std::wstring cmd = L"\"" + exe + L"\" --window --config config\\shenmue1.toml --disc \"" + disc + L"\" --vmu data\\card.bin --bindings data\\keys-remastered.txt";
    if (there(g_base + L"soundtrack")) cmd += L" --music ..\\soundtrack";
    SECURITY_ATTRIBUTES can_go_on{sizeof(can_go_on), nullptr, TRUE};
    HANDLE from = nullptr, to = nullptr;
    if (!CreatePipe(&from, &to, &can_go_on, 1 << 16)) return say(L"The game could not be started (no pipe for its log).");
    SetHandleInformation(from, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = to;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, g_game.c_str(), &si, &pi)) return say(L"The game could not be started:\n" + exe);
    CloseHandle(pi.hThread);
    CloseHandle(to);
    if (one) ReleaseMutex(one);
    wchar_t home[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH);
    const std::string a = n && n < MAX_PATH ? utf8(home) : "", b = n && n < MAX_PATH ? ansi(home) : "";
    const HANDLE log = CreateFileW((g_game + L"last-run.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    std::string line;
    const auto put = [&](std::string s) {
        hide(s, a, "(you)"), hide(s, b, "(you)");
        DWORD w = 0;
        if (log != INVALID_HANDLE_VALUE) WriteFile(log, s.data(), static_cast<DWORD>(s.size()), &w, nullptr);
    };
    char part[4096];
    for (DWORD got = 0; ReadFile(from, part, sizeof part, &got, nullptr) && got;) {
        line.append(part, got);
        if (const auto at = line.rfind('\n'); at != std::string::npos) put(line.substr(0, at + 1)), line.erase(0, at + 1);
    }
    put(line);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}
