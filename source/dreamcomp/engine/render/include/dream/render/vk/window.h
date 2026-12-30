// SDL3 window and Vulkan swapchain (WP2.3). Presentation only: what to draw comes from the
// renderer, and the probe draws a triangle to prove the stack works on this machine.
#pragma once

#include <chrono>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "dream/render/input.h"
#include "dream/render/vk/context.h"
#include "dream/render/vk/dxgi_present.h"
#include "dream/render/vk/resources.h"
#include "dream/render/vk/soft_light.h"

#include <vulkan/vulkan.h>

struct SDL_Window;
struct SDL_Gamepad;

namespace dream::render::vk {

// The controls a Dreamcast pad offers, as the window sees them. SDL's key codes stop here: the
// launcher maps these onto the Maple controller, so the keyboard layout lives in one place and the
// runtime never learns what a keyboard is.
//
//   arrow keys   d-pad          Z X A S   the A, B, X and Y buttons
//   return       start          Q W       the left and right analogue triggers
//   F12          screenshot     F11       capture everything about this frame
//   F1           the binding screen
//   escape       quit, or back while the binding screen is up
//
// These are the launcher's own keys and are deliberately not bindable. Menu and Back in particular
// are the way out of a layout that no longer works, so they cannot be rebound away.
enum class Control : unsigned {
    Up,
    Down,
    Left,
    Right,
    A,
    B,
    X,
    Y,
    Start,
    LeftTrigger,
    RightTrigger,
    Screenshot,
    Capture,
    ToggleFps,
    Menu,
    Back,
    Count
};

class Window {
public:
    Window() = default;
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    // How finished frames reach the display. FIFO is vsync and is the only mode Vulkan guarantees
    // exists, so it is the default and the fallback. The others matter for measurement: under FIFO
    // the swapchain paces the whole run to the panel, so an unthrottled windowed benchmark reports
    // the refresh rate rather than what the emulator can do.
    enum class PresentMode { Fifo, Mailbox, Immediate };
    // Call before create(). A mode the surface does not offer falls back to FIFO rather than
    // failing: a benchmark flag should not be able to stop the window opening.
    void set_present_mode(PresentMode m) noexcept { wanted_present_ = m; }
    // true (dreamcomp): begin_frame() returns only once the screen has given its image back, instead of leaving that wait to the graphics card. With pictures queued for the
    // screen the card stands still at that wait, and everything handed to it afterwards stands behind it: a picture drawn to be read back then took up to three refreshes.
    bool wait_for_image = false;
    // Where frames go (dreamcomp). Vulkan (Auto, the default): the Vulkan swapchain. Dxgi: on
    // Windows, a DXGI flip-model swapchain (dxgi_present.h) -- about a refresh less latency where
    // the machine finishes every frame in time, falling back to Vulkan when it cannot initialise.
    // Call before create().
    enum class PresentPath { Auto, Vulkan, Dxgi };
    void set_present_path(PresentPath p) noexcept { wanted_path_ = p; }
    // "DXGI flip model (...)" or "Vulkan swapchain", once created.
    std::string present_path() const;
    // Frames are flipped to the display at the vblank after they are presented (the DXGI path),
    // so when within a refresh a frame is presented decides its latency and whether it makes
    // that vblank.
    bool flips() const noexcept { return dxgi_ != nullptr; }
    // Frames allowed to wait for the display on the DXGI path (adapts 1-3); 0 otherwise.
    int flip_queue_depth() const noexcept { return dxgi_ ? dxgi_->queue_depth() : 0; }

    // Opens the window and creates the context, surface and swapchain. False on failure with
    // error() set; a machine with no display is an ordinary failure, not an exception.
    bool create(const char* title, int width, int height, bool want_validation);
    void destroy();

