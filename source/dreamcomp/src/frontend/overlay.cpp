// The frontend menu over the running game (docs/FRONTEND.md): MenuUi in InGame mode, drawn by
// the CPU renderer (soft_render.h) into an RGBA image that the engine blends over the game on the
// GPU (Extension::overlay_image), or composites into the frame for a test screenshot. Escape or a
// pad's Select/Back opens and closes it; the game keeps running. F1 opens the HUD editor
// (hud_editor.h) in the same overlay instead of the engine's binding screen.
//
// Threads: everything RmlUi does -- input, layout, rasterising -- runs on the overlay's own worker
// thread, so a redraw (10-15 ms at window size) never holds up a game frame. The game thread
// only queues events, picks up the latest finished image, and runs what the menu asks of the
// game (Apply, Quit, the binding screen) at its next vblank or present, where the game expects
// such calls. The two share a small mutex for that hand-over and nothing else.
#include <RmlUi/Core.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "dream/render/png.h"
#include "dream/render/vk/present.h"
#include "dream/runtime/host_ext.h"
#include "dreamcomp/frontend.h"
#include "dreamcomp/port.h"
#include "dreamcomp/settings.h"
#include "frontend_common.h"
#include "hud_editor.h"
#include "menu_ui.h"
#include "recomp_menu.h"
#include "soft_render.h"

namespace dreamcomp::frontend {

namespace {

class OverlaySystem final : public Rml::SystemInterface {
public:
    double GetElapsedTime() override { return static_cast<double>(SDL_GetTicksNS()) * 1e-9; }
    bool LogMessage(Rml::Log::Type type, const Rml::String& message) override {
        if (type <= Rml::Log::LT_WARNING)
            std::fprintf(stderr, "overlay: %s\n", message.c_str());
        return true;
    }
};

std::vector<std::string> split(const char* s, char sep) {
    std::vector<std::string> out;
    if (!s)
        return out;
    std::string all = s;
    std::size_t at = 0;
    while (at < all.size()) {
        std::size_t e = all.find(sep, at);
        if (e == std::string::npos)
            e = all.size();
        if (e > at)
            out.push_back(all.substr(at, e - at));
        at = e + 1;
    }
    return out;
}

// What the game thread wants drawn: the window's size (blended on the GPU), or a frame of w x h
// shown in a vw x vh window (composited on the CPU, for a test screenshot).
struct DrawMode {
    unsigned w = 0, h = 0, vw = 0, vh = 0;
    bool frame = false;
    bool operator==(const DrawMode& o) const noexcept {
        return w == o.w && h == o.h && vw == o.vw && vh == o.vh && frame == o.frame;
    }
    bool operator!=(const DrawMode& o) const noexcept { return !(*this == o); }
};

// The finished menu image, handed from the worker to the game thread.
struct Image {
    std::vector<std::uint32_t> px;
    DrawMode mode;
    unsigned w = 0, h = 0, x = 0, y = 0;  // where it sits in the frame (frame mode)
    std::uint64_t seq = 0;
};

bool consumed_while_open(const SDL_Event& ev) {
    switch (ev.type) {
    case SDL_EVENT_KEY_DOWN:
        // Alt+Enter is the window's fullscreen toggle. (F1 is the overlay's: the HUD editor.)
        if (ev.key.key == SDLK_RETURN && (ev.key.mod & SDL_KMOD_ALT))
            return false;
        return true;
    case SDL_EVENT_KEY_UP:
    case SDL_EVENT_TEXT_INPUT:
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_WHEEL:
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        return true;
    default:
        return false;
    }
}

}  // namespace

struct Overlay::Impl {
    OverlayContext ctx;

    // ---- shared between the game thread and the worker, under `q` ----------------------------
    std::mutex q;
    std::condition_variable cv;
    std::deque<SDL_Event> events;
    std::vector<std::function<void()>> guest_actions;  // run on the game thread
    DrawMode want;
    Image front;
    bool want_open = false, want_hud = false, stop = false;
    std::uint64_t vblank_frame = 0;
    bool shot_pending = false;
    std::string pending_shot;
    std::atomic<bool> open{false};
    bool icon_set = false;  // the port's icon put on the game window (first event naming it)
    std::atomic<bool> hud_mode{false};  // the HUD editor (F1) rather than the menu
    std::atomic<bool> hud_list{false};  // opened with F2: the list of elements with dropdowns

    // ---- the port's own settings page (recomp_menu.h, PortInfo::settings_tabs) -------------------
    // The game goes on behind it, its pads read as released until the button that closed the page is let go (with PortInfo::settings_holds it stands still while its picture is dark). What was changed
    // counts only with Save or Apply. With Save once the page's window has gone and the picture is still dark: whatever it does to the picture is over when the light comes back. With Apply at once, the picture is as
    // dark then; only while a line makes the game's window or its picture anew the page's window steps aside.
    std::atomic<bool> page_mode{false};              // open, and it is the page
    std::atomic<bool> page_holds{false};             // the game is to stand still
    std::atomic<bool> page_keys_up{true};            // nothing is held down
    std::atomic<std::uint64_t> page_free{0};         // the vblank from which on the light may come back; 0: not known yet
    std::atomic<std::uint32_t> page_level{0};        // the darkness of the newest picture, 0 to 255
    bool want_page = false;                          // under `q`, with the lines as the file holds them
    std::map<std::string, std::string> page_lines;
    std::set<std::uint64_t> page_down;               // game thread: the keys and buttons held down
    std::uint64_t page_last = 0;                     // game thread: when it was opened last
    std::map<std::string, std::string> page_puts;    // game thread: lines taken with Save or Apply that do not count yet
    bool page_new_size = false;                      // worker: one for page_resizes is among those taken now
    bool page_again = false;                         // game thread: the program is to start again as soon as they are written
    std::map<std::string, std::string> page_first;   // the lines of the rows that count from the next start only, as this start found them
    std::string page_told;                           // worker: the state of those rows for which the question about a restart was put last
    bool page_resizes = false;                       // game thread: one that makes the window or the picture's buffers anew
    enum class PageStep { opens, stands, aside, returns, leaves, settles, lifts };
    std::unique_ptr<RecompMenu> page;                // worker
    PageStep page_step = PageStep::opens;            // worker
    std::uint64_t page_since = 0;                    // worker: when this step began
    std::uint64_t page_sized = 0;                    // worker: when the window's size changed last
    DrawMode page_mode_drawn;                        // worker: the size the page was drawn for last
    std::vector<std::uint32_t> page_px;              // worker
    std::atomic<std::uint64_t> page_taken{0};        // the newest picture of the page that went to the window
    std::uint64_t page_drawn = 0;                    // worker: when the last one was made
    SDL_Joystick* vpad = nullptr;                    // worker: the test script's gamepad
    static constexpr std::uint64_t kPageApart = 1000;  // ms from one opening to the next at least: each one darkens the picture
    static constexpr std::uint64_t kPageSettle = 12;   // vblanks in the dark after a change: the first pictures behind one can still be of the old shape
    static constexpr std::uint64_t kPageResize = 36;   // the same when the window or the resolution changes

