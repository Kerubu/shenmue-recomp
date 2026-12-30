// Launcher extensions (dreamcomp addition): code linked into a title's executable can add
// command-line flags and run at fixed points of a run without editing the launcher.
//
// An extension is any object that registers itself during static initialisation:
//
//     struct Widescreen final : dream::host::Extension { ... };
//     static Widescreen ws;
//     static dream::host::Register reg_ws(ws);
//
// Points, in run order: parse_arg (each argv entry the launcher does not know), on_start (RAM
// loaded, devices installed, before the first guest instruction), on_vblank (every vblank-out, in
// the guest thread, before the frame is presented), on_stop (after the guest stopped, before the
// report). All run on the guest thread; none may block.
#pragma once

#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace dream {
class System;
}
namespace dream::render {
struct Frame;
}

#include "dream/runtime/state_io.h"

namespace dream::host {

// Who drew a stretch of a display list (dreamcomp, 2026-12-26; boot/capture.h): numbers of the port's own choosing, for Shenmue I the task, its record, the part of an object and its data.
struct DrawOwner {
    std::uint32_t task = 0, record = 0, function = 0, object = 0;
};

class Extension {
public:
    virtual ~Extension() = default;
    virtual const char* name() const = 0;
    // Before anything is parsed: the whole command line (args[0] is the program) may be edited,
    // e.g. to turn a bare double-click into a configured windowed run from saved settings.
    virtual void adjust_args(std::vector<std::string>& args) { (void)args; }
    // argv[i] is a flag the launcher did not recognise. Return how many argv entries this
    // extension consumed (0: not mine).
    virtual int parse_arg(int i, int argc, char** argv) {
        (void)i, (void)argc, (void)argv;
        return 0;
    }
    virtual void usage(std::FILE* out) { (void)out; }
    virtual void on_start(System& sys) { (void)sys; }
    virtual void on_vblank(System& sys) { (void)sys; }
    // Each decoded display list, before it is drawn (window builds only). Vertices are in the
    // guest's 640x480 screen space and may be edited: widescreen HUD correction, debug overlays.
    virtual void on_frame(render::Frame& frame) { (void)frame; }
    // dreamcomp: asked once for each decoded display list, right after on_frame(): true keeps the last
    // picture on the screen instead of drawing this one (a port that knows this list is not a whole
    // picture). Never asked before the first picture was drawn.
    virtual bool keep_last_picture() { return false; }
    // dreamcomp: a picture of the port's own making (HostControls::extra_picture), decoded, before it is
    // drawn: may be edited like on_frame()'s. False: it is not a whole picture, do not show it.
    virtual bool on_extra_frame(render::Frame& frame) {
        (void)frame;
        return true;
    }
    // What the port keeps beside the console's memory, for a save state (state_io.h; dreamcomp, 2026-12-26).
    virtual void state_io(StateIo& s) { (void)s; }
    // What the port knows about who drew the game's last picture: `each` is called with stretches of list words, the more exact owner first.
    virtual void list_owners(const std::function<void(const std::uint32_t* words, std::size_t n, const DrawOwner& owner)>& each) { (void)each; }
    virtual void on_stop(System& sys, const char* why) { (void)sys, (void)why; }
    // dreamcomp: the console was rebooted in place (host_controls().reboot): RAM holds the freshly
    // loaded boot file again and the devices are at their power-on state; the next guest
    // instruction is the boot file's first. Forget anything kept about the run so far.
    virtual void on_reboot(System& sys) { (void)sys; }

    // dreamcomp: each sector the GD-ROM hands the game (absolute LBA, its 2048 user bytes), before
    // it reaches guest memory. May edit the bytes. Guest thread.
    virtual void on_disc_sector(std::uint32_t lba, std::uint8_t* user) { (void)lba, (void)user; }
    // dreamcomp: sound of the extension's own mixed over the AICA's output, one stereo sample per
    // 44.1 kHz tick of the guest's clock (so it follows the guest's speed and pauses with it).
    // Only extensions returning true from wants_audio() (asked once, after on_start) are called.
    // Guest thread.
    virtual bool wants_audio() { return false; }
    virtual void mix_audio(std::int32_t& left, std::int32_t& right) { (void)left, (void)right; }