    // Acquires the next image. Returns false when the swapchain needs rebuilding (a resize), in
    // which case the caller should call recreate_swapchain() and try again.
    bool begin_frame(std::uint32_t& image_index, VkCommandBuffer& cmd);
    bool end_frame(std::uint32_t image_index);
    // The next end_frame() hands its picture over at this moment and not before (dreamcomp, 2026-12-29): the drawing goes to the graphics card at once, only the handing over waits, in `wait`. Counts
    // for one picture.
    void present_at(std::chrono::steady_clock::time_point t, void (*wait)(std::chrono::steady_clock::time_point)) noexcept { present_at_ = t, present_wait_ = wait; }
    // With `hand_apart` the calling thread goes on at once: a thread of its own hands the picture over at the moment (the Vulkan path only). Whatever here touches the chain waits for it first.
    // promised(): when the last picture is or was to be handed over. For the log, about the picture BEFORE the last one: when it was handed over, when its drawing had been given away; how many so far.
    bool hand_apart = false;
    std::chrono::steady_clock::time_point promised() const noexcept { return promised_; }
    std::chrono::steady_clock::time_point handed_before() const noexcept { return handed_before_; }
    std::chrono::steady_clock::time_point drawn_before() const noexcept { return drawn_before_; }
    std::uint64_t begun() const noexcept { return begun_; }
    bool recreate_swapchain();

    // True while the user has not closed the window; pumps the event queue and refreshes the
    // control state below.
    bool poll();
    // Borderless fullscreen on the window's display (dreamcomp). Alt+Enter toggles it in poll().
    void set_fullscreen(bool on) noexcept;
    void show() noexcept;  // create() leaves it hidden (dreamcomp)
    bool fullscreen() const noexcept { return fullscreen_; }
    // Refresh rate of the display the window is on, in Hz; 0 when unknown (dreamcomp).
    float refresh_rate() const noexcept;
    // The display's vblank grid (dreamcomp): the time of a recent vblank and the refresh period,
    // on std::chrono::steady_clock. Windows: from the compositor (DWM). False where the platform
    // does not say, and then nothing can be phase-locked to the display.
    bool vblank_grid(std::chrono::steady_clock::time_point& vblank,
                     std::chrono::nanoseconds& period) const noexcept;

    // Held down as of the last poll().
    bool held(Control c) const noexcept;
    // Went down since the previous poll(): for controls that act once rather than hold.
    bool pressed(Control c) const noexcept;

    // Escape closes the window by default. The binding screen turns that off while it is up, so
    // that backing out of a capture is not also the end of the run; Control::Back still reports
    // the press either way.
    void set_escape_quits(bool yes) noexcept { escape_quits_ = yes; }
    bool escape_quits() const noexcept { return escape_quits_; }

    // Host overlays (dreamcomp). `event_filter`, when set, sees every SDL_Event first (passed as
    // `const SDL_Event*`); returning true consumes it, so poll() does nothing else with it. The
    // keyboard and pad *state* the game reads is unaffected: the caller pauses the guest instead.
    std::function<bool(const void* sdl_event)> event_filter;
    // dreamcomp: while this is set, F6 (key 0) to F9 (key 3) belong to the host (runtime/boot/pause_keys.h, save_state.h). Nobody else sees them, and the game never
    // gets them, whatever a bindings file says. `repeat`: the keyboard sends the key again because it is held down.
    std::function<void(int key, bool down, bool repeat)> host_key;
    // Asked at each key event: do the further keys go to host_key now, too? F5 (4), F3 (5), the digits 0 to 9 above the letters (10 to 19) and the same with Shift
    // (20 to 29), F2 (7, held), F4 (8) and Shift with F4 (9). Never one that the player's own layout uses, and none with Ctrl, Alt or the Windows key held.
    std::function<bool()> host_keys_more;
    // Whether a pad's Back/Select button counts as Control::Menu (the binding screen). An overlay
    // that takes that button for itself turns this off; F1 still opens the binding screen.
    void set_pad_menu_button(bool yes) noexcept { pad_menu_button_ = yes; }
    // While set, the guest pad reads as released (pad_held/pad_pressed false, pad_value 0) for
    // every player: an overlay that owns the keyboard and pads keeps the game running without
    // the game also acting on its input.
    void set_game_input_blocked(bool yes) noexcept { game_input_blocked_ = yes; }
    bool game_input_blocked() const noexcept { return game_input_blocked_; }
    // Threaded mode (dreamcomp): the thread that created the window pumps SDL with
    // pump_events() while another thread runs the guest and calls poll(), which then works
    // through what was pumped instead of reading SDL itself. The OS's move and resize loops block
    // only the pumping thread, so the game keeps running while the window is dragged.
    void set_threaded(bool yes) noexcept { threaded_ = yes; }
    // The pumping thread: waits up to `timeout_ms` for events and queues them for poll().
    void pump_events(int timeout_ms);
    // Ends the run at the next poll(), as closing the window would.
    void request_close() noexcept { running_ = false; }
    // Takes back a close for now (dreamcomp): the run goes on until the caller lets it end.
    void keep_open() noexcept { running_ = true; }
    // The window's size in pixels (0 x 0 before create()).
    void pixel_size(int& w, int& h) const noexcept;

