// The dreamcomp core launcher extension: settings, bare-launch defaults, widescreen and
// presentation. Linked into every port executable (cmake/DreamcompPort.cmake).
//
// Flags it adds (`--help` lists them under "dreamcomp"):
//   --widescreen / --no-widescreen   override the saved setting for this run
//   --fit letterbox|crop|stretch     how the picture fills the window
//   --set KEY=VALUE                  override any setting for this run
//   --save-settings                  write this run's overrides back to the settings file
//   --settings FILE                  use FILE instead of the per-user settings file
//   --launcher / --no-launcher       open (or skip) the launcher window (docs/FRONTEND.md)
//   --launcher-screenshot FILE.png   render the frontend's screens to PNGs and exit
//   --launcher-screen NAME           the screen to open / to capture (--launcher-tab: alias)
// In a window, Escape or a pad's Select/Back opens the settings panel over the running game.
//   --launcher-size WxH              the launcher window's size (default 1280x720)
// Settings it turns into engine flags: texture_pack, dump_textures (docs/TEXTURE-PACKS.md),
// rumble (--rumble), mods (--mod, docs/MODS.md), aspect, fullscreen, scale.
#include <atomic>
#include <mutex>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "frontend/marks.h"
#include "dream/render/display_list.h"
#include "dream/runtime/host_ext.h"
#include "dream/runtime/system.h"
#include "dreamcomp/port.h"
#include "dreamcomp/hud.h"
#include "dreamcomp/sharp2d.h"
#include "dreamcomp/settings.h"

#include "dreamcomp/frontend.h"
#include "frontend/launcher_model.h"  // smooth_setting

#ifndef DREAMCOMP_VERSION
#define DREAMCOMP_VERSION "?"
#endif