    // --- in-game overlay (window builds) -------------------------------------------------------
    // An extension that draws a menu over the game returns true from wants_overlay(). The
    // launcher then stops Escape from quitting and the pad's Back button from opening the binding
    // screen (F1 still does), and offers every SDL event to on_event() first (`sdl_event` is a
    // `const SDL_Event*`; return true to consume it). While overlay_open() is true the guest keeps
    // running but its pads read as released, and each presented frame goes through
    // draw_overlay(): `rgba` is the frame (RGBA, red in the low byte, `w` x `h`, row 0 at the
    // top), `view_w` x `view_h` the window it is shown in. on_event() runs inside the window's
    // event poll, draw_overlay() inside the present: an extension must not assume both are on the
    // guest thread.
    virtual bool wants_overlay() { return false; }
    virtual bool on_event(const void* sdl_event) {
        (void)sdl_event;
        return false;
    }
    virtual bool overlay_open() { return false; }
    // dreamcomp: true holds the guest at its next vblank until it turns false again -- the clock,
    // sound and game logic stop. Meanwhile the last display list is drawn again every pass (so
    // on_frame() changes show on the still picture), the window keeps presenting, and
    // on_paused_tick() runs on the guest thread for work that would otherwise wait for a vblank.
    virtual bool guest_paused() { return false; }
    virtual void on_paused_tick() {}
    // dreamcomp: true holds the guest as F6 does, from its next vblank on until it turns false again: no cycle passes, the sound stands, and the picture
    // on the window stands as it is (nothing is drawn anew, unlike guest_paused()). The window keeps presenting, overlay_image() is asked every time, and
    // on_paused_tick() runs on the guest thread.
    virtual bool guest_held() { return false; }
    // The overlay as an image of the window's size (premultiplied RGBA, red in the low byte),
    // blended over the game on the GPU: the game frame never has to come back to the CPU.
    // `changed` says whether it differs from the last call, so it is uploaded only then.
    // Returning null falls back to draw_overlay().
    virtual const std::uint32_t* overlay_image(unsigned view_w, unsigned view_h, bool& changed) {
        (void)view_w, (void)view_h;
        changed = false;
        return nullptr;
    }
    virtual void draw_overlay(std::uint32_t* rgba, unsigned w, unsigned h, unsigned view_w,
                              unsigned view_h) {
        (void)rgba, (void)w, (void)h, (void)view_w, (void)view_h;
    }
};

// A small picture that lies over the game's all the time (dreamcomp, 2026-12-30): premultiplied RGBA, its upper left corner in window points. A new `made` says that the points are others.
struct Mark {
    std::vector<std::uint32_t> rgba;
    std::uint32_t w = 0, h = 0;
    int x = 0, y = 0;
    std::uint64_t made = 0;
};
// What an overlay may ask of the running launcher. Set by the launcher once its window is open;
// empty otherwise (headless), so callers check before calling.
struct HostControls {
    // Whether a finished display list can still be drawn after the next one was begun, and a render into texture memory goes there (dreamcomp,
    // 2026-12-24; both on by default, off as they were before). Set from the start of the run, window or not.
    std::function<void(bool)> set_kept_lists;
    std::function<void()> quit;                  // end the run, as closing the window does
    // dreamcomp: restart the console from its boot file in this window, as switching it off and on
    // with the disc in would (Extension::on_reboot follows). Set in every build; any thread.
    std::function<void()> reboot;
    // dreamcomp: the game's own step count, for replays that must line up across frame rates
    // (DREAM_REPLAY_BY_GAME_STEP=1 reads a recording's frame numbers as values of this). Set by a
    // port that has one; read at each vblank on the game thread.
    std::function<std::uint64_t()> replay_clock;
    // dreamcomp: the disc image the run is playing (its path as given), and a disc change to
    // another image: opens it (with the run's --mod folders over it, if any) and starts the lid
    // sequence of hle::Bios::change_disc (`open_ms` with the lid up, then `busy_ms` spinning up,
    // in guest time). False, with `err` set, when the image cannot be opened; the drive is then
    // left as it was. Set by the launcher in every build; game thread only.
    std::function<std::string()> disc_image;
    std::function<bool(const std::string& image, unsigned open_ms, unsigned busy_ms,
                       std::string& err)> change_disc;
    // The memory card in the first slot goes on as another one for a while (maple.h, MemoryCard::aside): `name` is a file beside the card the program was started with. False: it can not be written, or
    // there is no card. card_home() puts the card back as it was. For a save the title makes for itself alone (dreamcomp, 2026-12-30).
    std::function<bool(const std::string& name)> card_aside;
    std::function<void()> card_home;
    // Instead of card_home(): the run goes on with the card as it is now, in memory; the player's own card is another one from here on, and gets the saves by card_merge below.
    std::function<void()> card_stay;
    // Set by a port that knows its saves: one save put onto the player's card, the rest of that card left alone. own: that card as it lies there (empty: none); before, now: the run's card before and
    // after the save. out: the new card. 1: out is to be written; 0: nothing of the player's is new; -1: it can not be done (why), the player's card stays as it is.
    std::function<int(const std::vector<std::uint8_t>& own, const std::vector<std::uint8_t>& before, const std::vector<std::uint8_t>& now, std::vector<std::uint8_t>& out, std::string& why)> card_merge;
    // Set by a port with several discs: the image of the disc a save state was made with (its product number, version and "GD-ROMn/m"), or nothing.
    std::function<std::string(const std::string& id)> disc_for_state;
    std::function<void()> open_bindings;         // the controller binding screen (F1)
    std::function<void(float)> set_rumble;       // 0..1
    std::function<void(bool)> set_fullscreen;
    std::function<bool()> fullscreen;
    std::function<void(float)> set_volume;       // 0..1, master output level
    std::function<void(bool)> set_soft_clip;     // the AICA output's soft limiter (enhancement)
    // Live aspect (dreamcomp): the window's width / height in pixels, and a new shape for the
    // render target (the widened view of an anamorphic title; 4/3 or less is the original). The
    // target is rebuilt at the next vblank.
    std::function<float()> window_aspect;
    std::function<void(float)> set_render_aspect;
    // Native graphics are on (F3, dreamcomp): the picture is 4:3 whatever the settings say.
    bool native_graphics = false;
    // The shape of an anamorphic title's view changed (dreamcomp): told at the vblank it takes effect. A game need not run the same course in another shape, so a recording
    // keeps it and a replay gives it back: replay_view() is the recorded shape at this vblank, 0 (or empty) where the recording says nothing of it.
    std::function<void(float)> view_changed;
    std::function<float()> replay_view;
    // A new resolution multiple (1-8) for the render target, rebuilt at the next vblank like
    // set_render_aspect (dreamcomp: Resolution changes without a restart).
    std::function<void(unsigned)> set_render_scale;
    // dreamcomp: an extra picture between two of the game's own (window builds; empty otherwise). `stream`
    // is a display list as the Tile Accelerator would get it. It is drawn at once into a target of its own,
    // with the registers, palette and background of the game's last render, and shown from the vblank after
    // the one that first showed that render's picture, until the game's next picture is there. Nothing of the
    // game's own picture, its write-back or any register changes. False: not drawn (no picture yet, the last
    // render was not drawn either, or an extension turned it down).
    std::function<bool(const std::vector<std::uint32_t>& stream)> extra_picture;
    // The same with a safety net (boot/flash_net.h): the picture is only shown when nothing flashes with it that does not flash without it. `next` is the
    // display list of the game's next picture as far as the port can foresee it; empty: none is known, and the game's last picture stands in for it.
    // The net looks at it while the game runs on; true only says that the picture was drawn and handed to the net.
    std::function<bool(const std::vector<std::uint32_t>& stream, const std::vector<std::uint32_t>& next)> extra_picture_safe;
    // The net's rule for somebody who sits far from the screen (boot/flash_net.h, FlashNetRule::far_away) instead of the one for every distance. Read when the first
    // extra picture is looked at, so a port sets it before (dreamcomp, 2026-12-26).
    bool extra_net_far = false;
    // What the net's first rule holds back is shown all the same where it adds none of what the measure counts, turns of large areas, to what that rule alone would have shown (boot/flash_sweep.h). 0: not, 1: careful,
    // 2: not, but a mixed one (extra_net_mix) is looked at that way. 3: less strict, more: also what adds turns, as long as no area of more than a fifth of a field comes near the seventh within a second by it and the game itself does not flicker strongly there, and only while the player steers.
    // Read at the same moment (dreamcomp, 2026-12-28).
    // 4 added to 3: the title takes the view itself (a story scene), the same as while the player steers; read all the time (2026-12-29).
    // 8 added to 3: the measure's own count decides, all the time (FlashSweepRule::limit), and the rule for a wide view that speeds up is not asked; read at the first extra picture (2026-12-30).
    int extra_net_sweep = 0;
    // With extra_net_sweep, at the title's own drawing size: an extra picture that is held back as it was drawn is shown mixed with the game's pictures before and after it, a quarter of their mean in linear light (boot/mix_pictures.h), where that passes the same check, while the player steers.
    // Read at the same moment (dreamcomp, 2026-12-28).
    bool extra_net_mix = false;
    // The player has switched the net's hold-backs off, in a port's settings: an extra picture that it would hold back is shown all the same. With set_display_keys the net goes on looking and its records take in what is
    // shown, so that Shift + F4 can turn this round for a look at any moment; without, nothing of the net is worked out. What the port refuses itself is not touched by it. Read at every vblank (dreamcomp, 2026-12-30).
    bool extra_net_let = false;
    // A whole save the game makes after a load by number (set_state_key) goes onto the memory card file the program was started with, and the card that lay there is kept beside it (boot/save_state.h);
    // false: it stays in the file beside the state. Read at a load, so a port sets it before (dreamcomp, 2026-12-28).
    bool states_own_card = false;
    // True while on_extra_frame() is given that `next`: it is drawn for the net alone and never shown.
    bool extra_is_next = false;
    // A port that works out pictures between two of the game's sets this (dreamcomp, window builds): the work for them falls into every second vblank, so each picture is shown at
    // the same moment after the clock's due time instead of as soon as it is ready, and the wait for the screen's image does not stand in the graphics card's way.
    bool even_pictures = false;
    // This vblank's work lasts at least so long, in milliseconds (0: as long as it takes), set by the port before the wait for the clock (window builds, not with --unthrottled). For a program inside the
    // game that would run faster than in every version so far: its pace stays the same until somebody decides otherwise (dreamcomp, 2026-12-25).
    double vblank_least_ms = 0;
    // For a port's longer work of its own at that place: shows the picture that waits when its moment has come. To be called between the parts of the work, every half millisecond or so. May be empty.
    std::function<void()> show_tick;
    // Whether the PC has the time for a picture between two of the game's (dreamcomp, 2026-12-26; boot/extra_brake.h). To be called with true before the work for one begins: false says leave this one out, the
    // run would get behind its clock; and with false when that work is over, however it ended. Always true in a run that does not keep to the clock (--unthrottled). May be empty.
    std::function<bool(bool begins)> extra_time;
    // The display list the last render was given; the one the game is building now, as far as it has reached
    // the Tile Accelerator; and how many renders there were (window builds).
    std::function<const std::vector<std::uint32_t>&()> last_list, open_list;
    std::function<std::uint64_t()> renders;
    // Whether the net for extra pictures holds nothing back at this moment, by extra_net_let or by the player's key (dreamcomp, 2026-12-30; window builds). May be empty.
    std::function<bool()> extra_net_lets;
    // The controller bindings file (dreamcomp): an overlay that edits bindings writes this file,
    // then calls reload_bindings so the game uses them at once.
    std::function<std::string()> bindings_path;
    std::function<void()> reload_bindings;
    // dreamcomp (window builds; empty otherwise), any thread, never written to that file: the dead zone of a stick that stands for the
    // d-pad (percent of its travel; `at_least`: or the bindings' own dead zone if that is larger; -1: that one), and the console's own
    // stick layout for as long as it is on (left stick = analogue stick, d-pad = d-pad), for a part of a game that needs it.
    std::function<void(int percent, bool at_least)> set_dpad_stick_deadzone;
    std::function<void(bool on)> set_console_sticks;
    // dreamcomp (window builds; empty otherwise), any thread: the way of a stick that is the console's analogue stick, for as long as a part of a game
    // needs it as the console's own was (Window::set_stick_shape): rest up to `dead` percent by distance from the centre, the full value at `full`
    // percent, straight in between; left and right from `from` to `to` of 255 instead of 0 to 255. dead < 0: off, the bindings' dead zone.
    std::function<void(int dead, int full, int from, int to)> set_stick_shape;
    // dreamcomp: takes the device of a controller's expansion slot out, or puts it back (maple::Bus::set_expansion_out). Set in every
    // build; game thread.
    std::function<void(unsigned port, unsigned slot, bool out)> set_expansion_out;
    // dreamcomp (window builds; empty otherwise), game thread: two keys for looking closely at a picture, off until a port asks for them. F6 holds
    // the game between two of its vblanks and lets it go on; F7, while it is held, shows one picture more (runtime/boot/pause_keys.h). `free` says
    // whether the game may stand still now: a port says no while its memory card is at work. Empty: always.
    std::function<void(bool on, std::function<bool()> free)> set_pause_keys;
    // F8, once set_pause_keys has switched the keys on: takes a save state (boot/save_state.h) into this folder at the next moment it can be taken.
    // With Shift + 1 to 9 one is taken under that number, 1 to 9 goes on from the newest under it while the game runs, and 0 goes back to where it was before that.
    std::function<void(const std::string& dir)> set_state_key;
    // Likewise what is shown over the game (boot/displays.h): F10 the frame rate and the game's speed in place of the launcher's own counter, F5 player 1's controller as
    // the game reads it, and messages for the keys above. And F3: native graphics, Resolution at Original and no smooth motion until it is pressed once more.
    std::function<void(bool on)> set_display_keys;
    // F9, likewise: everything about three pictures that follow each other (boot/capture.h), each time into a new folder in this one.
    std::function<void(const std::string& dir)> set_capture_key;
    // A line for the capture's last ten seconds (recent.txt). Null when nothing keeps them.
    std::function<void(const std::string& line)> note;
    // Set before the window is made, asked for every picture on the thread that shows it, with the window's size: at most two. Null: none, and nothing is made for them.
    std::function<const std::vector<Mark>&(std::uint32_t w, std::uint32_t h)> marks;
};

// Buttons an extension holds on player 1's pad for a few vblanks, on top of what the player
// presses (dreamcomp): e.g. a game's own soft-reset combination. Maple bits (maple.h kA, kB...).
// Set from the game thread; the vblank that applies the last frame clears it.
struct HeldButtons {
    std::uint16_t bits = 0;
    unsigned frames = 0;
    // Player 1's buttons as the game reads them at this vblank (active low, Maple bits): what an
    // extension sees of the player's input, e.g. to drive a question of its own.
    std::uint16_t pad = 0xFFFF;
};

inline HeldButtons& held_buttons() {
    static HeldButtons h;
    return h;
}

inline HostControls& host_controls() {
    static HostControls c;
    return c;
}

inline std::vector<Extension*>& extensions() {
    static std::vector<Extension*> list;
    return list;
}

struct Register {
    explicit Register(Extension& e) { extensions().push_back(&e); }
};

}  // namespace dream::host