    // --- the guest pad, through the player's bindings ------------------------------------------
    //
    // Control above is the launcher's own fixed keys (screenshot, capture, the menu). PadControl is
    // what the player binds, and the two are separate so that rebinding the game's buttons can
    // never take the menu key away and leave no way back.

    // Resolves the portable names in `b` to SDL codes once, here, rather than per frame.
    void set_bindings(const Bindings& b);
    const Bindings& bindings() const noexcept { return bindings_; }
    // dreamcomp, 2026-12-24; both from any thread, and neither is ever written to the bindings file.
    // The dead zone of a stick that stands for the d-pad, percent of its travel, instead of the bindings' one number for all axes;
    // `at_least`: the larger of the two. -1: the bindings' number, as before.
    void set_dpad_stick_deadzone(int percent, bool at_least) noexcept {
        dpad_stick_deadzone_.store(percent < 0 ? -1 : std::min(percent, 90) + (at_least ? 1000 : 0));
    }
    // While on, and if the bindings have a stick stand for the d-pad: the sticks and the d-pad as on the console's own pad (left stick =
    // the analogue stick, d-pad = d-pad, the default dead zone). The other controls keep the player's bindings.
    void set_console_sticks(bool on) noexcept { console_sticks_.store(on); }
    // A stick that is the console's analogue stick, for a part of a game that wants it as the console's own was (2026-12-26). Rest is `dead`
    // percent of the way, by distance from the centre, so that a direction does not snap to an axis. From that edge the value grows straight to the
    // console's full value at `full` percent. For a game that uses only a part of the console's range left and right: there it grows from `from` to
    // `to` instead (of 255 for the full value) and is the full value from `full` on. dead < 0: off, the bindings' dead zone on each axis.
    void set_stick_shape(int dead, int full, int from, int to) noexcept {
        const auto byte = [](int v, int most) { return static_cast<std::uint32_t>(std::clamp(v, 0, most)); };
        stick_shape_.store(dead < 0 || full <= dead ? 0u : 0x80000000u | byte(dead, 90) << 24 | byte(full, 100) << 16 | byte(from, 255) << 8 | byte(to, 255));
    }
    // Testing (dreamcomp): a pad that is not there. The first call attaches a virtual gamepad, and the window then reads no other one, so
    // everything from the raw stick values on is as with a real pad. Sticks in percent (left x, y, right x, y), triggers 0 to 100.
    struct TestPad {
        float axis[6] = {};
        std::uint32_t buttons = 0;  // one bit for each SDL_GamepadButton
    };
    void set_test_pad(const TestPad& state);
    static int test_pad_button(const char* name);  // SDL's name of a button; -1: there is none