    // ---- game thread only ------------------------------------------------------------------------
    Image shown;

    // ---- worker only -----------------------------------------------------------------------------
    std::thread worker;
    bool failed = false, ready = false;
    std::unique_ptr<Utf8FileInterface> files;
    std::unique_ptr<OverlaySystem> system;
    std::unique_ptr<SoftRenderer> soft;
    std::unique_ptr<MenuUi> ui;
    std::unique_ptr<HudEditor> hud;
    Rml::Context* context = nullptr;
    unsigned fw = 0, fh = 0, vis_x = 0, vis_y = 0, vis_w = 0, vis_h = 0;
    float draw_w = 0, draw_h = 0, draw_x = 0, draw_y = 0;  // the frame's rectangle, window pixels
    DrawMode laid_out;
    bool need_render = true;
    bool profile = std::getenv("DREAMCOMP_OVERLAY_PROFILE") != nullptr;
    std::uint64_t prof_mark = 0, prof_renders = 0, prof_render_ns = 0;
    // Test script (DREAMCOMP_OVERLAY_KEYS="@FRAME,esc,shot:F.png,down,...").
    std::vector<std::string> script;
    std::uint64_t script_frame = 0, script_at = 0, script_done_at = 0;
    bool script_started = false;
    bool has_script = false;  // fixed at construction: safe to read from either thread

    explicit Impl(const OverlayContext& c) : ctx(c) {
        if (ctx.port && ctx.port->settings_tabs)
            for (const SettingTab& t : ctx.port->settings_tabs())
                for (const SettingRow& r : t.rows)
                    if (r.next_start)
                        page_first[r.key] = ctx.settings->get(r.key);
        script = split(std::getenv("DREAMCOMP_OVERLAY_KEYS"), ',');
        if (!script.empty() && script.front().size() > 1 && script.front()[0] == '@') {
            script_frame = std::strtoull(script.front().c_str() + 1, nullptr, 10);
            script.erase(script.begin());
        }
        has_script = !script.empty();
        worker = std::thread([this] { run(); });
    }

    ~Impl() {
        {
            std::lock_guard<std::mutex> lock(q);
            stop = true;
        }
        cv.notify_all();
        if (worker.joinable())
            worker.join();
        page_settle();
        // Every document owner goes before Rml::Shutdown, which frees the elements: the HUD
        // editor detaches its listeners from its document when destroyed (a crash on Quit Game
        // when it outlived the shutdown, 2026-10-06).
        page.reset();
        hud.reset();
        ui.reset();
        if (ready)
            Rml::Shutdown();
    }

    // ---- hand-over -------------------------------------------------------------------------------
    void post(std::function<void()> f) {
        std::lock_guard<std::mutex> lock(q);
        guest_actions.push_back(std::move(f));
    }

    void run_guest_actions() {
        std::vector<std::function<void()>> todo;
        {
            std::lock_guard<std::mutex> lock(q);
            todo.swap(guest_actions);
        }
        for (auto& f : todo) f();
    }

    // ---- worker ----------------------------------------------------------------------------------
    void run() {
        std::unique_lock<std::mutex> lock(q);
        while (!stop) {
            // Awake often while there is something to animate or a script to step; otherwise
            // only when the game thread has news.
            const bool busy = open.load() || (!script.empty() && !script_started) || script_started;
            if (busy)
                cv.wait_for(lock, std::chrono::milliseconds(page_mode.load() ? 4 : 15));
            else
                cv.wait(lock);
            if (stop)
                break;
            std::deque<SDL_Event> evs;
            evs.swap(events);
            const bool do_open = want_open, do_hud = want_hud, do_page = want_page;
            want_open = want_hud = want_page = false;
            std::map<std::string, std::string> lines;
            if (do_page)
                lines.swap(page_lines);
            const DrawMode mode = want;
            const std::uint64_t frame = vblank_frame;
            lock.unlock();
            if (do_hud)
                open_hud(hud_list.load());
            if (do_page)
                begin_page(std::move(lines));
            work(evs, do_open, mode, frame);
            lock.lock();
        }
    }

