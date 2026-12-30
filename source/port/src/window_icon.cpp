// The window's icon (30 December 2026, the player's wish): the phoenix circle of the title page, read from the player's own disc
// at the start, in the page's own colours, clear around it (the player's choice). Nothing of the picture is in
// this source or in the program; without the disc's file the window keeps the icon it has. The program file's own icon stays.
//
// DREAM_S1_ICON_FILE (set by the start program): an .ico beside it. There and readable: the window takes that one, so a player can
// put in a picture of their own. Not there: it is written once, 256, 48, 32 and 16 points; one that exists is never written over.
// A folder that cannot be written to is no error.
#include "window_icon.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "dream/runtime/gdrom/disc.h"
#include "dream/runtime/gdrom/mod_disc.h"

#pragma comment(lib, "user32.lib")

namespace {
using Bytes = std::vector<std::uint8_t>;
std::uint32_t u32(const std::uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<std::uint32_t>(p[3]) << 24; }
std::uint32_t u16(const std::uint8_t* p) { return static_cast<std::uint32_t>(p[0] | p[1] << 8); }
void put(Bytes& b, std::uint32_t v, int n) { for (int k = 0; k < n; ++k) b.push_back(static_cast<std::uint8_t>(v >> (8 * k))); }
constexpr int kSizes[] = {256, 48, 32, 16};

// The sheets of a .SPR file of the title page: TEXN, size, a name of eight letters, and a PVR picture.
struct Sheet { const std::uint8_t* data = nullptr; unsigned format = 0, kind = 0, w = 0, h = 0; };
bool sheet(const Bytes& b, const char* name, Sheet& out) {
    for (std::size_t i = 0; i + 64 <= b.size() && std::memcmp(&b[i], "TEXN", 4) == 0;) {
        const std::size_t size = u32(&b[i + 4]);
        if (size < 64 || size > b.size() - i) return false;
        if (std::strncmp(reinterpret_cast<const char*>(&b[i + 8]), name, 8) == 0)
            for (std::size_t j = i + 16; j < i + 48; j += 4)
                if (std::memcmp(&b[j], "PVRT", 4) == 0) {
                    out = {&b[j + 16], b[j + 8], b[j + 9], u16(&b[j + 12]), u16(&b[j + 14])};
                    return j + 16 + std::size_t{2} * out.w * out.h <= i + size;
                }
        i += size;
    }
    return false;
}
bool title_file(const std::string& disc_path, const char* name, Bytes& out) {
    std::string err;
    auto disc = dream::gdrom::open_disc(disc_path, err);
    std::vector<dream::gdrom::IsoEntry> list;
    if (!disc || !dream::gdrom::list_iso9660(*disc, list)) return false;
    for (const auto& e : list) {
        std::string p = e.path;
        for (char& c : p) c = static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
        if (e.dir || p != name || e.size > (8u << 20)) continue;
        out.resize((e.size + 2047u) / 2048u * 2048u);
        for (std::uint32_t s = 0; s < out.size() / 2048; ++s)
            if (!disc->read_user(e.lba + s, &out[std::size_t{s} * 2048])) return false;
        out.resize(e.size);
        return true;
    }
    return false;
}

struct Colour { float r = 0, g = 0, b = 0; bool solid = false; };
Colour colour(std::uint32_t v) { return {(v >> 10 & 31) * 255.0f / 31, (v >> 5 & 31) * 255.0f / 31, (v & 31) * 255.0f / 31, (v >> 15) != 0}; }
unsigned spread(unsigned x) { unsigned r = 0; for (int k = 0; k < 10; ++k) r |= (x >> k & 1u) << (2 * k); return r; }

// One size as rows of blue, green, red, alpha, the lowest row first.
Bytes picture(int size, const Sheet& bird, const IconPicture& of) {
    const float cx = of.x, cy = of.y, radius = of.radius * 1.02f;  // where the circle lies in its sheet
    const float step = 2 * radius / static_cast<float>(size);
    const int n = std::max(4, static_cast<int>(step * 1.5f) + 1);
    Bytes out;
    for (int y = size - 1; y >= 0; --y)
        for (int x = 0; x < size; ++x) {
            float in = 0, c[3] = {};
            for (int q = 0; q < n; ++q)
                for (int p = 0; p < n; ++p) {
                    const float dx = (static_cast<float>(x) + (static_cast<float>(p) + 0.5f) / static_cast<float>(n) - static_cast<float>(size) / 2) * step;
                    const float dy = (static_cast<float>(y) + (static_cast<float>(q) + 0.5f) / static_cast<float>(n) - static_cast<float>(size) / 2) * step;
                    if (dx * dx + dy * dy > radius * radius) continue;
                    const auto bx = static_cast<unsigned>(cx + dx), by = static_cast<unsigned>(cy + dy);
                    const Colour b = colour(u16(bird.data + 2 * (spread(by) | spread(bx) << 1)));
                    if (b.solid) in += 1, c[0] += b.b, c[1] += b.g, c[2] += b.r;
                }
            const float all = static_cast<float>(n * n);
            for (int k = 0; k < 3; ++k) out.push_back(static_cast<std::uint8_t>(in > 0 ? c[k] / in + 0.5f : 0.0f));
            out.push_back(static_cast<std::uint8_t>(std::min(1.0f, in / all * (size >= 200 ? 1.0f : 1.8f)) * 255.0f + 0.5f));  // small, the fine lines cover too little of a point to be seen
        }
    return out;
}
// The picture of one size as an .ico file holds it: a bitmap of twice the height, the second half a mask that says nothing.
Bytes entry(int size, const Bytes& rows) {
    Bytes b;
    put(b, 40, 4), put(b, static_cast<std::uint32_t>(size), 4), put(b, static_cast<std::uint32_t>(size * 2), 4), put(b, 1, 2), put(b, 32, 2);
    for (int k = 0; k < 6; ++k) put(b, 0, 4);
    b.insert(b.end(), rows.begin(), rows.end());
    b.resize(b.size() + static_cast<std::size_t>((size + 31) / 32 * 4 * size), 0);
    return b;
}
bool from_disc(const std::string& disc_path, const IconPicture& of, std::vector<Bytes>& entries) {
    Bytes file;
    Sheet bird;
    if (!title_file(disc_path, of.file, file) || !sheet(file, of.figure, bird)) return false;
    if (bird.format != 0 || bird.kind != 1 || bird.w != 512 || bird.h != 512) return false;
    for (const int s : kSizes) entries.push_back(entry(s, picture(s, bird, of)));
    return true;
}
bool write_once(const std::filesystem::path& to, const std::vector<Bytes>& entries) {
    Bytes b;
    put(b, 0, 2), put(b, 1, 2), put(b, static_cast<std::uint32_t>(entries.size()), 2);
    auto at = static_cast<std::uint32_t>(6 + 16 * entries.size());
    for (std::size_t k = 0; k < entries.size(); ++k) {
        const auto s = static_cast<std::uint32_t>(kSizes[k] & 255);  // 0 says 256
        put(b, s, 1), put(b, s, 1), put(b, 0, 2), put(b, 1, 2), put(b, 32, 2), put(b, static_cast<std::uint32_t>(entries[k].size()), 4), put(b, at, 4);
        at += static_cast<std::uint32_t>(entries[k].size());
    }
    for (const Bytes& e : entries) b.insert(b.end(), e.begin(), e.end());
    // CREATE_NEW: a file that is there is never touched, also not one that came in between
    const HANDLE f = CreateFileW(to.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD done = 0;
    const bool ok = WriteFile(f, b.data(), static_cast<DWORD>(b.size()), &done, nullptr) && done == b.size();
    CloseHandle(f);
    if (!ok) DeleteFileW(to.c_str());  // half a file of our own
    return ok;
}
HWND game_window() {
    struct Look { DWORD pid; HWND found; } look{GetCurrentProcessId(), nullptr};
    EnumWindows([](HWND w, LPARAM p) -> BOOL {
        auto& l = *reinterpret_cast<Look*>(p);
        DWORD pid = 0;
        wchar_t cls[32] = {};
        GetWindowThreadProcessId(w, &pid);
        if (pid != l.pid || !GetClassNameW(w, cls, 32) || std::wcscmp(cls, L"SDL_app") != 0) return TRUE;
        l.found = w;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&look));
    return look.found;
}
HICON from_entries(const std::vector<Bytes>& entries, int want) {
    std::size_t k = entries.size() - 1;
    while (k > 0 && kSizes[k] < want) --k;  // the smallest that is large enough
    Bytes e = entries[k];
    return CreateIconFromResourceEx(e.data(), static_cast<DWORD>(e.size()), TRUE, 0x00030000, want, want, LR_DEFAULTCOLOR);
}
void work(const std::string& disc_path, const IconPicture& of) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    const wchar_t* set = _wgetenv(L"DREAM_S1_ICON_FILE");
    const std::filesystem::path file = set ? set : L"";
    HWND w = nullptr;
    for (int k = 0; k < 300 && !(w = game_window()); ++k) Sleep(100);
    if (!w) {
        std::fprintf(stderr, "icon: no window found\n");
        return;
    }
    const UINT dpi = GetDpiForWindow(w);
    const int big = GetSystemMetricsForDpi(SM_CXICON, dpi), small_one = GetSystemMetricsForDpi(SM_CXSMICON, dpi);
    HICON icons[2] = {};
    const auto from_file = [&] {
        if (file.empty()) return false;
        icons[0] = static_cast<HICON>(LoadImageW(nullptr, file.c_str(), IMAGE_ICON, big, big, LR_LOADFROMFILE));
        icons[1] = static_cast<HICON>(LoadImageW(nullptr, file.c_str(), IMAGE_ICON, small_one, small_one, LR_LOADFROMFILE));
        return icons[0] && icons[1];
    };
    const char* how = "the file beside the start program";
    if (!from_file()) {
        std::vector<Bytes> entries;
        if (!from_disc(disc_path, of, entries)) {
            std::fprintf(stderr, "icon: the title page's picture was not found on the disc: the window keeps its icon\n");
            return;
        }
        const bool wrote = !file.empty() && write_once(file, entries);
        how = wrote ? "the disc, and written beside the start program" : "the disc";
        icons[0] = from_entries(entries, big), icons[1] = from_entries(entries, small_one);
    }
    if (icons[0]) PostMessageW(w, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icons[0]));  // the taskbar and Alt-Tab
    if (icons[1]) PostMessageW(w, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icons[1]));  // the title bar
    std::fprintf(stderr, "icon: %d and %d points, from %s\n", big, small_one, how);
}
}  // namespace

void window_icon_start(const std::string& disc_path, const IconPicture& picture) { std::thread([disc_path, picture] { work(disc_path, picture); }).detach(); }
#else
void window_icon_start(const std::string&, const IconPicture&) {}
#endif
