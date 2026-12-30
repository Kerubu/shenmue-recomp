// "Recomp Settings": a plain Dear ImGui window over the game's darkened, held picture. Tabs across the top, one setting a row; at its foot "Save" (takes what was changed and closes), "Apply" (takes it and stays),
// "Cancel" (closes and forgets it, as B, Escape and the window's X do) and "Reset to Defaults" (the rows of the page that is shown). When a row that counts from the next start only is taken with another value than
// the running program has, it asks whether to restart now. The rows come from the port (dreamcomp::PortInfo::settings_tabs); this file knows nothing about any game.
//
// Like the frontend's other overlays it is drawn on the processor into an image of the window's size, which the engine blends over the game on the graphics card (Overlay::render_window). So it needs no
// graphics backend of ImGui's, and it can be drawn and measured without a window.
//
// Light: the game's picture darkens and comes back within a quarter of a second each, without a step. close() lets the window go; the darkness stays until lift(): what a changed setting does to the
// picture happens in between.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "dreamcomp/setting_rows.h"

union SDL_Event;

namespace dreamcomp::frontend {

class RecompMenu {
public:
    struct Host {
        std::function<std::string(const std::string& key)> get;                          // the line's value, "" without one
        std::function<void(const std::string& key, const std::string& value)> put;       // a changed line, when it is taken: with Save or Apply
        std::function<void(bool stays, bool restart)> taken;                             // after the last of them, and when there was none; `stays`: with Apply; `restart`: the program is to start again now
        std::function<void()> pressed;                                                   // Save or Apply was pressed
        // For the rows that count from the next start only (SettingRow::next_start); without `new_start` nothing is asked.
        std::function<std::string(const std::string& key)> started;                      // the line's value as the program started with it
        std::function<bool(const std::string& rows)> new_start;                          // `rows` of them say something else than that ("": none): is the question about a restart due?
    };
    // Window points to points of the image; false: outside.
    using Mouse = std::function<bool(float x, float y, unsigned window_id, float& cx, float& cy)>;

    RecompMenu(std::string title, std::vector<SettingTab> tabs, Host host);
    ~RecompMenu();
    RecompMenu(const RecompMenu&) = delete;
    RecompMenu& operator=(const RecompMenu&) = delete;

    void open();
    void close();                                 // the window goes, the darkness stays
    void lift();                                  // the light comes back
    void step_aside(bool away);                   // the window goes and comes back as it was, the darkness stays: while a taken line makes the game's window or picture anew
    bool open_now() const;                        // from open() to close()
    bool showing() const;                         // from open() until the last of the darkness is gone
    bool window_gone() const;                     // closed or stepped aside, and nothing of the window is left
    float dark() const;                           // 0 the game's picture as it is, 1 as dark as it gets
    unsigned dark_now() const;                    // the same for the picture drawn last, as its cover (0 to 255)
    void event(const SDL_Event& ev, const Mouse& mouse);
    // Draws the picture for the time `now` (seconds). True: `px` (premultiplied RGBA, red in the low byte, w x h) is a new one.
    bool draw(unsigned w, unsigned h, double now, std::vector<std::uint32_t>& px);
    // For tests: the row that has the highlight, and what it holds.
    std::string where() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace dreamcomp::frontend