    void work(std::deque<SDL_Event>& evs, bool do_open, const DrawMode& mode, std::uint64_t frame) {
        if (do_open)
            open_menu();
        if (!script_started && !script.empty() && frame >= script_frame && frame > 0) {
            script_started = true;
            script_at = SDL_GetTicks();
            std::printf("overlay: script starts at frame %llu\n",
                        static_cast<unsigned long long>(frame));
        }
        step_script();
        if (page_mode.load()) {
            work_page(evs, mode, frame);
            return;
        }
        if (!open.load() || !ready || failed)
            return;
        for (const SDL_Event& ev : evs) {
            const unsigned wid = ev.type == SDL_EVENT_MOUSE_MOTION ? ev.motion.windowID : 0;
            auto mouse = [this, wid](float x, float y, float& cx, float& cy) {
                return map(x, y, wid, cx, cy);
            };
            if (hud_mode.load()) {
                hud->handle(ev, mouse);
            } else if (ev.type == SDL_EVENT_KEY_DOWN && (ev.key.key == SDLK_F1 || ev.key.key == SDLK_F2) &&
                       !ev.key.repeat) {
                open_hud(ev.key.key == SDLK_F2);  // from the menu straight to the HUD editor
            } else if (ui->handle(ev, mouse)) {
                need_render = true;
            }
            if (!open.load())
                return;  // closed by this event
        }
        if (mode.w == 0 || mode.h == 0)
            return;
        if (mode != laid_out) {
            if (mode.frame)
                layout(mode.w, mode.h, mode.vw, mode.vh);
            else
                layout_window(mode.w, mode.h);
            laid_out = mode;
            need_render = true;
        }
        bool redraw = need_render;
        if (hud_mode.load()) {
            hud->tick();
            redraw |= hud->take_redraw();
        } else {
            ui->tick();
            redraw |= ui->take_redraw();
        }
        if (!redraw)
            return;
        const std::uint64_t t0 = SDL_GetTicksNS();
        context->Update();
        soft->begin(vis_w, vis_h);
        context->Render();
        need_render = false;
        {
            std::lock_guard<std::mutex> lock(q);
            front.px = soft->pixels();
            front.mode = mode;
            front.w = soft->width();
            front.h = soft->height();
            front.x = vis_x;
            front.y = vis_y;
            ++front.seq;
        }
        ++prof_renders;
        prof_render_ns += SDL_GetTicksNS() - t0;
        const std::uint64_t now = SDL_GetTicks();
        if (profile && now - prof_mark > 2000) {
            std::printf("overlay: %llu renders, %.2f ms each (on the overlay thread)\n",
                        static_cast<unsigned long long>(prof_renders),
                        prof_render_ns / 1e6 / std::max<std::uint64_t>(1, prof_renders));
            prof_mark = now;
            prof_renders = prof_render_ns = 0;
        }
    }

    // Test script: `vpad` puts a gamepad in that is not there, `vpad+BUTTON` and `vpad-BUTTON` press it and let it go (the names behind `pad:`). It is SDL's own virtual device, so a press takes
    // every step a real one takes: its events, and what the game reads by asking for the buttons held. (Without the focus SDL wants SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1 for it.)
    void virtual_pad(const std::string& what) {
        if (!vpad) {
            SDL_VirtualJoystickDesc d;
            SDL_INIT_INTERFACE(&d);
            d.type = SDL_JOYSTICK_TYPE_GAMEPAD;
            d.naxes = SDL_GAMEPAD_AXIS_COUNT;
            d.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
            d.name = "test pad";
            d.vendor_id = 0x1209, d.product_id = 0x0001;  // numbers kept free for tests: with SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT=0x1209/0x0001 a test sees no real pad
            const SDL_JoystickID id = SDL_AttachVirtualJoystick(&d);
            vpad = id ? SDL_OpenJoystick(id) : nullptr;
            if (!vpad)
                std::fprintf(stderr, "overlay: no virtual pad: %s\n", SDL_GetError());
        }
        SDL_Event e;
        if (vpad && what.size() > 4 && what[0] == ':') {  // `vpad:lx:70`: a stick or trigger at so many hundredths of its way
            static const char* const kAxes[] = {"lx:", "ly:", "rx:", "ry:", "lt:", "rt:"};  // in the order of SDL_GamepadAxis
            for (int a = 0; a < 6; ++a)
                if (what.compare(1, 3, kAxes[a]) == 0)
                    SDL_SetJoystickVirtualAxis(vpad, a, static_cast<Sint16>(std::atoi(what.c_str() + 4) * 32767 / 100));
            return;
        }
        if (vpad && what.size() > 1 && MenuUi::script_event("pad:" + what.substr(1), e))
            SDL_SetJoystickVirtualButton(vpad, e.gbutton.button, what[0] == '+');
    }

    // ---- the settings page, worker ---------------------------------------------------------------
    void begin_page(std::map<std::string, std::string> lines) {
        RecompMenu::Host host;
        host.get = [lines = std::move(lines)](const std::string& key) {
            const auto it = lines.find(key);
            return it == lines.end() ? std::string() : it->second;
        };
        host.put = [this](const std::string& key, const std::string& value) {
            page_new_size |= makes_anew(key);
            post([this, key, value] {  // the game thread alone touches the settings
                page_puts[key] = value;
                std::printf("overlay: settings page: %s = %s\n", key.c_str(), value.c_str());
            });
        };
        host.pressed = [this] {
            if (ctx.port->settings_pressed)
                post(ctx.port->settings_pressed);
        };
        if (ctx.restart) {
            host.started = [this](const std::string& key) {
                const auto it = page_first.find(key);
                return it == page_first.end() ? std::string() : it->second;
            };
            host.new_start = [this](const std::string& rows) { return std::exchange(page_told, rows) != rows && !rows.empty(); };
        }
        host.taken = [this](bool stays, bool restart) {
            const bool aside = std::exchange(page_new_size, false) && stays;
            if (restart || (stays && !aside))
                post([this, restart] {
                    page_again |= restart;
                    if (!restart)
                        take_page();
                });
            if (aside)
                page->step_aside(true), go_page(PageStep::aside);
        };
        page = std::make_unique<RecompMenu>(ctx.port->settings_title, ctx.port->settings_tabs(), std::move(host));
        page->open();
        go_page(PageStep::opens);
    }