    // Players (dreamcomp): player 0 is the keyboard plus the first pad; pad N drives player N,
    // in connection order. The one-argument forms are player 0.
    static constexpr unsigned kMaxPlayers = 4;
    unsigned players() const noexcept {
        return pads_.empty() ? 1u : static_cast<unsigned>(std::min<std::size_t>(pads_.size(), kMaxPlayers));
    }
    bool pad_held(unsigned player, PadControl c) const noexcept;
    float pad_value(unsigned player, PadControl c) const noexcept;
    // Rumble on the pad driving `player`, strength 0..1 scaled by rumble_scale, for `ms`
    // milliseconds (0 stops). No-op without a pad or rumble motor.
    void rumble(unsigned player, float strength, unsigned ms) noexcept;
    float rumble_scale = 1.0f;

    bool pad_held(PadControl c) const noexcept;
    bool pad_pressed(PadControl c) const noexcept;
    // 0 to 1. A digital source reads 1 while held, except that a trigger with the ramp enabled
    // rises over about 150 ms, because a keyboard accelerator that is only ever fully down or
    // fully up is most of why a driving game needs a pad.
    float pad_value(PadControl c) const noexcept;

    // "KEYBOARD" first, then one row per connected pad. Rebuilt on hot-plug.
    const std::vector<std::string>& devices() const noexcept { return devices_; }
    bool gamepad_connected() const noexcept { return !pads_.empty(); }

    // Rebinding: the next physical input becomes a Binding rather than reaching the game. Escape
    // cancels. While capturing, pad_held() reports nothing, so the key being bound cannot also be
    // played.
    void begin_capture() noexcept;
    void cancel_capture() noexcept;
    bool capturing() const noexcept { return capturing_; }
    // True once, on the poll that captured something. `cancelled` distinguishes escape from a
    // binding, because those mean different things to the caller.
    bool take_capture(Binding& out, bool& cancelled) noexcept;

    // Copies the last presented image into `out` as 8-bit RGB rows, top to bottom. For
    // screenshots and for tests that want to look at what was drawn.
    bool read_pixels(std::vector<std::uint8_t>& out, std::uint32_t& width, std::uint32_t& height);

    Context& context() noexcept { return ctx_; }
    // While the limit of light holds (soften) a picture is drawn into another target first, with a pass that fits everything made for this one.
    VkRenderPass render_pass() const noexcept { return soft_now_ ? soft_light_.render_pass() : render_pass_; }
    VkFramebuffer framebuffer(std::uint32_t i) const noexcept { return soft_now_ ? soft_light_.framebuffer() : framebuffers_[i]; }
    // The limit of light (soft_light.h) for the next picture and all after it: `most` of full white in one picture, 0 = none. `afresh`: the next picture is taken as it is.
    void soften(float most, bool afresh) noexcept { soft_most_ = most, soft_afresh_ = afresh || soft_afresh_; }
    // Did the last picture go through it? False as well when the card can not do it.
    bool softened() const noexcept { return soft_shown_; }
    VkExtent2D extent() const noexcept { return extent_; }
    const std::string& error() const noexcept { return error_; }

private:
    bool create_swapchain();
    bool create_vulkan_swapchain(std::uint32_t& count);
    bool create_targets(std::uint32_t count);
    void destroy_swapchain();

    SDL_Window* window_ = nullptr;
    Context ctx_;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat format_ = VK_FORMAT_UNDEFINED;
    VkExtent2D extent_{};
    std::vector<VkImage> images_;
    std::vector<VkImageView> views_;
    std::vector<VkFramebuffer> framebuffers_;
    VkRenderPass render_pass_ = VK_NULL_HANDLE;
    AttachmentImage depth_;
    VkFormat depth_format_ = VK_FORMAT_UNDEFINED;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> cmds_;
    std::vector<VkFence> fences_;
    std::vector<VkSemaphore> acquired_, rendered_;
    VkFence image_free_ = VK_NULL_HANDLE;  // for wait_for_image
    std::uint32_t frame_ = 0;
    std::uint32_t last_presented_ = 0;
    HostBuffer read_staging_;  // read_pixels()
    bool held_[static_cast<unsigned>(Control::Count)]{};
    bool pressed_[static_cast<unsigned>(Control::Count)]{};
    bool running_ = true;
    bool threaded_ = false;
    struct EventQueue;
    std::shared_ptr<EventQueue> queue_;  // events pumped for poll() in threaded mode
    bool fullscreen_ = false;
    std::string error_;