#if __has_include("dream/render/vk/present.h") && defined(DREAM_WITH_RENDERER)
#include "dream/render/vk/present.h"
#define DREAMCOMP_HAS_PRESENTER 1
#endif

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace dreamcomp {

namespace {

const PortInfo* g_port = nullptr;
Settings g_settings;
// Function-local: the port's generated initialiser may run before this file's globals.
std::string& port_version_ref() {
    static std::string v;
    return v;
}

// "dreamcomp 0.1.0 · Soulcalibur 0.1.0", bottom-left in the launcher; a port with a name of its own (PortInfo::product): that and the port's version.
std::string version_line() {
    if (g_port && g_port->product) return g_port->product + (port_version_ref().empty() ? std::string() : " " + port_version_ref());
    std::string v = std::string("dreamcomp ") + DREAMCOMP_VERSION;
    if (g_port && g_port->title)
        v += std::string("  \xC2\xB7  ") + g_port->title +
             (port_version_ref().empty() ? std::string() : " " + port_version_ref());
    return v;
}

std::filesystem::path exe_dir(const std::string& argv0) {
#ifdef _WIN32
    wchar_t buf[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH)
        return std::filesystem::path(buf).parent_path();
#endif
    std::error_code ec;
    auto p = std::filesystem::absolute(argv0, ec);
    return ec ? std::filesystem::current_path() : p.parent_path();
}

void set_env(const std::string& name, const std::string& value) {
#ifdef _WIN32
    _putenv_s(name.c_str(), value.c_str());
#else
    setenv(name.c_str(), value.c_str(), 1);
#endif
}

// A port without the launcher window: what a start with nothing behind the program's name does stands in start.txt beside the
// program. A line is one argument, or NAME=VALUE (capitals, digits and _ before the sign) for an environment variable that is
// not set yet, or `log FILE` for the program's text when nothing takes it; %HERE% is that folder, # begins a comment.
// False when there is no such file.
bool start_file(std::vector<std::string>& args) {
    const auto dir = exe_dir(args[0]);
    std::ifstream in(dir / "start.txt");
    if (!in)
        return false;
#ifdef _WIN32
    // Double-clicked in the Explorer, a console program gets a text window of its own: not for a game.
    DWORD ids[2];
    if (GetConsoleProcessList(ids, 2) == 1)
        FreeConsole();
#endif
    for (std::string line; std::getline(in, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        if (line.empty() || line[0] == '#')
            continue;
        for (std::size_t at; (at = line.find("%HERE%")) != std::string::npos;)
            line.replace(at, 6, dir.string());
        const auto eq = line.find('=');
        const bool name = eq != std::string::npos && eq > 0 &&
                          line.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == eq;
        if (name) {
            const char* now = std::getenv(line.substr(0, eq).c_str());
            if (!now || !*now)
                set_env(line.substr(0, eq), line.substr(eq + 1));
        } else if (line.rfind("log ", 0) == 0) {
#ifdef _WIN32
            const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
            const DWORD type = out && out != INVALID_HANDLE_VALUE ? GetFileType(out) : FILE_TYPE_UNKNOWN;
            const bool taken = type == FILE_TYPE_DISK || type == FILE_TYPE_PIPE;
            if (!taken && std::freopen(line.c_str() + 4, "w", stdout) && std::freopen(line.c_str() + 4, "a", stderr))
                std::setvbuf(stderr, nullptr, _IONBF, 0);
#endif
        } else {
            args.push_back(line);
        }
    }
    return true;
}

bool has_flag(const std::vector<std::string>& a, const char* f) {
    return std::find(a.begin(), a.end(), f) != a.end();
}

std::string flag_value(const std::vector<std::string>& a, const char* f) {
    for (std::size_t i = 1; i + 1 < a.size(); ++i)
        if (a[i] == f)
            return a[i + 1];
    return {};
}

// Removes every `f` (and its value when `takes_value`) so the engine never sees the flag.
void drop_flag(std::vector<std::string>& a, const char* f, bool takes_value) {
    for (std::size_t i = 1; i < a.size();) {
        if (a[i] == f)
            a.erase(a.begin() + static_cast<std::ptrdiff_t>(i),
                    a.begin() + static_cast<std::ptrdiff_t>(std::min(a.size(), i + (takes_value ? 2 : 1))));
        else
            ++i;
    }
}

// `rumble` (0-100, default 100) -> --rumble N; `volume` (0-100) -> --volume N; `mods = a,b` -> --mod <config dir>/mods/a ...
// (first wins, docs/MODS.md). A flag the user passed wins over the setting.
void add_input_and_mod_flags(std::vector<std::string>& args,
                             const std::filesystem::path& config_dir) {
    if (!has_flag(args, "--rumble") && !g_settings.get("rumble").empty()) {
        args.push_back("--rumble");
        args.push_back(std::to_string(std::clamp(g_settings.get_int("rumble", 100), 0, 100)));
    }
    if (!has_flag(args, "--volume") && !g_settings.get("volume").empty()) {
        args.push_back("--volume");
        args.push_back(std::to_string(std::clamp(g_settings.get_int("volume", 100), 0, 100)));
    }
    if (!has_flag(args, "--soft-clip") && g_settings.get("clip", "hard") == "soft")
        args.push_back("--soft-clip");
    if (has_flag(args, "--mod"))
        return;
    const std::string mods = g_settings.get("mods");
    std::size_t at = 0;
    while (at < mods.size()) {
        std::size_t comma = mods.find(',', at);
        if (comma == std::string::npos)
            comma = mods.size();
        std::string name = mods.substr(at, comma - at);
        at = comma + 1;
        const auto b = name.find_first_not_of(" \t");
        if (b == std::string::npos)
            continue;
        name = name.substr(b, name.find_last_not_of(" \t") - b + 1);
        const auto dir = config_dir / "mods" / name;
        std::error_code ec;
        if (!std::filesystem::is_directory(dir, ec)) {
            std::fprintf(stderr, "dreamcomp: mod %s: no folder %s\n", name.c_str(),
                         dir.string().c_str());
            continue;
        }
        args.push_back("--mod");
        args.push_back(dir.string());
    }
}

// Texture packs and dumps (docs/TEXTURE-PACKS.md). `texture_pack` names the pack directory;
// unset, `<config dir>/textures` is used when it exists, and "off" turns packs off.
// `dump_textures = true` writes every new texture to `<config dir>/texture_dump/`. The config dir
// is the settings file's own directory, so `--settings` moves both with it. A flag the user passed
// wins over the setting.
void add_texture_flags(std::vector<std::string>& args, const std::filesystem::path& config_dir) {
    if (!has_flag(args, "--texture-pack")) {
        std::string pack = g_settings.get("texture_pack");
        std::error_code ec;
        if (pack.empty() && std::filesystem::is_directory(config_dir / "textures", ec))
            pack = (config_dir / "textures").string();
        if (pack == "off" || pack == "none" || pack == "false")
            pack.clear();
        if (!pack.empty()) {
            args.push_back("--texture-pack");
            args.push_back(pack);
        }
    }
    if (!has_flag(args, "--dump-textures") && g_settings.get_bool("dump_textures", false)) {
        args.push_back("--dump-textures");
        args.push_back((config_dir / "texture_dump").string());
    }
}

// "16:9" -> 1.7778. The setting `aspect` (default 16:9) applies to ports that implement
// PortInfo::widescreen; others stay 4:3. The older `widescreen = false` key still means 4:3.
float parse_aspect(const std::string& s) {
    const auto colon = s.find(':');
    if (colon == std::string::npos)
        return 4.0f / 3.0f;
    const float w = std::strtof(s.c_str(), nullptr);
    const float h = std::strtof(s.c_str() + colon + 1, nullptr);
    return (w > 0.0f && h > 0.0f) ? std::clamp(w / h, 4.0f / 3.0f, 4.0f) : 4.0f / 3.0f;
}

// Aspect ratio, as in the N64 recomps: `aspect = original` always shows the 4:3 picture (bars
// on a wider window), `expanded` widens the game's view to the window's own shape, never
// stretching. Older values ("4:3", "16:9", ...) read as original / expanded.
bool expanded_aspect() {
    if (!g_port || !g_port->widescreen || dream::host::host_controls().native_graphics)
        return false;
    const std::string a = g_settings.get("aspect", g_port->wide_by_default ? "expanded" : "original");
    if (a == "original" || a == "4:3")
        return false;
    if (!g_port->wide_by_default)  // only by a line that says so: an unknown word leaves the picture as it is
        return a == "16:9" || a == "expanded";
    if (g_settings.get("aspect").empty() && !g_settings.get("widescreen").empty())
        return g_settings.get_bool("widescreen", true);
    return true;
}

// The shape in effect now: 4:3, or with Expanded the window's (clamped to what the port has been
// verified with); kept by Core::follow_window(), read by the widescreen hook and the HUD fix.
float g_aspect_now = 4.0f / 3.0f;

float target_aspect() { return g_aspect_now; }

// Where the HUD stands on a wide picture: `hud_layout = fit` (or edges): each piece at its own side; `4:3` (or center): all of it where the 4:3 picture has it.
bool hud_to_the_edges() {
    const std::string h = g_settings.get("hud_layout", "edges");
    return h != "center" && h != "4:3";
}

// `--aspect W:H` wider than 4:3 on the command line: that fixed shape for this run, whatever the
// window's (headless shots and tests at 21:9 without a 21:9 screen). 0: follow the window. Not a
// setting: the saved `aspect` keeps meaning original / expanded.
float g_fixed_aspect = 0.0f;

float parse_ratio(const std::string& s) {
    float w = 0.0f, h = 0.0f;
    if (std::sscanf(s.c_str(), "%f:%f", &w, &h) == 2 && w > 0.0f && h > 0.0f)
        return w / h;
    return 0.0f;
}

// The shape Expanded asks for from a window of `window_aspect` (0: not known yet).
float expanded_target(float window_aspect) {
    const float a = g_fixed_aspect > 0.0f ? g_fixed_aspect
                    : window_aspect > 0.0f ? window_aspect
                                           : 16.0f / 9.0f;
    return std::clamp(a, 4.0f / 3.0f, g_port ? g_port->max_aspect : 4.0f / 3.0f);
}

class Core final : public dream::host::Extension {
public:
    const char* name() const override { return "dreamcomp"; }

    void adjust_args(std::vector<std::string>& args) override {
        std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef DREAMCOMP_PRE_RELEASE
        frontend::pre_release_mark();
#endif
        const bool window = !g_port || g_port->start_window;
        if (!window) {
            if (args.size() == 1 && !start_file(args))
                no_start_file();
            if (const char* data = std::getenv("DREAM_DATA_DIR"); !data || !*data) {
                const auto beside = exe_dir(args[0]) / "data";
                std::error_code ec;
                std::filesystem::create_directories(beside, ec);
                set_env("DREAM_DATA_DIR", beside.string());
            }
        }
        const bool bare = args.size() == 1;
        const std::string id = g_port && g_port->id ? g_port->id : "dreamcomp";
        // Launcher flags are dreamcomp's alone: take them out before the engine parses.
        const bool want_launcher = window && has_flag(args, "--launcher");
        const char* env_nl = std::getenv("DREAMCOMP_NO_LAUNCHER");
        const bool no_launcher =
            has_flag(args, "--no-launcher") || (env_nl && *env_nl && *env_nl != '0');
        const std::string shot = window ? flag_value(args, "--launcher-screenshot") : std::string();
        std::string shot_tab = flag_value(args, "--launcher-screen");
        if (shot_tab.empty())
            shot_tab = flag_value(args, "--launcher-tab");
        const std::string shot_size = flag_value(args, "--launcher-size");
        drop_flag(args, "--launcher", false);
        drop_flag(args, "--no-launcher", false);
        drop_flag(args, "--launcher-screenshot", true);
        drop_flag(args, "--launcher-tab", true);
        drop_flag(args, "--launcher-screen", true);
        drop_flag(args, "--launcher-size", true);
        // Double-clicked, or the launcher asked for: the play path with the saved settings.
        const bool play = bare || want_launcher;

        std::filesystem::path file = flag_value(args, "--settings");
        if (file.empty())
            if (const char* env = std::getenv("DREAMCOMP_SETTINGS"))
                file = env;
        if (file.empty())
            file = default_config_dir(id) / "settings.ini";
        g_settings.load(file);
        load_state_line();
        // record_presses = off: this start writes down neither the presses nor a copy of the memory card.
        if (g_settings.get("record_presses", "on") == "off")
            set_env("DREAM_RECORD_INPUT_DIR", "");

        if (!has_flag(args, "--config")) {
            // A packaged port keeps its config next to the executable; a build tree one level up.
            const auto dir = exe_dir(args[0]);
            for (const auto& cand : {dir / (id + ".toml"), dir / "game" / (id + ".toml"),
                                     dir.parent_path().parent_path() / "game" / (id + ".toml")}) {
                if (std::filesystem::exists(cand)) {
                    args.push_back("--config");
                    args.push_back(cand.string());
                    break;
                }
            }
        }
        // The launcher runs before anything is derived from the settings: Start saves the
        // player's choices, and everything below builds the engine's flags from them.
        if (window && (!shot.empty() || (play && !no_launcher)))
            run_launcher(args, shot, shot_tab, shot_size);
        // `--set` is parsed after this, but the texture keys decide which engine flags to add
        // here, so those two are applied now. parse_arg sets them again to the same value, and a
        // setting only becomes dirty once, so --save-settings behaves as it does for any key.
        for (std::size_t i = 1; i + 1 < args.size(); ++i) {
            if (args[i] != "--set")
                continue;
            const std::string& kv = args[i + 1];
            const auto eq = kv.find('=');
            const std::string key = kv.substr(0, eq);
            if (eq != std::string::npos &&
                (key == "texture_pack" || key == "dump_textures" || key == "aspect" ||
                 key == "fullscreen" || key == "scale" || key == "rumble" || key == "mods" || key == "volume" || key == "clip" ||
                 key == "fps" || key == "smooth" || key == "frame_timing" || key == "latency" ||
                 key == "skip_notice" || key == "quit_prompt"))
                g_settings.set(key, kv.substr(eq + 1));
        }
        // The aspect flags decide the render target's shape, which the engine needs before it
        // parses anything: apply them now too (parse_arg consumes them later).
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (args[i] == "--widescreen")
                g_settings.set("aspect", "16:9");
            else if (args[i] == "--no-widescreen")
                g_settings.set("aspect", "4:3");
            else if (args[i] == "--aspect" && i + 1 < args.size()) {
                g_settings.set("aspect", args[i + 1]);
                const float r = parse_ratio(args[i + 1]);
                g_fixed_aspect = r > 4.0f / 3.0f + 0.01f ? r : 0.0f;
            }
        }
        add_texture_flags(args, g_settings.file().parent_path());
        add_input_and_mod_flags(args, g_settings.file().parent_path());
        // Expanded starts at 16:9 (the window opens at that shape) and then follows the window.
        g_aspect_now = expanded_aspect() ? expanded_target(0.0f) : 4.0f / 3.0f;
        const float aspect = target_aspect();
        if (aspect > 4.0f / 3.0f + 0.01f && g_port->widescreen_anamorphic &&
            !has_flag(args, "--render-aspect")) {
            args.push_back("--render-aspect");
            args.push_back(std::to_string(aspect));
        }
        if (g_settings.get_bool("fullscreen", false) && !has_flag(args, "--fullscreen"))
            args.push_back("--fullscreen");
        // Boot notice skip (setting `skip_notice`, default on): the port's boot presses, unless
        // the run scripts its own.
        if (g_port && g_port->boot_presses && g_settings.get("skip_notice", "on") != "off" &&
            !has_flag(args, "--press")) {
            args.push_back("--press");
            args.push_back(g_port->boot_presses);
        }
        // Frame rate (docs/INTERPOLATION.md): auto blends a frame between game frames on displays
        // above 60 Hz; 120 forces it; 60 is the game's own rate only.
        if (!has_flag(args, "--interpolate") && !has_flag(args, "--interpolate-auto")) {
            const std::string smooth = frontend::smooth_setting(g_settings);  // `fps` still read (alias)
            if (smooth == "auto")
                args.push_back("--interpolate-auto");
            else if (smooth == "on")
                args.push_back("--interpolate");
        }
        // Frame timing (docs/PACING.md): "display" (default) paces the game at the display's
        // rate when it is within 0.5 % of the game's, so a 60 Hz panel never repeats a frame;
        // "exact" keeps the Dreamcast's 59.94 Hz.
        if (g_settings.get("frame_timing", "display") != "exact" && !has_flag(args, "--sync-display"))
            args.push_back("--sync-display");
        // Latency (docs/PACING.md): "low" presents through DXGI on Windows (about 13 ms less where
        // every frame is finished in time); "standard" (default) through the Vulkan swapchain.
        if (g_settings.get("latency", "standard") == "low" && !has_flag(args, "--present-path")) {
            args.push_back("--present-path");
            args.push_back("dxgi");
        }

        // For the in-game menu (wants_overlay()).
        config_path_ = flag_value(args, "--config");
        exe_dir_ = exe_dir(args[0]);
        // HUD overrides: the port's beside its config, the player's beside the settings.
        if (!config_path_.empty())
            hud_port_file_ = config_path_.parent_path() / "hud_overrides.ini";
        if (!g_settings.file().empty())
            hud_user_file_ = g_settings.file().parent_path() / "hud_overrides.ini";
        load_hud_overrides();

        if (!has_flag(args, "--disc")) {
            const std::string disc = g_settings.get("disc");
            if (!disc.empty()) {
                args.push_back("--disc");
                args.push_back(disc);
            }
        }
        // Played in a window -- double-clicked, --launcher, or `--window` (tools/dc.py run) -- with
        // the player's saved choices. A flag given on the command line wins (scenarios pass their
        // own --scale and --vmu). Until 2026-10-07 only the first two got them: `dc.py run
        // --window` started at 1x and with no memory card, so the game could not save.
        if (play || has_flag(args, "--window")) {
            if (!has_flag(args, "--window"))
                args.push_back("--window");
            if (g_port && g_port->product && !has_flag(args, "--window-title")) {
                args.push_back("--window-title");
                args.push_back(g_port->product);
            }
            if (!has_flag(args, "--scale")) {
                args.push_back("--scale");
                args.push_back(g_settings.get("scale") == "window" ? std::string("window") : std::to_string(std::clamp(g_settings.get_int("scale", 1), 1, 8)));
            }
            if (!has_flag(args, "--vmu")) {
                const std::string vmu = g_settings.get(
                    "vmu", (default_config_dir(id) / "vmu_a1.bin").string());
                // The engine creates a missing card, but not the folder it lives in, which on a
                // first launch does not exist yet.
                std::error_code ec;
                std::filesystem::create_directories(std::filesystem::path(vmu).parent_path(), ec);
                args.push_back("--vmu");
                args.push_back(vmu);
            }
        }
    }

    int parse_arg(int i, int argc, char** argv) override {
        const char* a = argv[i];
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[i + 1] : nullptr; };
        if (!std::strcmp(a, "--widescreen") || !std::strcmp(a, "--no-widescreen"))
            return 1;  // applied in adjust_args
        if (!std::strcmp(a, "--aspect") && next())
            return 2;  // applied in adjust_args
        if (!std::strcmp(a, "--fit") && next()) {
            g_settings.set("fit", next());
            return 2;
        }
        if (!std::strcmp(a, "--settings") && next())
            return 2;  // consumed in adjust_args
        if (!std::strcmp(a, "--save-settings")) {
            save_on_exit_ = true;
            return 1;
        }
        if (!std::strcmp(a, "--set") && next()) {
            const std::string kv = next();
            const auto eq = kv.find('=');
            if (eq != std::string::npos)
                g_settings.set(kv.substr(0, eq), kv.substr(eq + 1));
            return 2;
        }
        return 0;
    }

    // `load_state = 003` (or 3) in settings.ini, together with `debug_keys = on`: this start goes on from data/states/003-....state (boot/save_state.h). The line stays
    // until it is taken out or emptied. The game then saves to a memory card of its own beside the state, made anew at each such start.
    static void load_state_line() {
        const std::string want = g_settings.get("load_state", "");
        if (want.empty() || g_settings.get("debug_keys", "off") != "on" || std::getenv("DREAM_LOAD_STATE"))
            return;
        const char* data = std::getenv("DREAM_DATA_DIR");
        const std::filesystem::path dir = std::filesystem::path(data && *data ? data : "data") / "states";
        std::error_code ec;
        const auto bare = [](const std::string& s) { return s.substr(std::min(s.find_first_not_of('0'), s.empty() ? 0 : s.size() - 1)); };  // 003 and 3 are the same number
        for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
            const std::string n = e.path().filename().string();
            if (e.path().extension() == ".state" && (n == want || bare(n.substr(0, n.find('-'))) == bare(want))) {
                set_env("DREAM_LOAD_STATE", e.path().string());
                std::fprintf(stderr, "dreamcomp: load_state: this start goes on from %s\n", n.c_str());
                return;
            }
        }
        std::fprintf(stderr, "dreamcomp: load_state = %s: no such state in the folder states, a normal start\n", want.c_str());
    }

    // A port without the launcher window, started by itself, and no start.txt: says so and ends.
    [[noreturn]] static void no_start_file() {
        const std::string title = g_port && !g_port->product && g_port->title ? g_port->title : product_name();
        const std::string text = "This is the program of the game. Please start the game with its own start file, not with this one.";
        std::fprintf(stderr, "%s\n", text.c_str());
#ifdef _WIN32
        if (!std::getenv("DREAM_NO_DIALOGS"))
            MessageBoxA(nullptr, text.c_str(), title.c_str(), MB_OK | MB_ICONINFORMATION);
#endif
        std::exit(2);
    }

    // The launcher window (docs/FRONTEND.md). Quit ends the process; Start returns with the
    // settings saved; a launcher that cannot open says why and the game starts as before.
    static void run_launcher(const std::vector<std::string>& args, const std::string& shot,
                             const std::string& tab, const std::string& size) {
#ifdef DREAMCOMP_WITH_FRONTEND
        frontend::LaunchContext ctx;
        ctx.settings = &g_settings;
        ctx.port = g_port;
        ctx.config = flag_value(args, "--config");
        ctx.exe_dir = exe_dir(args[0]);
        ctx.screenshot = shot;
        ctx.tab = tab;
        ctx.version = version_line();
        if (const auto x = size.find('x'); x != std::string::npos) {
            ctx.width = std::clamp(std::atoi(size.c_str()), 640, 7680);
            ctx.height = std::clamp(std::atoi(size.c_str() + x + 1), 360, 4320);
        }
        std::string err;
        const auto out = frontend::run_launcher(ctx, &err);
        if (!shot.empty()) {
            if (out == frontend::Outcome::Error)
                std::fprintf(stderr, "launcher: %s\n", err.c_str());
            std::fflush(stdout);
            std::exit(out == frontend::Outcome::Error ? 1 : 0);
        }
        if (out == frontend::Outcome::Quit) {
            std::fflush(stdout);
            std::exit(0);
        }
        if (out == frontend::Outcome::Error)
            std::fprintf(stderr, "launcher: %s; starting the game directly\n", err.c_str());
#else
        (void)args, (void)tab, (void)size;
        if (!shot.empty()) {
            std::fprintf(stderr, "launcher: this build has no launcher (SDL3 not found)\n");
            std::exit(1);
        }
#endif
    }

    void usage(std::FILE* out) override {
        std::fprintf(out,
                     "\ndreamcomp:\n"
                     "  --aspect W:H           4:3 (original), 16:9, 21:9 or 32:9: a wider view, not\n"
                     "                         a stretch (ports with widescreen support), fixed for\n"
                     "                         this run (clamped to the port's maximum); `expanded`\n"
                     "                         follows the window\n"
                     "  --widescreen / --no-widescreen  shorthand for --aspect 16:9 / 4:3\n"
                     "  --fit MODE             letterbox, crop or stretch (default crop: no bars)\n"
                     "  --set KEY=VALUE        override one setting for this run\n"
                     "  --save-settings        keep this run's overrides\n"
                     "  --settings FILE        settings file (default: %s)\n"
                     "  --launcher             open the launcher window first (the default\n"
                     "                         when started with no arguments)\n"
                     "  --no-launcher          skip it (also DREAMCOMP_NO_LAUNCHER=1)\n"
                     "  --launcher-screenshot FILE.png  write the frontend's screens as PNGs, exit\n"
                     "  --launcher-screen NAME launcher, or settings/TAB (general, controls,\n"
                     "                         graphics, sound, mods)\n"
                     "  In a window, Escape or a pad's Select/Back opens the settings panel over\n"
                     "  the running game; DREAMCOMP_NO_OVERLAY=1 turns that off.\n"
                     "  --launcher-size WxH    launcher window size (default 1280x720)\n"
                     "  Settings rumble=0..100, volume=0..100 and mods=a,b add --rumble,\n"
                     "  --volume and --mod\n"
                     "  <settings dir>/mods/<name> (first wins).\n"
                     "  Settings texture_pack=DIR|off and dump_textures=true add --texture-pack\n"
                     "  and --dump-textures (default pack: <settings dir>/textures if present).\n"
                     "  Started with no arguments, the launcher opens; Start Game plays in a\n"
                     "  window with the saved settings (disc, scale, memory card).\n",
                     g_settings.file().string().c_str());
    }

    void on_start(dream::System& sys) override {
        // Settings changed by flags this run are not saved unless asked: a test run must not
        // leave its choices behind in the player's file.
        launch_dirty_ = g_settings.dirty();
        // Always on: a widened picture never stretches the HUD (Daniel's rule).
        // DREAMCOMP_NO_HUD_FIX=1 shows the stretched HUD, for comparison.
        hud_fix_ = std::getenv("DREAMCOMP_NO_HUD_FIX") == nullptr;
        hud_edges_ = hud_to_the_edges();
        // `sharp_2d` (default true): 1:1 2D quads point sampled, as the console showed them at 1x
        // (include/dreamcomp/sharp2d.h). DREAMCOMP_NO_SHARP_2D=1 forces it off, for comparison.
        sharp_2d_ = g_settings.get_bool("sharp_2d", true) &&
                    std::getenv("DREAMCOMP_NO_SHARP_2D") == nullptr;
        apply_presentation();
        if (g_port && g_port->on_start)
            g_port->on_start(sys, g_settings);
        std::printf("dreamcomp: %s, settings %s%s\n", g_port && g_port->title ? g_port->title : "?",
                    g_settings.file().string().c_str(),
                    expanded_aspect() ? ", aspect expanded" : ", aspect original");
    }

    // Expanded: the view follows the window's shape. A new shape is taken once the window has
    // kept it for a quarter of a second, so dragging an edge does not rebuild the render target
    // every frame. Original: back to 4:3.
    void follow_window() {
        if (!g_port || !g_port->widescreen)
            return;
        auto& hc = dream::host::host_controls();
        if (const float a = hc.replay_view ? hc.replay_view() : 0.0f; a > 0.0f) {  // a replay: the recording's shape at the recording's vblank
            if (a != g_aspect_now) {
                g_aspect_now = a;
                if (g_port->widescreen_anamorphic && hc.set_render_aspect)
                    hc.set_render_aspect(a);
            }
            return;
        }
        const float want = expanded_aspect()
                               ? expanded_target(hc.window_aspect ? hc.window_aspect() : 0.0f)
                               : 4.0f / 3.0f;
        if (std::fabs(want - g_aspect_now) < 0.005f) {
            settle_ = 0, chosen_ = false;
            return;
        }
        const bool native = hc.native_graphics;  // F3 and back: at once, no window is being dragged; so is a choice applied in a menu
        const bool chosen = std::exchange(chosen_, false);
        if (std::exchange(native_, native) != native || chosen)
            settle_ = 15, settle_aspect_ = want;
        if (std::fabs(want - settle_aspect_) > 0.002f) {
            settle_aspect_ = want;
            settle_ = 0;
            return;
        }
        if (++settle_ < 15)
            return;
        settle_ = 0;
        g_aspect_now = want;
        if (g_port->widescreen_anamorphic && hc.set_render_aspect)
            hc.set_render_aspect(want);
    }

    void state_io(dream::StateIo& s) override {
        if (g_port && g_port->on_state)
            g_port->on_state(s);
    }
    void list_owners(const std::function<void(const std::uint32_t*, std::size_t, const dream::host::DrawOwner&)>& each) override {
        if (g_port && g_port->on_owners)
            g_port->on_owners(each);
    }

    void on_vblank(dream::System& sys) override {
#ifdef DREAMCOMP_WITH_FRONTEND
        if (overlay_)
            overlay_->on_vblank(vblanks_);
#endif
        ++vblanks_;
        follow_window();
        if (g_aspect_now != told_aspect_ && dream::host::host_controls().view_changed)
            dream::host::host_controls().view_changed(told_aspect_ = g_aspect_now);
        if (g_port && g_port->widescreen)
            g_port->widescreen(sys, widescreen() ? target_aspect() : 4.0f / 3.0f);
        if (g_port && g_port->on_vblank)
            g_port->on_vblank(sys, g_settings);
    }

    // Widescreen HUD correction (PortInfo::hud, docs/HUD.md, src/hud.cpp) with the port's and the
    // player's overrides. While the F1 editor watches, every frame also leaves a snapshot of the
    // HUD for it -- with a 4:3 picture too, where nothing is moved.
    bool keep_last_picture() override { return g_port && g_port->keep_last_picture && g_port->keep_last_picture(); }
    // An extra picture goes through the same corrections, but never into the editor's snapshot.
    bool on_extra_frame(dream::render::Frame& frame) override {
        if (g_port && g_port->on_extra_frame && !g_port->on_extra_frame(frame))
            return false;
        if (sharp_2d_)
            sharpened_ += sharpen_2d(frame);
        if (g_port && g_port->hud.enabled && widescreen() && hud_fix_) {
            hud::Stats stats;
            hud::correct(frame, g_port->hud, target_aspect(), hud_edges_, true, hud_overrides_, nullptr, stats);
        }
        return true;
    }
    void on_frame(dream::render::Frame& frame) override {
        if (g_port && g_port->on_frame)
            g_port->on_frame(frame);
        // Before the HUD correction, which moves pieces off whole console pixels.
        if (sharp_2d_)
            sharpened_ += sharpen_2d(frame);
        if (!g_port || !g_port->hud.enabled)
            return;
        const bool watching = hud_watch_.load(std::memory_order_relaxed);
        const bool apply = widescreen() && hud_fix_;
        if (!apply && !watching)
            return;
        hud::Snapshot snap;
        hud::Stats stats;
        hud::correct(frame, g_port->hud, apply ? target_aspect() : 4.0f / 3.0f, hud_edges_, apply,
                     hud_overrides_, watching ? &snap : nullptr, stats);
        hud_corrected_ += stats.corrected;
        if (!watching)
            return;
        snap.image_aspect = widescreen() ? target_aspect() : 4.0f / 3.0f;
        snap.frame = ++hud_snap_seq_;  // not vblanks_: a paused game redraws without a vblank
        snap.port_overrides = hud_port_overrides_.items.size();
        snap.user_overrides = hud_user_overrides_.items.size();
        snap.unsaved = hud_unsaved_;
        snap.status = hud_status_;
        snap.user_file = hud_user_file_.string();
        std::lock_guard<std::mutex> lock(hud_mutex_);
        hud_snapshot_ = std::move(snap);
        hud_snapshot_ready_ = true;
    }

    // --- HUD overrides (game thread) ---
    void load_hud_overrides() {
        hud_port_overrides_.items.clear();
        hud_user_overrides_.items.clear();
        std::string err;
        if (!hud_port_file_.empty() && !hud_port_overrides_.load(hud_port_file_, &err))
            std::fprintf(stderr, "dreamcomp: %s\n", err.c_str());
        err.clear();
        if (!hud_user_file_.empty() && !hud_user_overrides_.load(hud_user_file_, &err))
            std::fprintf(stderr, "dreamcomp: %s\n", err.c_str());
        rebuild_hud_overrides();
        if (!hud_overrides_.items.empty())
            std::printf("dreamcomp: HUD overrides: %zu from the port, %zu from the player\n",
                        hud_port_overrides_.items.size(), hud_user_overrides_.items.size());
    }
    void rebuild_hud_overrides() {
        hud_overrides_.items = hud_port_overrides_.items;
        hud_overrides_.items.insert(hud_overrides_.items.end(), hud_user_overrides_.items.begin(),
                                    hud_user_overrides_.items.end());
    }
    // The player's override for `box`: the one that decided it if that is the player's, else a
    // new one covering the element (2 px of slack) and its textures.
    // An element wider than the rule's full_width spans the screen: a grouping accident (pieces
    // chained across it), and a new override from it would catch everything with its textures
    // everywhere. Large but narrower elements are real (Jet Grind Radio: a 486x484 picture Daniel
    // could not edit when the guard also refused anything over half the screen's area).
    static bool too_large(const hud::Box& box) {
        const float full = g_port ? g_port->hud.full_width : 600.0f;
        return box.ox1 - box.ox0 > full;
    }
    hud::Override& user_override_for(const hud::Box& box) {
        const int port_n = static_cast<int>(hud_port_overrides_.items.size());
        if (box.override_index >= port_n &&
            box.override_index - port_n < static_cast<int>(hud_user_overrides_.items.size()))
            return hud_user_overrides_.items[static_cast<std::size_t>(box.override_index - port_n)];
        hud::Override o;
        o.x0 = std::floor(box.ox0) - 2.0f;
        o.y0 = std::floor(box.oy0) - 2.0f;
        o.x1 = std::ceil(box.ox1) + 2.0f;
        o.y1 = std::ceil(box.oy1) + 2.0f;
        o.tcws = box.tcws;
        hud_user_overrides_.items.push_back(std::move(o));
        return hud_user_overrides_.items.back();
    }
    void hud_edit(const hud::Box& box, hud::Edit edit) {
        using hud::Anchor;
        const int port_n = static_cast<int>(hud_port_overrides_.items.size());
        const bool own = box.override_index >= port_n;  // edits the player's own override
        if (edit != hud::Edit::Reset && !own && too_large(box)) {
            hud_status_ = "this outline spans most of the screen: it is several elements the "
                          "grouping chained together. Right click resets an override that made it; "
                          "edit the pieces once they show separately.";
            std::printf("hud editor: refused an override over %.0f,%.0f-%.0f,%.0f (too large)\n",
                        box.ox0, box.oy0, box.ox1, box.oy1);
            return;
        }
        switch (edit) {
            case hud::Edit::Cycle: {
                const Anchor next = box.anchor == Anchor::Left     ? Anchor::Center
                                    : box.anchor == Anchor::Center ? Anchor::Right
                                    : box.anchor == Anchor::Right  ? Anchor::Stretch
                                                                   : Anchor::Left;
                user_override_for(box).anchor = next;
                hud_status_ = std::string("element set to ") + hud::name(next);
                break;
            }
            case hud::Edit::Add:
                user_override_for(box).anchor = Anchor::Auto;
                hud_status_ = "piece added to the HUD (automatic anchor)";
                break;
            case hud::Edit::Reset:
                if (box.override_index >= port_n) {
                    hud_user_overrides_.items.erase(hud_user_overrides_.items.begin() +
                                                    (box.override_index - port_n));
                    hud_status_ = "override removed";
                } else if (box.override_index >= 0) {
                    user_override_for(hud::Box{box}).anchor = Anchor::Auto;  // masks the port's
                    hud_status_ = "port override masked: automatic anchor";
                } else {
                    hud_status_ = "nothing to reset: this element is automatic";
                    return;
                }
                break;
        }
        hud_unsaved_ = true;
        rebuild_hud_overrides();
    }
    // The F2 list: an anchor chosen from a dropdown rather than cycled by clicks.
    void hud_set(const hud::Box& box, const std::string& value) {
        using hud::Anchor;
        const int port_n = static_cast<int>(hud_port_overrides_.items.size());
        if (value == "none")
            return;  // a grey piece left out of the HUD: nothing to record
        if (value == "auto" && box.hud) {
            if (box.override_index < 0) {
                hud_status_ = "already automatic";
                return;
            }
            hud_edit(box, hud::Edit::Reset);
            return;
        }
        Anchor a = Anchor::Auto;
        if (value != "auto" && !hud::parse(value, a))
            return;
        if (box.override_index < port_n && too_large(box)) {
            hud_status_ = "this outline spans the screen: it is several elements chained together";
            std::printf("hud editor: refused an override over %.0f,%.0f-%.0f,%.0f (too large)\n",
                        box.ox0, box.oy0, box.ox1, box.oy1);
            return;
        }
        user_override_for(box).anchor = a;
        hud_status_ = std::string(box.hud ? "element set to " : "piece added: ") + hud::name(a);
        std::printf("hud editor: set %s at %.0f,%.0f-%.0f,%.0f\n", hud::name(a), box.ox0, box.oy0,
                    box.ox1, box.oy1);
        hud_unsaved_ = true;
        rebuild_hud_overrides();
    }

    void hud_save() {
        std::string err;
        if (hud_user_overrides_.save(hud_user_file_, &err)) {
            hud_unsaved_ = false;
            hud_status_ = "saved " + std::to_string(hud_user_overrides_.items.size()) +
                          " override(s); tools/hud_promote.py moves them into the port";
            std::printf("dreamcomp: HUD overrides saved to %s\n", hud_user_file_.string().c_str());
        } else {
            hud_status_ = "save failed: " + err;
            std::fprintf(stderr, "dreamcomp: %s\n", err.c_str());
        }
    }

    // --- the in-game menu (docs/FRONTEND.md) ---
    bool wants_overlay() override {
#ifdef DREAMCOMP_WITH_FRONTEND
        const char* off = std::getenv("DREAMCOMP_NO_OVERLAY");
        if (off && *off && *off != '0')
            return false;
        if (!overlay_) {
            frontend::OverlayContext oc;
            oc.settings = &g_settings;
            oc.port = g_port;
            oc.config = config_path_;
            oc.exe_dir = exe_dir_;
            oc.version = version_line();
            oc.applied = [this] { apply_live(); };
#ifdef _WIN32
            oc.restart = [] { return start_again(); };
#endif
            // The F1 HUD editor (src/frontend/hud_editor.cpp). hud_edit and hud_save are run on
            // the game thread by the overlay (posted), the snapshot is handed over under a mutex.
            oc.hud_watch = [this](bool on) { hud_watch_ = on; };
            oc.hud_snapshot = [this](hud::Snapshot& out) {
                std::lock_guard<std::mutex> lock(hud_mutex_);
                if (!hud_snapshot_ready_)
                    return false;
                out = hud_snapshot_;
                return true;
            };
            oc.hud_edit = [this](const hud::Box& box, hud::Edit edit) { hud_edit(box, edit); };
            oc.hud_save = [this] { hud_save(); };
            oc.hud_pause = [this](bool on) { hud_paused_ = on; };
            oc.hud_set = [this](const hud::Box& box, const std::string& v) { hud_set(box, v); };
            overlay_ = std::make_unique<frontend::Overlay>(oc);
        }
        return true;
#else
        return false;
#endif
    }
#ifdef DREAMCOMP_WITH_FRONTEND
    bool on_event(const void* ev) override { return overlay_ && overlay_->on_event(ev); }
    bool overlay_open() override { return overlay_ && overlay_->is_open(); }
    // The HUD editor's pause (P key / Pause button): the game holds at its vblank and the last
    // frame is redrawn with each HUD change (host_ext.h guest_paused).
    bool guest_paused() override { return hud_paused_.load(std::memory_order_relaxed); }
    void on_paused_tick() override {
        if (overlay_)
            overlay_->on_paused_tick();
    }
    // The port's own settings page: the game stands still behind it, as F6 holds it.
    bool guest_held() override { return overlay_ && overlay_->holds(); }
    bool open_page() { return overlay_ && overlay_->open_page(); }
    const std::uint32_t* overlay_image(unsigned vw, unsigned vh, bool& changed) override {
#ifdef DREAMCOMP_WITH_FRONTEND
        if (overlay_)
            return overlay_->render_window(vw, vh, changed);
#endif
        (void)vw, (void)vh;
        changed = false;
        return nullptr;
    }

    void draw_overlay(std::uint32_t* rgba, unsigned w, unsigned h, unsigned vw,
                      unsigned vh) override {
        if (overlay_)
            overlay_->draw(rgba, w, h, vw, vh);
    }
#endif

    // After Apply in the in-game menu: what can change without a restart does so now (fit, HUD,
    // rumble, fullscreen). Everything else is marked "Next start" in the menu.
    void apply_live() {
        chosen_ = true;  // a new shape of the picture counts from the next vblank on (follow_window)
        // Always on: a widened picture never stretches the HUD (Daniel's rule).
        // DREAMCOMP_NO_HUD_FIX=1 shows the stretched HUD, for comparison.
        hud_fix_ = std::getenv("DREAMCOMP_NO_HUD_FIX") == nullptr;
        hud_edges_ = hud_to_the_edges();
        // `sharp_2d` (default true): 1:1 2D quads point sampled, as the console showed them at 1x
        // (include/dreamcomp/sharp2d.h). DREAMCOMP_NO_SHARP_2D=1 forces it off, for comparison.
        sharp_2d_ = g_settings.get_bool("sharp_2d", true) &&
                    std::getenv("DREAMCOMP_NO_SHARP_2D") == nullptr;
        apply_presentation();
        auto& hc = dream::host::host_controls();
        if (hc.set_rumble)
            hc.set_rumble(static_cast<float>(std::clamp(g_settings.get_int("rumble", 100), 0, 100)) /
                          100.0f);
        if (hc.set_volume)
            hc.set_volume(static_cast<float>(std::clamp(g_settings.get_int("volume", 100), 0, 100)) /
                          100.0f);
        if (hc.set_soft_clip)
            hc.set_soft_clip(g_settings.get("clip", "hard") == "soft");
        // Resolution: the render target is rebuilt at the next vblank (no restart).
        if (hc.set_render_scale)
            hc.set_render_scale(g_settings.get("scale") == "window" ? 0u : static_cast<unsigned>(std::clamp(g_settings.get_int("scale", 1), 1, 8)));  // 0: as many points as the window shows
        if (hc.set_fullscreen && hc.fullscreen &&
            hc.fullscreen() != g_settings.get_bool("fullscreen", false))
            hc.set_fullscreen(g_settings.get_bool("fullscreen", false));
        launch_dirty_ = false;  // the file now holds what is in effect
        std::printf("dreamcomp: applied in game: aspect %s, hud %s/%s, rumble %d%%, fullscreen %s\n",
                    expanded_aspect() ? "expanded" : "original", hud_fix_ ? "on" : "off",
                    hud_edges_ ? "edges" : "center", g_settings.get_int("rumble", 100),
                    g_settings.get_bool("fullscreen", false) ? "on" : "off");
    }

    void on_stop(dream::System& sys, const char* why) override {
#ifdef DREAMCOMP_WITH_FRONTEND
        overlay_.reset();
#endif
        if (hud_corrected_)
            std::printf("dreamcomp: widescreen HUD: %llu primitives corrected\n",
                        static_cast<unsigned long long>(hud_corrected_));
        if (sharpened_)
            std::printf("dreamcomp: sharp 2D: %llu one-texel-per-pixel quads point sampled\n",
                        static_cast<unsigned long long>(sharpened_));
        (void)sys, (void)why;
        if (save_on_exit_ || (g_settings.dirty() && !launch_dirty_))
            g_settings.save();
    }

private:
    static bool widescreen() { return target_aspect() > 4.0f / 3.0f + 0.01f; }
    float told_aspect_ = 4.0f / 3.0f;  // the shape a recording knows of

    static void apply_presentation() {
#ifdef DREAMCOMP_HAS_PRESENTER
        auto& o = dream::render::vk::present_options();
        // Never stretched or cropped: the picture keeps its shape and the rest of the window is
        // black (with Expanded the shapes match, so there are no bars).
        o.fit = dream::render::vk::PresentOptions::Fit::Letterbox;
        // The render target already has the picture's shape: show it as is.
        o.display_aspect = 0.0f;
#endif
    }

    bool save_on_exit_ = false;
    std::filesystem::path config_path_, exe_dir_;
    std::uint64_t vblanks_ = 0;
#ifdef DREAMCOMP_WITH_FRONTEND
    std::unique_ptr<frontend::Overlay> overlay_;
#endif
    bool hud_fix_ = true, hud_edges_ = true, native_ = false, chosen_ = false;
    float settle_aspect_ = 0.0f;
    unsigned settle_ = 0;
    std::uint64_t hud_corrected_ = 0;
    std::uint64_t sharpened_ = 0;
    bool sharp_2d_ = true;
    // HUD overrides: the port's (read only), the player's (edited with F1), and both in order.
    hud::Overrides hud_port_overrides_, hud_user_overrides_, hud_overrides_;
    std::filesystem::path hud_port_file_, hud_user_file_;
    bool hud_unsaved_ = false;
    std::string hud_status_;
    std::atomic<bool> hud_watch_{false};
    std::atomic<bool> hud_paused_{false};
    std::uint64_t hud_snap_seq_ = 0;
    std::mutex hud_mutex_;  // hud_snapshot_ for the overlay thread
    hud::Snapshot hud_snapshot_;
    bool hud_snapshot_ready_ = false;
    bool launch_dirty_ = false;
};