    static bool makes_anew(const std::string& key) { return key == "fullscreen" || key == "scale"; }
    // Game thread: what was taken with Save or Apply begins to count, and goes into the file, all at once (at the latest when the program ends). True: something changed.
    bool page_settle() {
        bool changed = false;
        for (const auto& [key, value] : std::exchange(page_puts, {})) {
            if (ctx.settings->get(key) == value)
                continue;
            ctx.settings->set(key, value);
            changed = true;
            page_resizes |= makes_anew(key);
        }
        if (changed && !ctx.settings->save())
            std::fprintf(stderr, "overlay: cannot write the settings file\n");
        return changed;
    }

    void take_page() {  // game thread
        const bool changed = page_settle();
        if (std::exchange(page_again, false) && ctx.restart && ctx.restart())
            return;  // the lines are written and the program ends now: nothing has to count here any more, and the light stays out
        if (changed && ctx.applied)
            ctx.applied();
        page_free = vblank_now() + (std::exchange(page_resizes, false) ? kPageResize : changed ? kPageSettle : 1);
    }

    void go_page(PageStep to) {
        page_step = to;
        page_since = SDL_GetTicks();
    }

    static bool map_window(float x, float y, unsigned window_id, float& cx, float& cy) {
        SDL_Window* const w = SDL_GetWindowFromID(window_id);
        const float d = w ? SDL_GetWindowPixelDensity(w) : 1.0f;
        cx = x * d;
        cy = y * d;
        return true;
    }

    void work_page(std::deque<SDL_Event>& evs, const DrawMode& mode, std::uint64_t frame) {
        if (!page)
            return;
        for (const SDL_Event& ev : evs) page->event(ev, map_window);
        if (!mode.frame && mode != page_mode_drawn)
            page_mode_drawn = mode, page_sized = SDL_GetTicks();
        // The next one is made when the window has shown the last: however late its pictures come, the fade goes one small step with each of them. (Nothing takes them while the window is hidden: then at its own pace.)
        const bool shown_already = front.seq == page_taken.load() || front.mode != mode || SDL_GetTicks() > page_drawn + 100;
        if (mode.w && mode.h && !mode.frame && shown_already && page->draw(mode.w, mode.h, static_cast<double>(SDL_GetTicksNS()) * 1e-9, page_px)) {
            page_level = static_cast<std::uint32_t>(page->dark_now());
            page_drawn = SDL_GetTicks();
            std::lock_guard<std::mutex> lock(q);
            front.px.swap(page_px);
            front.mode = mode;
            front.w = mode.w;
            front.h = mode.h;
            front.x = front.y = 0;
            ++front.seq;
        }
        const std::uint64_t waited = SDL_GetTicks() - page_since;
        switch (page_step) {
        case PageStep::opens:
            if (!page->open_now())
                go_page(PageStep::leaves);  // closed again before it was dark: the game never stood
            else if (page->dark() >= 1.0f)
                page_holds = ctx.port->settings_holds, go_page(PageStep::stands);
            break;
        case PageStep::stands:
            if (!page->open_now())
                go_page(PageStep::leaves);
            break;
        case PageStep::aside:
        case PageStep::leaves:
            if (!page->window_gone())
                break;
            page_free = 0;
            go_page(page_step == PageStep::aside ? PageStep::returns : PageStep::settles);
            post([this] {
                take_page();
                page_holds = false;
            });
            break;
        case PageStep::returns:
            if ((page_free && frame >= page_free && SDL_GetTicks() > page_sized + 250) || waited > 3000)
                page->step_aside(false), go_page(PageStep::opens);  // dark already: it stands with the next look
            break;
        case PageStep::settles:
            if ((page_free && frame >= page_free && SDL_GetTicks() > page_sized + 250) || waited > 3000)
                page->lift(), go_page(PageStep::lifts);
            break;
        case PageStep::lifts:
            // The button that closed it is not the game's; but a stick or trigger that never comes to rest keeps the game from its pad for three seconds at most.
            if (page->showing() || (!page_keys_up && waited < 3000))
                break;
            page.reset();  // so that this one is not taken for the next one, which the game thread may open from the next line but one on
            page_holds = false;
            page_mode = false;
            open = false;
            std::printf("overlay: settings page closed\n");
            break;
        }
    }

    std::uint64_t vblank_now() {
        std::lock_guard<std::mutex> lock(q);
        return vblank_frame;
    }

    bool init() {
        if (ready)
            return !failed;
        if (failed)
            return false;
        files = std::make_unique<Utf8FileInterface>();
        system = std::make_unique<OverlaySystem>();
        soft = std::make_unique<SoftRenderer>();
        Rml::SetFileInterface(files.get());
        Rml::SetSystemInterface(system.get());
        Rml::SetRenderInterface(soft.get());
        Rml::Initialise();
        ready = true;
        std::string err;
        if (!load_fonts(ctx.exe_dir, &err)) {
            std::fprintf(stderr, "overlay: %s\n", err.c_str());
            failed = true;
            return false;
        }
        context = Rml::CreateContext("overlay", Rml::Vector2i(1280, 720));
        UiConfig cfg{ctx.settings, ctx.port, ctx.config, ctx.exe_dir, ctx.version};
        UiHost host;
        host.close_panel = [this] { close(); };
        host.exit_game = [this] {
            std::printf("overlay: exit game\n");
            post([] {
                if (dream::host::host_controls().quit)
                    dream::host::host_controls().quit();
            });
        };
        host.open_bindings = [this] {
            std::printf("overlay: opening the binding screen\n");
            close();
            post([] {
                if (dream::host::host_controls().open_bindings)
                    dream::host::host_controls().open_bindings();
            });
        };
        host.applied = [this] {
            post([this] {
                if (ctx.applied)
                    ctx.applied();
            });
        };
        host.bindings_path = [] {
            const auto& hc = dream::host::host_controls();
            return hc.bindings_path ? hc.bindings_path() : std::string();
        };
        host.bindings_changed = [this] {
            post([] {
                if (dream::host::host_controls().reload_bindings)
                    dream::host::host_controls().reload_bindings();
            });
        };
        ui = std::make_unique<MenuUi>(cfg, Mode::InGame, host);
        if (!context || !ui->load(context, &err)) {
            std::fprintf(stderr, "overlay: %s\n", err.c_str());
            failed = true;
            return false;
        }
        hud = std::make_unique<HudEditor>(
            ctx, [this](std::function<void()> f) { post(std::move(f)); }, [this] { close(); });
        if (!hud->load(context, &err)) {
            std::fprintf(stderr, "overlay: %s\n", err.c_str());
            hud.reset();
        }
        return true;
    }

