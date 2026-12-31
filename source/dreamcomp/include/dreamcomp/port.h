// What a port tells dreamcomp about its game. One registration per executable, from the port's
// own sources:
//
//     static const dreamcomp::PortInfo kInfo = [] {
//         dreamcomp::PortInfo p;
//         p.id = "soulcalibur";
//         p.title = "Soulcalibur";
//         p.widescreen = &apply_widescreen;
//         return p;
//     }();
//     static dreamcomp::RegisterPort reg(kInfo);
//
// Every field is optional except id/title; a missing capability simply hides that option.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "dreamcomp/setting_rows.h"

namespace dream {
class System;
class StateIo;  // dream/runtime/state_io.h
namespace host {
struct DrawOwner;  // dream/runtime/host_ext.h
}
namespace render {
struct Frame;
}
}  // namespace dream

namespace dreamcomp {

class Settings;

struct PortInfo {
    const char* id = nullptr;     // settings folder name, e.g. "soulcalibur"
    const char* title = nullptr;  // shown in the window title and menus
    // The name of the port itself, where a player would otherwise read the framework's: the window's title bar, the menu's bottom line and its About text, message
    // boxes, the first line of the files it writes. Null: the framework's own words. Credits and licences keep their names whatever stands here.
    const char* product = nullptr;
    unsigned players = 4;         // player cards in the Controls tab (1..4, Maple ports A-D)
    // Presses that get past a boot notice the player has seen before (--press syntax, e.g.
    // "a@420"), sent when the setting `skip_notice` is on (the default) and the run has no --press
    // of its own. The frame must fall where the notice is already waiting for that button.
    const char* boot_presses = nullptr;
    // The launcher window for a start with nothing behind the program's name (docs/FRONTEND.md). false: the port has none.
    // Such a start then takes its arguments from start.txt beside the program, and nothing the program keeps goes to a
    // per-user folder in any way of starting: without DREAM_DATA_DIR it is `data` beside the program.
    bool start_window = true;

    // Widescreen. Called every vblank on the guest thread with the target aspect ratio (4/3 means
    // off: restore the original), so it can re-assert values the game recomputes. `anamorphic`
    // means the game still renders into its 640x480 framebuffer with a horizontally squeezed
    // view: the engine then draws into a render target of the target's shape (--render-aspect),
    // which undoes the squeeze at full horizontal resolution. `max_aspect` caps what the port has
    // been verified with.
    void (*widescreen)(dream::System& sys, float aspect) = nullptr;
    bool widescreen_anamorphic = true;
    float max_aspect = 32.0f / 9.0f;
    bool wide_by_default = true;  // false: without a line `aspect` in the settings the picture stays 4:3
    bool menu_over_game = true;   // false: no key and no button opens the menu over the running game; pages the port opens itself stay
    bool menu_on_tab = false;     // the menu over the running game opens and closes with Tab; Escape alone opens nothing then

    // Widescreen HUD correction (anamorphic ports). The game draws its 2D HUD in 640x480 screen
    // space, so the horizontal stretch that widens the 3D view also widens the HUD. Primitives
    // the rule matches are scaled back around the screen centre: the HUD keeps its original 4:3
    // layout and proportions, centred. Measured per game (docs/HUD.md); off when !enabled.
    // The rule: a sprite (PCW para type 5) drawn at a single depth is HUD when another sprite in
    // the same frame shares that exact depth (2D layers are drawn at a common 1/w; 3D particles
    // each have their own), or when its depth is at least `overlay_z` (a fixed overlay layer).
    struct HudRule {
        bool enabled = false;
        unsigned min_shared = 2;      // sprites at one depth for that depth to count as a 2D layer
        float overlay_z = 1000.0f;    // 1/w at or above this is always a 2D overlay
        float full_width = 600.0f;    // wider than this: a fade or flash covering the screen; left
        // Flat polygons too, not only sprites (dreamcomp): some 2D screens draw their pieces as
        // ordinary polygons at one depth (Soulcalibur's character select portraits).
        bool polygons = false;
        // A depth whose flat pieces together cover more than this share of the 640x480 screen is
        // a backdrop (tiled full-screen art, e.g. Soulcalibur's attract-mode character intros),
        // not HUD; it is left to fill the widened picture (dreamcomp).
        float backdrop_cover = 0.6f;
    };
    HudRule hud;

    // Anything else the port wants each vblank (cheats, debug overlays...).
    void (*on_vblank)(dream::System& sys, Settings& settings) = nullptr;
    // Save states (dream/runtime/state_io.h): the values the port keeps beside the console's memory, handed over the same way for saving and loading.
    void (*on_state)(dream::StateIo& s) = nullptr;
    // Who drew what in the game's last picture (host_ext.h, Extension::list_owners).
    void (*on_owners)(const std::function<void(const std::uint32_t* words, std::size_t n, const dream::host::DrawOwner& owner)>& each) = nullptr;
    // Each render's display list before it is drawn (game thread), to change or add primitives.
    void (*on_frame)(dream::render::Frame& frame) = nullptr;
    // Asked right after on_frame: true keeps the last picture instead of drawing that list.
    bool (*keep_last_picture)() = nullptr;
    // A picture of the port's own making between two of the game's (host_controls().extra_picture), before
    // it is drawn: may be edited like on_frame's; false: it is not a whole picture, do not show it.
    bool (*on_extra_frame)(dream::render::Frame& frame) = nullptr;
    // Once, before the first guest instruction.
    void (*on_start)(dream::System& sys, Settings& settings) = nullptr;

    // A settings page of the port's own (docs/FRONTEND.md): its title and its rows. The port opens it itself with open_settings_page(), from wherever its game has a
    // place for it. It is drawn in the plain look of Dear ImGui over the game's picture, which darkens behind it. The game goes on there with its pads released; with settings_holds it stands still, its sound too.
    const char* settings_title = "Settings";
    bool settings_holds = false;
    std::vector<SettingTab> (*settings_tabs)() = nullptr;
    // Save or Apply was pressed there. Game thread, with the game going on behind the page: a port can have its game make the sound of its own menus.
    void (*settings_pressed)() = nullptr;
};

const PortInfo* port();
const char* product_name();  // PortInfo::product, else "dreamcomp"
Settings& settings();

// Holds controller buttons (Maple bits: A 0x04, B 0x02, X 0x400, Y 0x200, Start 0x08) on player
// 1's pad for `frames` vblanks, on top of what the player presses: a game's own button combination.
void hold_buttons(std::uint16_t bits, unsigned frames);
// Ends the run as closing the window does. The memory card is written as the game saves, so
// nothing is lost.
void quit_game();
// Ends the run like that and starts the program again as it was started: the same command line, folder and environment. The new one waits, before its first step, until this one is gone. False: it could not be started,
// and nothing ends. (Windows only.)
bool start_again();
// Opens the port's settings page (PortInfo::settings_tabs). Game thread. False: this run has no window for it, it is open already, or it was opened less than a second ago.
bool open_settings_page();

struct RegisterPort {
    explicit RegisterPort(const PortInfo& info);
};

}  // namespace dreamcomp