    // One binding resolved to the codes SDL actually compares against.
    struct Resolved {
        BindSource source = BindSource::None;
        int code = 0;
        int sign = 1;
    };
    Bindings bindings_;
    Resolved key_[kBindingSlots][kPadControlCount]{};
    Resolved gpad_[kBindingSlots][kPadControlCount]{};
    Resolved gpad_console_[kBindingSlots][kPadControlCount]{};  // set_console_sticks
    bool stick_is_dpad_ = false;                                // a d-pad direction is bound to a stick
    std::atomic<int> dpad_stick_deadzone_{-1};
    std::atomic<bool> console_sticks_{false};
    std::atomic<std::uint32_t> stick_shape_{0};  // set_stick_shape: 0 off, else 1 bit, dead 7, full 8, from 8, to 8
    StickDpad stick_dpad_[kMaxPlayers][2];  // left and right stick
    bool pad_held_[kMaxPlayers][kPadControlCount]{};
    bool pad_pressed_[kMaxPlayers][kPadControlCount]{};
    float pad_value_[kMaxPlayers][kPadControlCount]{};
    // How long each trigger has been held, for the ramp. In poll ticks rather than seconds, scaled
    // by the measured frame interval, so a fast host does not ramp faster than a slow one.
    float ramp_[kMaxPlayers][kPadControlCount]{};
    std::uint64_t last_poll_ns_ = 0;

    std::vector<SDL_Gamepad*> pads_;
    std::uint32_t test_pad_ = 0;  // SDL_JoystickID of the test pad
    int host_key_of(int scancode, unsigned mod) const;  // the number host_key gets for it, or -1
    std::vector<std::string> devices_;
    void refresh_devices();
    VkPresentModeKHR choose_present_mode() const;

    bool capturing_ = false, captured_ = false, capture_cancelled_ = false;
    bool escape_quits_ = true;
    bool pad_menu_button_ = true;
    bool game_input_blocked_ = false;
    PresentMode wanted_present_ = PresentMode::Fifo;
    std::chrono::steady_clock::time_point present_at_{}, handed_{}, drawn_{}, promised_{}, handed_before_{}, drawn_before_{};  // present_at()
    std::uint64_t begun_ = 0;
    void (*present_wait_)(std::chrono::steady_clock::time_point) = nullptr;
    void hand_over_now();
    VkResult queue_present(std::uint32_t image_index);
    struct Handing;  // hand_apart
    std::shared_ptr<Handing> handing_;
    void hand_loop();
    bool settle();  // until the last picture is handed over; false: the chain did not fit the window any more
    SoftLight soft_light_;  // soften()
    float soft_most_ = 0.0f;
    bool soft_afresh_ = true, soft_now_ = false, soft_shown_ = false;
    PresentPath wanted_path_ = PresentPath::Auto;
    std::unique_ptr<DxgiPresenter> dxgi_;  // set when presenting through DXGI (dreamcomp)
    std::uint32_t dxgi_presents_ = 0;      // DXGI presents so far, for the start-up rebuild (dreamcomp)
    bool dxgi_rebuilt_ = false;
    Binding capture_{};
};

// Where a player's bindings are kept when nothing else is asked for: the host's own per-user
// settings directory, so one layout follows them across every title rather than being written
// beside whichever game happened to be running. Empty when SDL cannot name such a place, which the
// caller should treat as "do not persist" rather than as a failure.
std::string default_bindings_path();

}  // namespace dream::render::vk