    // The HUD editor (F1 outlines, F2 the list): the menu's page hidden, the editor's shown, over
    // the running game.
    void open_hud(bool list = false) {
        if (!init() || !hud) {
            open = false;
            hud_mode = false;
            return;
        }
        open = true;
        hud_mode = true;
        ui->set_visible(false);
        hud->show(list);
        need_render = true;
        laid_out = DrawMode{};
        std::printf("overlay: HUD editor open\n");
    }

    void open_menu() {
        if (!init()) {
            // No menu to show: Escape still has to end the game somehow.
            open = false;
            post([] {
                if (dream::host::host_controls().quit)
                    dream::host::host_controls().quit();
            });
            return;
        }
        need_render = true;
        laid_out = DrawMode{};
        ui->refresh_pads();
        ui->open_panel();  // the last tab used
        std::printf("overlay: open\n");
    }

    void close() {
        if (hud_mode.exchange(false) && hud) {
            hud->hide();
            if (ui)
                ui->set_visible(true);
        }
        if (!open.exchange(false))
            return;
        std::printf("overlay: closed\n");
    }

    bool map(float wx, float wy, unsigned window_id, float& cx, float& cy) const {
        float d = 1.0f;
        if (SDL_Window* w = SDL_GetWindowFromID(window_id))
            d = SDL_GetWindowPixelDensity(w);
        const float px = wx * d, py = wy * d;
        if (draw_w <= 0 || draw_h <= 0 || fw == 0)
            return false;
        const float fx = (px - draw_x) / draw_w * static_cast<float>(fw);
        const float fy = (py - draw_y) / draw_h * static_cast<float>(fh);
        cx = fx - static_cast<float>(vis_x);
        cy = fy - static_cast<float>(vis_y);
        return true;
    }

    // The panel covers the window 1:1 (the GPU path), so the mouse maps straight through.
    void layout_window(unsigned vw, unsigned vh) {
        fw = vis_w = vw;
        fh = vis_h = vh;
        vis_x = vis_y = 0;
        draw_x = draw_y = 0.0f;
        draw_w = static_cast<float>(vw);
        draw_h = static_cast<float>(vh);
        context->SetDimensions(Rml::Vector2i(static_cast<int>(vw), static_cast<int>(vh)));
        context->SetDensityIndependentPixelRatio(static_cast<float>(vh) / 720.0f);
        if (hud)
            hud->set_window(static_cast<float>(vw), static_cast<float>(vh));
    }

    // The part of the frame the window shows, as the presenter fits it (present.cpp).
    void layout(unsigned w, unsigned h, unsigned vw, unsigned vh) {
        const auto& o = dream::render::vk::present_options();
        const float ia = o.display_aspect > 0.0f ? o.display_aspect
                                                 : static_cast<float>(w) / static_cast<float>(h);
        const float ta = static_cast<float>(vw) / static_cast<float>(std::max(1u, vh));
        float s0 = 1.0f, s1 = 1.0f;
        using Fit = dream::render::vk::PresentOptions::Fit;
        if (o.fit == Fit::Letterbox) {
            if (ta > ia)
                s0 = ia / ta;
            else
                s1 = ta / ia;
        } else if (o.fit == Fit::Crop) {
            if (ta > ia)
                s1 = ta / ia;
            else
                s0 = ia / ta;
        }
        draw_w = static_cast<float>(vw) * s0;
        draw_h = static_cast<float>(vh) * s1;
        draw_x = (static_cast<float>(vw) - draw_w) * 0.5f;
        draw_y = (static_cast<float>(vh) - draw_h) * 0.5f;
        const unsigned nw = std::min(w, static_cast<unsigned>(static_cast<float>(w) / s0 + 0.5f));
        const unsigned nh = std::min(h, static_cast<unsigned>(static_cast<float>(h) / s1 + 0.5f));
        fw = w;
        fh = h;
        vis_w = std::max(1u, nw);
        vis_h = std::max(1u, nh);
        vis_x = (w - vis_w) / 2;
        vis_y = (h - vis_h) / 2;
        context->SetDimensions(Rml::Vector2i(static_cast<int>(vis_w), static_cast<int>(vis_h)));
        context->SetDensityIndependentPixelRatio(static_cast<float>(vis_h) / 720.0f);
        if (hud)  // the context is the visible part of the frame, which is the picture
            hud->set_frame(-static_cast<float>(vis_x), -static_cast<float>(vis_y),
                           static_cast<float>(fw), static_cast<float>(fh));
    }