Core g_core;
dream::host::Register g_reg_core(g_core);

}  // namespace

const PortInfo* port() { return g_port; }

void set_port_version(const char* version) { port_version_ref() = version ? version : ""; }
const std::string& port_version() { return port_version_ref(); }
const char* product_name() { return g_port && g_port->product ? g_port->product : "dreamcomp"; }

namespace {
const unsigned char* g_icon_png = nullptr;
std::size_t g_icon_size = 0;
}  // namespace
void set_port_icon(const unsigned char* png, std::size_t size) {
    g_icon_png = png;
    g_icon_size = size;
}
bool port_icon(const unsigned char** png, std::size_t* size) {
    if (!g_icon_png || !g_icon_size)
        return false;
    *png = g_icon_png;
    *size = g_icon_size;
    return true;
}
Settings& settings() { return g_settings; }

RegisterPort::RegisterPort(const PortInfo& info) { g_port = &info; }

void hold_buttons(std::uint16_t bits, unsigned frames) {
    auto& h = dream::host::held_buttons();
    h.bits = bits;
    h.frames = frames;
}

void quit_game() {
    if (dream::host::host_controls().quit)
        dream::host::host_controls().quit();
}

bool open_settings_page() {
#ifdef DREAMCOMP_WITH_FRONTEND
    return g_core.open_page();
#else
    return false;
#endif
}

}  // namespace dreamcomp