    // One scripted input every 150 ms: keys and pad buttons go into SDL's queue, so they take the
    // same path as real ones (event pump -> engine poll -> event filter -> on_event).
    void step_script() {
        if (!script_started)
            return;
        const std::uint64_t now = SDL_GetTicks();
        if (script.empty()) {
            if (open.load() && script_done_at && now > script_done_at + 5000) {
                std::printf("overlay: script finished with the menu open; resuming\n");
                script_done_at = 0;
                if (!page_mode.load())
                    close();
                else if (page)
                    page->close();
            }
            return;
        }
        {
            std::lock_guard<std::mutex> lock(q);
            if (now < script_at || shot_pending)
                return;
        }
        const std::string k = script.front();
        script.erase(script.begin());
        script_at = now + 150;
        if (script.empty())
            script_done_at = now;
        const bool showing = ui && open.load();
        if (page_mode.load() && page)
            std::printf("overlay: script %s (settings page, %s)\n", k.c_str(), page->where().c_str());
        else
            std::printf("overlay: script %s (screen %s, focus %s)\n", k.c_str(),
                        showing ? ui->screen_name().c_str() : "-",
                        showing ? ui->focus_id().c_str() : "-");
        if (page_mode.load() && k.rfind("shot:", 0) == 0)
            return;  // the settings page is drawn at the window's size only: --screenshot-at with --screenshot-presented shows it
        if (k.rfind("shot:", 0) == 0) {
            std::lock_guard<std::mutex> lock(q);
            pending_shot = k.substr(5);
            shot_pending = true;
            need_render = true;
            return;
        }
        // select:<id>:<value> -- a dropdown set as if chosen (the HUD editor's F2 list).
        if (k.rfind("select:", 0) == 0) {
            const std::string rest = k.substr(7);
            const auto c = rest.find(':');
            if (c != std::string::npos && showing && hud_mode.load() && hud)
                hud->choose(rest.substr(0, c), rest.substr(c + 1));
            return;
        }
        // point:<x>:<y>, or press:<x>:<y> -- the mouse goes to that place of the settings page's window (in window points of 1280 x 720, scaled to its size); press also clicks there.
        if (k.rfind("point:", 0) == 0 || k.rfind("press:", 0) == 0) {
            float x = 0, y = 0;
            int n = 0, pw = 0, ph = 0;
            SDL_Window** const list = SDL_GetWindows(&n);
            SDL_Window* const win = list && n > 0 ? list[0] : nullptr;
            SDL_free(list);
            if (!win || std::sscanf(k.c_str() + 6, "%f:%f", &x, &y) != 2 || !SDL_GetWindowSize(win, &pw, &ph))
                return;
            SDL_Event e{};
            e.type = SDL_EVENT_MOUSE_MOTION;
            e.motion.windowID = SDL_GetWindowID(win);
            e.motion.x = x / 1280.0f * static_cast<float>(pw), e.motion.y = y / 720.0f * static_cast<float>(ph);
            SDL_PushEvent(&e);
            for (const bool down : {true, false}) {
                if (k[1] != 'r')
                    break;
                e = SDL_Event{};
                e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
                e.button.button = SDL_BUTTON_LEFT;
                e.button.down = down;
                SDL_PushEvent(&e);
            }
            return;
        }
        // click:<id>, or drag:<id>:<dx>:<dy> -- press near the element's top-left corner and
        // move by dx, dy context pixels before releasing.
        const bool drag = k.rfind("drag:", 0) == 0;
        if (k.rfind("click:", 0) == 0 || drag) {
            std::string id = k.substr(drag ? 5 : 6);
            float ddx = 0, ddy = 0;
            if (drag) {
                const auto c1 = id.find(':');
                if (c1 == std::string::npos)
                    return;
                std::sscanf(id.c_str() + c1 + 1, "%f:%f", &ddx, &ddy);
                id.resize(c1);
            }
            Rml::Element* el = !showing ? nullptr
                               : hud_mode.load() && hud ? hud->element(id)
                                                        : ui->element(id);
            if (!el || draw_w <= 0)
                return;
            const Rml::Vector2f pos = el->GetAbsoluteOffset(Rml::BoxArea::Border);
            const Rml::Vector2f size = el->GetBox().GetSize(Rml::BoxArea::Border);
            const float fx = static_cast<float>(vis_x) + pos.x + (drag ? 20.0f : size.x * 0.5f);
            const float fy = static_cast<float>(vis_y) + pos.y + (drag ? 20.0f : size.y * 0.5f);
            SDL_Window* win = SDL_GetKeyboardFocus();
            if (!win) {
                int n = 0;
                SDL_Window** list = SDL_GetWindows(&n);
                if (list && n > 0)
                    win = list[0];
                SDL_free(list);
            }
            const float d = win ? std::max(0.1f, SDL_GetWindowPixelDensity(win)) : 1.0f;
            SDL_Event e{};
            e.type = SDL_EVENT_MOUSE_MOTION;
            e.motion.windowID = win ? SDL_GetWindowID(win) : 0;
            e.motion.x = (draw_x + fx / static_cast<float>(fw) * draw_w) / d;
            e.motion.y = (draw_y + fy / static_cast<float>(fh) * draw_h) / d;
            SDL_PushEvent(&e);
            e = SDL_Event{};
            e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
            e.button.button = SDL_BUTTON_LEFT;
            e.button.down = true;
            SDL_PushEvent(&e);
            if (drag) {
                SDL_Event m{};
                m.type = SDL_EVENT_MOUSE_MOTION;
                m.motion.windowID = win ? SDL_GetWindowID(win) : 0;
                m.motion.x = (draw_x + (fx + ddx) / static_cast<float>(fw) * draw_w) / d;
                m.motion.y = (draw_y + (fy + ddy) / static_cast<float>(fh) * draw_h) / d;
                SDL_PushEvent(&m);
            }
            e.type = SDL_EVENT_MOUSE_BUTTON_UP;
            e.button.down = false;
            SDL_PushEvent(&e);
            return;
        }
        SDL_Event e;
        if (k == "wait")
            return;  // 150 ms of nothing
        if (k.rfind("vpad", 0) == 0) {
            virtual_pad(k.substr(4));
            return;
        }
        if (!MenuUi::script_event(k, e)) {
            std::fprintf(stderr, "overlay: unknown script step %s\n", k.c_str());
            return;
        }
        SDL_PushEvent(&e);
        if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
            e.type = SDL_EVENT_GAMEPAD_BUTTON_UP;
            e.gbutton.down = false;
        } else {
            e.type = SDL_EVENT_KEY_UP;
            e.key.down = false;
        }
        SDL_PushEvent(&e);
    }

    // ---- the settings page, game thread ------------------------------------------------------------
    static std::uint64_t key_id(unsigned scancode) { return 1ull << 48 | scancode; }
    static std::uint64_t pad_id(SDL_JoystickID which, unsigned button) { return static_cast<std::uint64_t>(which) << 8 | button; }
    static std::uint64_t axis_id(SDL_JoystickID which, unsigned axis) { return pad_id(which, 0x80u | axis); }
    static bool pushed(int value) { return value > 12000 || value < -12000; }  // a stick or a trigger away from its rest

    bool open_page() {
        if (open.load() || !ctx.settings || !ctx.port || !ctx.port->settings_tabs)
            return false;
        const std::uint64_t now = SDL_GetTicks();
        if (page_last && now < page_last + kPageApart)
            return false;
        page_last = now;
        // Alt+Enter changes the window without a word to the file: the page shows what is, and a change of another row does not put the window back.
        if (const auto& hc = dream::host::host_controls(); hc.fullscreen && hc.fullscreen() != ctx.settings->get_bool("fullscreen", false))
            ctx.settings->set("fullscreen", hc.fullscreen() ? "true" : "false");
        std::map<std::string, std::string> lines;
        for (const SettingTab& t : ctx.port->settings_tabs())
            for (const SettingRow& r : t.rows) lines[r.key] = ctx.settings->get(r.key);
        page_down.clear();  // what is held down now (the button that opened the page) counts too: its release arrives here
        int n = 0;
        if (const bool* keys = SDL_GetKeyboardState(&n))
            for (int i = 0; i < n; ++i)
                if (keys[i])
                    page_down.insert(key_id(static_cast<unsigned>(i)));
        if (SDL_JoystickID* ids = SDL_GetGamepads(&n)) {
            for (int i = 0; i < n; ++i)
                if (SDL_Gamepad* g = SDL_GetGamepadFromID(ids[i]))
                {
                    for (unsigned b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; ++b)
                        if (SDL_GetGamepadButton(g, static_cast<SDL_GamepadButton>(b)))
                            page_down.insert(pad_id(ids[i], b));
                    for (unsigned a = 0; a < SDL_GAMEPAD_AXIS_COUNT; ++a)
                        if (pushed(SDL_GetGamepadAxis(g, static_cast<SDL_GamepadAxis>(a))))
                            page_down.insert(axis_id(ids[i], a));
                }
            SDL_free(ids);
        }
        page_keys_up = page_down.empty();
        page_puts.clear(), page_resizes = false;
        page_holds = false;
        page_level = 0;
        shown = Image{};
        page_mode = true;
        open = true;  // the game's input stops at once; the darkness follows
        {
            std::lock_guard<std::mutex> lock(q);
            want_page = true;
            page_lines = std::move(lines);
            events.clear();
        }
        cv.notify_one();
        std::printf("overlay: settings page opened\n");
        return true;
    }

    void note_held(const SDL_Event& ev) {
        switch (ev.type) {
        case SDL_EVENT_KEY_DOWN: page_down.insert(key_id(ev.key.scancode)); break;
        case SDL_EVENT_KEY_UP: page_down.erase(key_id(ev.key.scancode)); break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: page_down.insert(pad_id(ev.gbutton.which, ev.gbutton.button)); break;
        case SDL_EVENT_GAMEPAD_BUTTON_UP: page_down.erase(pad_id(ev.gbutton.which, ev.gbutton.button)); break;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION:
            if (pushed(ev.gaxis.value))
                page_down.insert(axis_id(ev.gaxis.which, ev.gaxis.axis));
            else
                page_down.erase(axis_id(ev.gaxis.which, ev.gaxis.axis));
            break;
        case SDL_EVENT_GAMEPAD_REMOVED: page_down.clear(); break;
        default: return;
        }
        page_keys_up = page_down.empty();
    }

    // The picture to lay over the window: the worker's newest, or the darkness alone while there is none of this size (the first one, or a window that has just changed its size): the game's
    // picture never comes through brighter than it is meant to.
    const std::uint32_t* page_window(const DrawMode& mode, bool& changed) {
        changed = take_image(mode);
        const std::size_t size = static_cast<std::size_t>(mode.w) * mode.h;
        if (shown.mode != mode || shown.px.size() != size) {
            shown.px.assign(size, page_level.load() << 24);
            shown.mode = mode;
            shown.w = mode.w;
            shown.h = mode.h;
            shown.x = shown.y = 0;
            changed = true;
        }
        return shown.px.data();
    }

    // ---- game thread -----------------------------------------------------------------------------
    bool on_event(const SDL_Event& ev) {
        // The engine creates the game window; its first event is the earliest point dreamcomp
        // sees it, on the thread that polls it.
        if (!icon_set) {
            if (SDL_Window* w = SDL_GetWindowFromEvent(&ev)) {
                apply_port_icon(w);
                icon_set = true;
            }
        }
        // Tab by itself, where the port has it for the menu; with Alt, Ctrl, Shift or the Windows key it belongs to somebody else (Alt+Tab).
        const bool tab = (port() && port()->menu_on_tab) && ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_TAB && !ev.key.repeat &&
                         !(ev.key.mod & (SDL_KMOD_ALT | SDL_KMOD_CTRL | SDL_KMOD_SHIFT | SDL_KMOD_GUI));
        if (tab && open.load() && !page_mode.load() && !hud_mode.load()) {  // it closes the menu as well, as Escape does in it
            SDL_Event esc = ev;
            esc.key.key = SDLK_ESCAPE;
            esc.key.scancode = SDL_SCANCODE_ESCAPE;
            {
                std::lock_guard<std::mutex> lock(q);
                if (events.size() < 512)
                    events.push_back(esc);
            }
            cv.notify_one();
            return true;
        }
        if (!open.load() && ev.type == SDL_EVENT_KEY_DOWN && (ev.key.key == SDLK_F1 || ev.key.key == SDLK_F2) &&
            !ev.key.repeat) {
            hud_list = ev.key.key == SDLK_F2;
            // F1: the HUD editor (it used to be the engine's binding screen; the Controls tab
            // edits bindings now). Consumed, so the engine never sees it.
            std::printf("overlay: HUD editor opened by %s\n", hud_list.load() ? "F2 (list)" : "F1");
            open = true;
            shown = Image{};
            {
                std::lock_guard<std::mutex> lock(q);
                want_hud = true;
                events.clear();
            }
            cv.notify_one();
            return true;
        }
        if (!open.load()) {
            if (port() && !port()->menu_over_game)
                return false;
            const bool esc = tab || (!(port() && port()->menu_on_tab) && ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_ESCAPE &&
                                     !ev.key.repeat);
            const bool select = ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
                                ev.gbutton.button == SDL_GAMEPAD_BUTTON_BACK;
            if (!esc && !select)
                return false;
            std::printf("overlay: opened by %s\n", tab ? "Tab" : esc ? "Escape" : "a pad's Select/Back");
            open = true;  // the game's input stops at once; the first image follows
            shown = Image{};  // never show the panel as it was when last closed
            {
                std::lock_guard<std::mutex> lock(q);
                want_open = true;
                events.clear();
            }
            cv.notify_one();
            return true;
        }
        if (page_mode.load())
            note_held(ev);
        const bool used = consumed_while_open(ev) || (page_mode.load() && ev.type == SDL_EVENT_KEY_DOWN);
        if (used || ev.type == SDL_EVENT_GAMEPAD_ADDED || ev.type == SDL_EVENT_GAMEPAD_REMOVED) {
            {
                std::lock_guard<std::mutex> lock(q);
                if (events.size() < 512)
                    events.push_back(ev);
            }
            cv.notify_one();
        }
        return used;
    }

    // The newest finished image for `mode`, if it is newer than what `shown` holds.
    bool take_image(const DrawMode& mode) {
        bool notify = false;
        bool got = false;
        {
            std::lock_guard<std::mutex> lock(q);
            if (want != mode) {
                want = mode;
                notify = true;
            }
            if (front.seq != shown.seq && front.mode == mode && !front.px.empty()) {
                shown.px.swap(front.px);
                shown.mode = front.mode;
                shown.w = front.w;
                shown.h = front.h;
                shown.x = front.x;
                shown.y = front.y;
                shown.seq = front.seq;
                page_taken = front.seq;
                got = true;
            }
        }
        if (notify)
            cv.notify_one();
        return got;
    }

    const std::uint32_t* render_window(unsigned vw, unsigned vh, bool& changed) {
        changed = false;
        run_guest_actions();
        if (!open.load() || vw == 0 || vh == 0)
            return nullptr;
        const DrawMode mode{vw, vh, vw, vh, false};
        if (page_mode.load())
            return page_window(mode, changed);
        {
            std::lock_guard<std::mutex> lock(q);
            if (shot_pending)
                return nullptr;  // the screenshot is taken through draw()
        }
        changed = take_image(mode);
        if (shown.mode != mode || shown.px.size() != static_cast<std::size_t>(vw) * vh)
            return nullptr;  // not drawn at this size yet (a resize): nothing this frame
        return shown.px.data();
    }

    void draw(std::uint32_t* px, unsigned w, unsigned h, unsigned vw, unsigned vh) {
        run_guest_actions();
        if (!open.load() || !px || w == 0 || h == 0)
            return;
        const DrawMode mode{w, h, vw, vh, true};
        take_image(mode);
        if (shown.mode != mode || shown.px.empty())
            return;
        composite(px, w, h, shown.px.data(), shown.w, shown.h, shown.x, shown.y);
        std::string shot;
        {
            std::lock_guard<std::mutex> lock(q);
            if (shot_pending) {
                shot = pending_shot;
                shot_pending = false;
                pending_shot.clear();
            }
        }
        if (!shot.empty()) {
            if (dream::render::png::write_file(std::filesystem::u8path(shot), px, w, h))
                std::printf("overlay: wrote %s (%ux%u)\n", shot.c_str(), w, h);
            else
                std::fprintf(stderr, "overlay: cannot write %s\n", shot.c_str());
        }
    }

    void on_vblank(std::uint64_t frame) {
        run_guest_actions();
        {
            std::lock_guard<std::mutex> lock(q);
            vblank_frame = frame;
        }
        if (has_script && frame == script_frame)
            cv.notify_one();
    }
};

Overlay::Overlay(const OverlayContext& ctx) : impl_(new Impl(ctx)) {}
Overlay::~Overlay() { delete impl_; }

bool Overlay::on_event(const void* sdl_event) {
    if (!sdl_event)
        return false;
    return impl_->on_event(*static_cast<const SDL_Event*>(sdl_event));
}
bool Overlay::is_open() const { return impl_->open.load(); }
bool Overlay::open_page() { return impl_->open_page(); }
bool Overlay::holds() const { return impl_->page_holds.load(); }
void Overlay::draw(std::uint32_t* rgba, unsigned w, unsigned h, unsigned view_w, unsigned view_h) {
    impl_->draw(rgba, w, h, view_w, view_h);
}
const std::uint32_t* Overlay::render_window(unsigned view_w, unsigned view_h, bool& changed) {
    return impl_->render_window(view_w, view_h, changed);
}
void Overlay::on_vblank(std::uint64_t frame) { impl_->on_vblank(frame); }
void Overlay::on_paused_tick() { impl_->run_guest_actions(); }

}  // namespace dreamcomp::frontend
