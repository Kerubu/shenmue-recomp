// Generic launcher (WP2.6 acceptance, WP3.1): boots a translated title on the runtime without any
// graphics and reports what it did. Each game target compiles this file together with its emitted
// units; the per-game TOML says what to load.
//
//   <game>_boot --config games/crazytaxi/crazytaxi.toml [--stop-on-ta] [--max-frames N]
//               [--max-seconds S] [--report FILE]
//
// Exit code 0 when the run reached the requested stop (the first TA FIFO write with --stop-on-ta,
// otherwise the frame or time limit), 1 on a fault, 2 on a setup error.
#include <algorithm>
#include <map>
#include <array>
#include <atomic>
#include <bit>
#include <functional>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#if defined(__APPLE__) || defined(__linux__)
#include <execinfo.h>
#endif
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "between_check.h"
#include "flash_check.h"
#include "flash_same.h"
#include "flash_net.h"
#include "flash_sweep.h"
#include "mix_pictures.h"
#include "flash_try.h"
#include "flash_wide.h"
#include "pause_keys.h"
#include "capture.h"
#include "displays.h"
#include "dream/runtime/aica/aica.h"
#include "dream/runtime/aica/rtc.h"
#include "dream/runtime/gdrom/disc.h"
#include "dream/runtime/gdrom/mod_disc.h"
#include "dream/runtime/sha1.h"
#include "dream/runtime/fast_wait.h"
#include "dream/runtime/host_ext.h"
#include "dream/runtime/quick_key.h"
#include "dream/runtime/hle/bios.h"
#include "dream/runtime/holly/g2dma.h"
#include "dream/runtime/modem/modem.h"
#include "dream/runtime/holly/sysblock.h"
#include "dream/runtime/maple/maple.h"
#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/pvr/core.h"
#include "dream/runtime/sh4/abi.h"
#include "dream/runtime/sh4/dmac.h"
#include "dream/runtime/sh4/ops.h"
#include "dream/runtime/system.h"
#ifdef DREAM_DEV_INTERPRETER
#include "save_state.h"

#include "dream/runtime/devinterp/interpreter.h"
#include "dream/runtime/devinterp/replay.h"
#endif
#include "dream/translator/config/game_config.h"
#ifdef DREAM_WITH_AUDIO
#include "dream/audio/sink.h"
#endif
#ifdef DREAM_WITH_RENDERER
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

#include "dream/render/background.h"
#include "dream/render/display_list.h"
#include "dream/render/framebuffer.h"
#include "dream/render/interpolate.h"
#include "dream/render/input_menu.h"
#include "dream/render/overlay.h"
#include "dream/render/vk/offscreen.h"
#include "dream/render/vk/present.h"
#include "dream/render/vk/renderer.h"
#include "dream/render/vk/window.h"
#endif

void precise_sleep_until(std::chrono::steady_clock::time_point t);  // defined at the end
// To a moment as exactly as this PC can (dreamcomp, 2026-12-29): the timer for most of the way, the last half a millisecond awake, since the timer wakes some tenths of one late.
static void exact_sleep_until(std::chrono::steady_clock::time_point t) {
    if (const auto early = t - std::chrono::microseconds(500); early > std::chrono::steady_clock::now()) precise_sleep_until(early);
    while (std::chrono::steady_clock::now() < t) {}
}

namespace {

struct StopRun {
    const char* why;
};
// dreamcomp: host_controls().reboot() sets this; the watchdog tick then stops the run with
// StopRun{"reboot"} and run_title() starts the console again (see reboot_console there).
std::atomic<bool> g_reboot_requested{false};

// The guest program counter in the context is only refreshed where the emitted code checks for an
// interrupt, so it names the last such point and not the instruction that faulted. The host stack
// does name it: every guest function is a real C++ function called `fn_<address>`, so walking the
// host stack and keeping those frames gives the guest call chain exactly, innermost first. Cheap,
// and it needs nothing tracked while the run is going well.
void print_guest_backtrace() {
#if defined(__APPLE__) || defined(__linux__)
    void* frames[64];
    const int n = ::backtrace(frames, 64);
    char** names = ::backtrace_symbols(frames, n);
    if (!names)
        return;
    std::fprintf(stderr, "  guest call chain (innermost first):\n");
    unsigned shown = 0;
    for (int i = 0; i < n && shown < 12; ++i) {
        // Keep the emitted guest functions and drop the runtime's own frames, which are the same
        // half-dozen every time and say nothing about the title.
        const char* fn = std::strstr(names[i], "fn_0c");
        if (!fn)
            fn = std::strstr(names[i], "fn_8c");
        if (!fn)
            continue;
        char addr[16] = {};
        std::snprintf(addr, sizeof addr, "%.11s", fn);
        std::fprintf(stderr, "    %s\n", addr);
        ++shown;
    }
    if (shown == 0)
        std::fprintf(stderr,
                     "    (no emitted frames on the stack; the fault is in the runtime "
                     "or in interpreted code)\n");
    std::free(names);
#else
    std::fprintf(stderr, "  guest call chain: not available on this platform\n");
#endif
}

#ifdef DREAM_WITH_RENDERER
// The windowed mode (WP2.3 step 6). Nothing here is constructed without --window, so the default
// run stays exactly as headless as it was, which is what CI builds and what the emitter's
// differential tests use.
//
// The guest still nominates what is shown: at vertical blank the address in FB_R_SOF1 decides.
// What differs is where those pixels are read from.
//
//   the guest displays a buffer we rendered    the rendered image is shown directly, at whatever
//                                              resolution --scale asked for
//   the guest displays anything else           that buffer is decoded out of video memory, which
//                                              is how a title's own pixel writes appear
//
// What it deliberately does *not* do by default is write the rendered frame back into video
// memory. That is exact, and it is what a render to texture needs, but on Crazy Taxi the write
// lands on top of texture data the title has in the same memory and erases its logo. Until the
// written region can be worked out precisely enough to be safe, --framebuffer-writeback turns it
// on and the default leaves video memory alone. Flycast reaches the same conclusion from the other
// direction: its framebuffer emulation is off unless a title needs it.
// CPU cycles the game thread used, set when the title's run ends (dreamcomp; report line).
static std::uint64_t g_game_thread_cycles = 0;

// Display sync (dreamcomp, --sync-display): when the display refreshes within 0.5 % of the guest's
// frame rate, the pacing clock runs at the display's rate instead of the guest's. A 59.94 Hz game
// on a 60 Hz panel otherwise falls one frame behind every 16.7 s and the panel shows a frame twice.
// The rate is aimed 0.01 % under the display's, so the swapchain queue stays drained (the lowest
// latency) and the panel repeats one frame about every 2.8 minutes instead. The game runs 0.1 %
// fast (60 for 59.94); the audio sink's rate control absorbs it. Only the rate is matched, not
// the phase: on Intel's Windows Vulkan driver (a compositor copy) presenting at a chosen point
// before vblank changed neither latency nor smoothness (docs/PACING.md in dreamcomp).
struct DisplaySync {
    bool enabled = false;
    double guest_frame_s = 0;  // average guest frame length, from cycles per vblank
    std::uint64_t last_cycles = 0;
    double display_hz = 0, factor = 1.0;
    std::uint64_t locked = 0, unlocked = 0;
    // Recent guest frame lengths in host time (pads read -> next vblank), for the report.
    std::vector<float> emu_ms;
    // Phase lock (dreamcomp), where frames are flipped (Window::flips(), the DXGI path): each
    // frame starts so that even a slow one is presented `margin` before its vblank. The start is
    // `budget` (the slowest frame of the last second plus `pad`) before that point, so the pads
    // are still read just before the guest runs, and a typical frame lands a few ms before the
    // vblank instead of straddling it. Without it, presents drifted across vblanks with the
    // emulation time and the panel dropped one frame and repeated another (181 in a minute).
    std::chrono::nanoseconds margin{3'000'000};  // DREAM_SYNC_MARGIN_MS
    std::chrono::nanoseconds pad{1'000'000};     // DREAM_SYNC_PAD_MS
    std::chrono::steady_clock::time_point target{};  // the vblank the frame being run aims at
    std::uint64_t phase_locked = 0, late = 0, reanchored = 0;
    std::vector<float> aim_ms;  // present time against target - margin
    std::chrono::nanoseconds budget(std::chrono::nanoseconds period) const {
        const std::size_t n = emu_ms.size(), from = n > 60 ? n - 60 : 0;
        float worst = 10.0f;
        if (n > from)
            worst = *std::max_element(emu_ms.begin() + static_cast<std::ptrdiff_t>(from), emu_ms.end());
        const auto b = std::chrono::nanoseconds(static_cast<long long>(worst * 1e6)) + pad;
        return std::min(b, period - margin - std::chrono::nanoseconds(1'000'000));
    }
    double note_guest_frame(std::uint64_t cycles) {
        double s = 0;
        if (last_cycles && cycles > last_cycles) {
            s = static_cast<double>(cycles - last_cycles) / 200e6;
            guest_frame_s = guest_frame_s == 0 ? s : guest_frame_s * 0.95 + s * 0.05;
        }
        last_cycles = cycles;
        return s;
    }
    void report() const {
        if (enabled)
            std::printf("display sync: %llu frames at the display's rate (%.3f Hz display, guest "
                        "%.3f Hz, clock x%.5f), %llu at the guest's\n",
                        static_cast<unsigned long long>(locked), display_hz,
                        guest_frame_s > 0 ? 1.0 / guest_frame_s : 0.0, factor,
                        static_cast<unsigned long long>(unlocked));
        if (phase_locked) {
            std::printf("display sync: %llu frames phase-locked (margin %.1f ms), %llu presented after "
                        "their aim by more than the margin, %llu re-aimed",
                        static_cast<unsigned long long>(phase_locked),
                        static_cast<double>(margin.count()) * 1e-6, static_cast<unsigned long long>(late),
                        static_cast<unsigned long long>(reanchored));
            if (aim_ms.size() >= 10) {
                std::vector<float> v = aim_ms;
                std::sort(v.begin(), v.end());
                std::printf("; present vs aim p5 %.2f p50 %.2f p95 %.2f max %.1f ms",
                            static_cast<double>(v[v.size() / 20]), static_cast<double>(v[v.size() / 2]),
                            static_cast<double>(v[v.size() * 19 / 20]), static_cast<double>(v.back()));
            }
            std::printf("\n");
        }
        if (emu_ms.size() >= 10) {
            std::vector<float> v = emu_ms;
            std::sort(v.begin(), v.end());
            std::printf("pacing: host time per guest frame (pads read -> vblank) p50 %.2f p90 %.2f "
                        "p99 %.2f max %.1f ms\n",
                        static_cast<double>(v[v.size() / 2]), static_cast<double>(v[v.size() * 9 / 10]),
                        static_cast<double>(v[v.size() * 99 / 100]), static_cast<double>(v.back()));
        }
    }
};

// Frame pacing as the player sees it (dreamcomp): the wall-clock interval between successive
// vblanks of a real-time run, and how far the pacing sleep overshot. Printed as the `pacing:`
// report line; a stutter shows up as late frames long before it shows in the average speed.
}  // namespace
// Gives the running thread a name that a debugger or a profiler shows (dreamcomp). Defined at the end of this file, with <windows.h>.
void dreamcomp_name_this_thread(const wchar_t* name);
namespace {

// One more thread for work whose result is wanted a little later (dreamcomp). Pieces are done one after the other, in the order they were given.
class Helper {
public:
    Helper() = default;
    Helper(const Helper&) = delete;
    Helper& operator=(const Helper&) = delete;
    ~Helper() {
        if (!thread_.joinable()) return;
        {
            const std::lock_guard lock(mutex_);
            stop_ = true;
        }
        more_.notify_one();
        thread_.join();
    }
    void start(std::function<void()> piece) {
        if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
        {
            const std::lock_guard lock(mutex_);
            pieces_.push_back(std::move(piece));
            ++open_;
        }
        more_.notify_one();
    }
    void wait() {
        if (!thread_.joinable()) return;
        std::unique_lock lock(mutex_);
        none_.wait(lock, [this] { return open_ == 0; });
    }
    bool idle() {
        const std::lock_guard lock(mutex_);
        return open_ == 0;
    }

private:
    void run() {
        dreamcomp_name_this_thread(L"safety check");
        std::unique_lock lock(mutex_);
        for (;;) {
            more_.wait(lock, [this] { return stop_ || !pieces_.empty(); });
            if (pieces_.empty()) return;
            const std::function<void()> piece = std::move(pieces_.front());
            pieces_.pop_front();
            lock.unlock();
            piece();
            lock.lock();
            if (--open_ == 0) none_.notify_all();
        }
    }
    std::mutex mutex_;
    std::condition_variable more_, none_;
    std::deque<std::function<void()>> pieces_;
    unsigned open_ = 0;
    bool stop_ = false;
    std::thread thread_;
};

// Even showing (dreamcomp, 2026-12-25; HostControls::even_pictures). A port that works out a picture between two of the game's does that work right after the game's picture was drawn, and every picture
// went to the window at the end of its vblank period: after 14 to 20 ms of work in one period and 4 to 8 in the next, so 8 and 25 ms apart instead of 16.7. A screen with more than 60 pictures a second
// shows that. Now each is shown at its moment inside the period, the same one after the clock's due time every time, out of whatever is going on then: the game's own code (Spg::on_any_line), a run on the
// side (System::on_side_tick), the port's own work (HostControls::show_tick). Nothing waits for the moment. It is when nearly all of the last pictures could have been shown, and moves slowly, so that it
// never shows itself. The work may run over into the next period without making a picture late. Nothing the game sees changes: it runs its vblanks from the same due times as before.
struct EvenShow {
    static constexpr std::size_t kKept = 240;            // pictures looked back at
    static constexpr float kMost = 12.0f;                // ms: the latest moment (what is needed and ahead())
    static constexpr float kUp = 0.25f, kDown = 0.02f;   // ms the moment moves in one vblank
    std::array<float, kKept> work{};
    std::size_t seen = 0;
    float hold = 0;
    std::uint64_t waited = 0, late = 0;
    double waited_ms = 0;
    float latest = 0;
    // The period that runs now: its due time (none: pictures are shown as they come), the vblank that ends it, whether a picture between two of the game's waits for its moment in it.
    std::chrono::steady_clock::time_point due{};
    std::uint64_t vblank = 0;
    bool waits = false, own = false;  // a picture waits for its moment; it is the game's own
    std::uint64_t shown = 0, shown_render = 0;  // the last vblank whose picture was shown at its moment, and the last render then
    bool closed = false;                        // the window was closed at that
    // The game's picture is shown before the vblank that would show it. What that vblank shows is known then: the game names the picture to be shown in the same interrupt in which it has the next one
    // drawn. The vblank looks whether it was right.
    std::uint64_t guess = 0, guess_render = 0, right = 0, wrong = 0;
    // A vblank has one picture. Should another one be drawn after one was shown at its moment (dreamcomp, 2026-12-27; `twice` counts them), the first would stand for a part of a vblank only: nothing is shown early for
    // kRest then, the pictures come at the vblanks, as they do without all this. `passed`: renders into texture memory that were drawn nowhere (Live::render).
    static constexpr std::chrono::seconds kRest{10};
    std::uint64_t passed = 0, twice = 0;
    std::chrono::steady_clock::time_point rest{};
    using Clock = std::chrono::steady_clock;
    // ON THE SCREEN'S GRID (dreamcomp, 2026-12-29). A screen of 120, 180, 240 Hz … shows 2, 3, 4 pictures for each one of the game's. Handed over at a moment that only follows the game's clock, a picture of
    // ours stands that many of them, but wherever the moment comes near the edge between two of the screen's it wobbles around it, and some stand one fewer or one more. So the clock runs at the screen's
    // rate (DisplaySync::factor), and each picture is handed over in the middle of one of the screen's, always the same number after the last one: `grid`, none = as before. The work decides how late the
    // moment has to stand after the clock (`hold`), as before; it is the clock that is moved for it, a little in each vblank (what on_grid() gives back), never the pictures.
    static constexpr double kLead = 0.25, kLag = 0.05;  // ms the clock moves in one vblank at the most, to earlier and to later
    Clock::time_point grid{};
    std::uint64_t on = 0, aimed = 0;  // vblanks on the grid; how often it was begun afresh
    // A SCREEN THAT FOLLOWS OUR PICTURES (dreamcomp, 2026-12-30). With a variable refresh rate the screen has no grid of its own: it shows a picture when it is handed over, and what Windows tells as its last
    // vblank is our own last moment and a bit. The middle of "its" picture then always lies on the same side of ours: the grid is pulled that way in every vblank, for ever, and the clock with it, at most
    // 1.6 % too fast (0.7 % was seen). The sound can be stretched by 0.5 %, so pieces of it were thrown away. A screen with a grid of its own is met after half of one of its pictures at the most, and then
    // hardly anything is left to pull. So all the pulls of the last kLook vblanks together may not be more than one of the screen's pictures. If they are, the screen has no grid, and ours is one of the game's
    // vblanks after the other (on_own_grid): such a screen shows every picture when it is handed over, so what is even there is even on the screen. DREAM_TEST_SCREEN_OLD=1: the grid is never given up (testing).
    static constexpr std::size_t kLook = 600;
    std::array<float, kLook> pulled{};  // ms, to later
    std::size_t pulls = 0;
    double pull = 0;         // of the last kLook vblanks together
    std::uint64_t kind = 0;  // the window and the screen the pulls are of
    bool alone = false;      // the screen's grid is left alone
    std::uint64_t gave_up = 0, own_on = 0;  // how often it was given up; vblanks on our own
    // Once given up, the grid stays given up until the window goes into or out of full screen or the screen's rate changes. Once at most it is taken up again, and only when the screen has proven that it has one:
    // the vblanks it tells stood on one raster for a whole minute, whole numbers of its pictures apart (to a twentieth of one), and ran away from that by no more than an error of its told rate makes (3 pictures in
    // a minute are 0.02 %; one of the game's vblanks is 0.09 % more than a whole number of them, so a screen that shows ours as they come has run away by 13). For half a day it was enough that our moments had stood
    // in every quarter of its picture within ten seconds. But the system may tell vblanks that go on evenly by themselves from the last one it has seen, and jump whenever it sees one again: a screen that followed us
    // was taken for one with a grid every ten seconds, and the pulls came back until they were noticed again.
    static constexpr unsigned kProof = 3600;
    Clock::time_point told{};           // the vblank told last
    unsigned proof = 0;                 // vblanks since the proof began
    double strays = 0;                  // how far the told ones ran away from the raster since then, in the screen's pictures
    bool back = false;                  // it was taken up again
    std::uint64_t jumps = 0, calm = 0, calmest = 0, again = 0;  // told ones beside the raster of the one before; vblanks since the last of them, and the most there were; how often the grid was taken up again
    void no_pulls() { pulled = {}, pulls = 0, pull = 0, proof = 0, strays = 0; }
    // Asked once in a vblank, before on_grid(): is there a grid to follow? `now`: another number whenever the window goes into or out of full screen or the screen's rate changes.
    bool has_grid(std::uint64_t now, Clock::time_point vb, std::chrono::nanoseconds beat) {
        if (now != kind) kind = now, alone = back = false, told = {}, no_pulls();
        const double k = told.time_since_epoch().count() ? static_cast<double>((vb - told).count()) / static_cast<double>(beat.count()) : 0.0, off = k - std::round(k);
        const bool known = std::abs(k) < 120.0, jumped = known && std::abs(off) > 0.05;  // not asked for half a second and more (an overlay stood open): nothing is said about that time
        told = vb;
        jumps += jumped, calm = jumped ? 0 : calm + 1, calmest = std::max(calmest, calm);
        if (!alone) return true;
        strays += off;
        if (!known || jumped || std::abs(strays) > 3.0) proof = 0, strays = 0;
        if (back || ++proof < kProof) return false;
        alone = false, back = true, ++again;
        no_pulls();
        return true;
    }
    // One of the game's vblanks after the last, whatever the screen says. The clock is moved for it as on_grid() does.
    Clock::duration on_own_grid(Clock::time_point clock, Clock::duration vblank) {
        const auto wanted = clock + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<float, std::milli>(hold));
        const auto follows = grid + vblank;
        const bool goes_on = grid.time_since_epoch().count() && std::chrono::abs(follows - wanted) < std::chrono::microseconds(2500);
        if (!goes_on) ++aimed;
        grid = goes_on ? follows : wanted;
        ++own_on;
        return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(std::clamp(std::chrono::duration<double, std::milli>(grid - wanted).count(), -kLead, kLag)));
    }
    // How long before its moment a picture has to be begun to be drawn into the window, at the latest. A screen with a grid shows a picture that comes a little behind its moment at the same time all the same.
    double ahead() const { return alone ? 1.5 : 0.5; }  // ms
    void note_pull(double ms, double picture) {
        const float v = static_cast<float>(ms);
        pull += static_cast<double>(v) - static_cast<double>(std::exchange(pulled[pulls++ % kLook], v));
        static const bool old = [] { const char* e = std::getenv("DREAM_TEST_SCREEN_OLD"); return e && *e == '1'; }();
        if (std::abs(pull) <= picture || old) return;
        if (++gave_up <= 5)
            std::fprintf(stderr, "even showing: the screen follows our pictures (pulled by %.1f ms within %llu vblanks): the game's own clock counts\n", pull, static_cast<unsigned long long>(std::min(pulls, kLook)));
        alone = true;
        no_pulls();
    }
    Clock::time_point at() const { return grid.time_since_epoch().count() ? grid : due + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<float, std::milli>(hold)); }
    // The clock's next time, a vblank of the screen (any), how long one of its pictures stands, how many there are for one of the game's. What the clock's time is to be moved by.
    Clock::duration on_grid(Clock::time_point clock, Clock::time_point vb, std::chrono::nanoseconds beat, int many) {
        const auto wanted = clock + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<float, std::milli>(hold));
        const auto middle = [&](Clock::time_point t) {  // of the screen's picture that stands at t
            const double k = std::floor(static_cast<double>((t - vb).count()) / static_cast<double>(beat.count()));
            return vb + std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds(static_cast<long long>((k + 0.5) * static_cast<double>(beat.count()))));
        };
        Clock::time_point next = middle(wanted);
        if (grid.time_since_epoch().count()) {
            const auto follows = grid + std::chrono::duration_cast<Clock::duration>(beat * many);
            const auto there = follows + (middle(follows) - follows) / 8;  // the screen's own times come with a few millionths of a second of noise
            if (std::chrono::abs(there - wanted) * 10 < beat * 6) next = there, note_pull(std::chrono::duration<double, std::milli>(there - follows).count(), std::chrono::duration<double, std::milli>(beat).count());
            else ++aimed;
        } else ++aimed;
        grid = next;
        ++on;
        const double off = std::chrono::duration<double, std::milli>(next - wanted).count();
        return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(std::clamp(off, -kLead, kLag)));
    }
    // `ms`: how long after the due time of its period a picture could have been shown at the earliest. Sets the moment. Nothing ever waits for the moment (what comes after goes on meanwhile), so a later
    // moment makes nothing else later.
    void ready(float ms) {
        work[seen++ % kKept] = ms;
        const std::size_t have = std::min(seen, kKept), at = have - 1 - have * 2 / 100;
        std::array<float, kKept> v = work;
        std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(at), v.begin() + static_cast<std::ptrdiff_t>(have));
        hold += std::clamp(std::clamp(v[at] + static_cast<float>(ahead()), 0.0f, kMost) - hold, -kDown, kUp);
    }
    void shows() {
        const float ms = std::chrono::duration<float, std::milli>(at() - std::chrono::steady_clock::now()).count();
        if (ms >= 0) ++waited, waited_ms += ms;
        else ++late, latest = std::max(latest, -ms);
    }
    void report() const {
        if (right || wrong) std::printf("even showing: what the next vblank shows was foreseen %llu times, wrongly %llu times\n", static_cast<unsigned long long>(right + wrong), static_cast<unsigned long long>(wrong));
        if (passed || twice)
            std::printf("pictures: %llu renders into texture memory were not for the window; %llu pictures shown at their moment were followed by another one in the same vblank\n", static_cast<unsigned long long>(passed), static_cast<unsigned long long>(twice));
        if (!seen) return;
        std::printf("even showing: %llu pictures waited for their moment (%.2f ms each), %llu came after it (at most %.1f ms); the moment last stood %.1f ms after the clock\n",
                    static_cast<unsigned long long>(waited), waited ? waited_ms / static_cast<double>(waited) : 0.0, static_cast<unsigned long long>(late),
                    static_cast<double>(latest), static_cast<double>(hold));
        if (on)
            std::printf("even showing: the screen's own times lay beside its beat %llu times, and never for %llu vblanks at the most; its grid was taken up again %llu times\n", static_cast<unsigned long long>(jumps),
                        static_cast<unsigned long long>(calmest), static_cast<unsigned long long>(again));
        if (on) std::printf("even showing: %llu vblanks on the screen's own grid, begun afresh %llu times, given up %llu times because the screen followed our pictures; %llu vblanks on our own\n", static_cast<unsigned long long>(on), static_cast<unsigned long long>(aimed), static_cast<unsigned long long>(gave_up), static_cast<unsigned long long>(own_on));
    }
};

// A stretch that is not held to real time (fast_wait.h, dreamcomp): asked for by the port, begun and ended by Live::fast_vblank.
struct FastWaitRun {
    bool wanted = false, on = false;
    unsigned waited = 0;  // vblanks it was asked for and could not begin yet
    std::uint64_t vblanks = 0;
    std::chrono::steady_clock::time_point began{};
};

#ifdef DREAM_WITH_AUDIO
// The sound of such a stretch: the sound hardware keeps real time while the rest of the console runs faster. At every vblank it is worked out how many samples the device plays until the next
// one, and what its queue lacks is added: the hardware makes so many in this vblank instead of 735. In a run that keeps to no clock (a test) it is a fifth, always, so that it can be repeated.
class SoundPace {
public:
    void vblank(bool fast, bool clocked, unsigned queued, unsigned target) {
        std::uint64_t& extra = dream::host::sound_extra_cycles();
        if (!fast || dream::host::fast_wait().whole_sound) {
            extra = 0, on_ = false;
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        constexpr double kCycles = 200'000'000.0 / 59.94, kUsual = 200'000'000.0 / 44100.0, kFull = kCycles / kUsual;
        const double took = on_ ? std::clamp(std::chrono::duration<double>(now - last_).count(), 0.0005, 0.05) : 1.0 / (5 * 59.94);
        took_ = on_ ? took_ + (took - took_) * 0.2 : took;
        last_ = now, on_ = true;
        const double lacks = static_cast<double>(target) - static_cast<double>(queued);
        const double wanted = clocked ? std::clamp(took_ * 44100.0 + lacks * 0.1, kFull / 40, kFull) : kFull / 5;
        extra = static_cast<std::uint64_t>(std::max(0.0, kCycles / wanted - kUsual));
    }

private:
    std::chrono::steady_clock::time_point last_{};
    double took_ = 0;
    bool on_ = false;
};
#endif

struct Pacing {
    std::vector<float> intervals_ms;
    double overshoot_ms_sum = 0, overshoot_ms_max = 0;
    std::uint64_t sleeps = 0;
    std::chrono::steady_clock::time_point last{};
    // A late frame with what happened during it: textures decoded, pipelines created and host
    // time spent drawing, so a hitch can be attributed without a profiler.
    struct Late {
        std::uint64_t frame;
        float ms;
        std::uint64_t textures, pipelines;
        float render_ms, decode_ms;
    };
    std::vector<Late> late_frames;
    // Input age (dreamcomp): from reading the pads to presenting the frame the guest ran with them.
    std::vector<float> input_age_ms;
    std::chrono::steady_clock::time_point input_read{};
    void pads_read() { input_read = std::chrono::steady_clock::now(); }
    void presenting(std::chrono::steady_clock::time_point at = {}) {  // `at`: it is handed over then, if that is still to come
        if (input_read.time_since_epoch().count() != 0 && input_age_ms.size() < 2'000'000)
            input_age_ms.push_back(std::chrono::duration<float, std::milli>(
                                       std::max(at, std::chrono::steady_clock::now()) - input_read)
                                       .count());
    }
    std::uint64_t last_textures = 0, last_pipelines = 0, last_render_ns = 0, last_decode_ns = 0;
    void vblank(std::uint64_t frame, std::uint64_t textures, std::uint64_t pipelines,
                std::uint64_t render_ns, std::uint64_t decode_ns) {
        const auto now = std::chrono::steady_clock::now();
        if (last.time_since_epoch().count() != 0 && intervals_ms.size() < 2'000'000) {
            const float ms = std::chrono::duration<float, std::milli>(now - last).count();
            intervals_ms.push_back(ms);
            if (ms > 20.0f && late_frames.size() < 64)
                late_frames.push_back({frame, ms, textures - last_textures,
                                       pipelines - last_pipelines,
                                       static_cast<float>(render_ns - last_render_ns) * 1e-6f,
                                       static_cast<float>(decode_ns - last_decode_ns) * 1e-6f});
        }
        last = now;
        last_textures = textures;
        last_pipelines = pipelines;
        last_render_ns = render_ns;
        last_decode_ns = decode_ns;
    }
    void slept(std::chrono::steady_clock::time_point target) {
        const double over =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - target)
                .count();
        ++sleeps;
        overshoot_ms_sum += over;
        overshoot_ms_max = std::max(overshoot_ms_max, over);
    }
    void report() const {
        if (intervals_ms.size() < 10)
            return;
        std::vector<float> v = intervals_ms;
        std::sort(v.begin(), v.end());
        auto pct = [&](double q) { return v[static_cast<std::size_t>(q * (v.size() - 1))]; };
        std::size_t late = 0, very_late = 0;
        double sum = 0;
        for (float x : intervals_ms) {
            sum += x;
            late += x > 20.0f;
            very_late += x > 33.4f;
        }
        std::printf("pacing: %zu frames, mean %.2f ms, p50 %.2f p95 %.2f p99 %.2f max %.1f ms, "
                    "%zu over 20 ms, %zu over 33 ms; sleep overshoot mean %.2f max %.2f ms "
                    "(%llu sleeps)\n",
                    v.size(), sum / static_cast<double>(v.size()), pct(0.5), pct(0.95), pct(0.99),
                    v.back(), late, very_late, sleeps ? overshoot_ms_sum / static_cast<double>(sleeps) : 0.0,
                    overshoot_ms_max, static_cast<unsigned long long>(sleeps));
        if (input_age_ms.size() >= 10) {
            std::vector<float> a = input_age_ms;
            std::sort(a.begin(), a.end());
            double asum = 0;
            for (float x : a) asum += x;
            std::printf("pacing: input age at present (pads read -> frame presented): mean %.2f ms, "
                        "p50 %.2f p95 %.2f max %.1f ms\n",
                        asum / static_cast<double>(a.size()), a[a.size() / 2],
                        a[static_cast<std::size_t>(0.95 * (a.size() - 1))], a.back());
        }
        if (!late_frames.empty()) {
            std::printf("pacing: late frames (guest frame: ms, textures decoded, pipelines made, "
                        "render ms, of which texture decode ms):");
            for (const auto& l : late_frames)
                std::printf(" %llu:%.0f/%llut/%llup/%.0fr/%.0fd",
                            static_cast<unsigned long long>(l.frame), static_cast<double>(l.ms),
                            static_cast<unsigned long long>(l.textures),
                            static_cast<unsigned long long>(l.pipelines),
                            static_cast<double>(l.render_ms), static_cast<double>(l.decode_ms));
            std::printf("\n");
        }
    }
};

struct Live {
    Live(dream::mem::DcMemory& memory, const dream::pvr::Core& pvr) : memory_(memory), pvr_(pvr) {}
    Pacing pacing;
    EvenShow even;

    // `scale` multiplies the resolution the geometry is drawn at. The frame is resampled back to
    // the guest's own framebuffer on the way into video memory, so a higher setting sharpens the
    // geometry without lying to the guest about the size of its screen.
    // The render target's size for a scale and shape (dreamcomp: also used when the shape
    // changes at run time).
    void target_size(float render_aspect, std::uint32_t& w, std::uint32_t& h) const {
        if (scale_ == kMatchWindow && match_size(render_aspect, w, h)) return;
        const unsigned scale = scale_ == kMatchWindow ? 1 : scale_;
        const float wide = render_aspect > 0.0f ? render_aspect / (4.0f / 3.0f) : 1.0f;
        w = static_cast<std::uint32_t>(static_cast<float>(kGuestWidth * scale) * wide + 0.5f);
        h = kGuestHeight * scale;
    }

    // --scale window (dreamcomp, 2026-12-29): as many points as the picture takes up in the window, so that nothing is resized on the way to the screen; at both sides whole points stay black.
    // Presenter::draw_set works its size out from the picture's own shape, which then gives exactly these points. False: the window has no size worth it now (it is minimised).
    static constexpr unsigned kMatchWindow = 0xFFFF;
    bool match_size(float render_aspect, std::uint32_t& w, std::uint32_t& h) const {
        const VkExtent2D e = window.extent();
        if (e.width < 160 || e.height < 120) return false;
        const double shape = render_aspect > 0.0f ? render_aspect : 4.0 / 3.0;
        w = e.width, h = e.height;
        if (w > h * shape) w = std::min(w, static_cast<std::uint32_t>(std::lround(h * shape)));
        else h = std::min(h, static_cast<std::uint32_t>(std::lround(w / shape)));
        if ((e.width - w) & 1) w = w + 1 <= e.width ? w + 1 : w - 1;
        if ((e.height - h) & 1) h = h + 1 <= e.height ? h + 1 : h - 1;
        return true;
    }
    // The window has another size since the target was made, and has kept it for a quarter of a second: not while its edge is being dragged.
    VkExtent2D match_seen{};
    std::uint64_t match_since = 0;
    bool match_changed() {
        if (scale_ != kMatchWindow) return false;
        const VkExtent2D e = window.extent();
        if (e.width != match_seen.width || e.height != match_seen.height) match_seen = e, match_since = guest_frame;
        std::uint32_t w = 0, h = 0;
        return guest_frame - match_since >= 15 && match_size(render_aspect_, w, h) && (w != offscreen.width() || h != offscreen.height());
    }

    // The picture `px` of w x h pixels in another size, by the nearest points: until the game draws its next one.
    // Two sizes of a different shape (4:3 and wide; rounding to whole points is none). DREAM_TEST_SHAPE_OLD=1: never (testing).
    static bool other_shape(std::uint32_t w, std::uint32_t h, std::uint32_t W, std::uint32_t H) {
        static const bool old = std::getenv("DREAM_TEST_SHAPE_OLD") != nullptr;
        return !old && w && h && W && H && std::fabs(static_cast<double>(w) * H / (static_cast<double>(h) * W) - 1.0) >= 0.02;
    }

    // A picture that stands goes into a target of another size; into one of another shape as it is, in the middle: cut at the sides, or with black ones (dreamcomp, 2026-12-30). Before, it was pulled narrow or wide.
    static void resize(std::vector<std::uint32_t>& px, std::uint32_t w, std::uint32_t h, std::uint32_t W, std::uint32_t H) {
        if (w == W && h == H) return;
        const double wider = other_shape(w, h, W, H) ? static_cast<double>(W) * h / (static_cast<double>(H) * w) : 0.0;
        std::vector<std::uint32_t> to(std::size_t{W} * H, 0xFF000000u);
        for (std::uint32_t x = 0; x < W; ++x) {
            std::size_t from = std::size_t{x} * w / W;
            if (wider > 0.0) {
                const double u = ((x + 0.5) / W - 0.5) * wider + 0.5;
                if (u < 0.0 || u >= 1.0) continue;
                from = std::min<std::size_t>(w - 1, static_cast<std::size_t>(u * w));
            }
            for (std::uint32_t y = 0; y < H; ++y) to[std::size_t{y} * W + x] = px[std::size_t{y} * h / H * w + from];
        }
        px.swap(to);
    }

    // Rebuilds the render target(s) at a new shape (dreamcomp; Expanded aspect follows the
    // window). On the guest thread at a vblank: the device is idled, the old frame is not shown
    // again, and the next render fills the new target.
    // A new scale (dreamcomp: Resolution applied in game) takes the same path.
    void retarget() {
        const bool new_aspect =
            want_render_aspect > 0.0f && std::fabs(want_render_aspect - render_aspect_) >= 0.005f;
        const bool new_scale = want_scale != 0 && want_scale != scale_;
        const bool new_use = want_writable && !offscreen.writable;  // from now on a save state may put its picture into it
        if (!new_aspect && !new_scale && !new_use && !match_changed())
            return;
        if (new_aspect)
            render_aspect_ = want_render_aspect;
        if (new_scale)
            scale_ = want_scale;
        std::uint32_t w = 0, h = 0;
        target_size(render_aspect_, w, h);
        if (w == offscreen.width() && h == offscreen.height() && !new_use)
            return;
        net_answer();
        helper.wait();
        window.context().wait_idle();
        check_shape();
        // With the debug keys the picture that stands goes along into the new target. Without it the window shows the game's own picture memory until the next render, and that
        // may be black or a picture of long ago.
        std::vector<std::uint32_t> stands;
        const std::uint32_t was_w = offscreen.width(), was_h = offscreen.height();
        if (new_aspect && other_shape(was_w, was_h, w, h)) old_shape = 1;
        if (want_writable && rendered && !await_render && offscreen.has_frame())
            if (const std::uint32_t* p = offscreen.pixels()) stands.assign(p, p + std::size_t{was_w} * was_h);
        // The picture that stands stays in the window until the new target has its first one (dreamcomp, 2026-12-27; present() below). Before, the window showed the game's own picture memory meanwhile, which nothing here writes:
        // a picture of long ago, for one vblank after every change of the resolution or of the picture's shape. DREAM_TEST_SIZE_OLD=1: as before (testing).
        static const bool size_old = std::getenv("DREAM_TEST_SIZE_OLD") != nullptr;
        if (!await_render) {
            stood.clear();
            stood_w = stood_h = 0;
            if (!size_old && rendered && from_renderer && offscreen.has_frame()) {
                dream::render::vk::Offscreen& was = picture();
                if (const std::uint32_t* p = was.pixels()) {
                    stood.assign(p, p + std::size_t{was.width()} * was.height());
                    stood_w = was.width(), stood_h = was.height();
                }
            }
        }
        const bool readback = offscreen.readback;
        offscreen.destroy();
        offscreen.readback = readback;
        offscreen.writable = offscreen.writable || want_writable;
        if (!offscreen.create(window.context(), w, h))
            std::fprintf(stderr, "window: cannot rebuild the render target: %s\n",
                         offscreen.error().c_str());
        // The old pass is gone: pipelines made from now on use the new (compatible) one.
        renderer.set_render_pass(offscreen.render_pass());
        if (interpolate) {
            interp_off.destroy();
            interp_off.create(window.context(), w, h);
            interp_ready = false;
            have_prev = false;
        }
        extra_off.destroy();  // made again with the next extra picture
        presenter.forget_views();
        texture_off.destroy();  // and this one with the next render into a texture
        extra_ready = showing_extra = false;
        await_render = true;
        if (!stands.empty()) {
            resize(stands, was_w, was_h, w, h);
            if (offscreen.put(stands.data())) await_render = false, last_kept = true;  // as after a render that kept it: no in-between picture before the next one
        }
        std::printf("window: render target now %ux%u (aspect %.3f)\n", w, h,
                    static_cast<double>(render_aspect_));
    }

    bool start(unsigned scale, bool validation, const std::string& title,
               float render_aspect = 0.0f, bool fullscreen = false) {
        scale_ = scale;
        render_aspect_ = want_render_aspect = render_aspect;
        dream::boot::FlashCheck::shape(render_aspect);
        // --render-aspect (dreamcomp): an anamorphic widescreen title still addresses a 640x480
        // screen, but its view is squeezed horizontally; drawing it into a target that is wider
        // by the same factor keeps the horizontal resolution of a native wide render.
        // The target's size: below, once the window is there (--scale window goes by it).
        const std::uint32_t win_w = static_cast<std::uint32_t>(720.0f * (render_aspect > 0.0f ? render_aspect : 4.0f / 3.0f));
        if (!window.create(title.c_str(), win_w, 720, validation)) {
            error = window.error();
            return false;
        }
        if (fullscreen)
            window.set_fullscreen(true);
        window.show();
        std::uint32_t w = 0, h = 0;
        target_size(render_aspect, w, h);
        offscreen.writable = std::getenv("DREAM_LOAD_STATE") != nullptr;  // a save state puts its picture into it
        if (!offscreen.create(window.context(), w, h)) {
            error = offscreen.error();
            return false;
        }
        if (interpolate && interpolate_only_above_60) {
            const float hz = window.refresh_rate();
            interpolate = hz > 61.0f;
            std::printf("interpolation: display %.0f Hz, %s\n", static_cast<double>(hz),
                        interpolate ? "on" : "off (60 Hz or unknown)");
        }
        // Geometry interpolation (dreamcomp): a second target for the frame between two renders.
        if (interpolate && !interp_off.create(window.context(), w, h)) {
            error = interp_off.error();
            return false;
        }
        // The renderer's pipelines are built against the offscreen render pass, not the window's:
        // that is where the geometry is drawn.
        if (!renderer.create(window.context(), offscreen.render_pass())) {
            error = renderer.error();
            return false;
        }
        if (!presenter.create(window.context(), window.render_pass())) {
            error = presenter.error();
            return false;
        }
        overlay_presenter.overlay_layer = true;  // dreamcomp: the in-game menu, blended on top
        if (!overlay_presenter.create(window.context(), window.render_pass())) {
            error = overlay_presenter.error();
            return false;
        }
        counter_presenter.overlay_layer = true;  // dreamcomp: the frame counter, its own layer
        if (!counter_presenter.create(window.context(), window.render_pass())) {
            error = counter_presenter.error();
            return false;
        }
        if (dream::host::host_controls().marks)  // dreamcomp: a port's small pictures over the game
            for (auto& p : mark_presenters) {
                p.overlay_layer = true;
                if (!p.create(window.context(), window.render_pass())) {
                    error = p.error();
                    return false;
                }
            }
        // dreamcomp: pipelines from earlier runs, created now rather than mid-game.
        // DREAM_NO_PIPELINE_CACHE=1 starts cold, for measuring.
        if (!std::getenv("DREAM_NO_PIPELINE_CACHE")) {
            const std::string bindings = dream::render::vk::default_bindings_path();
            const auto slash = bindings.find_last_of("/\\");
            if (slash != std::string::npos) {
                const auto t0 = std::chrono::steady_clock::now();
                renderer.use_pipeline_cache(bindings.substr(0, slash + 1) + "pipeline_cache.bin");
                if (renderer.prewarmed)
                    std::printf("pipelines: %u prepared in %.1f ms\n", renderer.prewarmed,
                                std::chrono::duration<double, std::milli>(
                                    std::chrono::steady_clock::now() - t0)
                                    .count());
            }
        }
        renderer.set_memory(memory_.vram(), dream::mem::DcMemory::kVramSize,
                            pvr_.reg_block() + 0x1000 / 4, palette_format());
        std::printf("window: %s, drawing at %ux%u\n", window.context().caps().device_name.c_str(),
                    w, h);
        std::printf("window: presenting through %s\n", window.present_path().c_str());
        return true;
    }

    // FB_W_SOF1 bit 24: the render goes into the 64-bit view of video memory, where textures are read. It is no picture for the screen.
    bool render_into_texture() const { return (pvr_.reg(dream::pvr::Core::kFbWSof1) & 0x01000000u) != 0; }

    // A render without a list, and no earlier one is left in that buffer: the plane alone would be drawn, a flash of one plain colour
    // (dreamcomp, 2026-12-24). If the render before was a picture for the screen, that picture stays. After a render into a texture the
    // plane is drawn. Each time is written to the log. DREAM_EMPTY_RENDER=1 always draws the plane (testing).
    bool last_picture_stays() {
        static const bool draw_empty = std::getenv("DREAM_EMPTY_RENDER") != nullptr;
        if (draw_empty || rendered == 0 || !last_to_screen || render_into_texture())
            return false;
        std::fprintf(stderr, "window: vblank %llu: a render without a list: the last picture stays\n", static_cast<unsigned long long>(guest_frame));
        return true;
    }

    // The guest has handed the hardware a display list. Draw it, then put the result where the
    // hardware would have put it.
    void render(const std::vector<std::uint32_t>& stream) {
        net_answer();
        helper.wait();
        if (std::FILE* f = render_log()) std::fprintf(f, "R %08x %d %d %llu\n", pvr_.reg(dream::pvr::Core::kFbWSof1), render_into_texture() ? 1 : 0, stream.empty() ? 1 : 0, static_cast<unsigned long long>(rendered));
        const bool stays = stream.empty() && last_picture_stays();
        if (!stays) last_to_screen = !render_into_texture();
        if (render_into_texture()) {  // into texture memory: not a picture for the screen
            static const bool as_before = std::getenv("DREAM_NO_TEXTURE_TARGET") != nullptr;  // testing
            if (!as_before && pvr_.draw_into_textures) {
                render_texture(stream);
                return;
            }
            // Drawn into no texture, it is drawn nowhere (dreamcomp, 2026-12-27). The window shows the last picture that was drawn, and until now this one was drawn as if it were for the screen. Space Harrier draws
            // twice a vblank, into a texture first and for the screen after that: whenever a picture was handed to the window between the two, a bright one stood between black ones for a moment, at worst in every vblank.
            if (!as_before && even_test() < 1) {
                ++even.passed;
                return;
            }
        }
        last_kept = true;  // until it is drawn
        if (stays) {
            ++empty_renders;
            write_back();
            return;
        }
        decoder.reset();
        decoder.feed_stream(stream.data(), stream.size());
        // The plane the whole frame sits on is not in the stream: the title writes it into the
        // parameter buffer and points a register at it. Without it the screen behind the geometry
        // is whatever the renderer cleared to.
        if (dream::render::add_background(decoder.frame(), pvr_.reg_block(), memory_.vram(),
                                          dream::mem::DcMemory::kVramSize))
            ++backgrounds;
        for (auto* e : dream::host::extensions()) e->on_frame(decoder.frame());
        // An extension may ask to keep the last picture instead of this one (dreamcomp, 2026-12-24).
        if (rendered > 0) {
            // Nor the one the game was making when the picture's shape changed (dreamcomp, 2026-12-30): its list is for the shape before, and in the new one it stood pulled narrow or wide for one picture.
            bool keep = old_shape > 0;
            if (keep) --old_shape;
            for (auto* e : dream::host::extensions()) keep = e->keep_last_picture() || keep;
            if (keep) {
                ++kept_pictures;
                write_back(!await_render);
                return;
            }
        }
        last_stream = stream;  // kept so F11 can write the list that drew what is on screen
        render_regs.assign(pvr_.reg_block(), pvr_.reg_block() + 0x2000 / 4);  // for render_extra
        last_kept = false;
        const dream::render::Frame& frame = decoder.frame();
        read_registers();
        // Half-rate smoothing (dreamcomp, docs/INTERPOLATION.md): with a hint from the port, a key
        // frame is drawn as the blend of the previous key frame and itself, and the in-between
        // render is replaced by that key frame, so the picture runs one vblank late in even steps.
        const int hr_hint = dream::render::half_rate_hint();
        const dream::render::Frame* hr_draw = nullptr;
        if (hr_hint == 1) {
            if (hr_have_key) {
                const auto t0 = std::chrono::steady_clock::now();
                dream::render::BlendStats st;
                dream::render::BlendOptions o = interp_opts;
                o.t = 0.5f;
                // Key frames are two vblanks apart, so more strips change order or come and go than
                // between two 60 fps renders (on Shenmue I's 17:44 replay 2490 of 14396 key frames had
                // more than 0.5% of vertices unpaired, median 1.6%). Unpaired strips are drawn as in
                // the newer frame either way. DREAM_HALFRATE_MAX_LOOSE overrides (default 0.05).
                static const float hr_max_loose = [] {
                    const char* e = std::getenv("DREAM_HALFRATE_MAX_LOOSE");
                    return e ? std::strtof(e, nullptr) : 0.05f;
                }();
                o.max_loose = hr_max_loose;
                const bool blended = dream::render::blend_frames(hr_key, frame, o, interp_pairs, interp_frame, st);
                hr_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                hr_vertices += st.match.vertices_b;
                hr_matched += st.match.matched_vertices;
                hr_status = blended ? 0 : st.untrusted ? 2 : 1;
                hr_loose = st.match.vertices_b ? static_cast<float>(st.loose_vertices) / st.match.vertices_b : 0.0f;
                if (blended) { hr_draw = &interp_frame; ++hr_blended; }
                // DREAM_SHAPE_PROBE=FILE (dreamcomp, testing): body parts bent out of shape by a blend.
                // For every paired strip of the same length, each edge (consecutive vertices) of the
                // blended strip against the same edge in the older and newer frame: "stretched" when
                // longer than both by more than 2 px and 25%, "flipped" when a triangle's winding in the
                // blend differs from both. One line per blended key frame:
                // "render strips stretched flipped worst_px worst_x worst_y".
                if (blended) {
                    static std::FILE* sp = std::getenv("DREAM_SHAPE_PROBE") ? std::fopen(std::getenv("DREAM_SHAPE_PROBE"), "w") : nullptr;
                    if (sp) {
                        std::vector<dream::render::StripPair> pairs;
                        dream::render::match_frames(hr_key, frame, 8, pairs);
                        std::uint32_t strips = 0, stretched = 0, flipped = 0;
                        float worst = 0.0f, wx = 0.0f, wy = 0.0f;
                        auto on = [](const auto& v) { return v.x >= 0 && v.x <= 640 && v.y >= 0 && v.y <= 480; };
                        for (const auto& pr : pairs) {
                            const auto& pa = hr_key.lists[pr.list][pr.a];
                            const auto& pb = frame.lists[pr.list][pr.b];
                            if (pa.count != pb.count || pb.count < 2) continue;
                            ++strips;
                            bool st = false, fl = false;
                            for (std::uint32_t k = 1; k < pb.count; ++k) {
                                const auto& a0 = hr_key.vertices[pa.first + k - 1]; const auto& a1 = hr_key.vertices[pa.first + k];
                                const auto& b0 = frame.vertices[pb.first + k - 1]; const auto& b1 = frame.vertices[pb.first + k];
                                const auto& m0 = interp_frame.vertices[pb.first + k - 1]; const auto& m1 = interp_frame.vertices[pb.first + k];
                                if (!on(b0) || !on(b1)) continue;
                                const float la = std::hypot(a1.x - a0.x, a1.y - a0.y), lb = std::hypot(b1.x - b0.x, b1.y - b0.y);
                                const float lm = std::hypot(m1.x - m0.x, m1.y - m0.y), lmax = std::max(la, lb);
                                if (lm > lmax + 2.0f && lm > lmax * 1.25f) {
                                    st = true;
                                    if (lm - lmax > worst) { worst = lm - lmax; wx = b1.x; wy = b1.y; }
                                }
                                if (k >= 2) {
                                    const auto& a2 = hr_key.vertices[pa.first + k - 2]; const auto& b2 = frame.vertices[pb.first + k - 2];
                                    const auto& m2 = interp_frame.vertices[pb.first + k - 2];
                                    auto cr = [](const auto& p0, const auto& p1, const auto& p2) {
                                        return (p1.x - p0.x) * (p2.y - p0.y) - (p1.y - p0.y) * (p2.x - p0.x); };
                                    const float ca = cr(a2, a0, a1), cb = cr(b2, b0, b1), cm = cr(m2, m0, m1);
                                    if (std::fabs(ca) > 4.0f && std::fabs(cb) > 4.0f && (ca > 0) == (cb > 0) && std::fabs(cm) > 4.0f && (cm > 0) != (cb > 0))
                                        fl = true;
                                }
                            }
                            stretched += st; flipped += fl;
                        }
                        std::fprintf(sp, "%llu %u %u %u %.1f %.0f %.0f\n", static_cast<unsigned long long>(rendered), strips, stretched, flipped,
                                     static_cast<double>(worst), static_cast<double>(wx), static_cast<double>(wy));
                    }
                }
                // DREAM_CRACK_PROBE=FILE (dreamcomp, testing): seams opened by a blend. Vertices that sit
                // at exactly one place in the key frame but in several strips (shared corners of
                // neighbouring strips: body parts, shoes on the ground) should still meet in the
                // blended frame. One line per blended key frame: "render groups opened max_px x y".
                if (blended) {
                    static std::FILE* cp = std::getenv("DREAM_CRACK_PROBE") ? std::fopen(std::getenv("DREAM_CRACK_PROBE"), "w") : nullptr;
                    if (cp) {
                        struct Key { float x, y, z; bool operator<(const Key& o) const { return x != o.x ? x < o.x : y != o.y ? y < o.y : z < o.z; } };
                        std::map<Key, std::vector<std::uint32_t>> at;
                        for (unsigned li = 0; li < dream::render::kListCount; ++li)
                            for (const auto& pg : frame.lists[li])
                                for (std::uint32_t k = 0; k < pg.count; ++k) {
                                    const auto& v = frame.vertices[pg.first + k];
                                    if (v.x < 0 || v.x > 640 || v.y < 0 || v.y > 480) continue;
                                    at[{v.x, v.y, v.z}].push_back(pg.first + k);
                                }
                        std::uint32_t groups = 0, opened = 0;
                        float worst = 0.0f, wx = 0.0f, wy = 0.0f;
                        for (const auto& [key, idx] : at) {
                            if (idx.size() < 2) continue;
                            ++groups;
                            float spread = 0.0f;
                            const auto& v0 = interp_frame.vertices[idx[0]];
                            for (std::size_t q = 1; q < idx.size(); ++q) {
                                const auto& v1 = interp_frame.vertices[idx[q]];
                                spread = std::max(spread, std::hypot(v1.x - v0.x, v1.y - v0.y));
                            }
                            if (spread > 0.5f) ++opened;
                            if (spread > worst) { worst = spread; wx = key.x; wy = key.y; }
                        }
                        std::fprintf(cp, "%llu %u %u %.2f %.0f %.0f\n", static_cast<unsigned long long>(rendered), groups, opened,
                                     static_cast<double>(worst), static_cast<double>(wx), static_cast<double>(wy));
                    }
                }
                else {
                    // Not blended (a cut, or too many strips unpaired): the previous key frame once
                    // more, so the next render, this key frame, keeps the one-vblank delay.
                    hr_hold = std::move(hr_key);
                    hr_draw = &hr_hold;
                    ++(st.untrusted ? hr_untrusted : hr_cuts);
                }
            }
            hr_key = frame;
            hr_have_key = true;
        } else if (hr_hint == 2) {
            if (hr_have_key) { hr_draw = &hr_key; ++hr_between; }
        } else {
            hr_have_key = false;
        }
        if (interpolate && !hr_hint) {
            interp_ready = false;
            if (have_prev) {
                const auto t0 = std::chrono::steady_clock::now();
                dream::render::BlendStats st;
                const bool blended = dream::render::blend_frames(prev_frame, frame, interp_opts,
                                                                 interp_pairs, interp_frame, st);
                interp_ms += std::chrono::duration<double, std::milli>(
                                 std::chrono::steady_clock::now() - t0)
                                 .count();
                interp_vertices += st.match.vertices_b;
                interp_matched += st.match.matched_vertices;
                interp_jumped += st.jumped_strips;
                if (st.match.vertices_b) {
                    // Share of vertices left unblended, in buckets: 0, <0.1%, <0.5%, <1%, <2%,
                    // <5%, <10%, more (dreamcomp).
                    const double f = static_cast<double>(st.loose_vertices) / st.match.vertices_b;
                    const double edges[] = {0.0, 0.001, 0.005, 0.01, 0.02, 0.05, 0.10};
                    unsigned k = 0;
                    while (k < 7 && f > edges[k]) ++k;
                    ++interp_loose_hist[k];
                }
                interp_rejected = !blended && st.untrusted;
                // DREAM_INTERP_LOG_DISAGREE=1 (dreamcomp, testing): in-between frames where strips
                // sharing a vertex blend it to places more than 2 guest px apart.
                static const bool log_disagree = std::getenv("DREAM_INTERP_LOG_DISAGREE") != nullptr;
                if (log_disagree && st.max_disagree > 2.0f)
                    std::fprintf(stderr, "interp-disagree: render %llu, presented %llu, %u vertices, max %.1f px at %.0f,%.0f, %u strips unblended%s\n",
                                 static_cast<unsigned long long>(rendered),
                                 static_cast<unsigned long long>(presented), st.disagreements,
                                 static_cast<double>(st.max_disagree), static_cast<double>(st.disagree_x),
                                 static_cast<double>(st.disagree_y), st.reverted_strips, blended ? "" : " (not shown)");
                if (!blended) {
                    if (st.untrusted) ++interp_untrusted; else
                    ++interp_cuts;
                } else if (interp_off.render(renderer, interp_frame, geometry)) {
                    interp_ready = true;
                    ++interp_rendered;
                }
            }
            prev_frame = frame;
            have_prev = true;
        }
        await_render = false;
        if (stood_w) stood = {}, stood_w = stood_h = 0;
        // DREAM_MOTION_PROBE=FILE (dreamcomp, testing): for each drawn frame, how far its strips
        // moved since the previous drawn frame: "render hint strips paired_vertices median p90"
        // (guest px, on-screen vertices of paired strips). Shows 30 vs 60 steps in numbers.
        if (static std::FILE* mp = std::getenv("DREAM_MOTION_PROBE") ? std::fopen(std::getenv("DREAM_MOTION_PROBE"), "w") : nullptr; mp) {
            const dream::render::Frame& d = hr_draw ? *hr_draw : frame;
            if (mp_have) {
                std::vector<dream::render::StripPair> pairs;
                dream::render::match_frames(mp_prev, d, 8, pairs);
                std::vector<float> mv;
                for (const auto& pr : pairs) {
                    const auto& pa = mp_prev.lists[pr.list][pr.a];
                    const auto& pb = d.lists[pr.list][pr.b];
                    for (std::uint32_t k = 0; k < pb.count && k < pa.count; ++k) {
                        const auto& va = mp_prev.vertices[pa.first + k];
                        const auto& vb = d.vertices[pb.first + k];
                        if (vb.x < 0 || vb.x > 640 || vb.y < 0 || vb.y > 480) continue;
                        mv.push_back(std::hypot(vb.x - va.x, vb.y - va.y));
                    }
                }
                std::sort(mv.begin(), mv.end());
                const float med = mv.empty() ? 0.0f : mv[mv.size() / 2];
                const float p90 = mv.empty() ? 0.0f : mv[mv.size() * 9 / 10];
                // DREAM_MOTION_PROBE_TCW=hex (testing): a last column, how many drawn polygons use it.
                static const long long mp_tcw = std::getenv("DREAM_MOTION_PROBE_TCW") ? std::strtoll(std::getenv("DREAM_MOTION_PROBE_TCW"), nullptr, 16) : -1;
                unsigned tcw_n = 0;
                if (mp_tcw >= 0)
                    for (const auto& lst : d.lists)
                        for (const auto& pg : lst)
                            if (pg.tcw == static_cast<std::uint32_t>(mp_tcw)) ++tcw_n;
                std::fprintf(mp, "%llu %d %zu %zu %.3f %.3f %d %.4f %u\n", static_cast<unsigned long long>(rendered), hr_hint,
                             pairs.size(), mv.size(), static_cast<double>(med), static_cast<double>(p90),
                             hr_hint == 1 ? hr_status : -1, static_cast<double>(hr_loose), tcw_n);
            }
            mp_prev = d;
            mp_have = true;
        }
        net_source(offscreen);
        if (!offscreen.render(renderer, hr_draw ? *hr_draw : frame, geometry)) {
            if (!reported_error) {
                reported_error = true;
                std::fprintf(stderr, "render: %s\n", offscreen.error().c_str());
            }
            return;
        }
        write_back();
        if (catching.wants())  // F9: this picture is taken apart (capture.h)
            catching.picture(false, (rendered + 1) * 2, stream, hr_draw ? *hr_draw : frame, geometry, renderer, window.context(), memory_.vram(), dream::mem::DcMemory::kVramSize, offscreen);
        // DREAM_FLICKER_PROBE=FILE (dreamcomp, testing; needs DREAM_NO_DIRECT_PRESENT=1): for each
        // drawn frame, the mean brightness (0-255, Rec.601 of the 8-bit channels) of the whole picture
        // and of an 8 x 6 grid of regions: "render whole r0 .. r47". A region whose brightness goes
        // back and forth on consecutive frames is a flicker.
        if (static std::FILE* fp = std::getenv("DREAM_FLICKER_PROBE") ? std::fopen(std::getenv("DREAM_FLICKER_PROBE"), "w") : nullptr; fp) {
            if (const std::uint32_t* px = offscreen.pixels()) {
                const std::uint32_t W = offscreen.width(), H = offscreen.height();
                double cell[48] = {}, whole = 0;
                unsigned long long cn[48] = {};
                for (std::uint32_t y = 0; y < H; y += 2)
                    for (std::uint32_t x = 0; x < W; x += 2) {
                        const std::uint32_t c = px[static_cast<std::size_t>(y) * W + x];
                        const double l = 0.299 * (c & 0xFF) + 0.587 * ((c >> 8) & 0xFF) + 0.114 * ((c >> 16) & 0xFF);
                        const unsigned k = (y * 6 / H) * 8 + (x * 8 / W);
                        cell[k] += l; ++cn[k]; whole += l;
                    }
                unsigned long long n = 0;
                for (auto v : cn) n += v;
                std::fprintf(fp, "%llu %.2f", static_cast<unsigned long long>(rendered), n ? whole / static_cast<double>(n) : 0.0);
                for (int k = 0; k < 48; ++k) std::fprintf(fp, " %.1f", cn[k] ? cell[k] / static_cast<double>(cn[k]) : 0.0);
                std::fprintf(fp, "\n");
            }
        }
        ++rendered;
    }

    // What a render takes from the guest's registers, and the texture cache made ready for it.
    void read_registers() {
        // PT_ALPHA_REF: the punch-through threshold the guest chose, which changes per scene.
        geometry.alpha_ref = static_cast<float>(pvr_.reg(0x11C) & 0xFFu) / 255.0f;
        geometry.shadow_scale = static_cast<float>(pvr_.reg(0x074) & 0xFFu) / 256.0f;
        dream::render::describe_fog(pvr_.reg_block(), geometry.fog);
        // Auto-sort: with FPU_PARAM_CFG bit 21 the region array's per-tile PreSort bit decides
        // (not read yet: games that use type-2 headers sort, as Soulcalibur's tiles all do);
        // otherwise ISP_FEED_CFG bit 0 clear means the hardware sorts.
        geometry.autosort = (pvr_.reg(0x07C) & (1u << 21)) != 0 || (pvr_.reg(0x098) & 1u) == 0;
        // Palette memory is re-read every render but only invalidates the cache when it has
        // actually changed, which is rare; dropping it every frame would decode every texture
        // every frame.
        renderer.textures().begin_frame();  // LRU eviction between renders (dreamcomp)
        // Textures the guest has overwritten since the last render are decoded again (dreamcomp;
        // Flycast write-protects texture pages for the same reason). DREAM_NO_VRAM_INVALIDATE=1
        // keeps the old behaviour, for comparison.
        {
            static const bool keep = std::getenv("DREAM_NO_VRAM_INVALIDATE") != nullptr;
            memory_.take_vram_dirty([&](std::uint32_t begin, std::uint32_t end) {
                if (!keep)
                    vram_invalidated +=
                        renderer.textures().invalidate_range(begin, end, /*rendered=*/false);
            });
        }
        if (renderer.textures().set_palette(pvr_.reg_block() + 0x1000 / 4, palette_format()))
            ++palette_changes;
    }

    // A render into texture memory (FB_W_SOF1 bit 24, the 64-bit view; dreamcomp, 2026-12-24). It is never a picture for the screen: it is
    // drawn at the guest's own size into a target of its own, without the port's changes to the picture (widescreen, HUD), and written
    // where the title will read it as a texture. Space Harrier in Shenmue draws every picture this way: the sprites and the background
    // side by side into a texture, then the texture onto the screen.
    void render_texture(const std::vector<std::uint32_t>& stream) {
        dream::render::FramebufferInfo target;
        if (stream.empty() ||
            !dream::render::describe_write_framebuffer(pvr_.reg_block(), kGuestWidth, kGuestHeight, target))
            return;
        if (texture_off.width() != target.width || texture_off.height() != target.height) {
            texture_off.destroy();
            if (!texture_off.create(window.context(), target.width, target.height)) {
                std::fprintf(stderr, "window: no target for a render into a texture: %s\n", texture_off.error().c_str());
                texture_off.destroy();
                return;
            }
        }
        texture_off.readback = true;
        texture_list.reset();
        texture_list.feed_stream(stream.data(), stream.size());
        dream::render::add_background(texture_list.frame(), pvr_.reg_block(), memory_.vram(),
                                      dream::mem::DcMemory::kVramSize);
        read_registers();
        dream::render::vk::FrameGeometry g = geometry;
        g.left = g.top = 0;
        g.width = static_cast<float>(target.width);
        g.height = static_cast<float>(target.height);
        if (!texture_off.render(renderer, texture_list.frame(), g))
            return;
        const std::uint32_t* px = texture_off.pixels();
        if (!px || !dream::render::encode_framebuffer(target, px, texture_off.width(), texture_off.height(),
                                                      memory_.vram(), dream::mem::DcMemory::kVramSize))
            return;
        ++texture_renders;
        const std::uint32_t bytes = (target.width + target.modulus) * target.height * bytes_per_written_pixel(target);
        renderer.textures().invalidate_range(target.address, target.address + bytes);
    }

    // An extra picture between the game's last one and its next (dreamcomp, 2026-12-24;
    // host_controls().extra_picture): drawn into a target of its own with what the last render was drawn
    // with (`geometry`, the background's registers, the palette the texture cache holds). Textures the game
    // has overwritten since keep their marks for the game's next render, which decodes them again as ever.
    bool render_extra(const std::vector<std::uint32_t>& stream) {
        extra_ready = false;
        if (stream.empty() || rendered == 0 || await_render || last_kept || render_regs.empty())
            return false;
        const auto t0 = std::chrono::steady_clock::now();
        if (extra_off.width() != offscreen.width() || extra_off.height() != offscreen.height()) {
            extra_off.destroy();
            extra_off.writable = dream::host::host_controls().extra_net_mix;  // a mixed one is put into it (net_answer)
            if (!extra_off.create(window.context(), offscreen.width(), offscreen.height())) {
                std::fprintf(stderr, "window: no target for the extra picture: %s\n", extra_off.error().c_str());
                extra_off.destroy();
                return false;
            }
        }
        extra_off.readback = offscreen.readback;
        net_source(extra_off);
        extra_list.reset();
        extra_list.feed_stream(stream.data(), stream.size());
        dream::render::add_background(extra_list.frame(), render_regs.data(), memory_.vram(),
                                      dream::mem::DcMemory::kVramSize);
        bool whole = true;
        for (auto* e : dream::host::extensions()) whole = e->on_extra_frame(extra_list.frame()) && whole;
        if (!whole) {
            ++extra_refused;
            return false;
        }
        if (!extra_off.render(renderer, extra_list.frame(), geometry))
            return false;
        extra_for = rendered;
        extra_ready = true;
        ++extra_drawn;
        if (!catching.dir.empty()) extra_stream = stream;  // F9 on a held picture
        if (catching.wants())
            catching.picture(true, rendered * 2 + 1, stream, extra_list.frame(), geometry, renderer, window.context(), memory_.vram(), dream::mem::DcMemory::kVramSize, extra_off);
        extra_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        return true;
    }

    // The safety net for extra pictures (dreamcomp, 2026-12-25, flash_net.h): the picture just drawn is looked at before it may be shown, where it could matter
    // together with the picture that is expected after it (`next`, drawn into a target of its own that is never shown). False: it stays away.
    // Testing: DREAM_EXTRA_NET=off | log (nothing stays away, what would have is only written down). DREAM_EXTRA_NET_LOG=FILE: one line for every extra picture. DREAM_EXTRA_NET_DUMP=FILE with DREAM_EXTRA_NET_DUMP_AT=V0:V1[,V0:V1...]: the reduced
    // pictures themselves, to try rules on: vblank (32 bits), kind (32 bits: 0 the game's own, 1 the extra one, 2 the one expected after it), 240 x 180 x RGB.
    struct NetUse {
        bool on = true, all = false;
        std::FILE *log = nullptr, *dump = nullptr;
        std::vector<std::pair<std::uint64_t, std::uint64_t>> dump_at;
        std::shared_ptr<dream::boot::FlashTry> trial;  // DREAM_EXTRA_NET_TRY (flash_try.h)
        bool dumps(std::uint64_t vblank) const {
            return dump && std::any_of(dump_at.begin(), dump_at.end(), [&](const auto& r) { return vblank >= r.first && vblank < r.second; });
        }
    };
    static void net_dump(const NetUse& use, std::uint64_t vblank, std::uint32_t kind, const dream::boot::FlashNet::Small& s) {
        static std::vector<std::uint8_t> q;
        q.clear();
        const auto byte = [](float v) {
            const float c = v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
            return static_cast<std::uint8_t>(std::clamp(c, 0.0f, 1.0f) * 255.0f + 0.5f);
        };
        for (std::size_t i = 0; i < s.r.size(); ++i) q.push_back(byte(s.r[i])), q.push_back(byte(s.g[i])), q.push_back(byte(s.b[i]));
        const std::uint32_t head[2] = {static_cast<std::uint32_t>(vblank), kind};
        std::fwrite(head, 1, sizeof head, use.dump);
        std::fwrite(q.data(), 1, q.size(), use.dump);
    }
    static const NetUse& net_use() {
        static const NetUse use = [] {
            NetUse u;
            const char *e = std::getenv("DREAM_EXTRA_NET"), *f = std::getenv("DREAM_EXTRA_NET_LOG");
            if (e && !std::strcmp(e, "off")) u.on = false;
            if (e && !std::strcmp(e, "log")) u.all = true;
            if (f && *f) u.log = std::fopen(f, "w");
            if (const char *d = std::getenv("DREAM_EXTRA_NET_DUMP"), *r = std::getenv("DREAM_EXTRA_NET_DUMP_AT"); d && *d && r) {
                u.dump = std::fopen(d, "wb");
                unsigned long long v0 = 0, v1 = 0;
                for (int n = 0; std::sscanf(r, "%llu:%llu%n", &v0, &v1, &n) == 2; r += *r == ',') u.dump_at.push_back({v0, v1}), r += n;
            }
            if (const char *d = std::getenv("DREAM_EXTRA_NET_TRY"), *r = std::getenv("DREAM_EXTRA_NET_TRY_RULES"), *q = std::getenv("DREAM_EXTRA_NET_TRY_AT"); d && *d && r && q)
                u.trial = std::make_shared<dream::boot::FlashTry>(d, r, q);
            return u;
        }();
        return use;
    }
    // The points the net looks at: the ones the window shows (FlashPoints), made again when the window's size changes. A piece on the helper's thread holds its own.
    std::shared_ptr<const dream::boot::FlashPoints> net_points;
    // The check counts in points of the picture. With a new shape all it knows is worth nothing: it begins anew, and no extra picture is shown before it has seen a whole second.
    std::uint64_t net_from = 0;
    void check_shape() {
        if (dream::boot::FlashWide::running) dream::boot::FlashWide::running->drain();  // the measure (testing) is through with the pictures of the old shape first
        if (!dream::boot::FlashCheck::shape(render_aspect_)) return;
        if (dream::boot::FlashWide::running) dream::boot::FlashWide::running->anew();
        const bool had = net != nullptr;
        net_end();
        net_from = net_time(guest_frame) + 61;  // in the net's own time: that runs on when the game goes on from another place, and the number of the vblank may be a lower one there
        if (had) net_make();  // now, so that it does see that second
    }
    // The net and all it knows are gone, and with it all its work: the sums on the graphics card (net_source) and the looks on the helper's thread. An answer that is still to be fetched stands in net_result.
    void net_end() {
        helper.wait();
        net_tell();
        net.reset(), net_less = nullptr, net_points.reset();
        net_last = {}, net_extra = {}, net_next = {}, net_mix = {}, net_moved = net_moved_before = 0;
        net_real = net_shown = 0;
    }
    // A net as the port wants it (HostControls::extra_net_sweep, extra_net_far). What was on the screen before is not in its records.
    void net_make() {
        using Net = dream::boot::FlashNet;
        if (const int how = dream::host::host_controls().extra_net_sweep & 3; how) {
            net_limit = how == 3 && (dream::host::host_controls().extra_net_sweep & 8) != 0;
            net_plain = how == 2 ? dream::boot::FlashSweepRule::gaps() : net_limit ? dream::boot::FlashSweepRule::limit() : how == 3 ? dream::boot::FlashSweepRule::more() : dream::boot::FlashSweepRule::careful(), net_mixed = net_plain.mixed();
            for (const auto& [word, rule] : {std::pair{"DREAM_EXTRA_NET_SWEEP", &net_plain}, std::pair{"DREAM_EXTRA_NET_MIX", &net_mixed}})  // testing: other numbers ("alert=5/give=8")
                if (const char* e = std::getenv(word); e && *e) std::fprintf(stderr, rule->set(e) ? "boot: the net's numbers: %s\n" : "boot: %s: a word it does not know\n", e);
            net_mixes = dream::host::host_controls().extra_net_mix && extra_off.writable;
            auto sweep = std::make_unique<dream::boot::FlashSweep>(Net::Rule{}, net_plain);
            if (how == 3) net_less = sweep.get();
            net = std::move(sweep);
        } else {
            net = std::make_unique<Net>(dream::host::host_controls().extra_net_far ? Net::Rule::far_away() : Net::Rule{});
        }
    }
    // Is there anything for the net to do? Not while the player's settings have switched its hold-backs off, unless Shift + F4 is there, which can bring them back at any moment, or a test reads the net's answers.
    bool net_wanted() const {
        const NetUse& use = net_use();
        return use.on && (!unchecked.setting || display_keys || use.log || use.dump || use.trial);
    }
    std::shared_ptr<const dream::boot::FlashPoints> points_now() {
        using Fit = dream::render::vk::PresentOptions::Fit;
        const std::uint32_t w = offscreen.width(), h = offscreen.height();
        const VkExtent2D e = window.extent();
        const std::uint32_t ww = e.width >= 16 ? e.width : 960, wh = e.height >= 12 ? e.height : 720;
        const auto& o = dream::render::vk::present_options();
        const double image = o.display_aspect > 0 ? o.display_aspect : static_cast<double>(w) / h, target = static_cast<double>(ww) / wh;
        double sx = 1, sy = 1;  // Presenter::draw_set
        if (o.fit != Fit::Stretch) ((target > image) == (o.fit == Fit::Letterbox) ? sx : sy) = (target > image) == (o.fit == Fit::Letterbox) ? image / target : target / image;
        if (!net_points || !net_points->fits(w, h, ww, wh, sx, sy, presenter.smooth))
            net_points = std::make_shared<const dream::boot::FlashPoints>(dream::boot::FlashPoints::make(w, h, ww, wh, sx, sy, presenter.smooth));
        return net_points;
    }
    // The check's small pictures come from the graphics card, worked out together with the picture (render/vk/small_picture.h, dreamcomp, 2026-12-29). Before, every picture was copied to
    // memory whole and added up there on the helper's thread, point by point: at four and five times the console's resolution that took longer than a picture is shown.
    // DREAM_EXTRA_NET_MEANS=cpu (testing): as before; both: both ways, held against each other bit by bit; wrong: the same with one weight off by its last bit, which the comparison has to find.
    static int net_means_way() {
        static const int way = [] {
            const char* e = std::getenv("DREAM_EXTRA_NET_MEANS");
            return e && !std::strcmp(e, "cpu") ? 0 : e && !std::strcmp(e, "both") ? 2 : e && !std::strcmp(e, "wrong") ? 3 : 1;
        }();
        return way;
    }
    std::shared_ptr<const dream::render::vk::SmallPlan> net_plan;           // made of ...
    std::shared_ptr<const dream::boot::FlashPoints> net_plan_points;        // ... these
    std::shared_ptr<const dream::render::vk::SmallPlan> plan_now() {
        const auto points = points_now();
        if (net_plan && net_plan_points == points) return net_plan;
        auto p = std::make_shared<dream::render::vk::SmallPlan>();
        p->width = points->w, p->height = points->h, p->across = dream::boot::FlashPoints::kW, p->down = dream::boot::FlashPoints::kH, p->most_x = points->x.most, p->most_y = points->y.most;
        const auto floats = [&](const auto& v) { for (const float f : v) p->words.push_back(std::bit_cast<std::uint32_t>(f)); };
        const auto axis = [&](const dream::boot::FlashPoints::Axis& a) { p->words.insert(p->words.end(), a.first.begin(), a.first.end()), p->words.insert(p->words.end(), a.count.begin(), a.count.end()), floats(a.weight); };
        floats(dream::boot::FlashNet::linears()), axis(points->y), axis(points->x);
        if (net_means_way() == 3) p->words.back() ^= 1u, p->words[p->words.size() / 2] ^= 1u, p->words[256 + 2 * p->down + p->down / 2 * p->most_y] ^= 1u;
        net_plan = std::move(p), net_plan_points = points;
        return net_plan;
    }
    // Before a picture is drawn: how the check gets at it.
    void net_source(dream::render::vk::Offscreen& o) {
        const int way = net && !o.readback ? net_means_way() : 0;
        o.small_plan = way ? plan_now() : nullptr;
        o.copy_too = net && (way != 1 || net_mixes);
    }
    // Did the graphics card work out this picture's means, with the points that count now?
    bool net_by_card(const dream::render::vk::Offscreen& o) {
        const auto plan = o.means_plan();
        return plan && plan == plan_now();
    }
    // On the helper's thread: the picture's means.
    bool net_read(dream::render::vk::Offscreen& o, bool card, const dream::boot::FlashPoints& points, dream::boot::FlashNet::Small& s) {
        if (!card) {
            const std::uint32_t* const p = o.pixels();
            if (p) dream::boot::FlashNet::reduce(p, points, s);
            return p != nullptr;
        }
        const float* const m = o.means();
        if (!m) return false;
        dream::boot::FlashNet::take(m, s);
        if (net_means_way() >= 2)
            if (const std::uint32_t* const p = o.pixels()) {
                static dream::boot::FlashNet::Small other;
                dream::boot::FlashNet::reduce(p, points, other);
                ++net_means_seen;
                std::uint64_t differ = 0;
                for (const auto& [a, b] : {std::pair{&s.r, &other.r}, {&s.g, &other.g}, {&s.b, &other.b}, {&s.light, &other.light}})
                    for (std::size_t i = 0; i < a->size(); ++i)
                        if (std::bit_cast<std::uint32_t>((*a)[i]) != std::bit_cast<std::uint32_t>((*b)[i])) ++differ, net_means_most = std::max(net_means_most, std::fabs((*a)[i] - (*b)[i]));
                net_means_values += differ, net_means_other += differ != 0 || s.red != other.red;
            }
        return true;
    }
    std::uint64_t net_means_seen = 0, net_means_other = 0, net_means_values = 0;  // DREAM_EXTRA_NET_MEANS=both
    float net_means_most = 0;
    // The net's time: a picture's vblank, except that it goes on where the game goes on from another place (a save state): what was on the screen before counts as ever.
    std::uint64_t net_shift = 0;
    std::uint64_t net_time(std::uint64_t vblank) const { return vblank + net_shift; }
    // The extra picture that has just been drawn is held against the net's records, on the helper's thread; the answer is fetched when it is wanted (net_answer).
    void net_begin(const std::vector<std::uint32_t>& next) {
        using Net = dream::boot::FlashNet;
        if (!net_wanted()) return;  // it is shown as it was drawn
        const auto t0 = std::chrono::steady_clock::now();
        if (!net) net_make();
        std::uint64_t at = guest_frame + 1;  // where it would be shown
        if (net_real != rendered) {          // the game's own picture before it: known since it was shown, or it comes first
            if (real_shown != rendered) ++at;
            net_note_real(at - 1);
        }
        const bool foreseen = !next.empty() && draw_next(next);
        const bool card = net_by_card(extra_off), next_card = foreseen && net_by_card(next_off);
        if (!card && !extra_off.copied()) extra_off.pixels();
        extra_ready = net_free = check_lets();  // until the answer is there; with the hold-backs off nothing waits for it, it is for the records alone
        net_open = true;
        net_at = at;
        net_result = {};
        const std::size_t size = std::size_t{offscreen.width()} * offscreen.height(), mix_points = net_mixes && net_steer && net_time(at) <= net_steer + kNetSteer && net_real == rendered && size <= 640 * 480 ? size : 0;  // the title's own drawing size only: the mixing is not done on the graphics card
        const bool steers = net_limit || (net_steer && net_time(at) <= net_steer + kNetSteer);
        net_do([this, at, time = net_time(at), foreseen, mix_points, steers, card, next_card, points = points_now()] {
            const auto t1 = std::chrono::steady_clock::now();
            NetLook& l = net_result;
            if (!net_read(extra_off, card, *points, net_extra)) return;
            l.read = true;
            const bool dump = net_use().dumps(at);
            const bool trial = net_use().trial && net_use().trial->wants(at);
            if (dump) net_dump(net_use(), at, 1, net_extra);
            if (trial) net_use().trial->put(at, 1, net_extra);
            l.looked = net->matters(net_extra, time);
            if (l.looked || dump || trial) {
                const bool q = foreseen && net_read(next_off, next_card, *points, net_next);
                l.next = q;
                if (q && dump) net_dump(net_use(), at + 1, 2, net_next);
                if (q && trial) net_use().trial->put(at + 1, 2, net_next);
            }
            if (net_less) net_less->steered(steers);
            if (l.looked) l.v = net->look(net_extra, l.next ? net_next : net_last, time);
            if (l.looked && l.v.why == Net::Why::fine && net_wide() && !net_limit) {
                const unsigned was = l.next ? net_moved : net_moved_before, now = l.next ? net_moves(net_last.light, net_next.light) : net_moved;
                if (l.speeds = net_speeds(was, now); l.speeds) l.v = {Net::Why::swing, now, 0, 0, 0};
            }
            if (mix_points && l.looked && l.next && l.v.why != Net::Why::fine) net_try_mixed(l, time, mix_points);
            l.done = std::chrono::steady_clock::now();
            net_help_ms += std::chrono::duration<double, std::milli>(l.done - t1).count();
        });
        net_own_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }
    // A wide picture turns faster at its sides, and extra pictures shown just before a fast swing count together with the game's own turns behind it: none in a step in which the view speeds up.
    static bool net_wide() { return dream::boot::FlashCheck::kW > dream::boot::FlashCheck::kBase; }
    static bool net_speeds(unsigned was, unsigned now) {
        static const unsigned up = [] {
            const char* e = std::getenv("DREAM_EXTRA_NET_WIDE_UP");  // testing: another number; 0: never
            return e && *e ? static_cast<unsigned>(std::atoi(e)) : 20u;
        }();
        return up && now >= up && now * 10 >= was * 11;
    }
    static unsigned net_moves(const std::vector<float>& a, const std::vector<float>& b) {  // per mille of the points whose brightness is another by 0.10 and more
        if (a.empty() || a.size() != b.size()) return 0;
        std::size_t n = 0;
        for (std::size_t i = 0; i < a.size(); ++i) n += std::fabs(a[i] - b[i]) >= dream::boot::FlashCheck::kStep;
        return static_cast<unsigned>(n * 1000 / a.size());
    }
    // On the helper's thread: the picture is held back as it was drawn; does it pass mixed with the game's pictures before and after it (HostControls::extra_net_mix)?
    static constexpr unsigned kNetMix = 25;  // per cent of the mean of the two
    struct NetLook;
    void net_try_mixed(NetLook& l, std::uint64_t time, std::size_t n) {
        using Small = dream::boot::FlashNet::Small;
        for (std::vector<float> Small::*c : {&Small::light, &Small::r, &Small::g, &Small::b}) dream::boot::mix_means(net_last.*c, net_extra.*c, net_next.*c, kNetMix, net_mix.*c);
        net_mix.red = net_last.red || net_extra.red || net_next.red;
        auto& sweep = static_cast<dream::boot::FlashSweep&>(*net);
        sweep.use(net_mixed);
        const auto v = net->look(net_mix, net_next, time);
        sweep.use(net_plain);
        if (v.why != dream::boot::FlashNet::Why::fine) return;
        const std::uint32_t *a = offscreen.pixels(), *h = extra_off.pixels(), *b = next_off.pixels();
        if (!a || !h || !b) return;
        dream::boot::mix_pictures(a, h, b, n, kNetMix, net_mix_px);
        std::swap(net_extra, net_mix);  // what is shown goes into the records
        l.v = {}, l.mixed = kNetMix;
    }
    // The player steers: the stick is out of its middle or the D-pad held, for the game's next vblank. Pictures are mixed only then and for a moment behind it: a film or a scene stays as it is without the mixing.
    static constexpr std::uint64_t kNetSteer = 90;  // vblanks
    void net_steers(const dream::maple::ControllerState& p) {
        // A trigger held steers the view too: one of the two zooms (the player chooses in the game which one), the other makes the character run, and then a direction is held as well. (dreamcomp, 2026-12-29)
        static const bool zoom = [] { const char* e = std::getenv("DREAM_EXTRA_NET_ZOOM"); return !e || *e != '0'; }();  // testing: 0 = as before
        const bool scene = net_less && (dream::host::host_controls().extra_net_sweep & 4) != 0;  // the title takes the view itself, and its port asks for the same as while the player steers (dreamcomp, 2026-12-29)
        if ((net_mixes || net_less) && (scene || std::abs(p.joy_x - 128) > 16 || std::abs(p.joy_y - 128) > 16 || (~p.buttons & 0xF0) != 0 || (zoom && (p.ltrigger > 40 || p.rtrigger > 40)))) net_steer = net_time(guest_frame) + 1;
    }
    // The answer, right before the picture would be shown, or before the next one is drawn.
    void net_answer() {
        using Net = dream::boot::FlashNet;
        if (!net_open) return;
        net_open = false;
        const auto t0 = std::chrono::steady_clock::now();
        helper.wait();
        const NetUse& use = net_use();
        const NetLook& l = net_result;
        bool fine = l.read && l.v.why == Net::Why::fine;
        if (fine && l.mixed) {
            fine = extra_off.put(net_mix_px.data());
            net_mixed_shown += fine;
        }
        const double ms = net_own_ms + std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        net_ms += ms;
        net_ms_max = std::max(net_ms_max, ms);
        ++net_seen;
        if (l.looked) ++net_looked;
        const bool let = !fine && l.read && (net_free || check_lets());  // the hold-backs are off, by the settings or by Shift + F4: shown all the same, and the records take it in as what it is
        unchecked.shown += let, unchecked.all += let;
        if (!fine && !let) net_keep(net_at, l.v);
        if (use.log) {
            static const char* const name[] = {"fine", "level", "red", "single", "flash", "swing", "apart", "forecast"};
            std::fprintf(use.log, l.mixed ? "%llu %s %s share %u size %u at %u %u | %.2f ms, mixed %u\n" : let ? "%llu %s %s share %u size %u at %u %u | %.2f ms, let\n" : "%llu %s %s share %u size %u at %u %u | %.2f ms\n", static_cast<unsigned long long>(net_at), l.speeds ? "speeds" : l.read ? name[static_cast<std::size_t>(l.v.why)] : "unread",
                         l.looked ? l.next ? "looked" : "looked, no next" : "-", l.v.share, l.v.size, l.v.x, l.v.y, ms, l.mixed);
        }
        if (!net_free) extra_ready = fine || use.all || let, extra_done = l.done;
        if (!fine && !let && !catching.dir.empty()) {
            static const char* const what[] = {"fine", "brightness", "red", "a single bright or dark picture", "a flash", "a large area back and forth", "too far from the normal game's record", "too many changes could follow within the second", "?"};
            char why[160];
            std::snprintf(why, sizeof why, "held back by the check against flashing: %s, %.1f %% of a field of %u %% at %u, %u", what[std::min<std::size_t>(static_cast<std::size_t>(l.v.why), 7)],
                          static_cast<double>(l.v.share) / 10.0, l.v.size, l.v.x, l.v.y);
            if (l.speeds) std::snprintf(why, sizeof why, "held back in the wide picture: the view speeds up, %.1f %% of the points change", static_cast<double>(l.v.share) / 10.0);
            catching.note(std::string("extra picture ") + why);
            catching.held(extra_for * 2 + 1, why);
        }
    }
    // What was kept back goes into the program's log, one line for pictures that lie close together.
    void net_keep(std::uint64_t at, const dream::boot::FlashNet::Verdict& v) {
        ++net_kept[static_cast<std::size_t>(v.why)];
        if (net_group.n && at > net_group.last + 30) net_tell();
        if (!net_group.n) net_group = {at, at, 0, {}};
        net_group.last = at;
        ++net_group.n;
        if (v.share >= net_group.worst.share) net_group.worst = v;
    }
    void net_tell() {
        if (!net_group.n) return;
        static const char* const name[] = {"unread", "it would have gone up and down by", "red would have gone up and down by", "it stood out by", "it would have flashed with", "it would have swung by", "the memory of the pictures would have come apart by"};
        const auto& v = net_group.worst;
        std::fprintf(stderr, "safety net: vblank %llu to %llu: %u extra pictures kept back; at most %s %.1f %% of a field of %u %% at %u %u\n", static_cast<unsigned long long>(net_group.first),
                     static_cast<unsigned long long>(net_group.last), net_group.n, name[static_cast<std::size_t>(v.why)], v.share / 10.0, v.size ? v.size : 33, v.x, v.y);
        net_group = {};
    }
    // The game's own picture that stands in `offscreen` goes into the net's records.
    void net_note_real(std::uint64_t vblank) {
        if (!net || net_real == rendered) return;
        const bool card = net_by_card(offscreen);
        if (!card && !offscreen.copied() && !offscreen.pixels()) return;  // drawn before the net was there: the copy needs the graphics card's queue
        net_real = rendered;
        ++net_reals;
        net_do([this, vblank, time = net_time(vblank), card, points = points_now()] {
            if (!(card ? offscreen.means() != nullptr : offscreen.pixels() != nullptr)) return;
            const auto t0 = std::chrono::steady_clock::now();
            if (net_wide()) net_was = net_last.light;
            net_read(offscreen, card, *points, net_last);
            if (net_wide()) net_moved_before = net_moved, net_moved = net_moves(net_was, net_last.light);
            net->real(net_last, time);
            if (net_use().dumps(vblank)) net_dump(net_use(), vblank, 0, net_last);
            if (net_use().trial && net_use().trial->wants(vblank)) net_use().trial->put(vblank, 0, net_last);
            net_real_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        });
    }
    // DREAM_EXTRA_NET_THREAD=0 (testing): on the game's own thread.
    void net_do(std::function<void()> piece) {
        static const bool own = [] {
            const char* e = std::getenv("DREAM_EXTRA_NET_THREAD");
            return !(e && *e == '0');
        }();
        if (own) helper.start(std::move(piece));
        else piece();
    }
    // Hands the picture expected next to the graphics card.
    bool draw_next(const std::vector<std::uint32_t>& next) {
        if (next_off.width() != offscreen.width() || next_off.height() != offscreen.height()) {
            next_off.destroy();
            if (!next_off.create(window.context(), offscreen.width(), offscreen.height())) {
                next_off.destroy();
                return false;
            }
        }
        next_off.readback = offscreen.readback || net_means_way() == 0;
        net_source(next_off);
        next_list.reset();
        next_list.feed_stream(next.data(), next.size());
        dream::render::add_background(next_list.frame(), render_regs.data(), memory_.vram(), dream::mem::DcMemory::kVramSize);
        dream::host::host_controls().extra_is_next = true;
        bool whole = true;
        for (auto* e : dream::host::extensions()) whole = e->on_extra_frame(next_list.frame()) && whole;
        dream::host::host_controls().extra_is_next = false;
        if (!whole) return false;
        return next_off.render(renderer, next_list.frame(), geometry);
    }
    // The renderer's picture to show at this vblank.
    dream::render::vk::Offscreen& picture() { return showing_extra ? extra_off : offscreen; }

    // True for a buffer the renderer has drawn into at some point. A title alternates between two
    // and does not swap the displayed one on every render, so asking whether the displayed buffer
    // is *the* most recent target is too strict; asking whether it is one of ours is the question
    // that matters. A buffer we have never rendered to holds pixels the title put there itself,
    // and those have to come out of video memory.
    bool rendered_into(std::uint32_t address) const {
        for (std::uint32_t a : targets_)
            if (a == address)
                return true;
        return false;
    }

    // Where the frame went, and optionally the frame itself. The address is always worked out,
    // because presentation needs to know which buffer holds what the renderer drew.
    void write_back(bool drawn = true) {
        dream::render::FramebufferInfo display;
        std::uint32_t w = kGuestWidth, h = kGuestHeight;
        if (dream::render::describe_framebuffer(pvr_.reg_block(), display)) {
            w = display.width;
            h = display.height;
        }
        dream::render::FramebufferInfo target;
        if (!dream::render::describe_write_framebuffer(pvr_.reg_block(), w, h, target))
            return;
        target_address = target.address;
        if (!rendered_into(target.address) && targets_.size() < 8)
            targets_.push_back(target.address);
        if (!writeback || !drawn)
            return;
        if (!dream::render::encode_framebuffer(target, offscreen.pixels(), offscreen.width(),
                                               offscreen.height(), memory_.vram(),
                                               dream::mem::DcMemory::kVramSize))
            return;
        ++written_back;
        // Whatever the cache decoded from those bytes is now out of date. A title that is merely
        // double buffering has nothing cached there and loses nothing; a title rendering a texture
        // gets the frame it just drew.
        const std::uint32_t bytes =
            (target.width + target.modulus) * target.height * bytes_per_written_pixel(target);
        // DREAM_NO_WRITEBACK_INVALIDATE holds the cache across the write, to tell a texture that
        // went wrong here apart from one that was already wrong: if the picture does not change,
        // the fault is not in this step.
        if (!std::getenv("DREAM_NO_WRITEBACK_INVALIDATE"))
            renderer.textures().invalidate_range(target.address, target.address + bytes);
    }

    // Window events and pad state, once per frame (dreamcomp). The vblank hook calls this after
    // its pacing sleep, just before the guest's pads are read, so the input the game sees is
    // sampled right before it runs the frame rather than a whole sleep earlier; present() then
    // works on that same poll (its hotkeys are edges computed per poll, so a second poll would
    // lose them). Returns false when the user has closed the window.
    bool poll_input() {
        input_polled = true;
        bool open = window.poll();
        // Closing waits for the memory card (dreamcomp, 2026-12-22): a game saves a file as many
        // block writes over a second or more, and ending the run between two of them leaves a
        // half-saved file on the card. A close (the window's X, Alt+F4, a port's quit) is held
        // while the card has been written in the last second, for at most thirty seconds.
        if (!open)
            closing = true;
        if (closing) {
            if (!standing && card_busy()) {  // held by F6: only ever while the card is whole, and no vblank would pass to end the wait
                window.keep_open();
                open = true;
            } else {
                open = false;
            }
        }
        return window_open = open;
    }
    const dream::maple::MemoryCard* card = nullptr;
    std::uint64_t card_writes_seen = 0, card_write_frame = 0, close_frame = 0;
    bool closing = false, close_held_logged = false;
    // Called every poll: notes when the card was last written.
    bool card_busy() {
        if (!card)
            return false;
        if (close_frame == 0)
            close_frame = guest_frame + 1;
        const bool busy = guest_frame < card_write_frame + 60 && guest_frame < close_frame + 1800;
        if (busy && !close_held_logged) {
            std::printf("window: closing waits for the memory card write to finish\n");
            close_held_logged = true;
        }
        return busy;
    }
    void note_card_writes() {
        if (card && card->block_writes != card_writes_seen) {
            card_writes_seen = card->block_writes;
            card_write_frame = guest_frame;
        }
    }

    // Vertical blank: show what the video hardware would be scanning out, and read the keyboard.
    // Returns false when the user has closed the window.
    bool present(std::uint64_t frame, std::uint64_t guest_cycles) {
        guest_frame = frame;
        if (!standing) catching.vblank(frame);
        if (catch_done.exchange(false)) done_until = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        note_card_writes();
        if (rendered != render_mark) {  // a new render since the last vblank (dreamcomp)
            const std::uint64_t gap = frame - render_mark_frame;
            if (render_mark != 0 && gap >= 1 && gap <= 6)
                render_every_x16 = (render_every_x16 * 7 + static_cast<std::uint32_t>(gap) * 16) / 8;
            render_mark = rendered;
            render_mark_frame = frame;
        }
        if (!input_polled)
            poll_input();
        input_polled = false;
        if (!window_open)
            return false;
        if (display_keys) native_now();
        retarget();
        update_counter(guest_cycles);
        pump_menu();

        dream::render::FramebufferInfo fb;
        const bool described = dream::render::describe_framebuffer(pvr_.reg_block(), fb);
        // The guest is displaying the buffer the renderer drew into, so show what was drawn rather
        // than a copy of it squeezed back through the guest's pixel format. This is also what makes
        // --scale visible: the window gets the full rendered resolution.
        // Not while a rebuilt target waits for its first render: its image is not drawn yet.
        from_renderer = described && fb.enabled && rendered_into(fb.address) && !await_render;
        const bool stands_in = await_render && stood_w != 0 && described && fb.enabled;  // retarget(): the picture that stood before
        // An extra picture (dreamcomp) follows the game's picture it was made for, once that one has been
        // shown, and stays until the game's next one.
        // While the game is held (F6) the picture that stands is shown again, never the next one.
        if (net_open && !net_free && from_renderer && extra_for == rendered && real_shown == rendered) net_answer();
        showing_extra = from_renderer && extra_ready && extra_for == rendered && (standing ? showing_extra : real_shown == rendered);
        if (std::FILE* f = render_log())
            std::fprintf(f, "P %llu %08x %llu %d %d\n", static_cast<unsigned long long>(guest_frame), described ? fb.address : 0u, static_cast<unsigned long long>(rendered), from_renderer ? 1 : 0, showing_extra ? 1 : 0);
        if (from_renderer) {
            shown = fb;
            shown.width = offscreen.width();
            shown.height = offscreen.height();
            have_frame = true;
        } else if (stands_in) {
            shown = fb;
            shown.width = stood_w;
            shown.height = stood_h;
            have_frame = true;
        } else if (described && fb.enabled &&
                   dream::render::decode_framebuffer(fb, memory_.vram(),
                                                     dream::mem::DcMemory::kVramSize, pixels)) {
            shown = fb;
            have_frame = true;
            ++decoded_frames;
        } else if (have_frame) {
            // The game has nothing on its screen: it is switched off (dreamcomp, 2026-12-27). Black, as a television is. Before, the window went on showing whatever had last been handed over
            // through memory: after the Escape menu had been open once, the picture from that moment. DREAM_TEST_OFF_OLD=1: as before (testing).
            static const bool off_old = std::getenv("DREAM_TEST_OFF_OLD") != nullptr;
            if (!off_old) {
                pixels.assign(std::size_t{kGuestWidth} * kGuestHeight, 0xFF000000u);
                shown = fb;
                shown.width = kGuestWidth;
                shown.height = kGuestHeight;
                ++dark_frames;
            }
        }
        if ((pause_on || display_keys) && !standing)
            shown_id = picture_id();
        if (!have_frame)
            return true;  // nothing displayable yet: the window keeps its cleared background

        // The in-between frame goes first, before the real frame's swapchain image is acquired
        // (acquiring twice would wait on a fence the first acquire just reset).
        const bool overlay_up = overlay_open();
        // An open overlay owns the keyboard and pads; the game keeps running with them released.
        window.set_game_input_blocked(overlay_up);
        // 60 fps cap (dreamcomp, owner's choice 2026-12-20): an in-between frame is only shown when
        // the game draws every other vblank or slower, so 30 fps play becomes an even 60 and 60 fps
        // play stays 60. Without the cap, 60 fps stretches also got one, and the presented rate
        // wandered (about 90 on a 240 Hz display). DREAM_INTERP_UNCAPPED=1 lifts the cap.
        static const bool uncapped = std::getenv("DREAM_INTERP_UNCAPPED") != nullptr;
        if (interp_ready && !uncapped && render_every_x16 < 24) {
            interp_ready = false;
            ++interp_capped;
        }
        // Even pacing (dreamcomp): in 30 fps play a shown in-between frame puts the real frame one
        // vblank later. When the in-between frame is turned down (not trusted), presenting the real
        // frame at once put it a vblank early instead, so real frames wandered between two phases
        // and motion stepped unevenly (the player's recording, 2026-12-20). Keep the phase: leave the
        // previous picture up for this vblank and show the real frame at the next, as when an
        // in-between frame is shown. Camera cuts are not held. DREAM_INTERP_NO_HOLD=1 turns it off.
        {
            static const bool no_hold = std::getenv("DREAM_INTERP_NO_HOLD") != nullptr;
            static const bool old_pace_h = std::getenv("DREAM_INTERP_OLD_PACE") != nullptr;
            if (interpolate && !standing && interp_rejected && !no_hold && !old_pace_h && from_renderer &&
                !offscreen.readback && !menu.is_open() && !overlay_up && render_every_x16 >= 24) {
                interp_rejected = false;
                ++interp_held;
                hold_real = true;
                return true;
            }
            if (!standing)
                interp_rejected = false;
        }
        if (interpolate && !standing && interp_ready && from_renderer && !offscreen.readback &&
            !menu.is_open() && !overlay_up) {
            interp_ready = false;
            std::uint32_t iimage = 0;
            VkCommandBuffer icmd = VK_NULL_HANDLE;
            if (window.begin_frame(iimage, icmd)) {
                VkClearValue iclear[2]{};
                iclear[0].color = {{0.0f, 0.0f, 0.0f, 1.0f}};
                iclear[1].depthStencil = {0.0f, 0};
                VkRenderPassBeginInfo ib{};
                ib.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
                ib.renderPass = window.render_pass();
                ib.framebuffer = window.framebuffer(iimage);
                ib.renderArea.extent = window.extent();
                ib.clearValueCount = 2;
                ib.pClearValues = iclear;
                vkCmdBeginRenderPass(icmd, &ib, VK_SUBPASS_CONTENTS_INLINE);
                const VkViewport iv{0.0f, 0.0f, static_cast<float>(window.extent().width),
                                    static_cast<float>(window.extent().height), 0.0f, 1.0f};
                const VkRect2D isc{{0, 0}, window.extent()};
                vkCmdSetViewport(icmd, 0, 1, &iv);
                vkCmdSetScissor(icmd, 0, 1, &isc);
                presenter.draw_view(icmd, interp_off.sampled_view(), interp_off.width(),
                                    interp_off.height(), window.extent());
                vkCmdEndRenderPass(icmd);
                if (!window.end_frame(iimage))
                    window.recreate_swapchain();
                ++interp_presented;
                {
                    const auto now = std::chrono::steady_clock::now();
                    if (last_present.time_since_epoch().count() != 0) {
                        gap_to_interp_ms += std::chrono::duration<double, std::milli>(
                                                now - last_present).count();
                        ++gap_to_interp_n;
                    }
                    last_interp_present = now;
                }
                // A game that draws every other vblank (dreamcomp; Shenmue draws at 30 fps): the
                // real frame waits for the next vblank, so the in-between frame and the real one
                // are each shown for one vblank. Before, the real frame followed the in-between
                // one at once (its fixed half-60 Hz delay had long passed by then), and the pair
                // went out back to back with nothing for 33 ms after: motion still stepped at 30.
                // Waiting for the vblank instead of sleeping leaves the guest's timing alone.
                // DREAM_INTERP_OLD_PACE=1 keeps the old pacing, for comparison.
                static const bool old_pace = std::getenv("DREAM_INTERP_OLD_PACE") != nullptr;
                if (!old_pace && render_every_x16 >= 24) {  // 1.5 vblanks or more between renders
                    hold_real = true;
                    return true;
                }
                if (pace_interpolation) {
                    const auto due = last_present + std::chrono::microseconds(8342);
                    if (due > std::chrono::steady_clock::now())
                        std::this_thread::sleep_until(due);
                }
            }
        }
        hold_real = false;
        std::uint32_t image = 0;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        if (!window.begin_frame(image, cmd)) {
            window.recreate_swapchain();
            return true;
        }
        // Direct present (dreamcomp): a rendered frame nothing needs on the host is sampled where it
        // is, on the GPU. Overlays drawn on the CPU and framebuffer write-back still take the copy.
        // An overlay that can hand over a window-sized image is blended on the GPU (dreamcomp),
        // so it does not force the frame back to the CPU.
        const std::uint32_t* overlay_px = nullptr;
        bool overlay_changed = false;
        if (overlay_up) {
            const VkExtent2D ext = window.extent();
            for (auto* e : overlays)
                if (e->overlay_open() &&
                    (overlay_px = e->overlay_image(ext.width, ext.height, overlay_changed)))
                    break;
            if (overlay_px && (overlay_changed || overlay_w != ext.width ||
                               overlay_h != ext.height)) {
                overlay_w = ext.width;
                overlay_h = ext.height;
                overlay_dirty = true;
            }
        }
        const bool cpu_overlay = overlay_up && !overlay_px;
        // The frame counter is a layer of its own (dreamcomp): drawing it into the picture meant
        // reading every rendered frame back from the GPU, which slowed Shenmue to ~50 fps and
        // starved its sound.
        const bool direct =
            from_renderer && !offscreen.readback && !menu.is_open() && !cpu_overlay;
        if (!direct) helper.wait();
        const std::uint32_t* source =
            direct ? nullptr : from_renderer ? picture().pixels() : stands_in ? stood.data() : pixels.data();
        // Composited into the frame as it is handed to the GPU, so it costs no extra copy of the
        // picture. Deliberately not into the buffers screenshot() and capture() read: F12 and F11
        // are meant to produce the game's own pixels, which is what makes one comparable with
        // another and usable as a reference image.
        if (direct) {
            // nothing to upload
        } else if (cpu_overlay && source) {
            // dreamcomp: an extension overlay blends into the frame, which means reading it back.
            // The staging buffer `decorate` hands over is write-combined on some GPUs (reads cost
            // ~100x), so the overlay works on a cached host copy that is then uploaded as is.
            overlay_frame.assign(source, source + static_cast<std::size_t>(shown.width) *
                                                      shown.height);
            std::uint32_t* px = overlay_frame.data();
            for (auto* e : overlays)
                if (e->overlay_open())
                    e->draw_overlay(px, shown.width, shown.height, window.extent().width,
                                    window.extent().height);
            if (menu.is_open())
                menu.draw(px, shown.width, shown.width, shown.height, window.devices());
            presenter.upload(cmd, px, shown.width, shown.height);
        } else if (menu.is_open())
            presenter.upload(cmd, source, shown.width, shown.height,
                             [this](std::uint32_t* px, std::uint32_t w, std::uint32_t h) {
                                 menu.draw(px, w, w, h, window.devices());
                             });
        else
            presenter.upload(cmd, source, shown.width, shown.height);
        // The overlay image goes up only when the menu redrew or the window changed size.
        if (overlay_px && overlay_dirty) {
            overlay_presenter.upload(cmd, overlay_px, overlay_w, overlay_h);
            overlay_dirty = false;
        }
        // What the debug keys show (displays.h), a layer of its own.
        const std::uint32_t* displays_px = nullptr;
        if (display_keys && !menu.is_open()) {
            bool changed = false;
            displays_px = displays.layer(std::chrono::steady_clock::now(), changed);
            if (displays_px && changed)
                displays_presenter.upload(cmd, displays_px, kGuestWidth, kGuestHeight);
        }
        // The counter's image goes up only when its text changes (twice a second at most).
        const bool counter_up = show_fps && !menu.is_open();
        const int marks_down = counter_up ? 32 : displays_px ? displays.down() : 0;
        // The mark of a held game (F6), in the same layer.
        static const bool no_mark = std::getenv("DREAM_TEST_PAUSE_NO_MARK") != nullptr;
        const bool mark_up = pause_on && !no_mark && !menu.is_open() && pause_keys.mark(std::chrono::steady_clock::now());
        const bool done_up = !no_mark && !menu.is_open() && std::chrono::steady_clock::now() < done_until;
        if (counter_up || mark_up || done_up) {
            char line[64] = "";
            if (counter_up)
                std::snprintf(line, sizeof line, "%.1f FPS  %.2fX", fps_shown, speed_shown);
            const std::string wanted = std::string(line) + (mark_up ? "||" : "") + (done_up ? "#" : "") + (marks_down ? "v" : "");
            if (counter_text != wanted) {
                counter_text = wanted;
                counter_px.assign(static_cast<std::size_t>(kGuestWidth) * kGuestHeight, 0u);
                if (counter_up)
                    draw_counter(counter_px.data(), kGuestWidth, kGuestHeight);
                if (mark_up)
                    draw_mark(counter_px.data(), kGuestWidth, kGuestHeight, marks_down);
                if (done_up)
                    draw_done(counter_px.data(), kGuestWidth, kGuestHeight, marks_down);
                counter_presenter.upload(cmd, counter_px.data(), kGuestWidth, kGuestHeight);
            }
        } else {
            counter_text.clear();
        }
        const std::vector<dream::host::Mark>* marks = nullptr;
        if (const auto& ask = dream::host::host_controls().marks; ask && window.extent().height) {
            marks = &ask(window.extent().width, window.extent().height);
            for (std::size_t i = 0; i < marks->size() && i < mark_presenters.size(); ++i)
                if (const auto& k = (*marks)[i]; k.w && k.made != marks_up[i] && mark_presenters[i].upload(cmd, k.rgba.data(), k.w, k.h))
                    marks_up[i] = k.made;
        }
        VkClearValue clears[2]{};
        clears[0].color = {{0.0f, 0.0f, 0.0f, 1.0f}};
        clears[1].depthStencil = {0.0f, 0};
        VkRenderPassBeginInfo rpbi{};
        rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass = window.render_pass();
        rpbi.framebuffer = window.framebuffer(image);
        rpbi.renderArea.extent = window.extent();
        rpbi.clearValueCount = 2;
        rpbi.pClearValues = clears;
        vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
        const VkViewport viewport{0.0f,
                                  0.0f,
                                  static_cast<float>(window.extent().width),
                                  static_cast<float>(window.extent().height),
                                  0.0f,
                                  1.0f};
        const VkRect2D scissor{{0, 0}, window.extent()};
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        if (direct)
            presenter.draw_view(cmd, picture().sampled_view(), offscreen.width(), offscreen.height(),
                                window.extent());
        else
            presenter.draw(cmd, window.extent());
        if ((counter_up || mark_up || done_up) && !counter_text.empty())
            counter_presenter.draw(cmd, window.extent());
        if (displays_px)
            displays_presenter.draw(cmd, window.extent());
        if (marks) {
            for (std::size_t i = 0; i < marks->size() && i < mark_presenters.size(); ++i)
                if (const auto& k = (*marks)[i]; k.w && marks_up[i]) {
                    const VkViewport at{static_cast<float>(k.x), static_cast<float>(k.y), static_cast<float>(k.w), static_cast<float>(k.h), 0.0f, 1.0f};
                    vkCmdSetViewport(cmd, 0, 1, &at);
                    mark_presenters[i].draw(cmd, {k.w, k.h});
                }
            vkCmdSetViewport(cmd, 0, 1, &viewport);
        }
        if (overlay_px)
            overlay_presenter.draw(cmd, window.extent());
        vkCmdEndRenderPass(cmd);
        // The chain no longer fits the window: made anew at the end, once this picture has been read (dreamcomp, 2026-12-28). Before, the measure, F9 and F12 read an empty picture of the new chain.
        const bool fits = window.end_frame(image);
        last_present = std::max(std::chrono::steady_clock::now(), window.promised());
        if (last_interp_present.time_since_epoch().count() != 0) {
            gap_from_interp_ms += std::chrono::duration<double, std::milli>(
                                      last_present - last_interp_present).count();
            ++gap_from_interp_n;
            last_interp_present = {};
        }
        ++presented;
        if (display_keys) {
            displays_again = guest_frame == displays_vblank ? displays_again + 1 : 0;
            displays_vblank = guest_frame;
            if (standing || displays_again > 1)
                displays.afresh();  // held by a key or a menu: that is no slow game
            else
                displays.picture(shown_id, static_cast<double>(guest_cycles) / 200e6, last_present);
            displays.sound(sound_lost, last_present);
        }
        if (showing_extra) {
            ++extra_presented;
            extra_seen = rendered;
            if (net && net_shown != rendered) {
                net_do([this, time = net_time(guest_frame)] { net->extra(net_extra, time); });
                net_shown = rendered;
            }
        } else if (from_renderer) {
            real_shown = rendered;
            net_note_real(guest_frame);
        }
        gate_note();
        quick_shown();
        if (!catching.dir.empty()) catch_note();
        if (display_keys && window.pressed(dream::render::vk::Control::ToggleFps)) {
            displays.rate_key();
        } else if (window.pressed(dream::render::vk::Control::ToggleFps)) {
            show_fps = !show_fps;
            fps_mark = {};  // start the next average fresh rather than from whenever it last ran
        }
        if (window.pressed(dream::render::vk::Control::Screenshot))
            screenshot();
        if (window.pressed(dream::render::vk::Control::Capture))
            capture();
        if (screenshot_at.count(presented))
            screenshot();
        if (capture_at && presented == capture_at)
            capture();
        if (!fits) window.recreate_swapchain();
        return true;
    }

    // F9 (capture.h): what the window has just shown, for the last ten seconds and for the pictures being taken.
    void catch_note() {
        const std::uint64_t id = picture_id();
        if (id != catch_shown && !standing) {
            catch_shown = id;
            catching.note(!from_renderer ? "shown: what the game wrote into its picture itself" : (showing_extra ? "shown: the extra picture after " : "shown: the game's own picture ") + std::to_string(rendered));
        }
        if (!from_renderer || !catching.wants_window(id)) return;
        std::vector<std::uint8_t> px;
        std::uint32_t w = 0, h = 0;
        if (window.read_pixels(px, w, h)) catching.window(id, guest_frame, std::move(px), w, h);
        else catching.window(id, guest_frame, {0, 0, 0}, 1, 1);
    }
    // F9: the next three pictures; while the game is held, the picture that stands and the ones a step from here.
    void catch_key() {
        if (!catching.ask() || !standing || !from_renderer || last_stream.empty() || last_kept) return;
        catching.picture(false, rendered * 2, last_stream, decoder.frame(), geometry, renderer, window.context(), memory_.vram(), dream::mem::DcMemory::kVramSize, offscreen);
        if (showing_extra) catching.held(rendered * 2, "in the window right before the key was pressed");
        if (showing_extra)
            catching.picture(true, rendered * 2 + 1, extra_stream, extra_list.frame(), geometry, renderer, window.context(), memory_.vram(), dream::mem::DcMemory::kVramSize, extra_off);
        pause_keys.step_key(false);
    }
    // Save states (save_state.h): the picture that stands in the window. The game may not draw a new one for a while, and a render without a list keeps the last one.
    // After loading the next render draws as always; until then no in-between picture can be made (last_kept), and the net against flashing begins afresh with it.
    void state(dream::StateIo& s) {
        std::uint32_t w = 0, h = 0;
        std::vector<std::uint32_t> px;
        if (!s.loading() && rendered && !await_render && offscreen.has_frame()) {
            helper.wait();
            if (const std::uint32_t* p = offscreen.pixels()) w = offscreen.width(), h = offscreen.height(), px.assign(p, p + std::size_t{w} * h);
        }
        s(w, h, last_to_screen, target_address);
        s.list(targets_);
        s.list(px);
        if (!s.loading() || !s.ok()) return;
        if (px.empty() || px.size() != std::size_t{w} * h) {  // nothing had been drawn yet: what stands in the target now is of another place
            await_render = true;
            return;
        }
        if (other_shape(w, h, offscreen.width(), offscreen.height())) old_shape = 1;  // so may the list the game was making then
        resize(px, w, h, offscreen.width(), offscreen.height());  // it may have been made at another Resolution
        helper.wait();
        window.context().wait_idle();  // the window may still be reading the picture that stands there
        if (!offscreen.put(px.data()))
            return void(std::fprintf(stderr, "save state: the picture it was made with (%u x %u) can't be shown: the next one the game draws will\n", w, h));
        ++rendered;
        await_render = false;
        if (stood_w) stood = {}, stood_w = stood_h = 0;
        last_kept = have_frame = true;
    }
    // The game goes on from another place (save_state.h, by number). Before it: what is under way for the place it leaves is let go. The net against flashing keeps its records:
    // they say what has been on the screen.
    void leave() {
        helper.wait();
        net_tell();
        net_open = extra_ready = showing_extra = false;
        interp_ready = have_prev = hold_real = interp_rejected = false;
        even.waits = false;
    }
    // After it: `left` was the last vblank there, `now` is the last one here, `cycles` the console's clock. Every number of a vblank kept for later belongs to the other place.
    void arrive(std::uint64_t left, std::uint64_t now, std::uint64_t cycles) {
        net_shift += left + 1 - now;
        guest_frame = now;
        sync.last_cycles = cycles;
        clock_afresh = true;
        even.vblank = now + 1;
        even.due = {};
        even.waits = even.own = false;
        even.guess = even.shown = even.shown_render = 0;
        render_mark_frame = 0;
        fps_mark = {};
        displays.afresh();
        if (card) card_writes_seen = card->block_writes;
        card_write_frame = close_frame = 0;
    }
    // A stretch at full speed (fast_wait.h), once a vblank. True: this vblank belongs to it; its picture is not shown, the one on the window stays. It begins where that is one of the game's own, so
    // none between two of them is left standing, and the net's records then hold nothing that has not been shown. At its end they (and the flash measure) are told how long it really was: by the
    // game's clock it lasted several times that, and they would forget too early what was on the screen before it. `clocked`: the run keeps to real time; else (a test) a fifth, as for the sound.
    FastWaitRun fast;
    bool fast_vblank(std::uint64_t frame, bool clocked) {
        const bool was = fast.on;
        const auto now = std::chrono::steady_clock::now();
        if (!fast.wanted) fast.waited = 0;
        static const bool bad = std::getenv("DREAM_TEST_FAST_BAD") != nullptr;  // testing: it begins at once, whatever stands, and the records are told nothing, to show that the comparisons notice it
        fast.on = fast.wanted && (was || bad || !shows_render() || (real_shown == rendered && !showing_extra) || ++fast.waited > 8);
        dream::host::fast_wait().on = fast.on;
#ifdef DREAM_WITH_AUDIO
        if (fast.on || was) sound_pace.vblank(fast.on, sound && clocked, sound ? sound->queued_samples() : 0u, sound ? sound->target : 0u);
#endif
        if (fast.on) {
            if (!was) {
                leave();  // a picture between two that was ready is not shown any more
                fast.began = now;
                fast.vblanks = 0;
            }
            ++fast.vblanks;
            guest_frame = frame;
            note_card_writes();
            return true;
        }
        if (was) {
            const double s = std::chrono::duration<double>(now - fast.began).count();
            const std::uint64_t real = clocked ? static_cast<std::uint64_t>(std::llround(s * 59.94)) : fast.vblanks / 5;
            if (!bad) net_shift -= fast.vblanks - std::clamp<std::uint64_t>(real, 1, fast.vblanks);
            fps_mark = {};
            displays.afresh();
            std::fprintf(stderr, "fast wait: %llu pictures in %.2f s\n", static_cast<unsigned long long>(fast.vblanks), s);
        }
        return false;
    }
    // Is there a picture in the net's records that has not been on the screen yet? For a vblank or two after it was drawn (net_begin).
    bool net_ahead() const { return net && from_renderer && net_real == rendered && real_shown != rendered; }
    // Native graphics (F3): the picture as the Dreamcast drew it. Resolution at Original and no smooth motion; pressed once more, all of it is as it was. The half steps are no part
    // of it. Nothing is written into the settings: a new start goes by them, and a choice applied in the menu ends it.
    struct Native {
        bool asked = false, on = false;
        unsigned scale = 1;        // what was in force before
        bool interpolate = false;  // likewise
        bool wide = false;         // likewise: a picture wider than 4:3
        std::chrono::steady_clock::time_point changed{};
    } native;
    void native_key() {
        native.asked = !native.asked;  // twice before it could come: as if it had not been pressed
        if (native.asked && standing) displays.say({"THE GRAPHICS CHANGE WHEN THE GAME GOES ON"});
    }
    // At a vblank, not while the game is held. It changes the whole picture: never more often than every two seconds.
    void native_now() {
        const auto now = std::chrono::steady_clock::now();
        if (!native.asked || standing || menu.is_open() || overlay_open()) return;
        if (native.changed.time_since_epoch().count() != 0 && now - native.changed < std::chrono::seconds(2)) return;
        native.asked = false;
        if (!native.on && scale_ == 1 && !interpolate && render_aspect_ < 1.34f) return displays.say({"GRAPHICS ARE ALREADY NATIVE", "ORIGINAL RESOLUTION, 4:3"});
        native.changed = now;
        native.on = !native.on;
        native.wide = !native.on ? native.wide : render_aspect_ >= 1.34f;
        dream::host::host_controls().native_graphics = native.on;  // the port's wide picture goes back to 4:3 with it, and comes back with it
        if (native.on) native.scale = scale_, native.interpolate = interpolate;
        want_scale = native.on ? 1 : native.scale;
        interpolate = !native.on && native.interpolate;
        interp_ready = have_prev = hold_real = interp_rejected = false;
        std::printf("native graphics: %s at vblank %llu\n", native.on ? "on" : "off", static_cast<unsigned long long>(guest_frame));
        if (native.on) displays.say({"NATIVE GRAPHICS ON", "ORIGINAL RESOLUTION, 4:3", "F3 BRINGS YOUR OWN SETTINGS BACK"});
        else displays.say({"NATIVE GRAPHICS OFF", (native.scale == kMatchWindow ? std::string("RESOLUTION OF THE WINDOW") : native.scale > 1 ? "RESOLUTION " + std::to_string(native.scale) + "X" : std::string(native.wide ? "WIDE PICTURE" : "SMOOTH MOTION")) + " AS BEFORE"});
    }
    // The speed key (F2 held, with the debug keys; dreamcomp, 2026-12-29). The game runs at several times its speed, step for step the same. Of its pictures every kCap-th vblank's is shown, so
    // never more of them in a second than at its own speed, and none between two of the game's. All of them go through the limit of light (soft_light.h), and after the key until the picture has
    // caught up: at kMost of full white in one shown picture a point needs a sixth of a second for a tenth of it. Whatever ends it but the key, it begins again only with a new press.
    struct Quick {
        static constexpr unsigned kCap = 4, kAfter = 100;  // kAfter shown pictures: from black to white at that limit
        static constexpr float kMost = 0.01f;
        bool held = false, spent = false;
        unsigned speed = 1, skipped = 0, after = 0, shown = 0;
        float most = 0.0f;  // the limit for the next picture, 0: none
        std::uint64_t vblanks = 0, times = 0;
        VkExtent2D size{};
        std::chrono::steady_clock::time_point changed{};  // F4
    } quick;
    // DREAM_TEST_QUICK=N (testing): N times the speed. DREAM_TEST_QUICK_LIGHT=0: without the limit of light, to show that the measure notices it.
    static unsigned quick_cap() {
        static const unsigned n = [] { const char* e = std::getenv("DREAM_TEST_QUICK"); const int v = e ? std::atoi(e) : 0; return v > 0 ? static_cast<unsigned>(std::min(v, 16)) : Quick::kCap; }();
        return n;
    }
    static float quick_most() {
        static const float m = [] { const char* e = std::getenv("DREAM_TEST_QUICK_LIGHT"); return e && *e == '0' ? 1.0f : Quick::kMost; }();
        return m;
    }
    // The sound goes on only when nothing holds it any more: the held game (F6, F7), a page of an extension and the speed key each hold it.
    void sound_goes_on() {
#ifdef DREAM_WITH_AUDIO
        if (sound && sound->held() && !standing && !pause_keys.held() && quick.speed <= 1) sound->go_on();
#endif
    }
    void quick_key(bool down) {
        if (!down) quick.spent = false;
        quick.held = down;
    }
    // Once a vblank, before anything is shown: how fast the game runs until the next one.
    unsigned quick_vblank() {
        const VkExtent2D size = window.extent();
        const bool resized = quick.speed > 1 && (size.width != quick.size.width || size.height != quick.size.height);
        const bool unable = quick.speed > 1 && quick.shown > 0 && !window.softened();  // the card can not do it: then not at all
        const bool may = quick.held && !quick.spent && !resized && !unable && !standing && !fast.on && !fast.wanted && !menu.is_open() && !overlay_open() && !catching.open() && (!pause_free || pause_free());
        if (quick.speed > 1 && !may) {
            quick.spent = quick.held;
            quick.speed = 1;
            quick.after = quick.skipped = 0;
            fps_mark = {};
            displays.afresh();
            sound_goes_on();
            std::fprintf(stderr, "speed key: at the game's own speed again, vblank %llu%s\n", static_cast<unsigned long long>(guest_frame), unable ? "; this graphics card can't keep the light calm, so the key does nothing" : "");
            if (unable) quick.held = false, displays.say({"THE SPEED KEY DOES NOT WORK", "WITH THIS GRAPHICS CARD"});
        } else if (quick.speed == 1 && may) {
            leave();  // a picture between two that was ready is not shown any more
            quick.speed = quick_cap();
            quick.size = size;
            quick.skipped = quick.shown = 0;
            window.soften(quick_most(), quick.most <= 0.0f);
            quick.most = quick_most();
            dream::host::quick_keys().quick = true;
            ++quick.times;
#ifdef DREAM_WITH_AUDIO
            if (sound) sound->hold();
#endif
            std::fprintf(stderr, "speed key: %u times the game's speed, from vblank %llu on\n", quick.speed, static_cast<unsigned long long>(guest_frame));
            displays.say({std::to_string(quick.speed) + "X SPEED WHILE YOU HOLD F2"});
        }
        if (quick.speed > 1) {
            ++quick.vblanks;
#ifdef DREAM_WITH_AUDIO
            if (sound) sound->hold_tick();
#endif
        }
        return quick.speed;
    }
    // A picture has been handed to the window. After the key the limit stays as long as black needs to white, then it opens softly, and the pictures between two of the game's come back.
    void quick_shown() {
        ++quick.shown;
        if (quick.most <= 0.0f || quick.speed > 1) return;
        if (++quick.after > Quick::kAfter) quick.most *= 1.1f;
        if (quick.most >= 1.0f) {
            quick.most = 0.0f;
            dream::host::quick_keys().quick = false;
        }
        window.soften(standing || menu.is_open() || overlay_open() ? quick.most * 0.5f : quick.most, false);  // held, the window shows its picture twice as often
    }
    // 60 or 30 (F4, with the debug keys): the pictures between two of the game's, off and on again while it runs. Everything else stays as it is, so nothing jumps; at most once a second. The
    // settings are not touched: after a new start they count again.
    void rate_switch() {
        const auto now = std::chrono::steady_clock::now();
        if (quick.changed.time_since_epoch().count() != 0 && now - quick.changed < std::chrono::seconds(1)) return;
        quick.changed = now;
        auto& hc = dream::host::host_controls();
        if (!hc.even_pictures) return displays.say({"60 IS SWITCHED OFF IN THE SETTINGS"});
        dream::host::quick_keys().extra_pictures_off = !dream::host::quick_keys().extra_pictures_off;
        check_turn(false);
        const bool off = dream::host::quick_keys().extra_pictures_off;
        std::fprintf(stderr, "F4: %s, vblank %llu\n", off ? "30" : "60", static_cast<unsigned long long>(guest_frame));
        displays.sign(off ? "30 FPS (F4)" : "");  // it stays 30 until the key is pressed again, also when the game goes on from another place: the sign says so all the while
        if (!off) displays.say({"60 FRAMES PER SECOND"});
    }
    // The safety net's hold-backs can be switched off: by the port's settings (HostControls::extra_net_let), and with the debug keys by Shift + F4, which turns round what the settings say, and back again, to see the game
    // with and without them. While they are off, an extra picture that the net would hold back is shown all the same. With the debug keys the net goes on looking and its records take in what has been shown, so its answers
    // count again from the next picture on; without them it is gone meanwhile (net_wanted) and begins anew when the settings switch it on. What the key has turned round stands in no file and in no menu and is over at every
    // start, with F4 and when the setting itself changes; a sign in the corner says meanwhile what is on, and without the layer for the sign the key does nothing. What a port refuses itself (a picture between two that came
    // out wrong, a cut) stays refused. The key works at most once a second.
    struct Unchecked {
        bool setting = false;              // HostControls::extra_net_let as of the last vblank
        bool on = false;                   // the key has turned it round
        std::uint64_t shown = 0, all = 0;  // extra pictures that the net would have held back: since the hold-backs went off, and in the whole run
        std::chrono::steady_clock::time_point changed{};
    } unchecked;
    bool check_lets() const { return unchecked.on != unchecked.setting; }
    void check_key() {
        const auto now = std::chrono::steady_clock::now();
        if (!display_keys || (unchecked.changed.time_since_epoch().count() != 0 && now - unchecked.changed < std::chrono::seconds(1))) return;
        if (!unchecked.on && (!dream::host::host_controls().even_pictures || dream::host::quick_keys().extra_pictures_off)) return displays.say({"THIS KEY IS FOR 60 FRAMES PER SECOND"});
        unchecked.changed = now;
        check_turn(!unchecked.on);
    }
    void check_turn(bool on) {
        if (on == unchecked.on) return;
        unchecked.on = on;
        displays.sign(!on ? "" : check_lets() ? "SAFETY CHECK OFF" : "SAFETY CHECK ON");
        check_tell("Shift + F4");
    }
    // Once a vblank: a choice in the port's settings counts at once.
    void check_setting() {
        if (const bool let = dream::host::host_controls().extra_net_let; let != unchecked.setting) {
            const bool was = check_lets(), looked = net_wanted();
            if (std::exchange(unchecked.on, false)) displays.sign("");
            unchecked.setting = let;
            if (was != let) check_tell("the settings");
            if (!looked && net_wanted()) net_make(), net_from = net_time(guest_frame) + 61;  // it begins with nothing: no extra picture before it has seen a whole second
        }
        if (net && !net_wanted()) net_end();
    }
    void check_tell(const char* by) {
        const auto at = static_cast<unsigned long long>(guest_frame);
        if (check_lets()) {
            unchecked.shown = 0;
            std::fprintf(stderr, "%s: the safety check is off, vblank %llu\n", by, at);
        } else {
            std::fprintf(stderr, "%s: the safety check is on, vblank %llu; %llu extra pictures were shown that it would have held back\n", by, at, static_cast<unsigned long long>(unchecked.shown));
        }
    }
    // The menu has set the Resolution: that is what counts now.
    void native_over() {
        native.asked = false;
        if (!std::exchange(native.on, false)) return;
        dream::host::host_controls().native_graphics = false;
        interpolate = native.interpolate;
        displays.say({"NATIVE GRAPHICS OFF", "RESOLUTION AS CHOSEN IN THE MENU"});
    }
    // The debug keys beside F6 to F9 (Window::host_key): 4 the controller, 5 native graphics, 6 the frame rate (DREAM_TEST_KEYS; F10 comes by itself), 8 60 or 30, 9 the safety net, 10 to 19 the digits, 20 to 29
    // with Shift.
    void more_key(int key) {
        if (key == 5) native_key();
        if (key == 8) rate_switch();
        if (key == 9) check_key();
        if (key == 4) displays.pad_key();
        if (key == 6) displays.rate_key();
        const bool put = key >= 20;
        const unsigned n = static_cast<unsigned>(key % 10);
        if (key < 10 || (put && n == 0) || !number_key || state_dir.empty()) return;
        if (standing)
            displays.say({(n == 0 ? "THE PLACE BEFORE COMES" : "STATE " + std::to_string(n) + (put ? " IS SAVED" : " IS LOADED")) + std::string(" WHEN THE GAME GOES ON")});
        number_key(n, put);
    }
    // DREAM_TEST_KEYS=V:KEY[,V:KEY...] (testing): these keys, by the numbers of Window::host_key, from vblank V on; one after the other, at most one a vblank.
    void test_keys() {
        static std::vector<std::pair<unsigned long long, int>> keys = [] {
            std::vector<std::pair<unsigned long long, int>> v;
            const char* p = std::getenv("DREAM_TEST_KEYS");
            unsigned long long at = 0;
            int key = 0;
            for (int n = 0; p && std::sscanf(p, "%llu:%d%n", &at, &key, &n) == 2; p += *p == ',') v.push_back({at, key}), p += n;
            return v;
        }();
        static std::size_t next = 0;
        if (next == keys.size() || guest_frame < keys[next].first || !window.host_key) return;
        const int key = keys[next++].second;
        std::printf("test: key %d at vblank %llu\n", key, static_cast<unsigned long long>(guest_frame));
        if (key == 107 || key == 207) return window.host_key(7, key == 107, false);  // the speed key goes down, and up
        window.host_key(key, true, false);
        window.host_key(key, false, false);
    }
    // Would a vblank now show what the renderer drew (as present() decides it)?
    bool shows_render() const {
        dream::render::FramebufferInfo fb;
        return dream::render::describe_framebuffer(pvr_.reg_block(), fb) && fb.enabled && rendered_into(fb.address) && !await_render;
    }
    // Even showing (struct EvenShow): the picture for the vblank that ends this period, at its moment.
    void show_in_time(std::uint64_t guest_cycles) {
        even.shows();
        const bool on_grid = even.grid.time_since_epoch().count() != 0;
        window.hand_apart = on_grid;
        if (on_grid) window.present_at(even.at(), exact_sleep_until);  // drawn now, handed over at the moment itself on a thread of its own: this one goes on
        else precise_sleep_until(even.at());
        even.waits = false;
        even.shown = even.vblank;
        even.shown_render = rendered;
        pacing.presenting(on_grid ? even.at() : std::chrono::steady_clock::time_point{});
        if (!present(even.vblank, guest_cycles)) even.closed = true;
        if (on_grid) window.present_at({}, nullptr);
        show_note(guest_cycles);
        even_ready();
    }
    // The picture that has just been shown: when it could have been.
    void even_ready() {
        const auto done = showing_extra ? extra_done : own_done;
        if (from_renderer && even.due.time_since_epoch().count() != 0 && done.time_since_epoch().count() != 0)
            even.ready(std::chrono::duration<float, std::milli>(done - even.due).count());
    }
    // Testing. DREAM_TEST_EARLY_OLD=1: renders into texture memory are drawn like pictures for the screen, as before 27 December 2026; 2: and a second picture in a vblank stops nothing. DREAM_TEST_EARLY_MS=N: as if the
    // game's work after such a render took N ms, so that a moment falls between it and the next one however busy the PC is.
    static int even_test() {
        static const int old = std::getenv("DREAM_TEST_EARLY_OLD") ? std::atoi(std::getenv("DREAM_TEST_EARLY_OLD")) : 0;
        return old;
    }
    void test_busy(std::uint64_t guest_cycles) {
        static const int ms = std::getenv("DREAM_TEST_EARLY_MS") ? std::atoi(std::getenv("DREAM_TEST_EARLY_MS")) : 0;
        for (int i = 0; !last_to_screen && i < ms; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (even.waits) even_tick(guest_cycles);
        }
    }
    // DREAM_SHOWN_LOG=FILE (testing), in the order it happens. R: a render, its buffer (FB_W_SOF1), 1 = into texture memory, 1 = without a list, pictures drawn before it. V: a vblank, the buffer the screen shows, 1 = the screen is on.
    // P: a picture handed to the window, its vblank, the buffer the screen shows, pictures drawn so far, 1 = the last one drawn (0: out of video memory), 1 = one between two of the game's.
    static std::FILE* render_log() {
        static std::FILE* const f = [] {
            const char* p = std::getenv("DREAM_SHOWN_LOG");
            return p && *p ? std::fopen(p, "w") : nullptr;
        }();
        return f;
    }
    void vblank_note(std::uint64_t frame) const {
        std::FILE* const f = render_log();
        if (!f) return;
        dream::render::FramebufferInfo fb;
        const bool described = dream::render::describe_framebuffer(pvr_.reg_block(), fb);
        std::fprintf(f, "V %llu %08x %d\n", static_cast<unsigned long long>(frame), described ? fb.address : 0u, described && fb.enabled ? 1 : 0);
    }
    // The game's own picture has just been drawn.
    void even_drawn(std::uint64_t guest_cycles) {
        own_done = std::chrono::steady_clock::now();
        even.guess = shows_render() && !menu.is_open() && !overlay_open() ? even.vblank : 0;
        even.guess_render = rendered;
        if (!even.guess || even.due.time_since_epoch().count() == 0 || even.shown == even.vblank) return;
        even.waits = even.own = true;
        even_tick(guest_cycles);
    }
    // While a picture waits: from every line of the screen in the game's time, from the runs on the side, from the port between the parts of its own work.
    void even_tick(std::uint64_t guest_cycles) {
        if (std::chrono::steady_clock::now() < even.rest) {
            even.waits = false;
            return;
        }
        // On the screen's grid the picture is drawn into the window ahead of its moment: that takes a few tenths of a millisecond, and this is not asked for all the time (a long piece of the port's own work,
        // up to two milliseconds). Handing it over then waits for nobody (Window::hand_apart); over the DXGI path this thread waits for the moment itself, so it begins later. An answer of the safety check
        // that is still being worked out is not waited for before it is needed.
        const auto now = std::chrono::steady_clock::now();
        const bool on_grid = even.grid.time_since_epoch().count() != 0;
        if (now + std::chrono::microseconds(on_grid ? window.flips() ? 1200 : 3000 : 80) < even.at()) return;
        if (on_grid && !even.own && net_open && !net_free && now + std::chrono::microseconds(static_cast<long long>(even.ahead() * 1000.0)) < even.at() && !helper.idle()) return;
        even.waits = false;
        if (!shows_render() || menu.is_open() || overlay_open()) return;
        if (even.own ? real_shown != rendered : (extra_ready || net_open) && extra_for == rendered && real_shown == rendered) show_in_time(guest_cycles);
    }
    // DREAM_SHOW_LOG=FILE (testing): every picture handed to the window: vblank, the moment for it (ms after the due time), when it was handed over (ms after the due time; microseconds since the first),
    // 1 for a picture between two of the game's, the number of the game's last picture.
    void show_note(std::uint64_t) {
        static std::FILE* f = [] {
            const char* p = std::getenv("DREAM_SHOW_LOG");
            return p && *p ? std::fopen(p, "w") : nullptr;
        }();
        if (!f) return;
        static const auto zero = last_present;
        // Behind those: ms after its moment the picture was handed over, ms before it that its drawing had been given away, where in the screen's picture that was (0 to 1; -1: not known), how long one of those
        // stands (microseconds), microseconds since the first at the handing over itself.
        // A picture's line is written when the next one has been drawn: only then is it sure when it was handed over (Window::hand_apart).
        struct Line {
            std::uint64_t begun = 0, vblank = 0, render = 0;
            double hold = 0, after = 0;
            long long us = 0;
            int extra = 0;
            bool timed = false;
            std::chrono::steady_clock::time_point at{};
        };
        static Line was;
        if (was.begun && window.begun() == was.begun + 1) {
            std::chrono::steady_clock::time_point vb;
            std::chrono::nanoseconds beat{};
            const auto handed = window.handed_before();
            double place = -1;
            if (window.vblank_grid(vb, beat) && beat.count() > 0) {
                const double k = static_cast<double>((handed - vb).count()) / static_cast<double>(beat.count());
                place = k - std::floor(k);
            }
            std::fprintf(f, "%llu %.2f %.2f %lld %d %llu %.3f %.3f %.3f %.3f %lld\n", static_cast<unsigned long long>(was.vblank), was.hold, was.after, was.us, was.extra, static_cast<unsigned long long>(was.render),
                         was.timed ? std::chrono::duration<double, std::milli>(handed - was.at).count() : 0.0, was.timed ? std::chrono::duration<double, std::milli>(was.at - window.drawn_before()).count() : 0.0,
                         place, static_cast<double>(beat.count()) / 1000.0, static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(handed - zero).count()));
        }
        was = {window.begun(), guest_frame, rendered, static_cast<double>(even.hold), even.due.time_since_epoch().count() ? std::chrono::duration<double, std::milli>(last_present - even.due).count() : 0.0,
               static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(last_present - zero).count()), showing_extra ? 1 : 0, even.due.time_since_epoch().count() != 0, even.at()};
        if (guest_frame % 256 == 0) std::fflush(f);
    }

    // DREAM_GATE_REF=FILE (dreamcomp, testing): the record of another run that should show the same pictures of the game's own. Where one differs, it is written to DREAM_GATE_REF_OUT-VBLANK-NAME.ppm:
    // `window` as the window showed it, `first` as copied with its drawing, `again` copied from the target once more, `drawn` the same list drawn again now, `fresh` the same with every texture
    // decoded again. Which of them agree says whether the drawing, the textures or the way into the window went wrong.
    void gate_against(std::uint64_t hash, const std::vector<std::uint8_t>& px, std::uint32_t w, std::uint32_t h) {
        static const auto ref = [] {
            std::unordered_map<std::uint64_t, std::uint64_t> m;
            const char* p = std::getenv("DREAM_GATE_REF");
            std::ifstream in(p ? p : "");
            for (std::string line; p && std::getline(in, line);) {
                unsigned long long shown_at = 0, vblank = 0, x = 0;
                long long drawn = 0;
                if (std::sscanf(line.c_str(), "%llu %llu %lld %llx", &shown_at, &vblank, &drawn, &x) == 4 && drawn > 0) m[vblank] = x;
            }
            return m;
        }();
        static const char* const out = std::getenv("DREAM_GATE_REF_OUT");
        static unsigned written = 0;
        if (ref.empty() || !out || showing_extra || !from_renderer) return;
        const auto it = ref.find(guest_frame);
        if (it == ref.end() || it->second == hash || ++written > 40) return;
        const auto save = [&](const char* name, const void* p, std::uint32_t pw, std::uint32_t ph, unsigned step) {
            std::FILE* f = p ? std::fopen((std::string(out) + "-" + std::to_string(guest_frame) + "-" + name + ".ppm").c_str(), "wb") : nullptr;
            if (!f) return;
            std::fprintf(f, "P6\n%u %u\n255\n", pw, ph);
            for (std::size_t i = 0; i < static_cast<std::size_t>(pw) * ph; ++i) std::fwrite(static_cast<const std::uint8_t*>(p) + i * step, 1, 3, f);
            std::fclose(f);
        };
        helper.wait();
        std::fprintf(stderr, "gate: vblank %llu: not the picture of the other run\n", static_cast<unsigned long long>(guest_frame));
        const std::uint32_t W = offscreen.width(), H = offscreen.height();
        save("window", px.data(), w, h, 3);
        if (offscreen.copied()) save("first", offscreen.pixels(), W, H, 4);
        save("again", offscreen.pixels_again(), W, H, 4);
        static dream::render::vk::Offscreen& again = *new dream::render::vk::Offscreen;  // never given back: the device goes first at the end
        if (!again.width() && !again.create(window.context(), W, H)) return;
        if (again.render(renderer, decoder.frame(), geometry)) save("drawn", again.pixels(), W, H, 4);
        window.context().wait_idle();
        renderer.textures().invalidate_range(0, dream::mem::DcMemory::kVramSize);
        if (again.render(renderer, decoder.frame(), geometry)) save("fresh", again.pixels(), W, H, 4);
        window.context().wait_idle();
    }

    // DREAM_GATE=FILE (dreamcomp, testing): the flicker gate's record. For every present that reached
    // the window, no stride, the swapchain picture itself is read back (so scaling, overlays and
    // the direct path are in it) and one line is written: present number, guest vblank, frames
    // drawn so far, a hash of the picture, and the mean brightness (x 100) of a 16 x 12 grid of
    // cells. The rules that say what counts as a flicker are in the reader, not here.
    // DREAM_GATE_SPAN=from:to limits it to those guest vblanks. Slow: the device is idled each time.
    // For an extra picture (render_extra) the number of frames drawn is written negative.
    void gate_note() {
        static std::FILE* fp =
            std::getenv("DREAM_GATE") ? std::fopen(std::getenv("DREAM_GATE"), "w") : nullptr;
        if (!fp)
            return;
        static const auto span = [] {
            unsigned long long a = 0, b = ~0ull;
            if (const char* e = std::getenv("DREAM_GATE_SPAN"))
                std::sscanf(e, "%llu:%llu", &a, &b);
            return std::pair{a, b};
        }();
        if (guest_frame < span.first || guest_frame > span.second)
            return;
        std::fprintf(fp, "%llu %llu %s%llu", static_cast<unsigned long long>(presented),
                     static_cast<unsigned long long>(guest_frame), showing_extra ? "-" : "",
                     static_cast<unsigned long long>(rendered));
        static std::vector<std::uint8_t> px;
        static double read_s = 0, since_s = 0;
        static unsigned reads = 0;
        static auto last = std::chrono::steady_clock::now();
        const auto t0 = std::chrono::steady_clock::now();
        std::uint32_t w = 0, h = 0;
        const bool got = window.read_pixels(px, w, h);
        const auto t1 = std::chrono::steady_clock::now();
        read_s += std::chrono::duration<double>(t1 - t0).count();
        since_s += std::chrono::duration<double>(t0 - last).count();
        last = t1;
        if (++reads % 200 == 0)
            std::fprintf(stderr, "gate: %u pictures of %ux%u, read-back %.1f ms each, everything else %.1f ms each\n",
                         reads, w, h, read_s * 1000 / reads, since_s * 1000 / reads);
        if (!got || w < 16 || h < 12) {
            std::fprintf(fp, " unread\n");
            return;
        }
        // DREAM_GATE_FLASH=FILE: how much of the picture flashes, by the public definition (flash_check.h)
        static std::FILE* const flash = std::getenv("DREAM_GATE_FLASH") ? std::fopen(std::getenv("DREAM_GATE_FLASH"), "w") : nullptr;
        if (flash) {
            static std::unique_ptr<dream::boot::FlashCheck> made;  // anew with every change of the picture's shape
            static unsigned made_for = 0;
            if (made_for != dream::boot::FlashCheck::kW) made = std::make_unique<dream::boot::FlashCheck>(), made_for = dream::boot::FlashCheck::kW;
            dream::boot::FlashCheck& check = *made;
            const auto r = check.picture(px.data(), w, h, net_time(guest_frame));
            dream::boot::FlashCheck::write(flash, guest_frame, r);
            // DREAM_GATE_SAME=FILE with DREAM_GATE_SAME_AT=V,...: single seconds measured again with the same memory for both games (flash_same.h)
            static const std::unique_ptr<dream::boot::FlashSame> same = dream::boot::FlashSame::from_environment();
            if (same) same->picture(px.data(), w, h, guest_frame, showing_extra, check);
            // DREAM_GATE_WIDE=FILE: fields of many sizes, the game's own pictures alone and everything shown (flash_wide.h)
            static const std::unique_ptr<dream::boot::FlashWide> wide = dream::boot::FlashWide::from_environment();
            if (wide) wide->picture(check, showing_extra, net_time(guest_frame));
            // DREAM_GATE_POINTS=FILE: do the net for extra pictures and this measurement see the same points? Vblank, 1 = in between, the largest and the mean difference (linear light), how many of the 43,200 lie 0.01 or more apart
            static std::FILE* const points = std::getenv("DREAM_GATE_POINTS") ? std::fopen(std::getenv("DREAM_GATE_POINTS"), "w") : nullptr;
            if (points) {
                static dream::boot::FlashNet::Small s;
                auto& off = showing_extra ? extra_off : offscreen;
                if (const std::uint32_t* p = off.pixels(); p && off.width() == offscreen.width()) {
                    dream::boot::FlashNet::reduce(p, *points_now(), s);
                    double most = 0, all = 0;
                    unsigned far_off = 0;
                    for (std::size_t i = 0; i < s.light.size(); ++i) {
                        const double d = std::abs(s.light[i] - check.means()[i]);
                        most = std::max(most, d), all += d, far_off += d >= 0.01;
                    }
                    std::fprintf(points, "%llu %d %.5f %.6f %u\n", static_cast<unsigned long long>(guest_frame), showing_extra ? 1 : 0, most, all / static_cast<double>(s.light.size()), far_off);
                }
            }
            static std::FILE* const more = !r.more.empty() && std::getenv("DREAM_GATE_FLASH_MORE") ? std::fopen(std::getenv("DREAM_GATE_FLASH_MORE"), "w") : nullptr;
            if (more) dream::boot::FlashCheck::write_more(more, guest_frame, r);
            // DREAM_GATE_FLASH_SHIFT=FILE: the same once more with the grid shifted (the further sizes in FILE.more)
            static const std::string shifted = std::getenv("DREAM_GATE_FLASH_SHIFT") ? std::getenv("DREAM_GATE_FLASH_SHIFT") : "";
            if (!shifted.empty()) {
                static dream::boot::FlashCheck second(2.5f);
                static std::FILE *const f = std::fopen(shifted.c_str(), "w"), *const g = std::fopen((shifted + ".more").c_str(), "w");
                const auto q = second.picture(px.data(), w, h, net_time(guest_frame));
                if (f) dream::boot::FlashCheck::write(f, guest_frame, q);
                if (g && !q.more.empty()) dream::boot::FlashCheck::write_more(g, guest_frame, q);
            }
            // DREAM_GATE_BETWEEN=FILE: every in-between picture against the two around it
            static std::FILE* const range = std::getenv("DREAM_GATE_BETWEEN") ? std::fopen(std::getenv("DREAM_GATE_BETWEEN"), "w") : nullptr;
            if (range) {
                static std::unique_ptr<dream::boot::BetweenCheck> between_made;
                static unsigned between_for = 0;
                if (between_for != dream::boot::FlashCheck::kW) between_made = std::make_unique<dream::boot::BetweenCheck>(), between_for = dream::boot::FlashCheck::kW;
                between_made->picture(range, check.luminance(), showing_extra, guest_frame);
            }
        }
        std::uint64_t hash = 0xcbf29ce484222325ull;
        std::uint64_t sum[192] = {};
        std::uint32_t count[192] = {};
        for (std::uint32_t y = 0; y < h; ++y) {
            const std::uint8_t* row = px.data() + static_cast<std::size_t>(y) * w * 3;
            std::uint64_t* const line = sum + (y * 12 / h) * 16;
            std::uint32_t* const n = count + (y * 12 / h) * 16;
            for (std::uint32_t c = 0; c < 16; ++c) {
                const std::uint32_t x0 = w * c / 16, x1 = w * (c + 1) / 16;
                std::uint32_t t = 0;
                for (std::uint32_t i = x0 * 3; i < x1 * 3; ++i) t += row[i];
                line[c] += t;
                n[c] += (x1 - x0) * 3;
            }
        }
        for (std::size_t i = 0; i + 8 <= px.size(); i += 8) {  // eight bytes a step: every picture is hashed
            std::uint64_t v;
            std::memcpy(&v, px.data() + i, 8);
            hash = (hash ^ v) * 0x100000001b3ull;
            hash ^= hash >> 29;
        }
        gate_against(hash, px, w, h);
        std::fprintf(fp, " %016llx", static_cast<unsigned long long>(hash));
        for (int i = 0; i < 192; ++i)
            std::fprintf(fp, " %u", static_cast<unsigned>((sum[i] * 100 + count[i] / 2) / count[i]));
        std::fprintf(fp, "\n");
        std::fflush(fp);
    }

    // What the player is pressing, as a Maple controller sees it. The buttons are active low.
    //
    // Everything here comes through the player's bindings rather than off fixed keys, so a pad and
    // the keyboard are both live and either can be rebound. The stick and the triggers are read as
    // values rather than as flags: a real pad's travel reaches the guest, and a keyboard still
    // produces the extremes it always did, because a digital source reads a full 1.0.
    void read_controls(dream::maple::ControllerState& pad, unsigned player = 0) const {
        using dream::render::PadControl;
        auto pad_held = [&](PadControl c) { return window.pad_held(player, c); };
        auto pad_value = [&](PadControl c) { return window.pad_value(player, c); };
        std::uint16_t held = 0;
        if (pad_held(PadControl::Up))
            held |= dream::maple::kUp;
        if (pad_held(PadControl::Down))
            held |= dream::maple::kDown;
        if (pad_held(PadControl::Left))
            held |= dream::maple::kLeft;
        if (pad_held(PadControl::Right))
            held |= dream::maple::kRight;
        if (pad_held(PadControl::A))
            held |= dream::maple::kA;
        if (pad_held(PadControl::B))
            held |= dream::maple::kB;
        if (pad_held(PadControl::X))
            held |= dream::maple::kX;
        if (pad_held(PadControl::Y))
            held |= dream::maple::kY;
        if (pad_held(PadControl::Start))
            held |= dream::maple::kStart;
        pad.buttons = static_cast<std::uint16_t>(0xFFFFu & ~held);
        pad.joy_x = dream::maple::axis_byte(pad_value(PadControl::StickLeft),
                                            pad_value(PadControl::StickRight));
        pad.joy_y = dream::maple::axis_byte(pad_value(PadControl::StickUp),
                                            pad_value(PadControl::StickDown));
        pad.ltrigger = dream::maple::trigger_byte(pad_value(PadControl::LeftTrigger));
        pad.rtrigger = dream::maple::trigger_byte(pad_value(PadControl::RightTrigger));
    }

    // --- the binding screen --------------------------------------------------------------------

    // Its keys are the launcher's fixed ones, never the player's: rebinding the game's buttons can
    // never take away the way back out. Called once per poll, running or paused.
    void pump_menu() {
        using dream::render::vk::Control;
        // Escape does two things a keystroke apart: leave the screen, then end the run. The key has
        // to be let go before it means the second one. Without this, closing the screen with escape
        // re-arms quit under a finger that is still down, and one key repeat ends the run -- which
        // from the outside is indistinguishable from a crash.
        if (rearm_escape && !window.held(Control::Back)) {
            rearm_escape = false;
            window.set_escape_quits(overlays.empty());  // an overlay owns escape (dreamcomp)
        }
        // dreamcomp: an overlay host has its own controls screen and gives F1 to the HUD editor.
        // The key is polled here, not taken from the event the overlay consumed, so it has to be
        // refused here as well.
        if (window.pressed(Control::Menu) && overlays.empty()) {
            if (menu.is_open())
                close_menu();
            else
                open_menu();
            return;
        }
        if (!menu.is_open())
            return;
        // A finished capture takes the frame to itself. The escape that cancelled one is also a
        // Back press, and closing the screen on it would make cancelling and leaving the same
        // keystroke.
        dream::render::Binding captured;
        bool cancelled = false;
        if (window.take_capture(captured, cancelled)) {
            menu.apply_capture(captured, cancelled);
            apply_bindings();
            return;
        }
        if (window.pressed(Control::Back)) {
            menu.back();  // one leaves a capture, a second leaves the screen
            if (!menu.is_open())
                close_menu();
            return;
        }
        if (window.pressed(Control::Up))
            menu.move(-1);
        if (window.pressed(Control::Down))
            menu.move(1);
        // The device row counts what is actually plugged in, so the selector wraps over the
        // keyboard and however many pads are connected right now.
        const unsigned devices = static_cast<unsigned>(window.devices().size());
        if (window.pressed(Control::Left))
            menu.adjust(-1, devices);
        if (window.pressed(Control::Right))
            menu.adjust(1, devices);
        if (window.pressed(Control::Start) || window.pressed(Control::A)) {
            if (menu.activate() == dream::render::InputMenu::Action::Close) {
                close_menu();
                return;
            }
            // Activating a binding row asks for an input; the window collects it for us.
            if (menu.awaiting())
                window.begin_capture();
        }
        apply_bindings();
    }

    void open_menu() {
        menu.open(window.bindings());
        bindings_dirty = false;
        rearm_escape = false;
        // While the screen is up, escape backs out of it rather than ending the run.
        window.set_escape_quits(false);
    }

    void close_menu() {
        menu.close();
        window.cancel_capture();
        rearm_escape = true;  // not until escape is released; see pump_menu()
        if (!bindings_dirty)
            return;
        bindings_dirty = false;
        if (bindings_path.empty()) {
            std::printf("bindings changed for this run only: no file to save them in\n");
            return;
        }
        if (save_bindings())
            std::printf("bindings saved to %s\n", bindings_path.c_str());
        else
            std::fprintf(stderr, "cannot write the bindings to %s\n", bindings_path.c_str());
    }

    // Applied live, so a rebound control works the moment it is bound rather than after a restart.
    // The file waits until the screen closes: a dead zone nudged five times is one save, not five.
    void apply_bindings() {
        if (!menu.dirty())
            return;
        menu.mark_saved();
        bindings_dirty = true;
        window.set_bindings(menu.bindings());
    }

    // A missing file is the ordinary first run, not a fault: the defaults are the layout the
    // launcher always had, so nothing needs to exist for the keyboard to work.
    void load_bindings() {
        dream::render::Bindings b = dream::render::Bindings::defaults();
        std::ifstream in(bindings_path, std::ios::binary);
        if (!bindings_path.empty() && in) {
            const std::string text((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
            std::string warnings;
            b = dream::render::Bindings::from_text(text, &warnings);
            if (!warnings.empty())
                std::fprintf(stderr, "%s:\n%s", bindings_path.c_str(), warnings.c_str());
            std::printf("bindings: %s\n", bindings_path.c_str());
        }
        window.set_bindings(b);
    }

    bool save_bindings() const {
        std::ofstream out(bindings_path, std::ios::binary);
        if (!out)
            return false;
        const std::string text = menu.bindings().to_text();
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        return static_cast<bool>(out);
    }

    // Averaged over a window rather than taken frame to frame: an instantaneous figure on a
    // 60 Hz display flickers between two integers and is unreadable, which is the usual reason an
    // on-screen counter gets turned off again. Half a second is long enough to settle and short
    // enough to react to a stutter.
    void update_counter(std::uint64_t guest_cycles) {
        const auto now = std::chrono::steady_clock::now();
        const double guest_s = static_cast<double>(guest_cycles) / 200e6;
        if (fps_mark == std::chrono::steady_clock::time_point{}) {
            fps_mark = now;
            fps_frames_at_mark = presented;
            fps_guest_at_mark = guest_s;
            return;
        }
        const double elapsed = std::chrono::duration<double>(now - fps_mark).count();
        if (elapsed < 0.5)
            return;
        fps_shown = static_cast<double>(presented - fps_frames_at_mark) / elapsed;
        speed_shown = (guest_s - fps_guest_at_mark) / elapsed;
        fps_mark = now;
        fps_frames_at_mark = presented;
        fps_guest_at_mark = guest_s;
    }

    // Drawn into the frame the presenter is about to upload, so its size follows --scale and it
    // stays the same size relative to the picture however the window is resized.
    void draw_counter(std::uint32_t* px, std::uint32_t w, std::uint32_t h) {
        char line[64];
        std::snprintf(line, sizeof line, "%.1f FPS  %.2fX", fps_shown, speed_shown);
        dream::render::TextStyle style;
        // One text pixel per two guest pixels at --scale 1, and the same apparent size at every
        // scale above it, so the counter neither disappears nor swamps the picture.
        style.scale = std::max(2u, 2u * (w / kGuestWidth));
        const int margin = static_cast<int>(4 * style.scale);
        dream::render::draw_text(px, w, w, h, margin, margin, line, style);
    }

    // Two upright bars, light grey with a dark border: the game is held.
    static void draw_mark(std::uint32_t* px, std::uint32_t w, std::uint32_t h, int down) {
        for (const int x : {16, 27}) {
            dream::render::fill_rect(px, w, w, h, x - 2, 14 + down, 10, 24, 0xC0000000u);
            dream::render::fill_rect(px, w, w, h, x, 16 + down, 6, 20, 0xFFC8C8C8u);
        }
    }

    // A small square beside where the bars are, for a second: a save state (F8) was written. Asked again meanwhile it only stays longer, so it never blinks.
    static void draw_done(std::uint32_t* px, std::uint32_t w, std::uint32_t h, int down) {
        dream::render::fill_rect(px, w, w, h, 40, 18 + down, 16, 16, 0xC0000000u);
        dream::render::fill_rect(px, w, w, h, 42, 20 + down, 12, 12, 0xFFC8C8C8u);
    }

    // Which picture the window shows, as a number that is another one for every new picture: a render of the game, the in-between picture made for it, or
    // what the game wrote into its framebuffer itself (a movie).
    std::uint64_t picture_id() const {
        if (from_renderer)
            return rendered * 2 + (showing_extra ? 1 : 0);
        std::uint64_t id = 0xcbf29ce484222325ull;
        for (const std::uint32_t p : pixels) id = (id ^ p) * 0x100000001b3ull;
        return id | 1ull << 63;
    }
    dream::boot::PauseKeys pause_keys;
    bool pause_on = false;              // the port has asked for the two keys
    std::string state_dir;              // F8 puts save states there (empty: the key does nothing)
    std::function<void(unsigned n, bool put)> number_key;  // 0 to 9, `put` with Shift: a save state under that number
    bool want_writable = false;         // the target has to be one that a save state can put its picture into
    bool clock_afresh = false;          // the game went on from another place: the pacing clock starts from there
    dream::boot::Displays displays;     // what the debug keys show
    bool display_keys = false, displays_there = false;  // the port wants them; their layer is made
    std::uint64_t displays_vblank = ~0ull;              // the last vblank they were told of, and how often again
    unsigned displays_again = 0;
    std::atomic<bool> catch_done{false};  // its files are written
    std::uint64_t catch_shown = 0;
    std::vector<std::uint32_t> extra_stream;  // the list of the last extra picture, kept for it
    std::function<void(const std::string&)> take_state;
    std::chrono::steady_clock::time_point done_until{};  // the small square that says a state was taken stays until then
    std::function<bool()> pause_free;   // and says when the game may stand still
    bool standing = false;              // the game is held right now
    std::uint64_t shown_id = 0, held_id = 0;

    // DREAM_TEST_PAUSE=V:MS:STEPS[,V:MS:STEPS...] (testing): F6 at vblank V, then STEPS times F7, each MS milliseconds after what happened before, then F6.
    struct PauseScript {
        struct Item { unsigned long long at; int ms, steps; };
        std::vector<Item> items;
        std::size_t next = 0;
        bool on = false;
        int left = 0;
        std::chrono::steady_clock::time_point last{};
        PauseScript() {
            for (const char* p = std::getenv("DREAM_TEST_PAUSE"); p && *p;) {
                Item i{};
                int n = 0;
                if (std::sscanf(p, "%llu:%d:%d%n", &i.at, &i.ms, &i.steps, &n) != 3) break;
                items.push_back(i);
                p += n;
                if (*p == ',') ++p;
            }
        }
        void vblank(dream::boot::PauseKeys& keys, unsigned long long frame) {
            if (on || next >= items.size() || frame < items[next].at) return;
            keys.pause_key(false);
            on = true;
            left = items[next].steps;
        }
        void begin() { last = std::chrono::steady_clock::now(); }
        void held(dream::boot::PauseKeys& keys) {
            if (!on || std::chrono::steady_clock::now() - last < std::chrono::milliseconds(items[next].ms)) return;
            begin();
            if (left > 0) { --left; keys.step_key(false); return; }
            keys.pause_key(false);
            on = false;
            ++next;
        }
    } pause_script;

    void screenshot() {
        char name[64];
        do std::snprintf(name, sizeof name, "screenshot-%03u.ppm", screenshots++);
        while (std::filesystem::exists(name));  // (dreamcomp) one of an earlier start in the same folder stays
        screenshot_to(name);
        // DREAM_SHOT_INTERP=1 (dreamcomp): also the interpolated frame drawn before this one.
        if (interpolate && interp_rendered && std::getenv("DREAM_SHOT_INTERP")) {
            if (const std::uint32_t* src = interp_off.pixels()) {
                std::snprintf(name, sizeof name, "screenshot-%03u-interp.ppm", screenshots - 1);
                if (FILE* f = std::fopen(name, "wb")) {
                    std::fprintf(f, "P6\n%u %u\n255\n", interp_off.width(), interp_off.height());
                    const std::size_t n =
                        static_cast<std::size_t>(interp_off.width()) * interp_off.height();
                    for (std::size_t i = 0; i < n; ++i) {
                        const unsigned char rgb[3] = {static_cast<unsigned char>(src[i]),
                                                      static_cast<unsigned char>(src[i] >> 8),
                                                      static_cast<unsigned char>(src[i] >> 16)};
                        std::fwrite(rgb, 1, 3, f);
                    }
                    std::fclose(f);
                }
            }
        }
        std::printf("wrote %s: presented frame %llu, guest frame %llu\n", name,
                    static_cast<unsigned long long>(presented),
                    static_cast<unsigned long long>(guest_frame));
        std::fflush(stdout);  // the line marks a moment of the input recording: it has to be there after a crash too
    }

    void screenshot_to(const std::string& name) {
        // --screenshot-presented: what is actually on the screen, through the presenter, with the
        // overlays and the resolve. The default below is the game's own pixels instead, which is
        // what makes one screenshot comparable with another; this is for looking at the display
        // path itself, which nothing else can see.
        if (shot_presented) {
            std::vector<std::uint8_t> px;
            std::uint32_t w = 0, h = 0;
            if (window.read_pixels(px, w, h)) {
                if (FILE* pf = std::fopen(name.c_str(), "wb")) {
                    std::fprintf(pf, "P6\n%u %u\n255\n", w, h);
                    std::fwrite(px.data(), 1, px.size(), pf);
                    std::fclose(pf);
                }
                return;
            }
            std::fprintf(stderr, "could not read the presented image back\n");
            return;
        }
        // The renderer's image may not exist yet (nothing drawn through it so far): skip the shot
        // instead of reading through a null pointer (dreamcomp, Shenmue I crash 2026-12-21).
        helper.wait();
        const std::uint32_t* src = from_renderer ? picture().pixels() : pixels.data();
        if (!src || shown.width == 0 || shown.height == 0) {
            std::fprintf(stderr, "screenshot %s skipped: no image yet\n", name.c_str());
            return;
        }
        FILE* f = std::fopen(name.c_str(), "wb");
        if (!f)
            return;
        std::fprintf(f, "P6\n%u %u\n255\n", shown.width, shown.height);
        const std::size_t n = static_cast<std::size_t>(shown.width) * shown.height;
        for (std::size_t i = 0; i < n; ++i) {
            const std::uint32_t p = src[i];
            const unsigned char rgb[3] = {static_cast<unsigned char>(p),
                                          static_cast<unsigned char>(p >> 8),
                                          static_cast<unsigned char>(p >> 16)};
            std::fwrite(rgb, 1, 3, f);
        }
        std::fclose(f);
    }

    // Everything needed to reproduce what is on screen right now, in one keypress: the picture, the
    // display list that drew it, video memory and the PVR registers from the same instant, and the
    // numbers that say where the run had got to. A report that comes with one of these can be
    // rendered again offline with dream_render_view; a report without one is a description of a
    // picture nobody else can see.
    void capture() {
        char stem[64];
        std::snprintf(stem, sizeof stem, "capture-%03u", captures++);
        screenshot_to(std::string(stem) + ".ppm");
        if (!last_stream.empty()) {
            if (FILE* f = std::fopen((std::string(stem) + ".ta").c_str(), "wb")) {
                std::fwrite(last_stream.data(), 4, last_stream.size(), f);
                std::fclose(f);
            }
        }
        if (FILE* f = std::fopen((std::string(stem) + ".vram").c_str(), "wb")) {
            std::fwrite(memory_.vram(), 1, dream::mem::DcMemory::kVramSize, f);
            std::fclose(f);
        }
        if (FILE* f = std::fopen((std::string(stem) + ".vram.regs").c_str(), "wb")) {
            std::fwrite(pvr_.reg_block(), 4, 0x2000 / 4, f);
            std::fclose(f);
        }
        if (FILE* f = std::fopen((std::string(stem) + ".txt").c_str(), "w")) {
            std::fprintf(f, "guest frame %llu, presented frame %llu\n",
                         static_cast<unsigned long long>(guest_frame),
                         static_cast<unsigned long long>(presented));
            std::fprintf(f, "renders %llu, backgrounds %llu, written back %llu\n",
                         static_cast<unsigned long long>(rendered),
                         static_cast<unsigned long long>(backgrounds),
                         static_cast<unsigned long long>(written_back));
            std::fprintf(f, "textures: %u decoded, %u failed, %u overwritten\n",
                         renderer.textures().decoded, renderer.textures().failed,
                         renderer.textures().overwritten);
            std::fprintf(f, "display: %s\n", shown.describe().c_str());
            std::fprintf(f, "source: %s\n", from_renderer ? "the renderer" : "video memory");
            std::fprintf(f, "parameter words: %zu\n", last_stream.size());
            std::fclose(f);
        }
        std::printf("captured %s.{ppm,ta,vram,vram.regs,txt} at guest frame %llu\n", stem,
                    static_cast<unsigned long long>(guest_frame));
    }

    dream::render::PaletteFormat palette_format() const {
        return static_cast<dream::render::PaletteFormat>(pvr_.reg(0x108) & 3u);
    }

    static unsigned bytes_per_written_pixel(const dream::render::FramebufferInfo& info) {
        switch (info.format) {
            case dream::render::FramebufferFormat::Rgb888:
                return 3;
            case dream::render::FramebufferFormat::Argb8888:
                return 4;
            default:
                return 2;
        }
    }

    static constexpr std::uint32_t kGuestWidth = 640, kGuestHeight = 480;

    dream::render::vk::Window window;
    dream::render::vk::Renderer renderer;
    dream::render::vk::Offscreen offscreen;
    // Geometry interpolation (dreamcomp, docs/INTERPOLATION.md): --interpolate.
    bool interpolate = false, pace_interpolation = true, have_prev = false, interp_ready = false;
    unsigned scale_ = 1;
    float render_aspect_ = 0.0f, want_render_aspect = 0.0f;
    unsigned want_scale = 0;  // dreamcomp: a scale asked for at run time, 0: none
    bool await_render = false;
    std::vector<std::uint32_t> stood;        // retarget(): the picture that stood, for the window until the new target has one
    std::uint32_t stood_w = 0, stood_h = 0;  // its size
    bool interpolate_only_above_60 = false;
    dream::render::vk::Offscreen interp_off;
    // An extra picture between two of the game's own (dreamcomp, render_extra).
    dream::render::vk::Offscreen texture_off;  // renders into texture memory
    dream::render::DisplayList texture_list;
    std::uint64_t texture_renders = 0;
    dream::render::vk::Offscreen extra_off;
    dream::boot::Capture catching;  // F9. After `window`, whose device its target is made of: it has to go first
    dream::render::DisplayList extra_list;
    std::vector<std::uint32_t> render_regs;       // the graphics registers the last render was drawn with
    bool last_kept = true;                        // the last render was not drawn (its picture was kept)
    int old_shape = 0;                            // renders to come whose list the game made for the picture's shape before
    bool extra_ready = false, showing_extra = false;
    std::uint64_t extra_for = 0, real_shown = 0;  // the render it follows; the last render shown itself
    std::uint64_t extra_seen = 0;                 // the last render whose extra picture has been shown
    std::chrono::steady_clock::time_point own_done{}, extra_done{};  // since when the game's last picture, the extra one after it, could be shown
    std::uint64_t extra_drawn = 0, extra_presented = 0, extra_refused = 0;
    double extra_ms = 0.0;
    // The safety net for them (net_begin); made with the first one that is handed over with it.
    std::unique_ptr<dream::boot::FlashNet> net;
    dream::boot::FlashNet::Small net_last, net_extra, net_next;  // the game's last picture, the extra one, the one expected after it
    std::vector<float> net_was;                                   // wide picture: the game's picture before net_last,
    unsigned net_moved = 0, net_moved_before = 0;                 // and how much changed in the last two steps (per mille of the points)
    dream::render::vk::Offscreen next_off;
    dream::render::DisplayList next_list;
    std::uint64_t net_real = 0, net_shown = 0;  // the render whose picture, whose extra picture the records have
    dream::boot::FlashSweepRule net_plain, net_mixed;  // for a picture as it was drawn, for a mixed one
    bool net_mixes = false;
    bool net_limit = false;  // the measure itself decides (HostControls::extra_net_sweep, 8)
    dream::boot::FlashSweep* net_less = nullptr;  // the net, when it is less strict while the player steers (HostControls::extra_net_sweep = 3)
    std::uint64_t net_steer = 0;  // the last vblank (net_time) at which the player steered
    dream::boot::FlashNet::Small net_mix;
    std::vector<std::uint32_t> net_mix_px;
    std::uint64_t net_mixed_shown = 0;
    std::uint64_t net_seen = 0, net_looked = 0, net_reals = 0;
    std::array<std::uint64_t, static_cast<std::size_t>(dream::boot::FlashNet::Why::kinds)> net_kept{};
    struct NetGroup {  // pictures kept back that lie close together, for the log
        std::uint64_t first = 0, last = 0;
        unsigned n = 0;
        dream::boot::FlashNet::Verdict worst;
    } net_group;
    double net_ms = 0.0, net_ms_max = 0.0, net_real_ms = 0.0;
    struct NetLook {  // what the helper found out about an extra picture
        bool read = false, looked = false, next = false;
        unsigned mixed = 0;  // it passes mixed, by so many per cent
        bool speeds = false;  // wide picture: the view speeds up, nothing is shown (net_speeds)
        dream::boot::FlashNet::Verdict v;
        std::chrono::steady_clock::time_point done{};
    } net_result;
    bool net_open = false;     // the net has a picture whose answer has not been fetched yet
    bool net_free = false;     // that picture is shown without it
    std::uint64_t net_at = 0;  // the vblank it would be shown at
    double net_own_ms = 0.0, net_help_ms = 0.0;  // handing it over cost the game's thread; all looks the helper's
    // The net's records and looks are made on this thread; whoever else uses the net, its pictures or `offscreen`'s memory waits for it first.
    Helper helper;
    dream::render::Frame prev_frame, interp_frame;
    // Half-rate smoothing (dreamcomp): the last key frame, and counts for the end-of-run report.
    dream::render::Frame hr_key, hr_hold;
    int hr_status = 0;      // last key frame: 0 blended, 1 cut, 2 not trusted (DREAM_MOTION_PROBE)
    float hr_loose = 0.0f;  // its share of unblended vertices
    bool hr_have_key = false;
    dream::render::Frame mp_prev;  // DREAM_MOTION_PROBE (testing)
    bool mp_have = false;
    std::uint64_t hr_blended = 0, hr_cuts = 0, hr_untrusted = 0, hr_between = 0, hr_vertices = 0, hr_matched = 0;
    double hr_ms = 0.0;
    std::vector<dream::render::StripPair> interp_pairs;
    dream::render::BlendOptions interp_opts = [] {
        dream::render::BlendOptions o;
        // DREAM_INTERP_MAX_LOOSE=<fraction> (dreamcomp): in-between frames with more unblended
        // vertices than this are not shown; the real frame is. Default 0.005 (0.5%).
        o.max_loose = 0.005f;
        if (const char* e = std::getenv("DREAM_INTERP_MAX_LOOSE")) o.max_loose = std::strtof(e, nullptr);
        // Strip coherence (dreamcomp): vertices of one strip moving more than 12 guest px apart
        // between two game frames mean a wrong pairing; DREAM_INTERP_MAX_SPREAD overrides, 0 = off.
        o.max_spread = 12.0f;
        if (const char* e = std::getenv("DREAM_INTERP_MAX_SPREAD")) o.max_spread = std::strtof(e, nullptr);
        return o;
    }();
    std::uint64_t interp_untrusted = 0, interp_capped = 0, interp_loose_hist[8] = {};
    std::uint64_t interp_rendered = 0, interp_presented = 0, interp_cuts = 0, interp_jumped = 0,
                  interp_vertices = 0, interp_matched = 0;
    double interp_ms = 0.0;
    std::uint64_t vram_invalidated = 0;  // textures dropped because the guest rewrote them
    std::chrono::steady_clock::time_point last_present{};
    // Vblanks between the game's renders, smoothed, times 16 (dreamcomp): 32 for a 30 fps game.
    std::uint32_t render_every_x16 = 16;
    std::uint64_t render_mark = 0, render_mark_frame = 0;
    bool interp_rejected = false;      // this render's in-between frame was not trusted (dreamcomp)
    std::uint64_t interp_held = 0;     // real frames held a vblank to keep the phase (dreamcomp)
    bool hold_real = false;  // the in-between frame was shown this vblank; the real one is next
    // Mean gaps either side of an in-between frame (dreamcomp, printed with interpolation:): even
    // spacing means the two are about equal.
    std::chrono::steady_clock::time_point last_interp_present{};
    double gap_to_interp_ms = 0.0, gap_from_interp_ms = 0.0;
    std::uint64_t gap_to_interp_n = 0, gap_from_interp_n = 0;
    dream::render::vk::Presenter presenter;
    dream::render::vk::Presenter overlay_presenter;  // dreamcomp: the in-game menu layer
    dream::render::vk::Presenter counter_presenter;  // dreamcomp: the frame counter layer
    std::array<dream::render::vk::Presenter, 2> mark_presenters;  // dreamcomp: HostControls::marks
    std::array<std::uint64_t, 2> marks_up{};
    dream::render::vk::Presenter displays_presenter;  // dreamcomp: the layer of the debug keys, made when a port wants them
    std::vector<std::uint32_t> counter_px;
    std::string counter_text;
#ifdef DREAM_WITH_AUDIO
    SoundPace sound_pace;                  // the sound of a stretch at full speed (fast_wait.h)
    dream::audio::Sink* sound = nullptr;  // the running sink, for a held game (F6)
#endif
    std::uint32_t overlay_w = 0, overlay_h = 0;
    bool overlay_dirty = true;
    dream::render::DisplayList decoder;
    dream::render::vk::FrameGeometry geometry;
    dream::render::FramebufferInfo shown;
    std::vector<std::uint32_t> pixels;
    std::string error;
    std::uint64_t rendered = 0, written_back = 0, presented = 0, palette_changes = 0,
                  decoded_frames = 0, dark_frames = 0, backgrounds = 0;
    std::uint32_t target_address = 0;
    std::uint64_t guest_frame = 0;
    std::vector<std::uint32_t> last_stream;
    unsigned screenshots = 0, captures = 0;
    // The on-screen counter. Two numbers, because they answer different questions: how smooth it
    // looks (frames actually presented per second of wall clock) and whether it is keeping up
    // (guest time elapsed per second of wall clock, where 1.00x is the console's own pace).
    bool show_fps = false;
    bool input_polled = false, window_open = true;  // poll_input() (dreamcomp)
    DisplaySync sync;                                // --sync-display (dreamcomp)
    // Sound that was lost (dreamcomp, 2026-12-30): pieces thrown away because the game was ahead of the sound card, and gaps because it was behind. The frame rate's display says it for ten seconds after
    // each, the log at most once a minute.
    std::uint64_t sound_lost = 0, sound_told = 0;
    std::chrono::steady_clock::time_point sound_told_at{};
    void watch_sound() {
#ifdef DREAM_WITH_AUDIO
        if (!sound) return;
        sound_lost = sound->dropped + sound->underruns;
        const auto now = std::chrono::steady_clock::now();
        if (sound_lost == sound_told || (sound_told && now - sound_told_at < std::chrono::seconds(60))) return;
        sound_told = sound_lost, sound_told_at = now;
        std::fprintf(stderr, "audio: %.0f ms of the sound thrown away so far, run dry %llu times, playback ratio %.4f, vblank %llu\n", static_cast<double>(sound->dropped) / 44.1,
                     static_cast<unsigned long long>(sound->underruns), static_cast<double>(sound->ratio), static_cast<unsigned long long>(guest_frame));
#endif
    }
    // The screen's own times (Window::vblank_grid). DREAM_TEST_SCREEN=WHAT[,V=WHAT...] (testing): a made-up screen of 240.003 Hz instead, from vblank V on the next one. follows:MS = it has no times of its
    // own, its last vblank stands MS behind our last handing over; sleeps:S = the same, but a vblank is seen only every S seconds, and the ones told in between go on evenly from it; fixed[:N] = it has, and the
    // length of its picture is told N millionths too long; real = the real one.
    struct TestScreen {
        std::uint64_t from = 0;
        char kind = 'r';
        double number = 0;
    };
    std::chrono::steady_clock::time_point test_vb{}, test_seen{};
    bool screen_grid(std::chrono::steady_clock::time_point& vb, std::chrono::nanoseconds& period) {
        static const std::vector<TestScreen> made = [] {
            std::vector<TestScreen> v;
            const char* e = std::getenv("DREAM_TEST_SCREEN");
            std::istringstream all(e ? e : "");
            for (std::string one; std::getline(all, one, ',');) {
                TestScreen s;
                if (const auto at = one.find('='); at != std::string::npos) s.from = std::strtoull(one.c_str(), nullptr, 10), one.erase(0, at + 1);
                if (const auto at = one.find(':'); at != std::string::npos) s.number = std::strtod(one.c_str() + at + 1, nullptr);
                s.kind = one.rfind("follows", 0) == 0 ? 'f' : one.rfind("sleeps", 0) == 0 ? 's' : one.rfind("fixed", 0) == 0 ? 'x' : 'r';
                v.push_back(s);
            }
            return v;
        }();
        const TestScreen* screen = nullptr;
        for (const TestScreen& s : made)
            if (guest_frame >= s.from) screen = &s;
        if (!screen || screen->kind == 'r') return window.vblank_grid(vb, period);
        using Clock = std::chrono::steady_clock;
        using Ns = std::chrono::duration<double, std::nano>;
        constexpr double kPicture = 1e9 / 240.003;
        const Clock::time_point now = Clock::now();
        if (screen->kind == 'x') {
            vb = Clock::time_point(std::chrono::duration_cast<Clock::duration>(Ns(std::floor(Ns(now.time_since_epoch()).count() / kPicture) * kPicture)));
            period = std::chrono::nanoseconds(std::llround(kPicture * (1.0 + screen->number * 1e-6)));
            return true;
        }
        period = std::chrono::nanoseconds(std::llround(kPicture));
        if (screen->kind == 's') {
            if (const auto last = window.promised(); last <= now && now - test_seen >= std::chrono::duration<double>(screen->number)) test_vb = last, test_seen = now;
            vb = test_vb + std::chrono::duration_cast<Clock::duration>(Ns(std::floor(Ns(now - test_vb).count() / kPicture) * kPicture));
            return test_vb.time_since_epoch().count() != 0;
        }
        if (const auto last = window.promised() + std::chrono::duration_cast<Clock::duration>(Ns(screen->number * 1e6)); last <= now) test_vb = last;
        vb = test_vb;
        return test_vb.time_since_epoch().count() != 0;
    }
    // The binding screen (F1, or a pad's select button). The guest is stopped while it is up, so
    // nobody rebinds a control mid-corner.
    dream::render::InputMenu menu;
    // Extensions drawing an in-game overlay (host_ext.h, dreamcomp). While one is open the guest
    // is paused exactly as for the binding screen, and frames take the host-copy path so the
    // overlay can be composited.
    std::vector<dream::host::Extension*> overlays;
    std::vector<std::uint32_t> overlay_frame;  // the frame an overlay is composited into
    bool overlay_open() const {
        for (auto* e : overlays)
            if (e->overlay_open())
                return true;
        return false;
    }
    // Where a change is written back. Empty means this run only: --bindings was pointed nowhere
    // usable, or SDL could not name a settings directory on this host.
    std::string bindings_path;
    bool bindings_dirty = false;  // changed since the screen was opened
    // Escape closes the screen and also quits: quit stays disarmed until the key comes back up.
    bool rearm_escape = false;
    // --screenshot-at N / --capture-at N: the same thing F12 and F11 do, at the Nth presented
    // frame, for a run with nobody at the keyboard. These were environment variables, which is
    // fine for a one-off and wrong for something the documentation tells people to use.
    std::uint64_t empty_renders = 0;        // renders without a list where the last picture was kept (dreamcomp)
    bool last_to_screen = false;            // the last render was a picture for the screen, not a texture (dreamcomp)
    std::uint64_t kept_pictures = 0;        // pictures an extension asked not to draw: the last one was kept (dreamcomp)
    std::set<std::uint64_t> screenshot_at;  // --screenshot-at N[,N...] (list: dreamcomp)
    std::uint64_t capture_at = 0;
    std::chrono::steady_clock::time_point fps_mark{};
    std::uint64_t fps_frames_at_mark = 0;
    double fps_guest_at_mark = 0;
    double fps_shown = 0, speed_shown = 0;
    bool writeback = false;       // --framebuffer-writeback
    bool shot_presented = false;  // --screenshot-presented
    bool have_frame = false, from_renderer = false, reported_error = false;

private:
    dream::mem::DcMemory& memory_;
    const dream::pvr::Core& pvr_;
    std::vector<std::uint32_t> targets_;  // every buffer the renderer has drawn into
};
#endif  // DREAM_WITH_RENDERER

// The serial port Katana's debug output goes to (SCIF, 0xFFE80000): transmitted bytes are kept for
// the report; status reads say the FIFO is empty so polling senders never wait.
struct SerialCapture final : dream::mem::MmioHandler {
    std::string transmitted;
    std::uint32_t read(std::uint32_t addr, unsigned) override {
        switch (addr & 0xFFu) {
            case 0x10:
                return 0x0060u;  // SCFSR2: TEND | TDFE
            default:
                return 0;
        }
    }
    void write(std::uint32_t addr, std::uint32_t value, unsigned) override {
        if ((addr & 0xFFu) == 0x0C)
            transmitted.push_back(static_cast<char>(value & 0xFFu));
    }
};

std::string report_text(dream::System& sys, dream::hle::Bios& bios, const dream::pvr::Core& pvr,
                        const char* stop, double host_seconds, const std::vector<char>& image,
                        std::uint32_t image_base, const dream::maple::Bus& maple,
                        const dream::maple::Controller* pad_ptr,
                        const dream::maple::MemoryCard* card_ptr, const dream::aica::Aica& aica,
                        const dream::holly::G2Dma& g2, const dream::holly::SysBlock& sb,
                        const dream::sh4::Dmac& dmac) {
    std::string s;
    char buf[512];
    const double guest_s = static_cast<double>(sys.ctx.cycles) / 200e6;
    std::snprintf(buf, sizeof buf,
                  "stop: %s\nguest: %.3f s (%llu cycles), %llu frames, pc 0x%08x\nhost: %.2f s "
                  "(%.1fx real time)\n",
                  stop, guest_s, static_cast<unsigned long long>(sys.ctx.cycles),
                  static_cast<unsigned long long>(sys.spg.frames()), sys.ctx.pc, host_seconds,
                  host_seconds > 0 ? guest_s / host_seconds : 0.0);
    s += buf;
    if (g_game_thread_cycles) {
        std::snprintf(buf, sizeof buf, "game thread: %.3f G CPU cycles\n",
                      static_cast<double>(g_game_thread_cycles) * 1e-9);
        s += buf;
    }
    std::snprintf(buf, sizeof buf, "interrupts delivered: %llu (max nesting %u), traps: %llu\n",
                  static_cast<unsigned long long>(sys.interrupts_delivered), sys.max_nesting,
                  static_cast<unsigned long long>(sys.traps_taken));
    s += buf;
    std::snprintf(buf, sizeof buf, "task-switching RTEs: %llu\n",
                  static_cast<unsigned long long>(sys.task_switch_rtes));
    s += buf;
    for (const auto& sw : sys.first_switches) {
        std::snprintf(buf, sizeof buf, "  rte from pc 0x%08x sp 0x%08x -> pc 0x%08x sp 0x%08x\n",
                      sw[0], sw[1], sw[2], sw[3]);
        s += buf;
    }
    s += "syscalls:";
    for (const auto& [k, v] : bios.counts) {
        std::snprintf(buf, sizeof buf, " %s=%llu", k.c_str(), static_cast<unsigned long long>(v));
        s += buf;
    }
    std::snprintf(buf, sizeof buf, "\nGD-ROM sectors read: %llu\n",
                  static_cast<unsigned long long>(bios.sectors_read));
    s += buf;
    std::snprintf(
        buf, sizeof buf,
        "PVR: %llu TA chunks, %llu list inits, %llu renders (%llu done), %llu frame swaps, "
        "%llu texture words, %llu yuv words\n",
        static_cast<unsigned long long>(pvr.ta.chunks),
        static_cast<unsigned long long>(pvr.list_inits),
        static_cast<unsigned long long>(pvr.renders),
        static_cast<unsigned long long>(pvr.renders_done),
        static_cast<unsigned long long>(pvr.frame_swaps),
        static_cast<unsigned long long>(pvr.texture_words),
        static_cast<unsigned long long>(pvr.yuv_words));
    s += buf;
    static const char* names[5] = {"opaque", "opaque-mod", "translucent", "translucent-mod",
                                   "punch-through"};
    for (unsigned i = 0; i < 5; ++i) {
        const auto& l = pvr.ta.lists[i];
        if (l.chunks == 0 && l.ends == 0)
            continue;
        std::snprintf(buf, sizeof buf,
                      "  %s: %u polygons, %u sprites, %u modvols, %u vertices, %u ends\n", names[i],
                      l.polygons, l.sprites, l.modvols, l.vertices, l.ends);
        s += buf;
    }
    if (card_ptr) {
        std::snprintf(buf, sizeof buf,
                      "memory card: %llu block reads, %llu block writes, %llu media-info reads, "
                      "%llu screen writes\n",
                      static_cast<unsigned long long>(card_ptr->block_reads),
                      static_cast<unsigned long long>(card_ptr->block_writes),
                      static_cast<unsigned long long>(card_ptr->media_info_reads),
                      static_cast<unsigned long long>(card_ptr->screen_writes));
        s += buf;
    }
    {
        s += "maple frames by recipient:";
        for (unsigned i = 0; i < 256; ++i)
            if (maple.frames_by_recipient[i]) {
                std::snprintf(buf, sizeof buf, " %02x:%llu", i,
                              static_cast<unsigned long long>(maple.frames_by_recipient[i]));
                s += buf;
            }
        s += "\nmaple frames by command:";
        for (unsigned i = 0; i < 256; ++i)
            if (maple.frames_by_command[i]) {
                std::snprintf(buf, sizeof buf, " %02x:%llu", i,
                              static_cast<unsigned long long>(maple.frames_by_command[i]));
                s += buf;
            }
        s += "\n";
    }
    std::snprintf(buf, sizeof buf,
                  "maple: %llu transfers, %llu frames, %llu to empty ports, %llu pad polls\n",
                  static_cast<unsigned long long>(maple.transfers),
                  static_cast<unsigned long long>(maple.frames),
                  static_cast<unsigned long long>(maple.no_device),
                  static_cast<unsigned long long>(pad_ptr->condition_reads));
    s += buf;
    std::snprintf(buf, sizeof buf,
                  "ch2 DMA: %llu transfers (%llu TA bytes, %llu texture bytes, %llu refused), "
                  "%llu sort-DMA starts, %llu manual DMAC transfers\n",
                  static_cast<unsigned long long>(sb.ch2_transfers),
                  static_cast<unsigned long long>(sb.ch2_ta_bytes),
                  static_cast<unsigned long long>(sb.ch2_texture_bytes),
                  static_cast<unsigned long long>(sb.ch2_errors),
                  static_cast<unsigned long long>(sb.sort_dma_starts),
                  static_cast<unsigned long long>(dmac.manual_transfers));
    s += buf;
    if (sb.ch2_errors) {
        for (const auto* r : {&sb.first_refused, &sb.last_refused}) {
            std::snprintf(buf, sizeof buf,
                          "  %s refused: DMAOR 0x%08x SAR2 0x%08x C2DSTAT 0x%08x C2DLEN 0x%x\n",
                          r == &sb.first_refused ? "first" : "last", r->dmaor, r->src, r->dst,
                          r->len);
            s += buf;
        }
    }
    // Image integrity: code or data of the executable rewritten at run time. Katana patches a few
    // pool words; anything larger is a stray write worth chasing.
    {
        const std::uint8_t* ram = sys.memory.ram();
        const std::uint32_t off = image_base & (dream::mem::DcMemory::kRamSize - 1);
        std::vector<std::pair<std::uint32_t, std::uint32_t>> ranges;
        for (std::size_t i = 0; i < image.size(); ++i) {
            if (ram[off + i] == static_cast<std::uint8_t>(image[i]))
                continue;
            if (!ranges.empty() && ranges.back().second + 8 >= i)
                ranges.back().second = static_cast<std::uint32_t>(i);
            else
                ranges.push_back({static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(i)});
        }
        std::snprintf(buf, sizeof buf, "image bytes changed in RAM: %zu range(s)\n", ranges.size());
        s += buf;
        for (std::size_t k = 0; k < ranges.size() && k < 24; ++k) {
            std::snprintf(buf, sizeof buf, "  0x%08x..0x%08x (%u bytes)\n",
                          image_base + ranges[k].first, image_base + ranges[k].second + 1,
                          ranges[k].second - ranges[k].first + 1);
            s += buf;
        }
    }
    std::snprintf(
        buf, sizeof buf, "G2 DMA: %llu transfers (%llu bytes, %llu to sound RAM), %llu refused\n",
        static_cast<unsigned long long>(g2.transfers), static_cast<unsigned long long>(g2.bytes),
        static_cast<unsigned long long>(g2.to_aica_ram),
        static_cast<unsigned long long>(g2.refused));
    s += buf;
    std::snprintf(
        buf, sizeof buf,
        "AICA: arm7 %s at pc 0x%08x, %llu samples, %llu ARM instructions, %llu FIQs, "
        "%llu SWIs, %llu undefined, %llu timer irqs, %llu SH-4 irq raises, %llu channel "
        "writes, %llu dsp writes (%llu to its work registers); mixer: %llu key-ons, %u channels active, %llu of %llu "
        "samples non-zero, dsp %s; SCPU sh4->arm %llu, arm->sh4 %llu; reg writes sh4 %llu "
        "arm %llu\n",
        aica.arm.enabled() ? "running" : "held", aica.arm.next_pc(),
        static_cast<unsigned long long>(aica.samples),
        static_cast<unsigned long long>(aica.arm.instructions),
        static_cast<unsigned long long>(aica.arm.fiqs),
        static_cast<unsigned long long>(aica.arm.swis),
        static_cast<unsigned long long>(aica.arm.undefined_ops),
        static_cast<unsigned long long>(aica.timer_irqs),
        static_cast<unsigned long long>(aica.sh4_irq_raises),
        static_cast<unsigned long long>(aica.channel_writes),
        static_cast<unsigned long long>(aica.dsp_writes),
        static_cast<unsigned long long>(aica.mixer.dsp_state_writes),
        static_cast<unsigned long long>(aica.mixer.key_ons), aica.mixer.active_channels(),
        static_cast<unsigned long long>(aica.mixer.nonzero_samples),
        static_cast<unsigned long long>(aica.mixer.samples),
        aica.mixer.dsp_running() ? "running" : "stopped",
        static_cast<unsigned long long>(aica.scpu_to_arm),
        static_cast<unsigned long long>(aica.scpu_to_sh4),
        static_cast<unsigned long long>(aica.sh4_side_reg_writes),
        static_cast<unsigned long long>(aica.arm_side_reg_writes));
    s += buf;
    std::snprintf(
        buf, sizeof buf,
        "holly: ISTNRM %08x ISTEXT %08x IML2NRM %08x IML4NRM %08x IML6NRM %08x IML2EXT %08x "
        "IML4EXT %08x IML6EXT %08x; GD-ROM DMA irq %s\n",
        sys.memory.read32(0xA05F6900u), sys.memory.read32(0xA05F6904u),
        sys.memory.read32(0xA05F6910u), sys.memory.read32(0xA05F6920u),
        sys.memory.read32(0xA05F6930u), sys.memory.read32(0xA05F6914u),
        sys.memory.read32(0xA05F6924u), sys.memory.read32(0xA05F6934u),
        sys.holly.raised(dream::holly::Irq::GdromDma) ? "raised" : "clear");
    s += buf;
    std::snprintf(buf, sizeof buf, "untranslated call targets: %llu\n",
                  static_cast<unsigned long long>(sys.untranslated.total()));
    s += buf;
    s += sys.untranslated.format();
    for (const auto& [target, from] : sys.untranslated_sites) {
        std::snprintf(buf, sizeof buf, "  0x%08x called from 0x%08x\n", target, from);
        s += buf;
    }
    // For each untranslated target, look for the code the game placed there inside the executable
    // image: a match means a run-time copy the TOML's [[relocations]] should describe.
    std::uint64_t compared = 0;  // bytes compared so far
    for (const auto& rec : sys.untranslated.records()) {
        const std::uint32_t phys = rec.addr & 0x1FFFFFFFu;
        if ((phys & 0x1C000000u) != 0x0C000000u)
            continue;
        const std::uint8_t* ram = sys.memory.ram() + (phys & (dream::mem::DcMemory::kRamSize - 1));
        // Code that was loaded for one area may have been cleared since (dreamcomp, 2026-12-24).
        // Memory filled with one repeated word is no code, and comparing it with every filled
        // stretch of the image, from every place in it, kept a closed game busy for minutes.
        bool filled = true;
        for (std::size_t k = 4; k < 32 && filled; k += 4)
            filled = std::memcmp(ram, ram + k, 4) == 0;
        if (filled)
            continue;
        std::size_t best_len = 0, best_off = 0;
        for (std::size_t off = 0; off + 32 <= image.size(); off += 2) {
            if (std::memcmp(image.data() + off, ram, 32) != 0)
                continue;
            if (compared > 64'000'000u)  // whatever the pattern: a limit on the work
                break;
            std::size_t len = 32;
            while (off + len < image.size() &&
                   ram + len < sys.memory.ram() + dream::mem::DcMemory::kRamSize &&
                   image[off + len] == static_cast<char>(ram[len]))
                ++len;
            compared += len;
            if (len > best_len) {
                best_len = len;
                best_off = off;
            }
        }
        if (best_len) {
            // Matching the image at the address it already lives at is the code matching itself,
            // not a copy of it. Saying "relocation source = X, dest = X" invites an entry that
            // describes a move that never happened; what this address actually wants is a
            // [functions] extra seed, which suggest_entries writes.
            const auto found_at = static_cast<std::uint32_t>(image_base + best_off);
            if (found_at == rec.addr)
                std::snprintf(buf, sizeof buf,
                              "  0x%08x: in the image, %zu bytes of it, but discovery never "
                              "reached it (add to [functions] extra)\n",
                              rec.addr, best_len);
            else
                std::snprintf(buf, sizeof buf,
                              "  0x%08x: bytes match the image at 0x%08x for %zu bytes (relocation "
                              "source = 0x%08x, dest = 0x%08x)\n",
                              rec.addr, found_at, best_len, found_at, rec.addr);
            s += buf;
        }
    }
    std::snprintf(buf, sizeof buf, "unmapped memory accesses: %llu\n",
                  static_cast<unsigned long long>(sys.memory.faults().total()));
    s += buf;
    s += sys.memory.faults().format();
    return s;
}

// The config lines this run earned: every call target that had no translation and lies inside the
// executable's own range. Those are not relocations and not run-time-generated code; they are
// addresses discovery simply did not reach, and the TOML's [functions] extra list is how you tell
// it to start there.
//
// This closes the loop the tool otherwise leaves open. Everything needed was already in the report
// and the only way to act on it was to read an address off the screen, hand-edit the TOML and
// rebuild, once per address, which is most of what bringing a new title up consists of.
//
// A target whose bytes appear elsewhere in the image is a copy and belongs in [[relocations]], so
// it is left to suggest_relocations. A target at the same address it was copied from is not a copy
// at all, however much it looks like one: the match is the code matching itself.
std::string suggest_entries(dream::System& sys, std::uint32_t image_base, std::size_t image_size,
                            const std::vector<std::uint32_t>& known) {
    std::vector<std::pair<std::uint32_t, std::uint64_t>> misses;
    for (const auto& rec : sys.untranslated.records()) {
        const std::uint32_t link = (rec.addr & 0x1FFFFFFFu) | 0x0C000000u;
        if (link < image_base || link >= image_base + image_size)
            continue;
        // Already a seed and still untranslated means something else is wrong, and repeating it
        // here would send the reader round the same loop a second time.
        bool already = false;
        for (std::uint32_t e : known)
            already = already || ((e & 0x1FFFFFFFu) | 0x0C000000u) == link;
        if (!already)
            misses.push_back({link, rec.count});
    }
    if (misses.empty())
        return {};
    std::sort(misses.begin(), misses.end());
    std::string s =
        "# Call targets this run reached that the translator had not found. Paste into the game's\n"
        "# TOML, rebuild, and run again: each one seeds discovery, which usually finds more than\n"
        "# the one function. Addresses are in link space, which is what [functions] expects.\n"
        "[functions]\n";
    char buf[160];
    for (std::size_t i = 0; i < misses.size(); ++i) {
        const char* lead = i == 0 ? "extra = [" : "         ";
        const char* tail = i + 1 == misses.size() ? "]" : ",";
        std::snprintf(buf, sizeof buf, "%s0x%08X%s  # called %llu time%s\n", lead, misses[i].first,
                      tail, static_cast<unsigned long long>(misses[i].second),
                      misses[i].second == 1 ? "" : "s");
        s += buf;
    }
    return s;
}

// Runs of RAM below the load address that reproduce image bytes are code the program copied at run
// time (Katana's stub moves its interrupt trampoline and vector handlers there). Each run is a
// [[relocations]] entry for the TOML; the translator then emits a unit for it.
std::string suggest_relocations(dream::System& sys, const std::vector<char>& image,
                                std::uint32_t image_base, std::uint32_t load_address,
                                const std::vector<std::uint8_t>& ipbin,
                                const std::vector<dream::translator::Relocation>& known) {
    std::string s;
    const std::uint8_t* ram = sys.memory.ram();
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>>
        index;  // 16-byte window -> image offsets
    auto key = [](const void* p) {
        std::uint64_t a, b;
        std::memcpy(&a, p, 8);
        std::memcpy(&b, static_cast<const char*>(p) + 8, 8);
        return a * 0x9E3779B97F4A7C15ull ^ (b + 0x632BE59BD9B4E019ull);
    };
    for (std::size_t off = 0; off + 16 <= image.size(); off += 4) {
        // Skip uniform windows (zero fill, 0xFF fill, repeated words): they match everywhere.
        bool uniform = true;
        for (std::size_t k = 4; k < 16 && uniform; k += 4)
            uniform = std::memcmp(image.data() + off, image.data() + off + k, 4) == 0;
        if (uniform)
            continue;
        index[key(image.data() + off)].push_back(static_cast<std::uint32_t>(off));
    }
    const std::uint32_t lo = 0, hi = std::min<std::uint32_t>(load_address & 0xFFFFFFu, 0x10000u);
    std::uint64_t compared = 0;  // bytes compared so far
    std::uint32_t a = lo;
    char buf[512];
    while (a + 16 <= hi) {
        auto it = index.find(key(ram + a));
        std::size_t best_len = 0, best_off = 0;
        if (it != index.end()) {
            // A limit on the work (dreamcomp, 2026-12-24): after some sessions the low 64 KB holds
            // long stretches of one repeated pattern that is all over the image too, and comparing
            // every place with every place kept a closed game busy for over five minutes.
            for (std::uint32_t off : it->second) {
                if (compared > 64'000'000u)
                    break;
                std::size_t len = 0;
                while (a + len < hi && off + len < image.size() &&
                       ram[a + len] == static_cast<std::uint8_t>(image[off + len]))
                    ++len;
                compared += len + 1;
                if (len > best_len) {
                    best_len = len;
                    best_off = off;
                }
            }
        }
        // IP.BIN was loaded from the disc into 0x8C008000..; bytes still equal to that load are not
        // copies the program made.
        const bool still_ipbin = a >= 0x8000 && a + best_len <= 0x8000 + ipbin.size() && best_len &&
                                 std::memcmp(ram + a, ipbin.data() + (a - 0x8000), best_len) == 0;
        // A region the config already describes is one the translator already handled: repeating
        // it would have the reader paste a duplicate entry, which is worse than saying nothing.
        // Containment rather than equality, because the run sees the copy's real extent while the
        // config may describe a larger region it sits inside.
        const std::uint32_t dest_addr = 0x8C000000u + a;
        bool described = false;
        for (const auto& k : known)
            described = described || (dest_addr >= k.dest && dest_addr < k.dest + k.size);
        if (best_len >= 48 && !still_ipbin && !described) {
            std::snprintf(buf, sizeof buf,
                          "  [[relocations]]  # RAM 0x%08x reproduces image 0x%08x for %zu bytes\n "
                          " source = 0x%08X\n  size = 0x%zX\n  dest = 0x%08X\n",
                          0x8C000000u + a, static_cast<std::uint32_t>(image_base + best_off),
                          best_len, static_cast<std::uint32_t>(image_base + best_off),
                          (best_len + 3) & ~std::size_t{3}, 0x8C000000u + a);
            s += buf;
            a += static_cast<std::uint32_t>(best_len & ~std::size_t{3});
        } else {
            a += 4;
        }
    }
    return s;
}

}  // namespace

// Every flag, grouped by what someone is trying to do. The old usage line named eight of them and
// the other twenty were findable only by reading this file, which is how a capture flag that
// already existed went unused for a week.
void usage(const char* argv0, std::FILE* out) {
    std::fprintf(
        out,
        "usage: %s --config GAME.toml [options]\n"
        "\n"
        "Runs a recompiled title. Without --window it runs headless and prints a report, which is\n"
        "usually the faster way to find out what happened.\n"
        "\n"
        "Required:\n"
        "  --config FILE          the game's TOML (games/<id>/<id>.toml)\n"
        "\n"
        "Playing:\n"
        "  --window               open a window and play; implies sound\n"
        "  --window-title NAME    what the window's title bar says\n"
        "  --scale N              draw at N times the guest's 640x480 (1 to 8, default 1); window: as many points as the window shows\n"
        "  --render-aspect A      render target shape for anamorphic widescreen (e.g. 1.7778)\n"
        "  --fullscreen           start fullscreen (Alt+Enter toggles)\n"
        "  --interpolate          draw a blended frame between two game frames (needs a display\n"
        "                         above 60 Hz to be seen; docs/INTERPOLATION.md in dreamcomp)\n"
        "  --interpolate-auto     the same, only when the window's display is above 60 Hz\n"
        "  --sync-display         pace at the display's rate when it is within 0.5%% of the\n"
        "                         game's (60 Hz for a 59.94 Hz game: +0.1%% speed, no repeats)\n"
        "  --fps                  start with the on-screen frame-rate counter showing\n"
        "  --present-path P       vulkan (default) or dxgi (Windows: flip model, lower latency)\n"
        "  --present-mode M       vsync (default), mailbox or immediate. The default paces the\n"
        "                         whole run to the panel, so --unthrottled with a window measures\n"
        "                         the refresh rate rather than the emulator.\n"
        "  --bindings FILE        controller bindings; the default is one file per user, shared\n"
        "                         by every title. F1 (or a pad's select button) opens the screen\n"
        "                         that edits them, and writes them back here.\n"
        "  --disc FILE            the disc image (.gdi, .cue or .chd) instead of the config's\n"
        "                         [disc] image. Without an extracted [binary] path the boot\n"
        "                         file is read off this disc and checked against\n"
        "                         [disc] sha1_1st_read.\n"
        "  --vmu FILE             a 128 KB memory-card image; writes are saved back to it.\n"
        "  --mod DIR              serve DIR's files in place of the disc's (repeatable; the first\n"
        "                         --mod providing a file wins; dreamcomp docs/MODS.md)\n"
        "  --rumble N             controller rumble strength, 0 (off) to 100 percent (default)\n"
        "  --volume N             master volume, 0 to 100 percent (default 100)\n"
        "  --soft-clip            round loud peaks off instead of the console's hard clipping\n"
        "  --texture-pack DIR     replace textures with DIR/**/*_<hash>.png (with --window;\n"
        "                         dreamcomp docs/TEXTURE-PACKS.md)\n"
        "  --dump-textures DIR    write each distinct texture once as DIR/<w>x<h>_<fmt>_<hash>.png\n"
        "  --flash FILE           a 128 KB console flash image; without it one is synthesised\n"
        "  --language en|de|fr|es the console language (default: the PC's display language,\n"
        "                         English when it is none of these)\n"
        "                         Created, blank and formatted, if the path does not exist. A "
        "file\n"
        "                         that is not a card is refused, never overwritten.\n"
        "  --no-create-vmu        fail instead of creating a missing card\n"
        "  --unthrottled          run as fast as the host can rather than at the guest's clock\n"
        "  --no-audio / --audio   force sound off, or on for a headless run\n"
        "\n"
        "In the window: arrow keys are the d-pad, Z X A S are A B X Y, return is start, Q and W\n"
        "are the triggers, F10 toggles the frame-rate counter, F11 captures the frame, F12 writes\n"
        "a screenshot, escape quits.\n"
        "\n"
        "How long to run:\n"
        "  --max-frames N         stop after N guest frames. Without it, and without\n"
        "                         --max-seconds or --stop-on-ta, the run continues until you quit\n"
        "                         or it faults.\n"
        "  --max-seconds S        stop after S seconds of guest time\n"
        "  --stop-on-ta           stop at the first display-list write\n"
        "\n"
        "Reproducing a run:\n"
        "  --rtc-seed N           fix the console clock so two runs do the same thing\n"
        "  --press B@F[,B@F...]   hold a button for 8 frames from frame F (a b c x y z start\n"
        "                         up down left right), to get past screens that wait for input\n"
        "\n"
        "Reporting what happened:\n"
        "  --report FILE          write the end-of-run report to a file as well as stdout\n"
        "  --suggest-config FILE  write the TOML this run earned: the call targets discovery\n"
        "                         never reached, and the regions the program copied and ran\n"
        "                         elsewhere. Paste into the game's config and rebuild.\n"
        "  --dump-ta FILE         capture a render's display list; without --dump-ta-frame or\n"
        "                         --dump-ta-at-frame it writes the first 64 as FILE.000, .001, "
        "...\n"
        "  --dump-ta-frame N      capture the Nth render only\n"
        "  --dump-ta-at-frame N   capture the first render at or after guest frame N\n"
        "  --dump-ta-count K      with --dump-ta-at-frame: K consecutive renders, FILE.000...\n"
        "  --dump-vram FILE       video memory and the PVR registers from the same instant\n"
        "  --dump-aram FILE       the 2 MB of sound RAM at the stop\n"
        "  --dump FILE            a memory range at the stop\n"
        "  --screenshot-at N[,N]  write a screenshot at each listed presented frame (F12)\n"
        "  --capture-at N         write a full frame capture at the Nth (F11 by hand)\n"
        "  --wav FILE             record the audio as 16-bit stereo 44.1 kHz\n"
        "  --sample N             sample the CPU every N cycles (--sample-file FILE)\n"
        "  --profile FILE         sample the game thread's host call stacks (~1 kHz) into FILE;\n"
        "                         tools/profile.py names them (--profile-interval US)\n"
        "\n"
        "Finding where two runs diverged (docs/differential-harness.md):\n"
        "  --write-hash FILE      a rolling hash of every guest write, one line per frame\n"
        "  --write-log FILE       every store in a window of the write sequence, with call sites\n"
        "  --write-log-range F:N  which window: N stores from the Fth\n"
        "  --mask-segment         ignore pointer segment bits when hashing and logging\n"
        "\n"
        "Development build only:\n"
        "  --interpret            run everything through the interpreter\n"
        "  --replay               check each translated call against the interpreter\n"
        "  --replay-self-check    check the replay harness against itself\n"
        "  --replay-only ADDR     restrict the replay check to one function\n"
        "  --validation           turn on Vulkan validation layers\n"
        "  --framebuffer-writeback  write rendered frames back into video memory\n",
        argv0);
    for (auto* e : dream::host::extensions()) e->usage(out);
}

// DREAM_PROFILE: host time spent drawing renders (dreamcomp).
static std::uint64_t g_render_ns = 0, g_renders = 0;

// Crash reports (dreamcomp): defined at the end of this file, away from <windows.h>'s macros.
void install_crash_handler();
// Sleeps until `t` within a fraction of a millisecond (dreamcomp; Windows: a high-resolution
// waitable timer, where std::this_thread::sleep_until wakes 1-3 ms late). Defined at the end.
void precise_sleep_until(std::chrono::steady_clock::time_point t);
// The rate clock's sleep, kept out of line so a --profile capture can tell sleeping from working.
#ifdef _MSC_VER
__declspec(noinline)
#else
__attribute__((noinline))
#endif
static void pacing_sleep_until(std::chrono::steady_clock::time_point t) {
    std::this_thread::sleep_until(t);
}
// Host sampling profiler (dreamcomp, --profile FILE): samples the calling thread's call stack about
// every `interval_us` until host_profiler_stop(), which writes FILE (tools/profile.py names the
// frames). Windows only for now; elsewhere it says so and does nothing. Defined at the end.
void host_profiler_start(const std::string& file, unsigned interval_us);
void host_profiler_stop();
// CPU cycles the calling thread has used (dreamcomp; Windows QueryThreadCycleTime, 0 elsewhere).
// Unlike wall time it hardly moves with the clock speed a laptop picks, so it compares builds.
std::uint64_t thread_cpu_cycles();

// "en", "de", "fr", "es" or "" for the PC's display language (dreamcomp; end of this file).
std::string pc_display_language();

int main(int argc, char** argv) {
    install_crash_handler();
    if (std::getenv("DREAM_CRASH_TEST")) {  // checks the crash report itself
        volatile int* nowhere = nullptr;
        *nowhere = 1;
    }
    // Extensions may rewrite the command line before it is parsed (host_ext.h). The rewritten
    // strings must outlive every pointer taken into them below, hence the statics.
    static std::vector<std::string> ext_args;
    static std::vector<char*> ext_argv;
    if (!dream::host::extensions().empty()) {
        ext_args.assign(argv, argv + argc);
        for (auto* e : dream::host::extensions()) e->adjust_args(ext_args);
        for (auto& a : ext_args) ext_argv.push_back(a.data());
        ext_argv.push_back(nullptr);
        argc = static_cast<int>(ext_args.size());
        argv = ext_argv.data();
    }
    std::string config, report, sample_file, dump;
    std::string profile_file;          // --profile FILE (dreamcomp): host sampling profiler
    unsigned profile_interval_us = 1000;  // --profile-interval US
    bool stop_on_ta = false;
    // No limit unless one is asked for. A run that stops on its own after a number of frames
    // nobody chose is indistinguishable from a crash, and the flag is right there for the runs
    // that do want bounding: every headless check in this repository passes it explicitly.
    std::uint64_t max_frames = 0, max_seconds = 0, sample_every = 0;
    bool interpret_all = false;  // dev builds: run everything through the interpreter
    std::string wav;             // --wav FILE: record the AICA output (16-bit stereo 44.1 kHz)
    std::string dump_aram;       // --dump-aram FILE: write the 2 MB of sound RAM at the stop
    std::string dump_ta;         // --dump-ta FILE: write one render's TA parameter stream
    // --no-create-vmu: fail rather than make a card when --vmu names nothing. For a scripted run
    // that should not be quietly writing files.
    bool no_create_vmu = false;
    // --screenshot-presented: capture what reached the screen rather than the game's own
    // pixels. For looking at the display path -- overlays, letterboxing, the resolve.
    bool shot_presented = false;
#ifdef DREAM_WITH_RENDERER
    // --present-mode: vsync paces the run to the panel, which is right for playing and wrong for
    // measuring. Nothing about the guest changes either way.
    auto present_mode = dream::render::vk::Window::PresentMode::Fifo;
    // --present-path vulkan|dxgi (dreamcomp; DREAM_PRESENT_PATH the same): dxgi presents through a
    // DXGI flip-model swapchain on Windows, a refresh sooner than some drivers' Vulkan swapchains
    // where the machine has the headroom (dxgi_present.h, docs/PACING.md in dreamcomp).
    auto present_path = dream::render::vk::Window::PresentPath::Auto;
    if (const char* e = std::getenv("DREAM_PRESENT_PATH")) {
        if (!std::strcmp(e, "vulkan"))
            present_path = dream::render::vk::Window::PresentPath::Vulkan;
        else if (!std::strcmp(e, "dxgi"))
            present_path = dream::render::vk::Window::PresentPath::Dxgi;
    }
#endif
    // --bindings FILE: where the controller layout is read from and written back to. Unset means
    // the host's per-user settings directory, so one layout follows the player across every title.
    std::string bindings_file;
    bool bindings_file_set = false;
    std::string language_arg;         // --language en|de|fr|es: force the console language
    std::string flash_dump;           // --dump-flash FILE: write the flash out at the stop, so a
                                      // synthesised one can be compared against a reference.
    std::string flash_image;          // --flash FILE: a 128 KB console flash image. The runtime
                                      // synthesises one when this is absent, which is enough for
                                      // some titles and not others: a title that reads the user's
                                      // settings out of the flash user partition may refuse to
                                      // start on a synthetic one.
    const char* disc_override = nullptr;  // --disc FILE (dreamcomp): the image, overriding [disc]
    float render_aspect = 0.0f;           // --render-aspect A (dreamcomp): render target shape
    // --mod DIR (dreamcomp, repeatable): file-replacement mod roots layered over the disc
    // (gdrom/mod_disc.h); the first root providing a file wins.
    std::vector<std::filesystem::path> mod_roots;
    int rumble_percent = 100;  // --rumble N (dreamcomp): pad rumble strength, 0 = off
    int volume_percent = 100;  // --volume N (dreamcomp): master output level
    bool soft_clip = false;    // --soft-clip (dreamcomp): round loud peaks off instead of clipping
    bool fullscreen = false;              // --fullscreen (dreamcomp); Alt+Enter toggles
    bool interpolate_frames = false;      // --interpolate (dreamcomp): a blended frame between renders
    bool interpolate_auto = false;        // --interpolate-auto: only on displays above 60 Hz
    bool sync_display = false;            // --sync-display (dreamcomp): pace at the display's rate
    std::string vmu;                  // --vmu FILE: a 128 KB memory-card image in the standard
                                      // layout, as any Dreamcast tool or emulator writes. Writes
                                      // go back to the file. Never committed: owner data.
    std::string dump_vram;            // --dump-vram FILE: video memory and the PVR registers, so
                                      // the renderer's tools can decode a capture's textures
    std::uint64_t dump_ta_frame = 0;  // --dump-ta-frame N: which render to capture (default: the
                                      // first with more than a token amount of geometry)
    // --dump-ta-at-frame N: the first render at or after guest frame N. A visual fault is noticed
    // at a moment in the run, and the render index for that moment is not stable between runs.
    std::uint64_t dump_ta_at_frame = 0;
    unsigned dump_ta_count = 1;  // --dump-ta-count K (dreamcomp): K consecutive renders from there
    // --press BUTTON@FRAME[,BUTTON@FRAME...]: hold a controller button for 8 frames from that
    // frame, so a headless run can get past "press start" screens. Names: a b c x y z start up
    // down left right.
    std::string presses;
    // --window: open a window and play. Without it the run is headless exactly as before.
    // --scale N draws the geometry at N times the guest's resolution; the frame is resampled back
    // into the guest's framebuffer, so the guest never learns its screen changed size.
    bool window_mode = false, validation = false, unthrottled = false, writeback = false;
    std::string window_title;  // --window-title NAME (dreamcomp): what the title bar says; empty: the config's title and the engine's name
    // --fps: start with the on-screen counter showing. F10 toggles it either way; this only
    // decides where it starts, so a run nobody is sitting at still records the figure.
    bool start_with_fps = false;
    // --suggest-config FILE: the TOML this run earned, ready to paste into the game's config.
    std::string suggest_config;
    std::set<std::uint64_t> screenshot_at;  // --screenshot-at N[,N...] (list: dreamcomp)
    std::uint64_t capture_at = 0;
    unsigned scale = 1;
    // --texture-pack DIR / --dump-textures DIR (dreamcomp): replacement packs and the dump that
    // authors them, both keyed by the content hash in render/texture_pack.h.
    std::string texture_pack, dump_textures;
    // --rtc-seed N: a fixed console clock, so two runs of the same build do the same thing and can
    // be compared. Any non-zero value will do; the number itself only changes the date a title
    // shows.
    std::uint64_t rtc_seed = 0;
    // --write-hash FILE: one line per frame with a rolling hash of every guest memory write. Two
    // runs that agree line for line did the same thing; the first line that differs is the frame
    // the divergence began (docs/differential-harness.md).
    std::string write_hash;
    // --write-log FILE and --write-log-range FROM:COUNT: every guest store in that window of the
    // write sequence, with the call site. Diff two runs' logs to name the store that differs.
    std::string write_log;
    std::uint64_t log_from = 0, log_count = 0;
    // --mask-segment: ignore the segment bits of stored pointers when hashing and logging, so a
    // return address pushed from P1 in one run and P2 in the other does not read as a divergence.
    bool mask_segment = false;
    // --audio plays the AICA's output through the host's sound device. On by default with a window,
    // since a player expects sound; --no-audio turns it off for a run that is only being measured,
    // where a device that consumes at its own rate would pace the guest.
    bool audio = false, no_audio = false;
    // --replay compares each guest function against the interpreter with the same inputs: the
    // function runs, memory is put back, the interpreter runs it again, and the two exits are
    // compared. Needs a build translated with --replay-hooks. --replay-only limits it to named
    // functions, because comparing every call is slow.
    bool replay_all = false, replay_self_check = false;
    std::string replay_only;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--config") && i + 1 < argc)
            config = argv[++i];
        else if (!std::strcmp(argv[i], "--report") && i + 1 < argc)
            report = argv[++i];
        else if (!std::strcmp(argv[i], "--stop-on-ta"))
            stop_on_ta = true;
        else if (!std::strcmp(argv[i], "--max-frames") && i + 1 < argc)
            max_frames = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--dump") && i + 1 < argc)
            dump = argv[++i];
        else if (!std::strcmp(argv[i], "--sample-file") && i + 1 < argc)
            sample_file = argv[++i];
        else if (!std::strcmp(argv[i], "--profile") && i + 1 < argc)
            profile_file = argv[++i];
        else if (!std::strcmp(argv[i], "--profile-interval") && i + 1 < argc)
            profile_interval_us = static_cast<unsigned>(std::strtoul(argv[++i], nullptr, 0));
        else if (!std::strcmp(argv[i], "--sample") && i + 1 < argc)
            sample_every = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--interpret"))
            interpret_all = true;
        else if (!std::strcmp(argv[i], "--wav") && i + 1 < argc)
            wav = argv[++i];
        else if (!std::strcmp(argv[i], "--dump-aram") && i + 1 < argc)
            dump_aram = argv[++i];
        else if (!std::strcmp(argv[i], "--dump-ta") && i + 1 < argc)
            dump_ta = argv[++i];
        else if (!std::strcmp(argv[i], "--dump-vram") && i + 1 < argc)
            dump_vram = argv[++i];
        else if (!std::strcmp(argv[i], "--no-create-vmu"))
            no_create_vmu = true;
        else if (!std::strcmp(argv[i], "--screenshot-presented"))
            shot_presented = true;
#ifdef DREAM_WITH_RENDERER
        else if (!std::strcmp(argv[i], "--present-path") && i + 1 < argc) {
            const char* p = argv[++i];
            using PP = dream::render::vk::Window::PresentPath;
            present_path = !std::strcmp(p, "vulkan") ? PP::Vulkan
                           : !std::strcmp(p, "dxgi") ? PP::Dxgi
                                                     : PP::Auto;
        }
        else if (!std::strcmp(argv[i], "--present-mode") && i + 1 < argc) {
            const char* m = argv[++i];
            using PM = dream::render::vk::Window::PresentMode;
            if (!std::strcmp(m, "mailbox"))
                present_mode = PM::Mailbox;
            else if (!std::strcmp(m, "immediate"))
                present_mode = PM::Immediate;
            else if (!std::strcmp(m, "vsync") || !std::strcmp(m, "fifo"))
                present_mode = PM::Fifo;
            else {
                std::fprintf(stderr, "unknown present mode %s: vsync, mailbox or immediate\n", m);
                return 2;
            }
        }
#endif
        else if (!std::strcmp(argv[i], "--bindings") && i + 1 < argc) {
            bindings_file = argv[++i];
            bindings_file_set = true;
        } else if (!std::strcmp(argv[i], "--flash") && i + 1 < argc) {
            flash_image = argv[++i];
        } else if (!std::strcmp(argv[i], "--language") && i + 1 < argc) {
            language_arg = argv[++i];
        } else if (!std::strncmp(argv[i], "--language=", 11)) {
            language_arg = argv[i] + 11;
        } else if (!std::strcmp(argv[i], "--dump-flash") && i + 1 < argc) {
            flash_dump = argv[++i];
        } else if (!std::strcmp(argv[i], "--disc") && i + 1 < argc)
            disc_override = argv[++i];
        else if (!std::strcmp(argv[i], "--mod") && i + 1 < argc)
            mod_roots.emplace_back(argv[++i]);
        else if (!std::strcmp(argv[i], "--rumble") && i + 1 < argc)
            rumble_percent = std::clamp(std::atoi(argv[++i]), 0, 100);
        else if (!std::strcmp(argv[i], "--volume") && i + 1 < argc)
            volume_percent = std::clamp(std::atoi(argv[++i]), 0, 100);
        else if (!std::strcmp(argv[i], "--soft-clip"))
            soft_clip = true;
        else if (!std::strcmp(argv[i], "--vmu") && i + 1 < argc)
            vmu = argv[++i];
        else if (!std::strcmp(argv[i], "--dump-ta-frame") && i + 1 < argc)
            dump_ta_frame = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--dump-ta-at-frame") && i + 1 < argc)
            dump_ta_at_frame = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--dump-ta-count") && i + 1 < argc)
            dump_ta_count = static_cast<unsigned>(std::strtoul(argv[++i], nullptr, 0));
        else if (!std::strcmp(argv[i], "--press") && i + 1 < argc)
            presses = argv[++i];
        else if (!std::strcmp(argv[i], "--max-seconds") && i + 1 < argc)
            max_seconds = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--window"))
            window_mode = true;
        else if (!std::strcmp(argv[i], "--window-title") && i + 1 < argc)
            window_title = argv[++i];
        else if (!std::strcmp(argv[i], "--validation"))
            validation = true;
        else if (!std::strcmp(argv[i], "--unthrottled"))
            unthrottled = true;
        else if (!std::strcmp(argv[i], "--framebuffer-writeback"))
            writeback = true;
        else if (!std::strcmp(argv[i], "--fps"))
            start_with_fps = true;
        else if (!std::strcmp(argv[i], "--suggest-config") && i + 1 < argc)
            suggest_config = argv[++i];
        else if (!std::strcmp(argv[i], "--screenshot-at") && i + 1 < argc)
            for (const char* p = argv[++i]; *p;) {
                char* end = nullptr;
                const std::uint64_t n = std::strtoull(p, &end, 0);
                if (end == p)
                    break;
                screenshot_at.insert(n);
                p = (*end == ',') ? end + 1 : end;
            }
        else if (!std::strcmp(argv[i], "--capture-at") && i + 1 < argc)
            capture_at = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--rtc-seed") && i + 1 < argc)
            rtc_seed = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--write-hash") && i + 1 < argc)
            write_hash = argv[++i];
        else if (!std::strcmp(argv[i], "--write-log") && i + 1 < argc)
            write_log = argv[++i];
        else if (!std::strcmp(argv[i], "--mask-segment"))
            mask_segment = true;
        else if (!std::strcmp(argv[i], "--audio"))
            audio = true;
        else if (!std::strcmp(argv[i], "--no-audio"))
            no_audio = true;
        else if (!std::strcmp(argv[i], "--replay"))
            replay_all = true;
        else if (!std::strcmp(argv[i], "--replay-self-check"))
            replay_self_check = true;
        else if (!std::strcmp(argv[i], "--replay-only") && i + 1 < argc)
            replay_only = argv[++i];
        else if (!std::strcmp(argv[i], "--write-log-range") && i + 1 < argc) {
            const char* spec = argv[++i];
            log_from = std::strtoull(spec, nullptr, 0);
            if (const char* colon = std::strchr(spec, ':'))
                log_count = std::strtoull(colon + 1, nullptr, 0);
        } else if (!std::strcmp(argv[i], "--texture-pack") && i + 1 < argc)
            texture_pack = argv[++i];
        else if (!std::strcmp(argv[i], "--dump-textures") && i + 1 < argc)
            dump_textures = argv[++i];
        else if (!std::strcmp(argv[i], "--render-aspect") && i + 1 < argc)
            render_aspect = std::strtof(argv[++i], nullptr);
        else if (!std::strcmp(argv[i], "--fullscreen"))
            fullscreen = true;
        else if (!std::strcmp(argv[i], "--interpolate"))
            interpolate_frames = true;
        else if (!std::strcmp(argv[i], "--interpolate-auto"))
            interpolate_auto = true;
        else if (!std::strcmp(argv[i], "--sync-display"))
            sync_display = true;
        else if (!std::strcmp(argv[i], "--scale") && i + 1 < argc)
            scale = !std::strcmp(argv[i + 1], "window") ? (++i, Live::kMatchWindow) : static_cast<unsigned>(std::strtoul(argv[++i], nullptr, 0));
        else if (!std::strcmp(argv[i], "--help") || !std::strcmp(argv[i], "-h")) {
            usage(argv[0], stdout);
            return 0;
        } else {
            int used = 0;
            for (auto* e : dream::host::extensions())
                if ((used = e->parse_arg(i, argc, argv)) > 0)
                    break;
            if (used > 0) {
                i += used - 1;
                continue;
            }
            std::fprintf(stderr, "unknown option: %s\n\n", argv[i]);
            usage(argv[0], stderr);
            return 2;
        }
    }
    if (config.empty()) {
        std::fprintf(stderr, "--config is required\n");
        return 2;
    }
    if ((scale < 1 || scale > 8) && scale != Live::kMatchWindow) {
        std::fprintf(stderr, "--scale must be 1 to 8\n");
        return 2;
    }
#ifndef DREAM_WITH_RENDERER
    if (window_mode) {
        std::fprintf(stderr,
                     "this build has no renderer: configure with -DDREAM_RENDERER=ON and make sure "
                     "Vulkan, SDL3 and glslc are found\n");
        return 2;
    }
    (void)validation;
    (void)unthrottled;
    (void)rumble_percent;
    (void)volume_percent;
    (void)writeback;
#endif
    dream::translator::GameConfig cfg;
    std::string err;
    if (!dream::translator::load_game_config(config, cfg, err)) {
        std::fprintf(stderr, "%s\n", err.c_str());
        return 2;
    }
    std::unique_ptr<dream::gdrom::Disc> disc;
    if (disc_override)
        cfg.disc_image = std::filesystem::path(disc_override);
    if (cfg.disc_image) {
        disc = dream::gdrom::open_disc(*cfg.disc_image, err);
        if (!disc) {
            std::fprintf(stderr, "disc: %s\n", err.c_str());
            return 2;
        }
    }
    std::vector<char> bytes;
    if (std::ifstream in{cfg.binary_path, std::ios::binary}) {
        bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    } else if (disc) {
        // dreamcomp: no extracted copy beside the config, so take the boot file off the disc and
        // refuse anything but the exact build this executable was translated from.
        std::vector<std::uint8_t> boot;
        std::string boot_name;
        if (!dream::gdrom::read_root_file(*disc, "", boot, &boot_name)) {
            std::fprintf(stderr, "disc: no boot file in the image's filesystem\n");
            return 2;
        }
        const std::string sha = dream::sha1_hex(boot.data(), boot.size());
        if (!cfg.sha1_1st_read.empty() && sha != cfg.sha1_1st_read) {
            std::fprintf(stderr,
                         "disc: %s has SHA-1 %s, but this build was made from %s.\n"
                         "This is a different release or revision of the game; it cannot run "
                         "here.\n",
                         boot_name.c_str(), sha.c_str(), cfg.sha1_1st_read.c_str());
            return 3;
        }
        bytes.assign(boot.begin(), boot.end());
    } else {
        std::fprintf(stderr, "cannot read %s\n", cfg.binary_path.string().c_str());
        return 2;
    }
    // dreamcomp: file-replacement mods. Applied after the boot file was read and verified, so
    // the executable always comes from the disc this build was translated from.
    if (!mod_roots.empty()) {
        if (!disc) {
            std::fprintf(stderr, "--mod needs a disc image (--disc or [disc] image)\n");
            return 2;
        }
        std::string mod_log;
        disc = dream::gdrom::ModDisc::wrap(std::move(disc), mod_roots, mod_log);
        std::printf("%s", mod_log.c_str());
        if (!mod_log.empty() && mod_log.back() != '\n')
            std::printf("\n");
    }

    dream::System sys;
    dream::hle::Bios bios(sys);
    bios.attach_disc(disc.get());
    // dreamcomp: disc change for ports whose game asks for another disc (host_ext.h).
    {
        auto& hc = dream::host::host_controls();
        hc.disc_image = [&bios] { return bios.disc() ? bios.disc()->path() : std::string(); };
        hc.change_disc = [&bios, &mod_roots](const std::string& image, unsigned open_ms,
                                             unsigned busy_ms, std::string& why) {
            std::unique_ptr<dream::gdrom::Disc> next = dream::gdrom::open_disc(image, why);
            if (!next)
                return false;
            if (!mod_roots.empty()) {
                std::string mod_log;
                next = dream::gdrom::ModDisc::wrap(std::move(next), mod_roots, mod_log);
                std::printf("%s", mod_log.c_str());
            }
            constexpr std::uint64_t kCyclesPerMs = 200'000;  // SH-4 at 200 MHz
            bios.change_disc(std::move(next), open_ms * kCyclesPerMs, busy_ms * kCyclesPerMs);
            return true;
        };
    }
    // Load the flash before setup_boot: Bios::install() formats a synthetic one only when the
    // factory string is not already present, so an image loaded here is used as it stands.
    if (!flash_image.empty()) {
        std::ifstream f(flash_image, std::ios::binary);
        std::vector<char> raw((std::istreambuf_iterator<char>(f)),
                              std::istreambuf_iterator<char>());
        if (raw.size() != dream::hle::Flash::kSize) {
            std::fprintf(stderr, "--flash %s: expected %u bytes, got %zu\n", flash_image.c_str(),
                         dream::hle::Flash::kSize, raw.size());
            return 2;
        }
        std::memcpy(sys.memory.flash(), raw.data(), raw.size());
        std::printf("flash: loaded %s\n", flash_image.c_str());
    }
    // The console's locale, before setup_boot() installs and may synthesise a flash. The disc's
    // region is the only evidence here of which console the title was sold for, and a title that
    // reads the factory partition should not be told it is running on a Japanese machine because
    // that happened to be the hardcoded default.
    // This copy has no way to go online: no console ID and no dial-up settings are put into the made-up console's memory.
    const auto region = dream::hle::region_from_name(cfg.region);
    // The console language (dreamcomp): from the PC's Windows display language unless
    // --language forces it. The PAL discs carry English, German, French and Spanish, so any other
    // display language means English. Nothing is stored.
    dream::hle::Language lang = dream::hle::Language::English;
    {
        std::string want = language_arg;
        if (!want.empty() && want != "en" && want != "de" && want != "fr" && want != "es") {
            std::fprintf(stderr, "--language %s: not one of en, de, fr, es; using the PC's language\n",
                         want.c_str());
            want.clear();
        }
        const char* from = "--language";
        if (want.empty()) {
            want = pc_display_language();
            from = "the PC's display language";
        }
        if (want == "de") lang = dream::hle::Language::German;
        else if (want == "fr") lang = dream::hle::Language::French;
        else if (want == "es") lang = dream::hle::Language::Spanish;
        else want = "en";
        std::printf("console language: %s (from %s)\n", want.c_str(), from);
    }
    bios.set_locale(lang, region, dream::hle::broadcast_for(region));
    sys.install();
    bios.setup_boot(cfg.entry);
    const std::vector<std::uint8_t> ipbin(sys.memory.ram() + 0x8000, sys.memory.ram() + 0x10000);
    std::memcpy(sys.memory.ram() + (cfg.load_address & (dream::mem::DcMemory::kRamSize - 1)),
                bytes.data(), bytes.size());
    // PowerVR core: register block and TA FIFO (headless: lists are parsed and counted, nothing
    // drawn).
    dream::pvr::Core pvr(sys.sched, sys.holly, sys.spg, sys.memory);
    sys.memory.map_mmio(dream::pvr::Core::kRegBase, dream::pvr::Core::kRegEnd, &pvr);
    sys.memory.map_mmio(dream::pvr::Core::kFifoBase, dream::pvr::Core::kFifoEnd, &pvr);
    // The hook fires before the chunk is parsed, so `ta.chunks` is still zero when the stop
    // throws; the success check below has to read this flag rather than the counter.
    bool reached_ta = false;
    if (stop_on_ta)
        pvr.on_first_ta_data = [&] {
            reached_ta = true;
            throw StopRun{"first TA FIFO data"};
        };
    // --dump-ta: capture one render's parameter stream for the renderer's tests. By default the
    // first substantial one is taken, since the earliest renders are often near-empty.
    if (!dump_ta.empty() || dump_ta_at_frame) {
        std::uint64_t seen = 0;
        bool vram_written = false;
        // A one-shot capture has to stop capturing, not merely forget where to write. Clearing
        // dump_ta alone left every later render falling through to the numbered branch below with
        // an empty stem, which writes ".000", ".001" and so on into the working directory: 64
        // hidden files for asking for one.
        bool one_shot_done = false;
        pvr.on_render = [&, seen, vram_written,
                         one_shot_done](const std::vector<std::uint32_t>& stream) mutable {
            if (one_shot_done)
                return;
            ++seen;
            // The "substantial" filter skips the near-empty renders a boot starts with, but a
            // caller who names a render by number means that one: a simple screen can be small,
            // and silently declining to capture it looks like the render never happened.
            const bool substantial = stream.size() > 8 * 64;
            if (!substantial && !dump_ta_frame && !dump_ta_at_frame)
                return;
            if (dump_ta_at_frame && sys.spg.frames() < dump_ta_at_frame)
                return;
            // --dump-ta-frame N captures that render alone; without it the first sixteen
            // substantial renders are written as FILE.000, FILE.001 and so on, so a bring-up can
            // look for the one that holds the scene.
            char name[512];
            static unsigned at_frame_written = 0;
            if (dump_ta_at_frame && dump_ta_count > 1) {
                std::snprintf(name, sizeof name, "%s.%03u", dump_ta.c_str(), at_frame_written);
            } else if (dump_ta_at_frame) {
                std::snprintf(name, sizeof name, "%s", dump_ta.c_str());
            } else if (dump_ta_frame) {
                if (seen != dump_ta_frame)
                    return;
                std::snprintf(name, sizeof name, "%s", dump_ta.c_str());
            } else {
                static unsigned written = 0;
                if (written >= 64)
                    return;
                std::snprintf(name, sizeof name, "%s.%03u", dump_ta.c_str(), written++);
            }
            if (FILE* f = std::fopen(name, "wb")) {
                std::fwrite(stream.data(), 4, stream.size(), f);
                std::fclose(f);
                // The frame number as well as the render index: a visual fault is noticed at a
                // moment in the run, and without it there is no way to say which capture is the
                // screen being looked at.
                std::printf(
                    "wrote %s: render %llu at frame %llu, %zu parameter words (%zu chunks)\n", name,
                    static_cast<unsigned long long>(seen),
                    static_cast<unsigned long long>(sys.spg.frames()), stream.size(),
                    stream.size() / 8);
            }
            // Video memory belongs to the same moment as the display list: a texture a capture
            // refers to may be overwritten seconds later, and a dump taken at the end of the run
            // then decodes as noise. Written beside the first capture.
            if (!dump_vram.empty() && !vram_written) {
                vram_written = true;
                const std::string vpath = std::string(name) + ".vram";
                if (FILE* f = std::fopen(vpath.c_str(), "wb")) {
                    std::fwrite(sys.memory.vram(), 1, dream::mem::DcMemory::kVramSize, f);
                    std::fclose(f);
                }
                if (FILE* f = std::fopen((vpath + ".regs").c_str(), "wb")) {
                    for (std::uint32_t off = 0; off < 0x2000; off += 4) {
                        const std::uint32_t word = pvr.reg(off);
                        std::fwrite(&word, 4, 1, f);
                    }
                    std::fclose(f);
                }
                std::printf("wrote %s: video memory as it was for that render\n", vpath.c_str());
            }
            if (dump_ta_frame || (dump_ta_at_frame && ++at_frame_written >= dump_ta_count))
                one_shot_done = true;
        };
    }
    // SH-4 DMAC and the Holly system block: channel-2 DMA is how Kamui submits display lists and
    // textures. The other system-bus DMA blocks (G1 at 0x005F7400, G2 at 0x005F7800, PVR DMA at
    // 0x005F7C00) are stored registers until WP2.5 (AICA DMA) needs them.
    dream::sh4::Dmac dmac(sys.memory);
    dream::holly::SysBlock sysblock(dmac, sys.holly, sys.memory, pvr);
    sys.memory.map_p4(dream::sh4::Dmac::kBase, dream::sh4::Dmac::kEnd, &dmac);
    sys.memory.map_mmio(dream::holly::SysBlock::kBase, dream::holly::SysBlock::kEnd, &sysblock);
    dream::holly::G2Dma g2(sys.sched, sys.holly, sys.memory);
    dream::mem::RegisterFile g1(0x005F7400u, 0x100 / 4), pvrdma(0x005F7C00u, 0x100 / 4),
        dma_triggers(0x005F6940u, 0x20 / 4);
    sys.memory.map_mmio(0x005F6940u, 0x005F6960u, &dma_triggers);  // SB_PDTNRM .. SB_G2DTEXT
    if (!std::getenv("DREAM_NO_G1_STUB"))  // unset the stub to see the G1 registers a title touches
        sys.memory.map_mmio(0x005F7400u, 0x005F7500u, &g1);
    sys.memory.map_mmio(dream::holly::G2Dma::kBase, dream::holly::G2Dma::kEnd, &g2);
    sys.memory.map_mmio(0x005F7C00u, 0x005F7D00u, &pvrdma);
    // On-chip modules the startup code programs but the runtime does not model yet: stored so the
    // writes neither fault nor abort (BSC, UBC, CPG/WDT, on-chip RTC), plus the serial port and
    // the cache address/data arrays, which cache-maintenance loops write.
    dream::mem::RegisterFile bsc(0xFF800000u, 0x50 / 4), ubc(0xFF200000u, 0x24 / 4),
        cpg(0xFFC00000u, 0x10 / 4), rtc(0xFFC80000u, 0x40 / 4);
    dream::mem::NullRegion cache_arrays;
    SerialCapture scif;
    sys.memory.map_p4(0xF0000000u, 0xF8000000u, &cache_arrays);
    sys.memory.map_p4(0xFF800000u, 0xFF800050u, &bsc);
    sys.memory.map_p4(0xFF200000u, 0xFF200024u, &ubc);
    sys.memory.map_p4(0xFFC00000u, 0xFFC00010u, &cpg);
    sys.memory.map_p4(0xFFC80000u, 0xFFC80040u, &rtc);
    sys.memory.map_p4(0xFFE80000u, 0xFFE80028u, &scif);
    // Maple bus with a standard controller in port A (no buttons pressed); VBlank-triggered
    // transfers come from the SPG.
    dream::maple::Bus maple(sys.sched, sys.holly, sys.memory);
    auto pad = std::make_unique<dream::maple::Controller>();
    dream::maple::Controller* pad_ptr = pad.get();
    // A memory card in the controller's first expansion slot, where the hardware puts one.
    dream::maple::MemoryCard* card_ptr = nullptr;
    if (!vmu.empty()) {
        auto card = std::make_unique<dream::maple::MemoryCard>();
        switch (card->load(vmu)) {
            case dream::maple::CardStatus::Ok:
                std::printf("memory card %s: %s\n", vmu.c_str(),
                            card->formatted() ? "formatted" : "present but not formatted");
                break;
            case dream::maple::CardStatus::Missing:
                // Made only when nothing is there. Titles do not all offer to format a blank card
                // -- Crazy Taxi reads the system block, finds no marker and simply refuses to save
                // -- so an empty file would be no better than none.
                if (no_create_vmu) {
                    std::fprintf(stderr,
                                 "no memory card at %s (drop --no-create-vmu to make one)\n",
                                 vmu.c_str());
                    return 2;
                }
                card->format();
                if (!card->save_as(vmu)) {
                    std::fprintf(stderr, "cannot create a memory card at %s\n", vmu.c_str());
                    return 2;
                }
                std::printf("memory card %s: created, formatted and empty\n", vmu.c_str());
                break;
            case dream::maple::CardStatus::WrongSize:
                // Never overwritten. save() rewrites the whole 128 KB after every block write, so
                // adopting a file that is not a card destroys it the moment the title saves.
                std::fprintf(stderr,
                             "%s is not a memory card image: a card is exactly %zu bytes.\n"
                             "Refusing to touch it. Point --vmu at a card, or at a path that does "
                             "not exist yet and one will be made.\n",
                             vmu.c_str(), dream::maple::MemoryCard::kImageSize);
                return 2;
            case dream::maple::CardStatus::Unreadable:
                std::fprintf(stderr, "cannot read the memory card image %s\n", vmu.c_str());
                return 2;
        }
        card_ptr = card.get();
        maple.attach_expansion(0, 0, std::move(card));
        dream::host::host_controls().card_aside = [card_ptr, vmu](const std::string& name) {
            const std::filesystem::path own(vmu);
            return card_ptr->aside((own.has_parent_path() ? own.parent_path() / name : std::filesystem::path(name)).string());
        };
        dream::host::host_controls().card_home = [card_ptr] { card_ptr->home(); };
    }
    maple.attach(0, std::move(pad));
    // dreamcomp: a vibration pack in every attached controller's slot 1, reported to the window
    // as gamepad rumble for that player. `rumble_fn` stays empty headless.
    std::function<void(unsigned, float, unsigned)> rumble_fn;
    auto make_pack = [&rumble_fn](unsigned port) {
        auto pack = std::make_unique<dream::maple::VibrationPack>();
        pack->on_vibrate = [&rumble_fn, port](float strength, unsigned ms) {
            if (rumble_fn)
                rumble_fn(port, strength, ms);
        };
        return pack;
    };
    maple.attach_expansion(0, 1, make_pack(0));
    dream::host::host_controls().set_kept_lists = [&pvr](bool on) { pvr.keep_lists = pvr.draw_into_textures = on; };
    dream::host::host_controls().set_expansion_out = [&maple](unsigned port, unsigned slot, bool out) { maple.set_expansion_out(port, slot, out); };
    // Players 2-4: a controller (and pack) on ports B-D exists only while a pad drives that
    // player, so a game sees the second controller appear when it is plugged in.
    std::array<dream::maple::Controller*, dream::maple::Bus::kPorts> port_pads{pad_ptr};
    auto sync_ports = [&](unsigned players) {
        for (unsigned port = 1; port < dream::maple::Bus::kPorts; ++port) {
            const bool want = port < players;
            if (want == (port_pads[port] != nullptr))
                continue;
            if (want) {
                auto c = std::make_unique<dream::maple::Controller>();
                port_pads[port] = c.get();
                maple.attach(port, std::move(c));
                maple.attach_expansion(port, 1, make_pack(port));
            } else {
                port_pads[port] = nullptr;
                maple.attach(port, nullptr);
                maple.attach_expansion(port, 1, nullptr);
            }
            std::printf("maple: controller %s on port %c\n", want ? "connected" : "removed",
                        static_cast<char>('A' + port));
        }
    };
    sys.memory.map_mmio(dream::maple::Bus::kBase, dream::maple::Bus::kEnd, &maple);
    // Scripted controller presses (--press start@120,a@300): each is held for 8 frames.
    std::vector<std::pair<std::uint64_t, std::uint16_t>> scripted;
    bool scripted_holding = false;  // a scripted press is held at this vblank (dreamcomp)
    {
        static const struct {
            const char* name;
            std::uint16_t bit;
        } kNames[] = {{"c", dream::maple::kC},       {"b", dream::maple::kB},
                      {"a", dream::maple::kA},       {"start", dream::maple::kStart},
                      {"up", dream::maple::kUp},     {"down", dream::maple::kDown},
                      {"left", dream::maple::kLeft}, {"right", dream::maple::kRight},
                      {"z", dream::maple::kZ},       {"y", dream::maple::kY},
                      {"x", dream::maple::kX}};
        std::string rest = presses;
        while (!rest.empty()) {
            const std::size_t comma = rest.find(',');
            std::string one = rest.substr(0, comma);
            rest = comma == std::string::npos ? std::string() : rest.substr(comma + 1);
            const std::size_t at = one.find('@');
            if (at == std::string::npos)
                continue;
            const std::string name = one.substr(0, at);
            const std::uint64_t frame = std::strtoull(one.c_str() + at + 1, nullptr, 0);
            for (const auto& n : kNames)
                if (name == n.name)
                    scripted.push_back({frame, n.bit});
        }
    }
    // Input recording and replay (dreamcomp). DREAM_RECORD_INPUT_DIR=DIR writes the first pad's
    // state, each frame it changes, to DIR/<date-time>.rec, with the console clock the run booted
    // with and a copy of the memory card as it was at boot (DIR/<date-time>.card.bin), so the same
    // play can be run again: DREAM_REPLAY_INPUT=FILE.rec (with --vmu on a copy of that card) feeds
    // the states back at the same point in each frame and boots with the same clock. Local files
    // only. A recording that cannot be written is skipped with one line; the run goes on.
    // Format: "dreamrec 1 rtc <unix seconds>", then "<frame> <buttons> <lt> <rt> <jx> <jy>" in hex.
    // Where the player went on from a save state by number (boot/save_state.h): "load <frame> <cycles> <number> <file name>", the first two in hex and of the place that was
    // left; the lines after it count from the state's own frame. A replay needs that state in DREAM_STATE_DIR (a place gone back to with 0 is known from the replay itself).
    struct InputRec {
        std::uint64_t frame;
        dream::maple::ControllerState st;
        int load = -1;
        std::uint64_t cycles = 0;
        std::string name;
    };
    std::FILE* rec_out = nullptr;
    dream::maple::ControllerState rec_last;
    bool rec_first = true;
    std::vector<InputRec> input_replay;
    // The view's shape (host_ext.h view_changed): "view <frame> <the float's bits>", both in hex, from that vblank on; none in a session that stayed in 4:3.
    struct ViewRec {
        std::uint64_t frame;
        std::size_t loads;  // how many loads stand before it
        float shape;
    };
    std::vector<ViewRec> replay_views;
    std::size_t replay_loads_made = 0;
    std::size_t replay_next = 0, replay_loads_end = 0;  // the next line; the one behind the last load
    std::function<void(const InputRec&)> replay_load;    // hands a recording's load over (set with the save states)
    bool test_pad_on = false;  // DREAM_TEST_PAD (below) has taken over from the recording
    std::uint16_t replay_buttons = 0xFFFF;  // the recording's buttons; what a port holds for the player goes over them for its time only
    const bool replaying = [&] {
        const char* path = std::getenv("DREAM_REPLAY_INPUT");
        if (!path || !*path)
            return false;
        std::FILE* f = std::fopen(path, "r");
        if (!f) {
            std::fprintf(stderr, "replay: cannot open %s\n", path);
            return false;
        }
        char line[160];
        unsigned long long rtc = 0;
        if (std::fgets(line, sizeof line, f) && std::sscanf(line, "dreamrec 1 rtc %llu", &rtc) == 1 &&
            rtc_seed == 0)
            rtc_seed = rtc;
        while (std::fgets(line, sizeof line, f)) {
            unsigned long long fr = 0;
            unsigned b = 0, lt = 0, rt = 0, jx = 0x80, jy = 0x80;
            unsigned long long cycles = 0;
            int number = 0;
            char name[100];
            unsigned bits = 0;
            if (std::sscanf(line, "view %llx %x", &fr, &bits) == 2) {
                std::size_t loads = 0;
                for (const InputRec& r : input_replay) loads += r.load >= 0;
                replay_views.push_back({fr, loads, std::bit_cast<float>(bits)});
            } else if (std::sscanf(line, "load %llx %llx %d %99[^\r\n]", &fr, &cycles, &number, name) == 4) {
                InputRec r{fr, {}};
                r.load = std::clamp(number, 0, 9), r.cycles = cycles, r.name = std::strcmp(name, "-") ? name : "";
                input_replay.push_back(r);
                replay_loads_end = input_replay.size();
            } else if (std::sscanf(line, "%llx %x %x %x %x %x", &fr, &b, &lt, &rt, &jx, &jy) == 6) {
                InputRec r{fr, {}};
                r.st.buttons = static_cast<std::uint16_t>(b);
                r.st.ltrigger = static_cast<std::uint8_t>(lt);
                r.st.rtrigger = static_cast<std::uint8_t>(rt);
                r.st.joy_x = static_cast<std::uint8_t>(jx);
                r.st.joy_y = static_cast<std::uint8_t>(jy);
                input_replay.push_back(r);
            }
        }
        std::fclose(f);
        std::printf("replay: %zu input changes from %s, clock %llu\n", input_replay.size(), path,
                    static_cast<unsigned long long>(rtc_seed));
        return true;
    }();
    // The recording's lines up to this frame, but none behind a load that has not been made yet: that one is handed over.
    const auto replay_feed = [&](std::uint64_t upto) {
        while (!test_pad_on && replay_next < input_replay.size() && input_replay[replay_next].load < 0 && input_replay[replay_next].frame <= upto) {
            pad_ptr->state = input_replay[replay_next++].st;
            replay_buttons = pad_ptr->state.buttons;
        }
        static std::size_t handed = ~std::size_t{0};
        if (!test_pad_on && replay_next < input_replay.size() && input_replay[replay_next].load >= 0 && handed != replay_next && replay_load) {
            handed = replay_next;
            replay_load(input_replay[replay_next]);
        }
    };
    // Testing: DREAM_RECORD_REPLAY=1 records a replay too: what the game read, with everything a port or a test pad did meanwhile.
    if (!replaying || std::getenv("DREAM_TEST_PAD") || std::getenv("DREAM_RECORD_REPLAY")) {
        if (const char* dir = std::getenv("DREAM_RECORD_INPUT_DIR"); dir && *dir) {
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            char stamp[32];
            const std::time_t now = std::time(nullptr);
            std::strftime(stamp, sizeof stamp, "%Y-%m-%d_%H-%M-%S", std::localtime(&now));
            const std::filesystem::path base = std::filesystem::path(dir) / stamp;
            rec_out = std::fopen((base.string() + ".rec").c_str(), "w");
            if (!rec_out) {
                std::fprintf(stderr, "record: cannot write in %s; not recording\n", dir);
            } else {
                if (rtc_seed == 0)
                    rtc_seed = static_cast<std::uint64_t>(now);  // the same clock, written down
                std::fprintf(rec_out, "dreamrec 1 rtc %llu\n", static_cast<unsigned long long>(rtc_seed));
                std::fflush(rec_out);
                if (!vmu.empty())
                    std::filesystem::copy_file(vmu, base.string() + ".card.bin",
                                               std::filesystem::copy_options::overwrite_existing, ec);
                std::printf("record: input to %s.rec\n", base.string().c_str());
            }
        }
    }
    dream::host::host_controls().view_changed = [&](float a) {
        if (!rec_out) return;
        std::fprintf(rec_out, "view %llx %08x\n", static_cast<unsigned long long>(sys.spg.frames()), static_cast<unsigned>(std::bit_cast<std::uint32_t>(a)));
        std::fflush(rec_out);
    };
    if (!replay_views.empty())
        dream::host::host_controls().replay_view = [&] {
            static std::size_t next = 0;
            static float now = 4.0f / 3.0f;
            for (; next < replay_views.size(); ++next) {
                const ViewRec& r = replay_views[next];
                if (r.loads > replay_loads_made || (r.loads == replay_loads_made && r.frame > sys.spg.frames())) break;
                now = r.shape;
            }
            return now;
        };
#ifdef DREAM_DEV_INTERPRETER
    // DREAM_VTRACE=vblank,... (dreamcomp, measurement only): from each of those vblanks, for
    // DREAM_VTRACE_LEN vblanks (4), the game's main code runs in the interpreter and every vertex
    // of the display lists is written to DREAM_VTRACE_OUT-<vblank>.txt with where it came from.
    std::vector<std::uint64_t> vtrace_at;
    if (const char* v = std::getenv("DREAM_VTRACE"))
        for (const char* q = v; *q;) {
            char* e = nullptr;
            vtrace_at.push_back(std::strtoull(q, &e, 0));
            q = (*e == ',') ? e + 1 : e;
            if (e == q && *q) break;
        }
    const char* vtrace_len_env = std::getenv("DREAM_VTRACE_LEN");
    const std::uint64_t vtrace_len = vtrace_len_env ? std::strtoull(vtrace_len_env, nullptr, 0) : 4;
    if (!vtrace_at.empty()) {
        sys.memory.on_sq_burst = [](std::uint32_t d, unsigned n, const std::uint32_t* w) {
            dream::devinterp::vtrace_sq(d, n, w);
        };
        sysblock.on_ta_dma = [&](std::uint32_t src, std::uint32_t len) {
            dream::devinterp::vtrace_dma(sys.memory.ram(), src, len);
        };
    }
    auto vtrace_tick = [&, vtrace_at, vtrace_len] {
        const std::uint64_t f = sys.spg.frames();
        for (std::uint64_t at : vtrace_at) {
            if (f == at + vtrace_len && dream::devinterp::vtrace_open()) {
                dream::devinterp::vtrace_end();
                dream::sh4::set_interpret_range(0, 0);
            }
            if (f == at) {
                const char* o = std::getenv("DREAM_VTRACE_OUT");
                const std::string p = std::string(o ? o : "vtrace") + "-" + std::to_string(at) + ".txt";
                if (dream::devinterp::vtrace_begin(p.c_str()))
                    dream::sh4::set_interpret_range(0x0C010000u, 0x0D000000u);
            }
        }
    };
#else
    auto vtrace_tick = [] {};
#endif
    std::function<void()> state_hash;  // DREAM_STATE_HASH, set below once every device exists
    sys.spg.on_vblank_out = [&, vtrace_tick] {
        vtrace_tick();
        if (state_hash)
            state_hash();
        // DREAM_NONLOCAL_COUNT=FILE (dreamcomp, testing): "vblank count" for every vblank with non-local returns (each is a C++ exception), and
        // every 1000 vblanks the addresses most of them went to so far.
        {
            static std::FILE* const f = [] {
                const char* p = std::getenv("DREAM_NONLOCAL_COUNT");
                std::FILE* o = p && *p ? std::fopen(p, "w") : nullptr;
                dream::sh4::count_nonlocal_targets(o != nullptr);
                return o;
            }();
            static std::uint64_t was = 0;
            if (f) {
                const std::uint64_t now = dream::sh4::nonlocal_returns(), v = sys.spg.frames();
                if (now != was)
                    std::fprintf(f, "%llu %llu\n", static_cast<unsigned long long>(v), static_cast<unsigned long long>(now - was));
                was = now;
                if (v % 1000 == 0) {
                    std::fprintf(f, "# %llu:", static_cast<unsigned long long>(v));
                    int n = 0;
                    for (const auto& [a, k] : dream::sh4::nonlocal_targets()) {
                        if (++n > 40)
                            break;
                        std::fprintf(f, " %08x %llu", a, static_cast<unsigned long long>(k));
                    }
                    std::fprintf(f, "\n");
                    std::fflush(f);
                }
            }
        }
        for (auto* e : dream::host::extensions()) e->on_vblank(sys);
        if (replaying && !test_pad_on)
            pad_ptr->state.buttons = replay_buttons;
        if (!scripted.empty()) {
            const std::uint64_t f = sys.spg.frames();
            std::uint16_t held = 0;
            for (const auto& [start, bit] : scripted)
                if (f >= start && f < start + 8)
                    held |= bit;
            // dreamcomp: only while a scripted press is held, and once more to let it go. Before,
            // every vblank wrote "nothing pressed" over the live pad for the rest of the run (a
            // port's boot press is enough to arm this), so anything reading the pad at vblank
            // (extensions, input recordings, vblank-triggered Maple reads) never saw a button.
            static std::uint16_t was_held = 0;
            if (held || was_held)
                pad_ptr->state.buttons = static_cast<std::uint16_t>(0xFFFFu & ~held);
            was_held = held;
            scripted_holding = held != 0;
        }
        // Buttons an extension holds for the player (host_ext.h held_buttons, dreamcomp).
        std::uint16_t held_now = 0;
        if (auto& hb = dream::host::held_buttons(); hb.frames) {
            held_now = static_cast<std::uint16_t>(hb.bits);
            pad_ptr->state.buttons = static_cast<std::uint16_t>(pad_ptr->state.buttons & ~hb.bits);
            if (--hb.frames == 0)
                hb.bits = 0;
        }
        dream::host::held_buttons().pad = pad_ptr->state.buttons;
        // The state the game reads at this vblank (after any scripted press), recorded here.
        if (rec_out) {
            auto c = pad_ptr->state;
            // In a replay (DREAM_RECORD_REPLAY, testing) a line is the state seen since the last
            // vblank: a replay puts line F there right after vblank F-1, and the title's own
            // transfer runs in between. So a button held from this vblank on belongs to the next.
            static std::uint16_t held_before = 0;
            if (replaying && !test_pad_on)
                c.buttons = static_cast<std::uint16_t>(replay_buttons & ~held_before);
            held_before = held_now;
            if (rec_first || c.buttons != rec_last.buttons || c.ltrigger != rec_last.ltrigger ||
                c.rtrigger != rec_last.rtrigger || c.joy_x != rec_last.joy_x ||
                c.joy_y != rec_last.joy_y) {
                std::fprintf(rec_out, "%llx %x %x %x %x %x\n",
                             static_cast<unsigned long long>(sys.spg.frames()), c.buttons,
                             c.ltrigger, c.rtrigger, c.joy_x, c.joy_y);
                std::fflush(rec_out);
                rec_last = c;
                rec_first = false;
            }
        }
        maple.vblank();
        if (replaying) {
            // DREAM_REPLAY_BY_GAME_STEP=1 (testing, dreamcomp): the frame numbers are the port's
            // game step count (host_controls().replay_clock), so a recording made at one frame
            // rate drives the same game steps at another, loads of different lengths included.
            static const bool by_step = std::getenv("DREAM_REPLAY_BY_GAME_STEP") != nullptr;
            const auto& clock = dream::host::host_controls().replay_clock;
            replay_feed(by_step && clock ? clock() : sys.spg.frames() + 1);
        }
    };
#ifdef DREAM_WITH_RENDERER
    // --window: the renderer, the offscreen target and the window, hung off the same two hooks the
    // headless run uses. Both hooks may already be taken (--dump-ta captures renders, the scripted
    // presses run at vblank), so each is chained rather than replaced.
    std::unique_ptr<Live> live;
    if (window_mode) {
        live = std::make_unique<Live>(sys.memory, pvr);
        live->card = card_ptr;  // closing waits for its writes (dreamcomp)
        live->writeback = writeback;
        live->interpolate = interpolate_frames || interpolate_auto;
        live->interpolate_only_above_60 = interpolate_auto && !interpolate_frames;
        live->pace_interpolation = !unthrottled;
        live->sync.enabled = sync_display;
        auto env_ms = [](const char* name, std::chrono::nanoseconds& out) {
            if (const char* e = std::getenv(name))
                out = std::chrono::nanoseconds(static_cast<long long>(std::atof(e) * 1e6));
        };
        env_ms("DREAM_SYNC_MARGIN_MS", live->sync.margin);
        env_ms("DREAM_SYNC_PAD_MS", live->sync.pad);
        // The host copy of every frame is only needed for write-back; everything else reads it on
        // demand. DREAM_NO_DIRECT_PRESENT=1 restores the copy for A/B measurements.
        {
            const char* e = std::getenv("DREAM_NO_DIRECT_PRESENT");
            live->offscreen.readback = writeback || (e && *e && *e != '0');
        }
        live->show_fps = start_with_fps;
        live->shot_presented = shot_presented;
        live->window.set_present_mode(present_mode);
        live->window.set_present_path(present_path);
        live->screenshot_at = screenshot_at;
        live->capture_at = capture_at;
        // The window names the title being run. The config is the only place that name is written
        // down for a human, and a config without one still gets a window with a name on it.
        if (!live->start(
                scale, validation,
                !window_title.empty() ? window_title : cfg.title.empty() ? std::string("Dream Recomp") : cfg.title + " - Dream Recomp",
                render_aspect, fullscreen)) {
            std::fprintf(stderr, "window: %s\n", live->error.c_str());
            return 2;
        }
        auto& replacer = live->renderer.textures().replacer();
        if (!texture_pack.empty()) {
            std::string err;
            const auto t0 = std::chrono::steady_clock::now();
            if (replacer.open_pack(texture_pack, &err))
                std::printf("texture pack: %s, %zu textures (indexed in %.1f ms)\n",
                            texture_pack.c_str(), replacer.pack_size(),
                            std::chrono::duration<double, std::milli>(
                                std::chrono::steady_clock::now() - t0)
                                .count());
            else
                std::fprintf(stderr, "texture pack: %s\n", err.c_str());
        }
        if (!dump_textures.empty()) {
            std::string err;
            if (replacer.set_dump_dir(dump_textures, &err))
                std::printf("texture dump: writing new textures to %s\n", dump_textures.c_str());
            else
                std::fprintf(stderr, "texture dump: %s\n", err.c_str());
        }
        // After the window, because resolving a binding's name to a code needs SDL initialised.
        live->bindings_path =
            bindings_file_set ? bindings_file : dream::render::vk::default_bindings_path();
        live->load_bindings();
        live->window.rumble_scale = static_cast<float>(rumble_percent) / 100.0f;
        // dreamcomp: extensions may end the run as closing the window does, with or without an
        // overlay of their own (a port's quit question).
        {
            Live* lp = live.get();
            auto& hc = dream::host::host_controls();
            hc.quit = [lp] { lp->window.request_close(); };
            hc.set_dpad_stick_deadzone = [lp](int percent, bool at_least) { lp->window.set_dpad_stick_deadzone(percent, at_least); };
            hc.set_console_sticks = [lp](bool on) { lp->window.set_console_sticks(on); };
            dream::host::fast_wait() = {[lp](bool on) { lp->fast.wanted = on; }, false};
            dream::host::sound_extra_cycles() = 0;
            hc.set_stick_shape = [lp](int dead, int full, int from, int to) { lp->window.set_stick_shape(dead, full, from, to); };
            hc.set_pause_keys = [lp](bool on, std::function<bool()> free) {
                lp->pause_on = on;
                lp->pause_free = std::move(free);
                if (!on) {
                    lp->pause_keys.off();
                    lp->window.host_key = nullptr;
                    lp->window.host_keys_more = nullptr;
                    return;
                }
                lp->window.host_keys_more = [lp] {
                    if (lp->menu.is_open() || lp->overlay_open() || (!lp->display_keys && lp->state_dir.empty()))
                        return false;
                    for (auto* e : dream::host::extensions())
                        if (e->guest_paused()) return false;  // the HUD editor
                    return true;
                };
                lp->window.host_key = [lp](int key, bool down, bool repeat) {
                    if (key == 1 && !down)
                        lp->pause_keys.step_key_up();
                    if (key == 7) return lp->quick_key(down);
                    if (!down || lp->menu.is_open() || lp->overlay_open())
                        return;  // the menus keep the keyboard
                    if (key == 0)
                        lp->pause_keys.pause_key(repeat);
                    else if (key == 1)
                        lp->pause_keys.step_key(repeat);
                    else if (key == 2 && !repeat && !lp->state_dir.empty() && lp->take_state)
                        lp->take_state(lp->state_dir);  // F8; while the game is held it is taken when it goes on, or with the next F7
                    else if (key == 3 && !repeat)
                        lp->catch_key();
                    else if (key > 3 && !repeat)
                        lp->more_key(key);
                };
            };
            hc.set_state_key = [lp](const std::string& dir) {
                lp->state_dir = dir;
                lp->want_writable = lp->want_writable || !dir.empty();
            };
            hc.set_display_keys = [lp](bool on) {
                if (on && !lp->displays_there) {
                    lp->displays_presenter.overlay_layer = true;
                    lp->displays_there = lp->displays_presenter.create(lp->window.context(), lp->window.render_pass());
                    if (!lp->displays_there)
                        std::fprintf(stderr, "window: no layer for the displays: %s\n", lp->displays_presenter.error().c_str());
                }
                lp->display_keys = on && lp->displays_there;
                if (!lp->display_keys) lp->check_turn(false);  // never without its sign
                if (lp->display_keys && std::exchange(lp->show_fps, false))
                    lp->displays.rate_key();  // the counter was asked for at the start: this one takes its place
            };
            hc.set_capture_key = [lp](const std::string& dir) {
                if (lp->catching.dir.empty()) lp->catching.dir = dir;
                dream::host::host_controls().note = [lp](const std::string& line) { lp->catching.note(line); };
            };
            lp->catching.done = [lp] { lp->catch_done = true; };
            lp->catching.from_environment();
        }
        // dreamcomp: an extension's in-game overlay takes Escape and the pad's Back button, sees
        // events first, and may ask the launcher to quit or open the binding screen.
        for (auto* e : dream::host::extensions())
            if (e->wants_overlay())
                live->overlays.push_back(e);
        if (!live->overlays.empty()) {
            live->window.set_escape_quits(false);
            live->window.set_pad_menu_button(false);
            Live* lp = live.get();
            live->window.event_filter = [lp](const void* ev) {
                if (lp->menu.is_open())
                    return false;  // the binding screen keeps its own keys
                for (auto* e : lp->overlays)
                    if (e->on_event(ev))
                        return true;
                return false;
            };
            auto& hc = dream::host::host_controls();
            hc.quit = [lp] { lp->window.request_close(); };
            hc.open_bindings = [lp] {
                if (!lp->menu.is_open())
                    lp->open_menu();
            };
            hc.set_rumble = [lp](float v) { lp->window.rumble_scale = std::clamp(v, 0.0f, 1.0f); };
            hc.set_fullscreen = [lp](bool on) { lp->window.set_fullscreen(on); };
            hc.fullscreen = [lp] { return lp->window.fullscreen(); };
            hc.window_aspect = [lp] {
                const VkExtent2D e = lp->window.extent();
                return e.height ? static_cast<float>(e.width) / static_cast<float>(e.height) : 0.0f;
            };
            hc.set_render_aspect = [lp](float a) { lp->want_render_aspect = a; };
            hc.set_render_scale = [lp](unsigned sc) {
                lp->want_scale = sc ? std::clamp(sc, 1u, 8u) : Live::kMatchWindow;  // 0: as many points as the window shows
                lp->native_over();
            };
            hc.bindings_path = [lp] { return lp->bindings_path; };
            hc.reload_bindings = [lp] { lp->load_bindings(); };
            hc.set_volume = [&volume_percent](float v) {
                volume_percent = static_cast<int>(std::clamp(v, 0.0f, 1.0f) * 100.0f + 0.5f);
            };
            hc.set_soft_clip = [&soft_clip](bool on) { soft_clip = on; };
        }
        if (rumble_percent != 100)
            std::printf("rumble: %d%%\n", rumble_percent);
        rumble_fn = [&live](unsigned port, float strength, unsigned ms) {
            live->window.rumble(port, strength, ms);
        };
        if (live->overlays.empty())
            std::printf("F1 (or a pad's select button) opens the controller bindings\n");
        else
            std::printf("Escape or a pad's select button opens the menu (an overlay may take F1: "
                        "dreamcomp's HUD editor)\n");
        {  // dreamcomp: extra pictures for a port that makes some (host_ext.h)
            Live* lp = live.get();
            auto& hc = dream::host::host_controls();
            hc.extra_picture = [lp](const std::vector<std::uint32_t>& stream) {
                const auto t0 = std::chrono::steady_clock::now();
                const bool drawn = lp->render_extra(stream);
                lp->extra_done = std::chrono::steady_clock::now();
                g_render_ns += static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count());
                return drawn;
            };
            hc.extra_picture_safe = [lp, &sys](const std::vector<std::uint32_t>& stream, const std::vector<std::uint32_t>& next) {
                if (!lp->check_lets() && lp->net_time(lp->guest_frame) < lp->net_from) return false;  // the picture has just changed its shape, or the net has just been switched on. While the check is off nothing waits for it
                const auto t0 = std::chrono::steady_clock::now();
                const bool drawn = lp->render_extra(stream);
                lp->extra_done = std::chrono::steady_clock::now();
                if (lp->even.waits) lp->even_tick(sys.ctx.cycles);
                if (drawn) lp->net_begin(next);
                g_render_ns += static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count());
                return drawn;
            };
            hc.last_list = [lp]() -> const std::vector<std::uint32_t>& { return lp->last_stream; };
            hc.open_list = [&pvr]() -> const std::vector<std::uint32_t>& { return pvr.ta.stream; };
            hc.renders = [lp] { return lp->rendered; };
            hc.extra_net_lets = [lp] { return lp->check_lets(); };
            hc.show_tick = [lp, &sys] {
                if (lp->even.waits) lp->even_tick(sys.ctx.cycles);
            };
            sys.on_side_tick = hc.show_tick;
        }
        auto previous_render = std::move(pvr.on_render);
        pvr.on_render = [&live, &sys, previous_render](const std::vector<std::uint32_t>& stream) {
            if (previous_render)
                previous_render(stream);
            const auto t0 = std::chrono::steady_clock::now();
            const std::uint64_t before = live->rendered;
            live->render(stream);
            g_render_ns += static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - t0)
                    .count());
            ++g_renders;
            if (live->rendered != before && dream::host::host_controls().even_pictures)
                live->even_drawn(sys.ctx.cycles);
            live->test_busy(sys.ctx.cycles);
        };
        sys.spg.on_any_line = [&] {
            if (live->even.waits)
                live->even_tick(sys.ctx.cycles);
        };
        // Real time, so the title runs at the speed it was written for. The guest clock is the
        // reference: sleep only while ahead of it, never speed anything up to catch up, because a
        // frame that took too long is gone and pretending otherwise makes the audio stutter.
        // The pacing clock (dreamcomp): the wall-clock time the current guest frame is due,
        // advanced by each guest frame's length (divided by the display-sync factor). Held by the
        // callback itself: this block ends before the first vblank (a reference to a local here
        // once read a dead stack slot and pacing never slept). It restarts from now after a pause
        // or a long stall, so the run never sprints to catch up.
        auto previous_vblank = std::move(sys.spg.on_vblank_out);
        sys.spg.on_vblank_out = [&, previous_vblank,
                                 due = std::chrono::steady_clock::time_point{}, let_go = std::chrono::steady_clock::time_point{}]() mutable {
            if (previous_vblank)
                previous_vblank();
            if (std::exchange(live->clock_afresh, false))
                due = let_go = live->sync.target = std::chrono::steady_clock::time_point{};
            // A stretch at full speed (fast_wait.h): the picture stands, the clock is not waited for, everything the player could ask for waits until it is over.
            const bool fast_now = live->fast_vblank(sys.spg.frames(), !unthrottled);
            // The speed key: a picture is shown at every speed-th vblank only. For the safety check and the measure the time goes on by the pictures shown.
            const unsigned speed = fast_now ? 1u : live->quick_vblank();
            const bool pass_by = speed > 1 && ++live->quick.skipped < speed;
            if (pass_by) --live->net_shift;
            else live->quick.skipped = 0;
            if (speed > 1) live->even.due = {};
            const auto vblank_at = std::chrono::steady_clock::now();
            auto& sync = live->sync;
            if (live->pacing.input_read.time_since_epoch().count() != 0 &&
                sync.emu_ms.size() < 2'000'000)
                sync.emu_ms.push_back(std::chrono::duration<float, std::milli>(
                                          vblank_at - live->pacing.input_read)
                                          .count());
            const double frame_s = sync.note_guest_frame(sys.ctx.cycles);
            if (sync.target.time_since_epoch().count() != 0) {
                const auto aim = sync.target - sync.margin;
                const float off = std::chrono::duration<float, std::milli>(vblank_at - aim).count();
                if (sync.aim_ms.size() < 2'000'000)
                    sync.aim_ms.push_back(off);
                if (off > 0.0f)
                    ++sync.late;
                // Early: hold the frame until its moment, so presents keep one per refresh at a
                // fixed point before the vblank (a frame presented early would otherwise replace
                // the one before it while that still waits for its flip).
                else
                    precise_sleep_until(aim);
            }
            static const bool even_off = [] {  // testing: as it was before
                const char* e = std::getenv("DREAM_EVEN_SHOW");
                return e && *e == '0';
            }();
            const bool even = dream::host::host_controls().even_pictures && !even_off;
            live->window.wait_for_image = even;
            EvenShow& show = live->even;
            if (show.closed)
                throw StopRun{"the window was closed"};
            const bool ours = live->shows_render();
            if (show.guess != 0 && show.guess == sys.spg.frames() && show.guess_render == live->rendered) ++(ours ? show.right : show.wrong);
            show.guess = 0;
            show.waits = false;
            live->vblank_note(sys.spg.frames());
            if (show.shown != 0 && show.shown == sys.spg.frames() && show.shown_render != live->rendered) {
                ++show.twice;
                if (Live::even_test() < 2) show.rest = std::chrono::steady_clock::now() + EvenShow::kRest;
            }
            if (!fast_now && !pass_by && (show.shown != sys.spg.frames() || show.shown_render != live->rendered || !ours)) {
                // The console was through with this vblank before the picture's moment. On a screen that follows our pictures it is drawn ahead of the moment here too and handed over at it (show_in_time);
                // on any other the few tenths of a millisecond the drawing takes behind the moment are not seen.
                const bool apart = show.alone && show.grid.time_since_epoch().count() != 0;
                if (show.due.time_since_epoch().count() != 0)
                    precise_sleep_until(apart ? show.at() - std::chrono::microseconds(live->window.flips() ? 1200 : 3000) : show.at());
                live->pacing.presenting(apart ? show.at() : std::chrono::steady_clock::time_point{});
                if (apart) live->window.hand_apart = true, live->window.present_at(show.at(), exact_sleep_until);
                if (!live->present(sys.spg.frames(), sys.ctx.cycles))
                    throw StopRun{"the window was closed"};
                if (apart) live->window.present_at({}, nullptr);
                live->show_note(sys.ctx.cycles);
                live->even_ready();
            }
            const auto menus = [&] {
            // The binding screen stops the guest rather than drawing over a running one: nobody
            // rebinds a control mid-corner, and a control being captured cannot also be played.
            // The window keeps presenting, so the screen still draws and still answers the player.
            if (live->menu.is_open()) {
                while (live->menu.is_open()) {
                    if (!live->present(sys.spg.frames(), sys.ctx.cycles))
                        throw StopRun{"the window was closed"};
                    // Enough to keep the screen responsive without spinning a core on a still
                    // picture; the guest clock is not advancing, so there is nothing to keep up
                    // with.
                    std::this_thread::sleep_for(std::chrono::milliseconds(8));
                }
                due = {};  // start the clock again from now
                sync.target = {};
            }
            // An extension's pause (dreamcomp: the HUD editor holds a HUD on screen while it is
            // edited). The last display list is drawn again each pass, so changes an extension
            // makes in on_frame() show on the still picture.
            auto ext_paused = [] {
                for (auto* e : dream::host::extensions())
                    if (e->guest_paused())
                        return true;
                return false;
            };
            if (ext_paused()) {
                std::printf("paused by an extension at frame %llu\n",
                            static_cast<unsigned long long>(sys.spg.frames()));
                while (ext_paused()) {
                    for (auto* e : dream::host::extensions()) e->on_paused_tick();
                    if (!live->last_stream.empty()) {
                        const std::vector<std::uint32_t> stream = live->last_stream;
                        live->render(stream);
                    }
                    if (!live->present(sys.spg.frames(), sys.ctx.cycles))
                        throw StopRun{"the window was closed"};
                    std::this_thread::sleep_for(std::chrono::milliseconds(16));
                }
                std::printf("resumed\n");
                due = {};
                sync.target = {};
            }
            };
            if (!fast_now) menus();
            // F6 and F7 (dreamcomp, pause_keys.h). The game is held here, between its vblank and the reading of the pads: no cycle passes, so nothing of the guest
            // changes, and the pads are read afresh when it goes on, so nothing pressed meanwhile is left over. The picture on the window is shown again
            // and again as it is; the menus work. With smooth motion the hold waits for the game's own picture.
            if (live->pause_on && !fast_now) {
                auto& keys = live->pause_keys;
                live->pause_script.vblank(keys, sys.spg.frames());
                const bool step_done = keys.stepping();
                if (keys.vblank(std::chrono::steady_clock::now(), live->shown_id != live->held_id, !live->hold_real && !live->catching.open() && (!live->pause_free || live->pause_free()))) {
                    const auto from = std::chrono::steady_clock::now();
                    std::printf("pause: %s at vblank %llu, picture %llu\n", step_done ? "one picture further," : "held", static_cast<unsigned long long>(sys.spg.frames()),
                                static_cast<unsigned long long>(live->shown_id));
                    live->held_id = live->shown_id;
                    live->standing = true;
                    live->pause_script.begin();
#ifdef DREAM_WITH_AUDIO
                    if (live->sound)
                        live->sound->hold();
#endif
                    while (!keys.go_on(std::chrono::steady_clock::now())) {
                        menus();
                        if (!live->present(sys.spg.frames(), sys.ctx.cycles))
                            throw StopRun{"the window was closed"};
#ifdef DREAM_WITH_AUDIO
                        if (live->sound)
                            live->sound->hold_tick();
#endif
                        live->pause_script.held(keys);
                        std::this_thread::sleep_for(std::chrono::milliseconds(8));
                    }
                    live->standing = false;
                    std::printf("pause: %s after %.3f s\n", keys.stepping() ? "a step" : "goes on",
                                std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count());
                    due = {};
                    sync.target = {};
                    // testing: a hold that is NOT without a trace, to show that the comparisons notice it
                    static const bool leaky = std::getenv("DREAM_TEST_PAUSE_BAD") != nullptr;
                    if (leaky)
                        sys.ctx.cycles += 100;
                }
                live->sound_goes_on();
            }
            // An extension may hold the game the same way (dreamcomp, Extension::guest_held: a menu over the darkened game). guest_paused() above is another thing:
            // there the last list is drawn again and again, and the sound runs dry.
            const auto ext_held = [] {
                for (auto* e : dream::host::extensions())
                    if (e->guest_held()) return true;
                return false;
            };
            if (!fast_now && ext_held() && !live->hold_real && !live->catching.open() && (!live->pause_free || live->pause_free())) {
                const auto from = std::chrono::steady_clock::now();
                std::printf("held by an extension at vblank %llu\n", static_cast<unsigned long long>(sys.spg.frames()));
                live->standing = true;
#ifdef DREAM_WITH_AUDIO
                if (live->sound)
                    live->sound->hold();
#endif
                while (ext_held()) {
                    for (auto* e : dream::host::extensions()) e->on_paused_tick();
                    if (!live->present(sys.spg.frames(), sys.ctx.cycles))
                        throw StopRun{"the window was closed"};
#ifdef DREAM_WITH_AUDIO
                    if (live->sound)
                        live->sound->hold_tick();
#endif
                    std::this_thread::sleep_for(std::chrono::milliseconds(8));
                }
                live->standing = false;
                std::printf("goes on after %.3f s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count());
                live->sound_goes_on();
                due = {};
                sync.target = {};
            }
            // Pads are read after the pacing sleep (dreamcomp), right before the guest runs the
            // frame that uses them: read before the sleep, the input was a sleep older (about
            // 10 ms at scale 2) by the time the game saw it.
            auto read_pads = [&] {
                // DREAM_TEST_PAD=FILE (testing): a pad that is not there. One line for each change: the vblank at which the game reads
                // it, left stick x y and right stick x y in percent, triggers left right in percent, then the buttons held (SDL's names).
                // From its first line's vblank on it is the pad, also in a replay.
                struct TestPadLine {
                    std::uint64_t frame;
                    dream::render::vk::Window::TestPad pad;
                };
                static const std::vector<TestPadLine> test_pad = [] {
                    std::vector<TestPadLine> v;
                    const char* path = std::getenv("DREAM_TEST_PAD");
                    std::ifstream f(path ? path : "");
                    for (std::string line; path && std::getline(f, line);) {
                        std::istringstream s(line);
                        TestPadLine l{};
                        if (line.empty() || line[0] == '#' || !(s >> l.frame))
                            continue;
                        for (float& a : l.pad.axis) s >> a;
                        for (std::string name; s >> name;) {
                            const int b = dream::render::vk::Window::test_pad_button(name.c_str());
                            if (b < 0)
                                std::fprintf(stderr, "test pad: no button '%s'\n", name.c_str());
                            else
                                l.pad.buttons |= 1u << b;
                        }
                        v.push_back(l);
                    }
                    if (path)
                        std::fprintf(stderr, "test pad: %zu changes from %s\n", v.size(), path);
                    return v;
                }();
                static std::size_t test_pad_next = 0;
                const std::uint64_t reads_at = sys.spg.frames() + 1;
                if (!test_pad.empty() && test_pad.front().frame <= reads_at) {
                    test_pad_on = true;
                    while (test_pad_next + 1 < test_pad.size() && test_pad[test_pad_next + 1].frame <= reads_at) ++test_pad_next;
                    live->window.set_test_pad(test_pad[test_pad_next].pad);
                }
                // A window closed while the card is written at full speed closes when the file is whole, a few seconds later at most: a save cut off in the middle would be lost.
                if (!live->poll_input() && !live->fast.on)
                    throw StopRun{"the window was closed"};
                // Scripted presses win while they are held, so --press still works with a window
                // open.
                if (replaying && !test_pad_on) {
                    // A replay drives the first pad (dreamcomp); the window's own input is read
                    // into a throwaway state so its hotkeys keep working.
                    dream::maple::ControllerState ignored;
                    live->read_controls(ignored, 0);
                } else if (!scripted_holding)
                    // dreamcomp: live input unless a scripted press is being held right now. (Was
                    // "no button down", which only worked while vblank wiped the live pad each
                    // frame; with that gone a held live button froze the pad.)
                    live->read_controls(pad_ptr->state, 0);
                // Buttons an extension holds for the player (dreamcomp): kept over the live read.
                if (const auto& hb = dream::host::held_buttons(); hb.frames)
                    pad_ptr->state.buttons =
                        static_cast<std::uint16_t>(pad_ptr->state.buttons & ~hb.bits);
                sync_ports(live->window.players());
                for (unsigned port = 1; port < port_pads.size(); ++port)
                    if (port_pads[port])
                        live->read_controls(port_pads[port]->state, port);
                live->pacing.pads_read();
                live->net_steers(pad_ptr->state);
                if (live->display_keys) {
                    const auto& p = pad_ptr->state;  // what the game reads at its next vblank
                    live->displays.pad({p.buttons, p.ltrigger, p.rtrigger, p.joy_x, p.joy_y});
                }
                live->check_setting();
                live->test_keys();
            };
            live->even.vblank = sys.spg.frames() + 1;
            live->even.due = {};
            if (unthrottled || fast_now) {
                if (fast_now) {  // the clock starts afresh from the first picture after it
                    due = let_go = {};
                    sync.target = {};
                    live->pacing.last = {};
                    // Testing: DREAM_FAST_LEAST_MS=N: as on a slower PC, every vblank of such a stretch takes N ms or more.
                    static const double least = [] { const char* e = std::getenv("DREAM_FAST_LEAST_MS"); return e ? std::atof(e) : 0.0; }();
                    static std::chrono::steady_clock::time_point before{};
                    if (least > 0.0 && live->fast.vblanks > 1)
                        precise_sleep_until(before + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double, std::milli>(least)));
                    before = std::chrono::steady_clock::now();
                }
                read_pads();
                return;
            }
            // Display sync: the clock's rate.
            sync.factor = 1.0;
            bool phased = false;
            // A screen with several pictures for each of the game's (EvenShow::on_grid): how many, a vblank of it, how long each stands. DREAM_SCREEN_GRID=0: as before (testing).
            int many = 0;
            bool own_grid = false;  // such a screen, but one that follows our pictures
            std::chrono::steady_clock::time_point screen_vb{};
            std::chrono::nanoseconds screen_beat{};
            static const bool grid_off = [] { const char* e = std::getenv("DREAM_SCREEN_GRID"); return e && *e == '0'; }();
            if (sync.enabled && !live->interpolate && sync.guest_frame_s > 0) {
                std::chrono::steady_clock::time_point vb;
                std::chrono::nanoseconds period{};
                if (live->screen_grid(vb, period) && period.count() > 0) {
                    sync.display_hz = 1e9 / static_cast<double>(period.count());
                    const double guest_hz = 1.0 / sync.guest_frame_s;
                    if (const double n = std::round(sync.display_hz / guest_hz); even && !grid_off && n >= 2 && std::abs(sync.display_hz / n - guest_hz) / guest_hz < 0.005) {
                        own_grid = !live->even.has_grid(static_cast<std::uint64_t>(std::llround(sync.display_hz)) * 2 + (live->window.fullscreen() ? 1 : 0), vb, period);
                        if (!own_grid) {
                            many = static_cast<int>(n);
                            sync.factor = sync.display_hz / n / guest_hz;
                            screen_vb = vb;
                            screen_beat = period;
                        }
                    }
                    if (std::abs(sync.display_hz - guest_hz) / guest_hz < 0.005) {
                        sync.factor = sync.display_hz * (1.0 - 1e-4) / guest_hz;
                        static const bool phase_off = [] {
                            const char* e = std::getenv("DREAM_PHASE_LOCK");
                            return e && *e == '0';
                        }();
                        // Only while one frame waits: deeper (frames arriving late, e.g. on
                        // battery) the slot grid never makes up a late frame's time and the panel
                        // ran dry (7 repeats in 90 s at depth 3), while the rate clock below
                        // catches up (0), and the phase buys no latency at that depth anyway.
                        if (live->window.flips() && live->window.flip_queue_depth() == 1 && !phase_off) {
                            // The next vblank on the grid after the last target; started afresh
                            // (or after falling a whole refresh behind) from the first vblank a
                            // frame starting now could make.
                            const auto now = std::chrono::steady_clock::now();
                            const auto per = std::chrono::duration_cast<std::chrono::steady_clock::duration>(period);
                            auto snap = [&](std::chrono::steady_clock::time_point t) {
                                const double k = std::round(static_cast<double>((t - vb).count()) /
                                                            static_cast<double>(per.count()));
                                return vb + per * static_cast<long long>(k);
                            };
                            const auto budget = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                sync.budget(period));
                            const auto lead = budget + sync.margin;
                            auto next = sync.target.time_since_epoch().count() == 0
                                            ? sync.target
                                            : snap(sync.target + per);
                            if (next.time_since_epoch().count() == 0 || next - lead < now - per) {
                                next = snap(now + lead + per / 2);
                                if (sync.target.time_since_epoch().count() != 0)
                                    ++sync.reanchored;
                            }
                            sync.target = next;
                            const auto wake = next - lead;
                            if (wake > now) {
                                precise_sleep_until(wake);
                                live->pacing.slept(wake);
                            }
                            due = std::chrono::steady_clock::now();  // the rate clock follows
                            ++sync.phase_locked;
                            phased = true;
                        }
                    }
                }
                ++(sync.factor != 1.0 ? sync.locked : sync.unlocked);
            }
            if (!phased)
                sync.target = {};
            // A port can hold a vblank as long as its work took in another version (HostControls::vblank_least_ms); what follows is the same as if it had taken that long
            if (const double least = dream::host::host_controls().vblank_least_ms; least > 0 && !phased && let_go.time_since_epoch().count() != 0) {
                const auto till = let_go + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double, std::milli>(std::min(least, 200.0)));
                if (till > std::chrono::steady_clock::now()) pacing_sleep_until(till);
            }
            const auto now = std::chrono::steady_clock::now();
            const auto step = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                std::chrono::duration<double>(frame_s / sync.factor / speed));
            // A stall of more than a few frames (loading, the window dragged) is not caught up:
            // the frames that took too long are gone, and sprinting would only stutter the audio.
            if (!phased) {
                if (due.time_since_epoch().count() == 0 ||
                    now - (due + step) > std::chrono::milliseconds(50))
                    due = now;
                else
                    due += step;
                if (speed > 1) many = 0, own_grid = false;
                if (many) due += live->even.on_grid(due, screen_vb, screen_beat, many);
                else if (own_grid) due += live->even.on_own_grid(due, std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(sync.guest_frame_s)));
                else live->even.grid = {};
                if (due > now) {
                    if (many || own_grid) precise_sleep_until(due);
                    else pacing_sleep_until(due);
                    live->pacing.slept(due);
                }
            }
            live->watch_sound();
            let_go = std::chrono::steady_clock::now();
            read_pads();
            if (even && !phased && !live->interpolate && speed == 1) {
                live->even.due = due;
                live->even.own = false;
                live->even.waits = (live->extra_ready || live->net_open) && live->extra_for == live->rendered && live->real_shown == live->rendered && live->extra_seen != live->rendered;
            }
            live->pacing.vblank(sys.spg.frames(), live->renderer.textures().decoded,
                                live->renderer.pipelines, g_render_ns,
                                live->renderer.textures().decode_ns);
        };
    }
#endif
    // Real-time clock: the host date at start, then one tick per guest second.
    // AICA control block with the ARM7 that runs the title's sound driver from sound RAM
    // (WP2.5; no sound generation yet).
    dream::aica::Aica aica(sys.sched, sys.holly, sys.memory);
    aica.mixer.soft_clip = &soft_clip;
    // CD audio from the disc image (dreamcomp): the BIOS stand-in plays it, the mixer hears it.
    aica.mixer.cdda = [&bios](std::int16_t& l, std::int16_t& r) { bios.cdda_sample(l, r); };
    sys.memory.map_mmio(dream::aica::Aica::kRegBase, dream::aica::Aica::kRegEnd, &aica);
    // DREAM_STATE_HASH=FILE (dreamcomp, testing): one line per vblank about the whole console, to compare
    // two runs that should be the same machine step for step: vblank, device clock, CPU cycles; hashes of
    // the CPU registers, main, video and sound memory, flash, the graphics registers, the open display
    // list, the sound registers, the timers; then counts: interrupts, renders, list starts, disc sectors,
    // Maple transfers and frames, card blocks read and written, sound samples, writes to the sound chip from
    // both sides, the sound CPU's place and the last sample.
    if (const char* sh = std::getenv("DREAM_STATE_HASH"); sh && *sh) {
        if (std::FILE* out = std::fopen(sh, "wb")) {
            state_hash = [&, out] {
                const auto mix = [](const void* p, std::size_t n) {
                    const auto* b = static_cast<const std::uint8_t*>(p);
                    std::uint64_t h[4] = {1, 2, 3, 4};
                    std::size_t i = 0;
                    const auto put = [&](int k, std::uint64_t v) {
                        h[k] = (h[k] ^ v) * 0x9E3779B97F4A7C15ull;
                        h[k] ^= h[k] >> 29;
                    };
                    for (; i + 32 <= n; i += 32)
                        for (int k = 0; k < 4; ++k) {
                            std::uint64_t v;
                            std::memcpy(&v, b + i + 8 * k, 8);
                            put(k, v);
                        }
                    for (; i < n; ++i) put(0, b[i]);
                    for (int k = 1; k < 4; ++k) put(0, h[k]);
                    return static_cast<unsigned long long>(h[0]);
                };
                std::uint32_t sound[0x2E00 / 4], timers[12];
                for (std::uint32_t o = 0; o < 0x2E00u; o += 4) sound[o / 4] = aica.reg16(o);
                for (std::uint32_t i = 0; i < 12; ++i) timers[i] = sys.tmu.read(dream::sh4::Tmu::kBase + 4 * i, 4);
                const auto n = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
                std::fprintf(out, "%llu %llu %llu %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx",
                             n(sys.spg.frames()), n(sys.sched.now()), n(sys.ctx.cycles), mix(&sys.ctx, offsetof(dream::sh4::Ctx, cycles)),
                             mix(sys.memory.ram(), dream::mem::DcMemory::kRamSize), mix(sys.memory.vram(), dream::mem::DcMemory::kVramSize),
                             mix(sys.memory.aram(), dream::mem::DcMemory::kAramSize), mix(sys.memory.flash(), dream::mem::DcMemory::kFlashSize),
                             mix(pvr.reg_block(), 0x2000), mix(pvr.ta.stream.data(), pvr.ta.stream.size() * 4), mix(sound, sizeof sound),
                             mix(timers, sizeof timers));
                std::fprintf(out, " %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %08x %d %d\n", n(sys.interrupts_delivered),
                             n(pvr.renders), n(pvr.list_inits), n(bios.sectors_read), n(maple.transfers), n(maple.frames),
                             card_ptr ? n(card_ptr->block_reads) : 0ull, card_ptr ? n(card_ptr->block_writes) : 0ull, n(aica.samples),
                             n(aica.arm_side_reg_writes), n(aica.sh4_side_reg_writes), aica.arm.next_pc(), aica.last_left, aica.last_right);
                if (sys.spg.frames() % 64 == 0) std::fflush(out);
            };
            std::printf("state check: one line per vblank to %s\n", sh);
        }
    }
    // ARM7 program-counter histogram sampled once per 44.1 kHz tick (where the driver spends its
    // time), and the optional recording.
    // A count per instruction slot of the 2 MB sound RAM (dreamcomp): a hash map here cost ~1 % of
    // the game thread, at 44 100 updates a second.
    std::vector<std::uint32_t> arm_pcs((dream::aica::Arm7::kAramMask + 1) / 4, 0);
    std::vector<std::int16_t> pcm;  // interleaved L/R
#ifdef DREAM_WITH_AUDIO
    // Playback follows the window by default: a run with a picture should have sound, and a
    // headless run is usually being measured, where a device consuming at its own rate would pace
    // the guest rather than the other way round.
    dream::audio::Sink sink;
    const bool want_audio = !no_audio && (audio || window_mode);
    if (want_audio) {
        if (sink.open()) {
            std::printf("audio: playing through the default device\n");
            if (live)
                live->sound = &sink;
        }
        else
            std::fprintf(stderr, "audio: %s\n", sink.error().c_str());
    }
#else
    // Asking for sound from a build that cannot make any should say so, but it is not worth
    // refusing the run over: --window implies audio, and a build without SDL3 should still show a
    // picture. --wav still records what the mixer produced.
    if (audio && !no_audio)
        std::fprintf(stderr,
                     "audio: this build has no playback (SDL3 was not found); --wav still records "
                     "the mixer's output\n");
    (void)no_audio;
#endif
    // dreamcomp: extensions that mix their own sound in (host_ext.h mix_audio); listed at the
    // first sample, after every on_start has run.
    std::vector<dream::host::Extension*> audio_exts;
    bool audio_exts_known = false;
    aica.on_sample = [&](std::int16_t l, std::int16_t r) {
        ++arm_pcs[(aica.arm.next_pc() & dream::aica::Arm7::kAramMask) >> 2];
        if (!audio_exts_known) {
            for (auto* e : dream::host::extensions())
                if (e->wants_audio()) audio_exts.push_back(e);
            audio_exts_known = true;
        }
        if (!audio_exts.empty()) {
            std::int32_t ml = l, mr = r;
            for (auto* e : audio_exts) e->mix_audio(ml, mr);
            l = static_cast<std::int16_t>(std::clamp<std::int32_t>(ml, -32768, 32767));
            r = static_cast<std::int16_t>(std::clamp<std::int32_t>(mr, -32768, 32767));
        }
#ifdef DREAM_WITH_AUDIO
        if (dream::host::fast_wait().on && dream::host::fast_wait().whole_sound) {
            if (sink.queued_samples() < sink.target) sink.push(0, 0);
        } else if (volume_percent != 100) {  // --volume (dreamcomp); --wav keeps the mixer's own level
            sink.push(static_cast<std::int16_t>(l * volume_percent / 100),
                      static_cast<std::int16_t>(r * volume_percent / 100));
        } else {
            sink.push(l, r);
        }
#endif
        if (!wav.empty() && pcm.size() < 44100u * 2u * 600u) {  // cap at ten minutes
            pcm.push_back(l);
            pcm.push_back(r);
        }
    };
    // The console's clock. Seeded from the host clock so a title shows the right date, but that
    // makes two runs of the same build diverge, and a run that cannot be repeated cannot be
    // compared against another. --rtc-seed fixes it.
    dream::aica::Rtc aica_rtc((rtc_seed ? static_cast<std::uint32_t>(rtc_seed)
                                        : static_cast<std::uint32_t>(std::time(nullptr))) +
                              dream::aica::Rtc::kUnixEpochOffset);
    sys.memory.map_mmio(dream::aica::Rtc::kBase, dream::aica::Rtc::kEnd, &aica_rtc);
    // dreamcomp: the modem on the G2 bus (dial-up titles such as Shenmue Passport).
    dream::modem::Modem modem(sys.sched, sys.holly);
    modem.offline = true;  // this copy: nothing stands behind the line, it never answers
    sys.memory.map_mmio(dream::modem::Modem::kBase, dream::modem::Modem::kEnd, &modem);
    int rtc_tick = -1;
    rtc_tick = sys.sched.add("rtc", [&](std::uint64_t, std::uint64_t) {
        aica_rtc.tick();
        sys.sched.request(rtc_tick, 200'000'000ull);
    });
    sys.sched.request(rtc_tick, 200'000'000ull);
    // Frame and time limits, checked once per scanline.
    int tick = -1;
    const std::uint64_t period = sys.spg.line_cycles();
    // The first access to an address that is not in the memory map is the moment a run started
    // going wrong: everything after it is the guest following garbage. The fault log counts them
    // but records neither when nor from where, so the watchdog catches the transition and reports
    // the frame and the call site. DREAM_STOP_ON_UNMAPPED=1 stops there instead of carrying on,
    // which is what makes the cause reachable rather than the 220-millionth symptom.
    const bool stop_on_unmapped = std::getenv("DREAM_STOP_ON_UNMAPPED") != nullptr;
    bool unmapped_reported = false;
    if (stop_on_unmapped) {
        sys.memory.on_unmapped = [&](std::uint32_t addr, unsigned size, bool write) {
            if (unmapped_reported)
                return;
            unmapped_reported = true;
            std::fprintf(stderr,
                         "unmapped %s%u of 0x%08x at frame %llu: pc 0x%08x pr 0x%08x r15 0x%08x\n",
                         write ? "write" : "read", size * 8, addr,
                         static_cast<unsigned long long>(sys.spg.frames()), sys.ctx.pc, sys.ctx.pr,
                         sys.ctx.r[15]);
            for (unsigned i = 0; i < 16; i += 4)
                std::fprintf(stderr, "  r%-2u %08x  r%-2u %08x  r%-2u %08x  r%-2u %08x\n", i,
                             sys.ctx.r[i], i + 1, sys.ctx.r[i + 1], i + 2, sys.ctx.r[i + 2], i + 3,
                             sys.ctx.r[i + 3]);
            print_guest_backtrace();
            throw StopRun{"first unmapped memory access"};
        };
    }
    // --write-hash: one line per frame, so two runs can be lined up against each other. The first
    // line that differs is the frame a divergence began, which is usually long before the run
    // visibly fails.
    FILE* hash_file = nullptr;
    std::uint64_t hashed_frame = ~0ull;
    if (!write_hash.empty()) {
        hash_file = std::fopen(write_hash.c_str(), "w");
        if (!hash_file) {
            std::fprintf(stderr, "cannot write %s\n", write_hash.c_str());
            return 2;
        }
        sys.memory.hash_writes = true;
        sys.memory.hash_mask_segment = mask_segment;
        std::fprintf(hash_file, "# frame cycles hash writes\n");
    }
    FILE* log_file = nullptr;
    if (!write_log.empty()) {
        log_file = std::fopen(write_log.c_str(), "w");
        if (!log_file) {
            std::fprintf(stderr, "cannot write %s\n", write_log.c_str());
            return 2;
        }
        sys.memory.hash_writes = true;
        sys.memory.hash_mask_segment = mask_segment;
        sys.memory.log_from = log_from;
        sys.memory.log_to = log_from + (log_count ? log_count : 1000000ull);
        sys.memory.on_hashed_write = [&](std::uint64_t index, std::uint32_t addr,
                                         std::uint64_t value, unsigned size) {
            std::fprintf(log_file, "%llu %08x %u %016llx pc %08x pr %08x\n",
                         static_cast<unsigned long long>(index), addr, size,
                         static_cast<unsigned long long>(value), sys.ctx.pc, sys.ctx.pr);
        };
    }
    tick = sys.sched.add("watchdog", [&](std::uint64_t now, std::uint64_t) {
        if (hash_file && sys.spg.frames() != hashed_frame) {
            hashed_frame = sys.spg.frames();
            std::fprintf(hash_file, "%llu %llu %016llx %llu\n",
                         static_cast<unsigned long long>(hashed_frame),
                         static_cast<unsigned long long>(now),
                         static_cast<unsigned long long>(sys.memory.write_hash),
                         static_cast<unsigned long long>(sys.memory.writes_hashed));
        }
        if (!unmapped_reported && sys.memory.faults().total() != 0) {
            unmapped_reported = true;
            std::fprintf(stderr,
                         "first unmapped access by frame %llu (%.3f guest s): pc 0x%08x pr 0x%08x "
                         "r15 0x%08x\n",
                         static_cast<unsigned long long>(sys.spg.frames()),
                         static_cast<double>(now) / 200e6, sys.ctx.pc, sys.ctx.pr, sys.ctx.r[15]);
            for (unsigned i = 0; i < 16; i += 4)
                std::fprintf(stderr, "  r%-2u %08x  r%-2u %08x  r%-2u %08x  r%-2u %08x\n", i,
                             sys.ctx.r[i], i + 1, sys.ctx.r[i + 1], i + 2, sys.ctx.r[i + 2], i + 3,
                             sys.ctx.r[i + 3]);
            unsigned shown = 0;
            for (const auto& r : sys.memory.faults().records()) {
                if (shown++ >= 8)
                    break;
                std::fprintf(stderr, "  %s%u 0x%08x x%llu\n", r.write ? "write" : "read", r.size,
                             r.addr, static_cast<unsigned long long>(r.count));
            }
            if (stop_on_unmapped)
                throw StopRun{"first unmapped memory access"};
        }
        // A frame limit in the middle of a memory card write waits for it, as a close does
        // (dreamcomp, 2026-12-22): at most thirty seconds, then the run is reported as cut short.
        static std::uint64_t card_writes_seen = 0, card_write_frame = 0;
        if (card_ptr && card_ptr->block_writes != card_writes_seen) {
            card_writes_seen = card_ptr->block_writes;
            card_write_frame = sys.spg.frames();
        }
        if (g_reboot_requested.exchange(false))
            throw StopRun{"reboot"};
        // A recording that goes on from save states counts its frames anew each time: the limit is one of the last stretch.
        if (max_frames && sys.spg.frames() >= max_frames && replay_next >= replay_loads_end) {
            const std::uint64_t f = sys.spg.frames(), write_frame = f < card_write_frame ? 0 : card_write_frame;
            if (!(card_ptr && card_writes_seen && f < write_frame + 60 && f < max_frames + 1800))
                throw StopRun{card_ptr && card_writes_seen && f < write_frame + 60 ? "frame limit (during a memory card write)"
                                                                : "frame limit"};
        }
        if (max_seconds && now >= max_seconds * 200'000'000ull)
            throw StopRun{"time limit"};
        sys.sched.request(tick, period);
    });
    sys.sched.request(tick, period);
    // Optional register sampler: every N cycles record pc (last call site), r15, r0, sr.
    struct Sample {
        std::uint64_t cycles;
        std::uint32_t pc, r15, r10, sr, pr;
    };
    std::vector<Sample> samples;
    int sampler = -1;
    if (sample_every) {
        sampler = sys.sched.add("sampler", [&](std::uint64_t now, std::uint64_t) {
            samples.push_back({now, sys.ctx.pc, sys.ctx.r[15], sys.ctx.r[10],
                               dream::sh4::read_sr(sys.ctx), sys.ctx.pr});
            sys.sched.request(sampler, sample_every);
        });
        sys.sched.request(sampler, sample_every);
    }

#ifdef DREAM_DEV_INTERPRETER
    // DREAM_INTERP_RANGE=lo:hi hides the translations in that range so the interpreter runs them
    // (bisection aid for translated-code bugs; see docs/runtime-devinterp.md).
    if (const char* range = std::getenv("DREAM_INTERP_RANGE")) {
        const char* colon = std::strchr(range, ':');
        if (colon)
            dream::sh4::set_interpret_range(
                static_cast<std::uint32_t>(std::strtoul(range, nullptr, 0)),
                static_cast<std::uint32_t>(std::strtoul(colon + 1, nullptr, 0)));
    }
    // DREAM_INTERP_FUNCS=addr,addr,... hides those individual functions, so a set can be shrunk
    // until putting any member back brings a fault return. A range finds the neighbourhood; this
    // finds the function.
    // DREAM_INTERP_FUNCS=lo:hi,lo:hi,... hides those whole functions, so a set can be shrunk until
    // putting any member back brings a fault return. A range finds the neighbourhood; this finds
    // the function.
    if (const char* list = std::getenv("DREAM_INTERP_FUNCS")) {
        std::vector<std::pair<std::uint32_t, std::uint32_t>> fns;
        for (const char* p = list; *p;) {
            char* end = nullptr;
            const unsigned long lo = std::strtoul(p, &end, 0);
            if (end == p)
                break;
            unsigned long hi = lo;
            if (*end == ':')
                hi = std::strtoul(end + 1, &end, 0);
            fns.push_back({static_cast<std::uint32_t>(lo), static_cast<std::uint32_t>(hi)});
            p = (*end == ',') ? end + 1 : end;
        }
        dream::sh4::set_interpret_functions(fns);
        std::printf("interpreting %zu named functions\n", fns.size());
    }
#endif
    // DREAM_WATCH_WRITE=addr[:len]: log every guest store into that range with the last call
    // site, PR and r15 (development aid).
    if (const char* wv = std::getenv("DREAM_WATCH_WRITE")) {
        const std::uint32_t lo =
            static_cast<std::uint32_t>(std::strtoul(wv, nullptr, 0)) & 0x1FFFFFFFu;
        const char* colon = std::strchr(wv, ':');
        const std::uint32_t len =
            colon ? static_cast<std::uint32_t>(std::strtoul(colon + 1, nullptr, 0)) : 4u;
        sys.memory.watch_lo = lo;
        sys.memory.watch_hi = lo + len;
        // DREAM_WATCH_VALUE=v[,v...] (dreamcomp): log only the stores of these values, so a
        // whole-RAM watch finds where a word (a texture control word, a pointer) is built.
        static std::vector<std::uint32_t> watch_values;
        if (const char* vv = std::getenv("DREAM_WATCH_VALUE"))
            for (const char* q = vv; *q;) {
                char* end = nullptr;
                const unsigned long v = std::strtoul(q, &end, 0);
                if (end == q)
                    break;
                watch_values.push_back(static_cast<std::uint32_t>(v));
                q = (*end == ',') ? end + 1 : end;
            }
        sys.memory.on_watch_write = [&](std::uint32_t a, std::uint32_t v, unsigned size) {
            if (!watch_values.empty() &&
                std::find(watch_values.begin(), watch_values.end(), v) == watch_values.end())
                return;
            // DREAM_WATCH_FRAMES=from:to (dreamcomp, testing): only stores in those frames.
            static const std::pair<unsigned long long, unsigned long long> win = [] {
                std::pair<unsigned long long, unsigned long long> w{0, ~0ull};
                if (const char* e = std::getenv("DREAM_WATCH_FRAMES")) {
                    w.first = std::strtoull(e, nullptr, 10);
                    if (const char* c2 = std::strchr(e, ':')) w.second = std::strtoull(c2 + 1, nullptr, 10);
                }
                return w;
            }();
            {
                const unsigned long long fr = static_cast<unsigned long long>(sys.spg.frames());
                if (fr < win.first || fr > win.second) return;
            }
            std::fprintf(
                stderr,
                "watch:%s write%u 0x%08x = 0x%08x at pc 0x%08x pr 0x%08x r15 0x%08x frame %llu",
                sys.memory.side ? " side" : "", size * 8, a, v, sys.ctx.pc, sys.ctx.pr, sys.ctx.r[15],
                static_cast<unsigned long long>(sys.spg.frames()));
            // DREAM_WATCH_STACK=1 (dreamcomp): also the code addresses found on the guest stack
            // (likely callers, some stale), to see which caller chain made the store.
            static const bool stack = std::getenv("DREAM_WATCH_STACK") != nullptr;
            if (stack) {
                std::fprintf(stderr, " stack");
                int n = 0;
                for (std::uint32_t q = sys.ctx.r[15]; q < sys.ctx.r[15] + 0x600 && n < 16; q += 4) {
                    const std::uint32_t w = sys.memory.read32(q) & 0x1FFFFFFFu;
                    if (w >= 0x0c010000u && w < 0x0c200000u && !(w & 1)) {
                        std::fprintf(stderr, " %08x", w);
                        ++n;
                    }
                }
            }
            std::fprintf(stderr, "\n");
        };
    }
#ifdef DREAM_DEV_INTERPRETER
    dream::devinterp::Replay replay(sys.ctx, sys.memory);
    if (replay_all || replay_self_check || !replay_only.empty()) {
        for (const char* p = replay_only.c_str(); *p;) {
            char* end = nullptr;
            const unsigned long v = std::strtoul(p, &end, 0);
            if (end == p)
                break;
            replay.only.push_back(static_cast<std::uint32_t>(v));
            p = (*end == ',') ? end + 1 : end;
        }
        replay.interrupts = &sys.interrupts_delivered;
        replay.device_clock = [&sys] { return sys.sched.now(); };
        replay.self_check = replay_self_check;
        if (const char* most = std::getenv("DREAM_REPLAY_MOST"))
            replay.most = static_cast<std::uint32_t>(std::strtoul(most, nullptr, 10));
        dream::devinterp::set_replay(&replay);
        std::printf(
            "replay: comparing %s against %s\n",
            replay.only.empty() ? "every function" : "the named functions",
            replay_self_check ? "the translated code again (self-check)" : "the interpreter");
    }
#else
    (void)replay_all;
    (void)replay_self_check;
    (void)replay_only;
#endif
    dream::sh4::GuestFn entry = dream::sh4::find_function(cfg.entry);
    if (!entry) {
        std::fprintf(stderr, "no translated function at entry 0x%08x\n", cfg.entry);
        return 2;
    }
    const char* stop = "returned from the entry function";
    int rc = 0;
    sys.memory.refresh_fast_path();  // after the write hash / watch flags are final
    // DREAM_PROFILE=1 (dreamcomp): host time per scheduler event and in rendering, printed after
    // the report; the remainder is translated guest code, interrupt delivery and the HLE.
    const bool host_profile = [] {
        const char* e = std::getenv("DREAM_PROFILE");
        return e && *e && *e != '0';
    }();
    sys.sched.profile = host_profile;
    for (auto* e : dream::host::extensions()) e->on_start(sys);
    const auto t0 = std::chrono::steady_clock::now();
    // In-place reboot (dreamcomp, 2026-12-23: Shenmue's NO after the resume save and its
    // A+B+X+Y+Start go back to a working title this way; the game's own reset left the attract
    // demo black). Power-on state for what the boot file does not set up itself: main, video and
    // sound memory cleared (video marked rewritten, so no texture is drawn from before), the sound
    // chip with its ARM held in reset, the PowerVR, DMA, system block and Maple registers, pending
    // Holly interrupts; then the BIOS work area, the drive state and IP.BIN as at the first boot,
    // and the boot file copied in again. The guest clock and frame count carry on (the scheduler's
    // events stay on one timeline), so frame limits, recordings and the memory card's own timing
    // are unaffected. The memory card and the pads stay plugged in.
    dream::host::host_controls().reboot = [] { g_reboot_requested = true; };
    // Save states (save_state.h; dreamcomp, 2026-12-26).
    static dream::boot::SaveStates* g_states = nullptr;
    const std::vector<std::uint8_t> flash_at_start(sys.memory.flash(), sys.memory.flash() + dream::mem::DcMemory::kFlashSize);
    dream::boot::SaveStates states;
    states.from_environment();
    states.vblank = [&] { return sys.spg.frames(); };
    states.quiet = [&] { return !dream::host::fast_wait().on && sys.nesting == 0 && !bios.disc_changing() && modem.line() == dream::modem::Modem::Line::Off; };
    states.disc = [&]() -> std::string {
        std::uint8_t ip[2048];
        if (!bios.disc() || !const_cast<dream::gdrom::Disc*>(bios.disc())->read_user(45000, ip))
            return "no disc";
        return std::string(reinterpret_cast<const char*>(ip) + 0x40, 16) + " " + std::string(reinterpret_cast<const char*>(ip) + 0x25, 11);
    };
    states.other_disc = [&](const std::string& id, bool now) {
        const auto& find = dream::host::host_controls().disc_for_state;
        const std::string image = find ? find(id) : std::string();
        std::string err;
        std::uint8_t ip[2048];
        auto next = image.empty() ? nullptr : dream::gdrom::open_disc(image, err);
        if (!next || !next->read_user(45000, ip) ||
            std::string(reinterpret_cast<const char*>(ip) + 0x40, 16) + " " + std::string(reinterpret_cast<const char*>(ip) + 0x25, 11) != id)
            return false;
        if (now) {
            if (!mod_roots.empty()) {
                std::string mod_log;
                next = dream::gdrom::ModDisc::wrap(std::move(next), mod_roots, mod_log);
            }
            bios.put_disc(std::move(next));
            std::fprintf(stderr, "save state: made with another disc: %s is in the drive now\n", image.c_str());
        }
        return true;
    };
    states.machine = [&](dream::StateIo& s) {
        std::vector<int> host;  // the watchdog is no part of the console, but its moments end the processor's stretches, and a waiting interrupt comes with them: it goes in
#ifdef DREAM_DEV_INTERPRETER
        if (sampler >= 0)
            host.push_back(sampler);
#endif
        s.part("clock", [&] { sys.sched.state(s, host); });
        s.part("processor", [&] { sys.state(s), sys.intc.state(s), sys.tmu.state(s), dmac.state(s), bsc.state(s), ubc.state(s), cpg.state(s), rtc.state(s); });
        s.part("calls", [&] { dream::sh4::abi_state(s); });
        s.part("system bus", [&] { sys.holly.state(s), sysblock.state(s), g2.state(s), g1.state(s), pvrdma.state(s), dma_triggers.state(s); });
        s.part("memory", [&] { sys.memory.state(s); });
        s.part("settings memory", [&] {  // only what the game itself has written there since the start: never the console's ID or an online setting
            std::uint8_t* f = sys.memory.flash();
            std::uint32_t n = 0;
            for (std::size_t i = 0; i < flash_at_start.size(); ++i) n += f[i] != flash_at_start[i];
            s(n);
            if (s.loading()) {
                std::memcpy(f, flash_at_start.data(), flash_at_start.size());
                for (std::uint32_t k = 0; k < n && s.ok(); ++k) {
                    std::uint32_t at = 0;
                    std::uint8_t v = 0;
                    s(at, v);
                    if (at < flash_at_start.size()) f[at] = v;
                }
            } else {
                for (std::uint32_t i = 0; i < flash_at_start.size(); ++i)
                    if (f[i] != flash_at_start[i]) s(i, f[i]);
            }
        });
        s.part("graphics", [&] { sys.spg.state(s), pvr.state(s); });
        s.part("sound", [&] {
            const std::uint32_t today = aica_rtc.seconds();
            aica.state(s), aica_rtc.state(s);
            if (s.loading()) aica_rtc.keep(today);  // the date goes on: a save made after a load bears the day it was made on, not the day of the state
        });
        s.part("disc drive", [&] { bios.state(s); });
        s.part("controllers", [&] { maple.state(s); });
        s.part("modem", [&] { modem.state(s); });
        for (auto* e : dream::host::extensions()) s.part("port", [&] { e->state_io(s); });
        bool window_there = live != nullptr;  // a state may come from a run without a window, or go into one
        s(window_there);
        if (window_there) {
            if (live) s.part("window", [&] { live->state(s); });
            else if (s.loading()) s.skip_part("window");
        }
    };
    states.loaded = [&](const std::string&) {
        if (live) live->sync.last_cycles = sys.ctx.cycles;  // the clock goes on from here: else the next wait would be as long as the state is old
    };
    if (card_ptr) {
        states.card_file = [&] { return card_ptr->path(); };
        states.card_in = [&](const std::string& file, bool make) { return make ? card_ptr->save_as(file) : card_ptr->go_on_in(file); };
        states.card_writes = [&] { return card_ptr->own_block_writes(); };
        states.to_own_card = [&] {
            states.merge = dream::host::host_controls().card_merge;  // the port has set it by now
            return dream::host::host_controls().states_own_card;
        };
        states.card_now = [&]() -> const std::vector<std::uint8_t>& { return card_ptr->image(); };
        dream::host::host_controls().card_stay = [&] { states.merge = dream::host::host_controls().card_merge, states.card_stays(card_ptr->stay()); };
    }
    // By number, while the game runs: what the window and the sound have to know, and the recording.
    struct Left {
        std::uint64_t vblank = 0, cycles = 0;
        int n = 0;
        std::string name;
    } left;
    states.cycles = [&] { return sys.ctx.cycles; };
    states.goes = [&](int n, const std::string& name) {
        left = {sys.spg.frames(), sys.ctx.cycles, n, name};
        if (!live) return;
#ifdef DREAM_WITH_AUDIO
        if (live->sound) live->sound->hold();
#endif
        live->leave();
    };
    states.gone = [&](bool there) {
        if (live) {
            live->arrive(left.vblank, sys.spg.frames(), sys.ctx.cycles);
#ifdef DREAM_WITH_AUDIO
            if (live->sound) {
                live->sound->forget();
                live->sound_goes_on();  // else with the game (F6) or behind the speed key
            }
#endif
        }
        if (!there) return;
        if (rec_out) {
            std::fprintf(rec_out, "load %llx %llx %d %s\n", static_cast<unsigned long long>(left.vblank), static_cast<unsigned long long>(left.cycles), left.n, left.name.empty() ? "-" : left.name.c_str());
            std::fflush(rec_out);
            rec_first = true;  // the controller's state goes behind it in any case
        }
        if (states.recorded) {
            ++replay_loads_made;
            ++replay_next;
            replay_feed(sys.spg.frames() + 1);
        }
    };
    replay_load = [&](const InputRec& r) { states.ask_replayed(r.load, r.name, r.cycles); };
    states.taken = [&](bool ok) {
        if (ok && live) live->done_until = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    };
    if (live) {
        live->catching.memory = [&](std::vector<dream::boot::Capture::Blob>& to) {
            const auto put = [&to](const char* name, const void* p, std::size_t n) { to.push_back({name, {static_cast<const std::uint8_t*>(p), static_cast<const std::uint8_t*>(p) + n}}); };
            put("main.bin", sys.memory.ram(), dream::mem::DcMemory::kRamSize);
            std::fill_n(to.back().data.begin() + 0x68, 8, std::uint8_t{0});  // the copy of the console's ID
            put("video.bin", sys.memory.vram(), dream::mem::DcMemory::kVramSize);
            put("sound.bin", sys.memory.aram(), dream::mem::DcMemory::kAramSize);
            put("graphics registers.bin", pvr.reg_block(), 0x2000);
        };
        live->catching.about = [&](std::FILE* f) {
            std::fprintf(f, "%s\nvblank %llu, frame %llu of the game's own, window %u x %u, drawn at %u x %u, shown through %s\n\n", states.disc().c_str(), static_cast<unsigned long long>(sys.spg.frames()),
                         static_cast<unsigned long long>(live->rendered), live->window.extent().width, live->window.extent().height, live->offscreen.width(), live->offscreen.height(),
                         live->window.present_path().c_str());
            const auto personal = [](std::string line) {  // never in it: names, addresses, folders
                std::transform(line.begin(), line.end(), line.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                for (const char* w : {"login", "phone", "area", "name", "address", "host", "server", "console_id", "player", "\\", "/"})
                    if (line.find(w) != std::string::npos) return true;
                return false;
            };
            const char* data = std::getenv("DREAM_DATA_DIR");
            std::fputs("settings.ini (a line that isn't here has its default):\n", f);
            std::ifstream in(std::filesystem::path(data && *data ? data : "data") / "settings.ini");
            for (std::string line; std::getline(in, line);)
                if (!line.empty() && line.back() == '\r' ? (line.pop_back(), true) : true)
                    if (line.find('=') != std::string::npos && !personal(line)) std::fprintf(f, "  %s\n", line.c_str());
            std::fputs("switches from outside:\n", f);
#ifdef _WIN32
            char** e = _environ;
#else
            extern char** environ;
            char** e = environ;
#endif
            for (; e && *e; ++e)
                if (std::strncmp(*e, "DREAM_", 6) == 0 && !personal(*e)) std::fprintf(f, "  %s\n", *e);
        };
    }
    if (live) {
        live->take_state = [&](const std::string& dir) {
            states.dir = dir;
            states.ask();
        };
        live->number_key = [&](unsigned n, bool put) {
            states.dir = live->state_dir;
            if (put) states.ask_slot(n);
            else states.ask_load(n);
        };
        states.say = [&](std::vector<std::string> lines) {
            if (live->display_keys) live->displays.say(std::move(lines));
        };
        states.busy = [&]() -> std::string {
            if (live->catching.open()) return "WAITS UNTIL THE CAPTURE IS WRITTEN";
            if (live->pause_free && !live->pause_free()) return "WAITS UNTIL THE MEMORY CARD IS DONE";
            return live->net_ahead() ? "WAITS A MOMENT" : "";
        };
    }
    g_states = &states;
    dream::sh4::set_state_point([](dream::sh4::Ctx&, dream::Memory&, std::uint32_t pc) { return g_states->point(pc); });
    auto reboot_console = [&] {
        const std::uint64_t cycles = sys.ctx.cycles;
        std::memset(sys.memory.ram(), 0, dream::mem::DcMemory::kRamSize);
        std::memset(sys.memory.vram(), 0, dream::mem::DcMemory::kVramSize);
        sys.memory.mark_vram_written(0, dream::mem::DcMemory::kVramSize);
        std::memset(sys.memory.aram(), 0, dream::mem::DcMemory::kAramSize);
        aica.reset();
        pvr.reset();
        dmac.reset();
        sysblock.reset();
        maple.reset();
        sys.holly.reset();
        sys.nesting = 0;
        bios.setup_boot(cfg.entry);
        std::memcpy(sys.memory.ram() + (cfg.load_address & (dream::mem::DcMemory::kRamSize - 1)),
                    bytes.data(), bytes.size());
        sys.ctx.cycles = cycles;
        sys.ctx.next_event = 0;
        sys.sched.request(tick, period);
        std::fprintf(stderr, "reboot: the console restarts from its boot file (frame %llu)\n",
                     static_cast<unsigned long long>(sys.spg.frames()));
        for (auto* e : dream::host::extensions()) e->on_reboot(sys);
    };
    auto run_title = [&] {
    if (!profile_file.empty())
        host_profiler_start(profile_file, profile_interval_us);
    struct ProfileStop {
        bool on;
        ~ProfileStop() {
            g_game_thread_cycles = thread_cpu_cycles();
            if (on)
                host_profiler_stop();
        }
    } profile_stop{!profile_file.empty()};
    try {
#ifdef DREAM_DEV_INTERPRETER
        if (interpret_all) {
            // Everything interpreted: the translated code is never entered, so a divergence
            // between this run and the translated one points at the emitter.
            dream::devinterp::Options iopt;
            iopt.call_translated = false;
            iopt.native_lo = dream::hle::Bios::kHookSystem;
            iopt.native_hi = dream::hle::Bios::kHookGd2 + 2;
            sys.interpret_all = true;
            sys.ctx.pc = cfg.entry;
            // A cooperative task switch abandons the guest context it was running in: rte()
            // throws NonLocalReturn past every host frame between there and here. run_guest()
            // drives that loop for translated code, and this path does not go through it, so
            // until now the first task switch under --interpret reached terminate -- and the
            // handler below could not have caught it either, NonLocalReturn being a plain struct
            // rather than a std::exception. Resuming an interpreted context needs nothing more
            // than interpreting from the new PC; there is no entry point to re-enter.
            for (;;) {
                try {
                    dream::devinterp::run(sys.ctx, sys.memory, 0, iopt, nullptr);
                    break;
                } catch (const dream::sh4::NonLocalReturn& n) {
                    if (n.pc == 0)
                        break;  // the return_to this run was started with
                    sys.ctx.pc = n.pc;
                }
            }
        } else
#endif
        {
            (void)interpret_all;
            (void)entry;
            for (;;) {
                try {
                    dream::sh4::run_guest(sys.ctx, sys.memory, cfg.entry);
                    break;
                } catch (const StopRun& s) {
                    if (std::strcmp(s.why, "reboot") != 0)
                        throw;
                    reboot_console();
                }
            }
        }
    } catch (const StopRun& s) {
        stop = s.why;
    } catch (const std::exception& e) {
        stop = "fault";
        std::fprintf(stderr, "fault: %s (hooks at fault: %p, system: %p)\n", e.what(),
                     static_cast<void*>(dream::sh4::hooks()), static_cast<void*>(&sys));
        rc = 1;
    }
    };
#ifdef DREAM_WITH_RENDERER
    // dreamcomp: with a window, the guest runs on its own thread and this one only pumps window
    // events, so moving or resizing the window (a modal loop on Windows) does not stop the game.
    // DREAM_SINGLE_THREAD=1 keeps everything on one thread, as upstream does.
    const bool single_thread = [] {
        const char* e = std::getenv("DREAM_SINGLE_THREAD");
        return e && *e && *e != '0';
    }();
    if (live && !single_thread) {
        live->window.set_threaded(true);
        std::atomic<bool> guest_done{false};
        std::thread guest([&] {
            dreamcomp_name_this_thread(L"game");
            run_title();
            guest_done = true;
        });
        while (!guest_done.load()) live->window.pump_events(5);
        guest.join();
        live->window.set_threaded(false);
    } else
#endif
        run_title();
    states.card_settles(dream::boot::SaveStates::kWhole * 3 / 4);  // a save made after a state was loaded, and the window closed right behind it
    for (auto* e : dream::host::extensions()) e->on_stop(sys, stop);
    const double host_s =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (host_profile && host_s > 0.0) {
        struct Row {
            std::string name;
            double s;
            std::uint64_t calls;
        };
        std::vector<Row> rows;
        double accounted = 0.0;
        for (std::size_t i = 0; i < sys.sched.events(); ++i) {
            const auto& st = sys.sched.stat(static_cast<int>(i));
            if (!st.calls)
                continue;
            rows.push_back({sys.sched.name(static_cast<int>(i)), st.ns * 1e-9, st.calls});
            accounted += st.ns * 1e-9;
        }
        if (g_renders) {
            rows.push_back({"pvr render (TA list -> GPU)", g_render_ns * 1e-9, g_renders});
            accounted += g_render_ns * 1e-9;
        }
        std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.s > b.s; });
        std::printf("host profile (%.2f s):\n", host_s);
        for (const auto& r : rows)
            std::printf("  %6.1f%%  %8.3f s  %10llu calls  %s\n", 100.0 * r.s / host_s, r.s,
                        static_cast<unsigned long long>(r.calls), r.name.c_str());
        std::printf("  %6.1f%%  %8.3f s  %10s        guest code, interrupts, HLE (the rest)\n",
                    100.0 * (host_s - accounted) / host_s, host_s - accounted, "");
    }
#ifdef DREAM_DEV_INTERPRETER
    if (dream::devinterp::replay()) {
        dream::devinterp::set_replay(nullptr);
        std::printf(
            "replay: %llu calls compared, %llu skipped (device writes %llu, interrupts %llu, "
            "non-local returns %llu, too long %llu), %zu disagreements\n",
            static_cast<unsigned long long>(replay.compared),
            static_cast<unsigned long long>(replay.skipped_device + replay.skipped_interrupt +
                                            replay.skipped_nonlocal + replay.skipped_too_long),
            static_cast<unsigned long long>(replay.skipped_device),
            static_cast<unsigned long long>(replay.skipped_interrupt),
            static_cast<unsigned long long>(replay.skipped_nonlocal),
            static_cast<unsigned long long>(replay.skipped_too_long), replay.divergences().size());
        if (replay.most) {  // dreamcomp: which functions had their turn, and with what result
            std::vector<std::pair<std::uint32_t, dream::devinterp::Replay::Tally>> rows(replay.tally.begin(), replay.tally.end());
            std::sort(rows.begin(), rows.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
            std::size_t good = 0, never = 0, timed = 0, moved = 0, timed_functions = 0;
            for (const auto& r : rows) {
                if (r.second.other_time)
                    std::printf("replay: fn_%08x: other number of cycles in %u of %u calls (translated %+lld in all)\n", r.first, r.second.other_time,
                                r.second.compared - r.second.clock_moved, static_cast<long long>(r.second.cycles));
                timed += r.second.compared - r.second.clock_moved, moved += r.second.clock_moved, timed_functions += r.second.compared > r.second.clock_moved;
                if (r.second.different) std::printf("replay: fn_%08x: %u compared, %u DIFFERENT (%u of them while the devices' clock moved on), %u skipped\n", r.first, r.second.compared, r.second.different,
                                                    r.second.different_moved, r.second.skipped);
                else if (r.second.compared) ++good;
                else ++never, std::printf("replay: fn_%08x: only skipped calls (%u)\n", r.first, r.second.skipped);
            }
            std::printf("replay: %zu functions called: %zu always the same, %zu never compared\n", rows.size(), good, never);
            std::printf("replay: cycles compared in %zu calls of %zu functions; in %zu more the devices' clock moved on\n", timed, timed_functions, moved);
        }
        std::printf(
            "replay: %llu calls entered in a floating-point mode the emitter did not "
            "compile for, in %zu functions\n",
            static_cast<unsigned long long>(replay.mode_mismatches),
            replay.mode_mismatch_functions.size());
        for (std::uint32_t f : replay.mode_mismatch_functions) std::printf("  fn_%08x\n", f);
        for (const auto& d : replay.divergences())
            std::printf("  fn_%08x: %s\n", d.function, d.what.c_str());
    }
#endif
#ifdef DREAM_WITH_AUDIO
    if (sink.is_open()) {
        sink.flush();
        std::printf("audio: %llu samples played in %llu blocks, %llu dropped, %llu underruns, "
                    "%u still queued, playback ratio %.4f\n",
                    static_cast<unsigned long long>(sink.pushed),
                    static_cast<unsigned long long>(sink.blocks),
                    static_cast<unsigned long long>(sink.dropped),
                    static_cast<unsigned long long>(sink.underruns), sink.queued_samples(),
                    static_cast<double>(sink.ratio));
        std::printf("audio: queue depth at each block <512:%llu <1024:%llu <2048:%llu <4096:%llu "
                    "more:%llu; %llu silence cushions added, %llu playback ratio changes\n",
                    static_cast<unsigned long long>(sink.depth_hist[0]),
                    static_cast<unsigned long long>(sink.depth_hist[1]),
                    static_cast<unsigned long long>(sink.depth_hist[2]),
                    static_cast<unsigned long long>(sink.depth_hist[3]),
                    static_cast<unsigned long long>(sink.depth_hist[4]),
                    static_cast<unsigned long long>(sink.cushions),
                    static_cast<unsigned long long>(sink.ratio_changes));
    }
#endif
    if (hash_file) {
        std::fprintf(hash_file, "%llu %llu %016llx %llu\n",
                     static_cast<unsigned long long>(sys.spg.frames()),
                     static_cast<unsigned long long>(sys.ctx.cycles),
                     static_cast<unsigned long long>(sys.memory.write_hash),
                     static_cast<unsigned long long>(sys.memory.writes_hashed));
        std::fclose(hash_file);
        std::printf("wrote %s: %llu writes hashed\n", write_hash.c_str(),
                    static_cast<unsigned long long>(sys.memory.writes_hashed));
    }
    if (log_file) {
        std::fclose(log_file);
        std::printf("wrote %s\n", write_log.c_str());
    }
#ifdef DREAM_WITH_RENDERER
    if (live) {
        std::printf(
            "window: %llu frames drawn (%llu with a background plane), %llu presented (%llu "
            "decoded from video memory), %llu written back; textures %u decoded, %u failed, %u "
            "overwritten by a render, %llu palette changes\n",
            static_cast<unsigned long long>(live->rendered),
            static_cast<unsigned long long>(live->backgrounds),
            static_cast<unsigned long long>(live->presented),
            static_cast<unsigned long long>(live->decoded_frames),
            static_cast<unsigned long long>(live->written_back), live->renderer.textures().decoded,
            live->renderer.textures().failed, live->renderer.textures().overwritten,
            static_cast<unsigned long long>(live->palette_changes));
        if (live->empty_renders)
            std::printf("window: %llu renders came without any list, the last picture was kept\n",
                        static_cast<unsigned long long>(live->empty_renders));
        if (live->kept_pictures)
            std::printf("window: %llu pictures not drawn: the port asked to keep the last one\n",
                        static_cast<unsigned long long>(live->kept_pictures));
        if (const auto& r = live->renderer.textures().replacer(); r.active())
            std::printf(
                "textures: %llu hashed (%.1f ms), %u replaced from the pack (%u failed to load, "
                "%.1f ms loading), %u dumped (%.1f ms writing)\n",
                static_cast<unsigned long long>(r.hashed), r.hash_ms, r.replaced,
                r.replace_failed, r.load_ms, r.dumped, r.dump_ms);
        if (live->hr_blended || live->hr_between)
            std::printf("half-rate smoothing: %llu key frames blended, %llu in-between renders replaced, %llu cuts, %llu not trusted; %.1f%% of vertices paired; %.2f ms per blend\n",
                        static_cast<unsigned long long>(live->hr_blended), static_cast<unsigned long long>(live->hr_between),
                        static_cast<unsigned long long>(live->hr_cuts), static_cast<unsigned long long>(live->hr_untrusted),
                        live->hr_vertices ? 100.0 * static_cast<double>(live->hr_matched) / static_cast<double>(live->hr_vertices) : 0.0,
                        live->hr_blended ? live->hr_ms / static_cast<double>(live->hr_blended) : 0.0);
        if (live->extra_drawn || live->extra_refused)
            std::printf("extra pictures: %llu drawn (%.2f ms each), shown at %llu vblanks, %llu turned down by the port\n",
                        static_cast<unsigned long long>(live->extra_drawn),
                        live->extra_drawn ? live->extra_ms / static_cast<double>(live->extra_drawn) : 0.0,
                        static_cast<unsigned long long>(live->extra_presented),
                        static_cast<unsigned long long>(live->extra_refused));
        if (live->net) {
            live->net_tell();
            std::printf("safety net for extra pictures: %llu tried (%.2f ms each of the game's time, longest %.2f; on a thread of its own %.2f ms, the game's own pictures %.2f), the next one looked at for %llu; kept back: %llu for the level, %llu for red, "
                        "%llu stood out, %llu unread; %llu shown mixed\n",
                        static_cast<unsigned long long>(live->net_seen), live->net_seen ? live->net_ms / static_cast<double>(live->net_seen) : 0.0, live->net_ms_max, live->net_seen ? live->net_help_ms / static_cast<double>(live->net_seen) : 0.0,
                        live->net_reals ? live->net_real_ms / static_cast<double>(live->net_reals) : 0.0, static_cast<unsigned long long>(live->net_looked),
                        static_cast<unsigned long long>(live->net_kept[1] + live->net_kept[4] + live->net_kept[5] + live->net_kept[6] + live->net_kept[7]), static_cast<unsigned long long>(live->net_kept[2]), static_cast<unsigned long long>(live->net_kept[3]),
                        static_cast<unsigned long long>(live->net_kept[0]), static_cast<unsigned long long>(live->net_mixed_shown));
            if (live->unchecked.all) std::printf("safety net for extra pictures: %llu shown all the same while its hold-backs were off\n", static_cast<unsigned long long>(live->unchecked.all));
            if (live->net_means_seen)  // DREAM_EXTRA_NET_MEANS=both
                std::printf("safety net for extra pictures: %llu small pictures worked out by the graphics card and by the processor, %llu of them not the same (%llu values, by %g at the most)\n",
                            static_cast<unsigned long long>(live->net_means_seen), static_cast<unsigned long long>(live->net_means_other), static_cast<unsigned long long>(live->net_means_values), static_cast<double>(live->net_means_most));
        }
        if (live->interpolate)
            std::printf(
                "interpolation: %llu blended frames drawn, %llu presented, %llu camera cuts; "
                "%.1f%% of vertices paired, %llu strips not blended (implausible jump); "
                "%.2f ms per blend\n",
                static_cast<unsigned long long>(live->interp_rendered),
                static_cast<unsigned long long>(live->interp_presented),
                static_cast<unsigned long long>(live->interp_cuts),
                live->interp_vertices ? 100.0 * static_cast<double>(live->interp_matched) /
                                            static_cast<double>(live->interp_vertices)
                                      : 0.0,
                static_cast<unsigned long long>(live->interp_jumped),
                live->interp_rendered ? live->interp_ms / static_cast<double>(live->rendered) : 0.0);
        if (live->interpolate)
            std::printf("interpolation: %llu in-between frames left out by the 60 fps cap\n",
                        static_cast<unsigned long long>(live->interp_capped));
        if (live->interpolate)
            std::printf("interpolation: %llu real frames held a vblank to keep the phase\n",
                        static_cast<unsigned long long>(live->interp_held));
        if (live->interpolate)
            std::printf("interpolation: %llu frames shown unblended (too many vertices unblended, "
                        "limit %.2f%%); unblended share 0:%llu <0.1%%:%llu <0.5%%:%llu <1%%:%llu "
                        "<2%%:%llu <5%%:%llu <10%%:%llu more:%llu\n",
                        static_cast<unsigned long long>(live->interp_untrusted),
                        100.0 * live->interp_opts.max_loose,
                        static_cast<unsigned long long>(live->interp_loose_hist[0]),
                        static_cast<unsigned long long>(live->interp_loose_hist[1]),
                        static_cast<unsigned long long>(live->interp_loose_hist[2]),
                        static_cast<unsigned long long>(live->interp_loose_hist[3]),
                        static_cast<unsigned long long>(live->interp_loose_hist[4]),
                        static_cast<unsigned long long>(live->interp_loose_hist[5]),
                        static_cast<unsigned long long>(live->interp_loose_hist[6]),
                        static_cast<unsigned long long>(live->interp_loose_hist[7]));
        if (live->gap_to_interp_n && live->gap_from_interp_n)
            std::printf("interpolation: mean gap before an in-between frame %.2f ms, after it "
                        "%.2f ms, game render interval %.2f ms\n",
                        live->gap_to_interp_ms / static_cast<double>(live->gap_to_interp_n),
                        live->gap_from_interp_ms / static_cast<double>(live->gap_from_interp_n),
                        static_cast<double>(live->render_every_x16) / 16.0 * 16.683);
        live->pacing.report();
        {
            double ms = 0;  // how fast the console really went (dreamcomp)
            std::size_t n = 0;
            for (const float v : live->pacing.intervals_ms)
                if (v < 50.0f) ms += static_cast<double>(v), ++n;
            if (n && live->sync.guest_frame_s > 0)
                std::printf("pacing: %.2f %% of the console's own speed (%llu vblanks; stalls of more than 50 ms left out)\n", static_cast<double>(n) * live->sync.guest_frame_s * 1e5 / ms, static_cast<unsigned long long>(n));
        }
        live->sync.report();
        live->even.report();
        if (live->dark_frames) std::printf("pictures: %llu handed over black while the game had its screen switched off\n", static_cast<unsigned long long>(live->dark_frames));
        std::printf("textures: %u decoded in %.1f ms, uploads recorded in %.1f ms, %llu dropped "
                    "because the guest rewrote them\n",
                    live->renderer.textures().decoded,
                    static_cast<double>(live->renderer.textures().decode_ns) * 1e-6,
                    static_cast<double>(live->renderer.textures().upload_ns) * 1e-6,
                    static_cast<unsigned long long>(live->vram_invalidated));
        if (live->have_frame)
            std::printf("window: last shown %s\n", live->shown.describe().c_str());
        // The reports below read the machine's registers, and a read lets its clock catch up: a screen line, a vblank, a render may still come. None of them may reach
        // for the window any more (dreamcomp: a crash at closing, 2026-12-25).
        sys.spg.on_any_line = nullptr;
        sys.spg.on_vblank_out = nullptr;
        sys.on_side_tick = nullptr;
        pvr.on_render = nullptr;
        rumble_fn = nullptr;
        {
            auto& hc = dream::host::host_controls();
            hc.extra_picture = nullptr;
            hc.extra_picture_safe = nullptr;
            hc.last_list = nullptr;
            hc.open_list = nullptr;
            hc.renders = nullptr;
            hc.extra_net_lets = nullptr;
            hc.show_tick = nullptr;
            hc.note = nullptr;
        }
        // Vulkan objects are destroyed now rather than at scope exit, while everything they were
        // created from is still alive.
        live.reset();
    }
#endif
    if (!dump_vram.empty()) {
        if (FILE* f = std::fopen(dump_vram.c_str(), "wb")) {
            std::fwrite(sys.memory.vram(), 1, dream::mem::DcMemory::kVramSize, f);
            std::fclose(f);
            std::printf("wrote %s: %u bytes of video memory\n", dump_vram.c_str(),
                        dream::mem::DcMemory::kVramSize);
        }
        // The PVR register block carries palette memory (at +0x1000) and its format.
        const std::string regs_path = dump_vram + ".regs";
        if (FILE* f = std::fopen(regs_path.c_str(), "wb")) {
            for (std::uint32_t off = 0; off < 0x2000; off += 4) {
                const std::uint32_t w = pvr.reg(off);
                std::fwrite(&w, 4, 1, f);
            }
            std::fclose(f);
        }
    }
    if (!dump_aram.empty()) {
        if (FILE* f = std::fopen(dump_aram.c_str(), "wb")) {
            std::fwrite(sys.memory.aram(), 1, dream::mem::DcMemory::kAramSize, f);
            std::fclose(f);
        }
    }
    {
        std::vector<std::pair<std::uint64_t, std::uint32_t>> top;
        for (std::size_t i = 0; i < arm_pcs.size(); ++i)
            if (arm_pcs[i])
                top.push_back({arm_pcs[i], static_cast<std::uint32_t>(i * 4)});
        std::sort(top.rbegin(), top.rend());
        std::printf("ARM7 pc histogram (per sample tick):");
        for (std::size_t i = 0; i < top.size() && i < 12; ++i)
            std::printf(" %08x:%llu", top[i].second, static_cast<unsigned long long>(top[i].first));
        std::printf("\n");
    }
    if (!wav.empty()) {
        if (FILE* f = std::fopen(wav.c_str(), "wb")) {
            const std::uint32_t data_bytes = static_cast<std::uint32_t>(pcm.size() * 2);
            auto put32 = [&](std::uint32_t v) {
                const unsigned char b[4] = {
                    static_cast<unsigned char>(v), static_cast<unsigned char>(v >> 8),
                    static_cast<unsigned char>(v >> 16), static_cast<unsigned char>(v >> 24)};
                std::fwrite(b, 1, 4, f);
            };
            auto put16 = [&](std::uint32_t v) {
                const unsigned char b[2] = {static_cast<unsigned char>(v),
                                            static_cast<unsigned char>(v >> 8)};
                std::fwrite(b, 1, 2, f);
            };
            std::fwrite("RIFF", 1, 4, f);
            put32(36 + data_bytes);
            std::fwrite("WAVEfmt ", 1, 8, f);
            put32(16);
            put16(1);      // PCM
            put16(2);      // stereo
            put32(44100);  // rate
            put32(44100 * 4);
            put16(4);
            put16(16);
            std::fwrite("data", 1, 4, f);
            put32(data_bytes);
            for (std::int16_t v : pcm) put16(static_cast<std::uint16_t>(v));
            std::fclose(f);
            std::printf("wrote %s: %zu frames (%.1f s)\n", wav.c_str(), pcm.size() / 2,
                        static_cast<double>(pcm.size() / 2) / 44100.0);
        }
    }
    // How long each closing report takes (dreamcomp): a closed game must be gone at once.
    auto closing = [t = std::chrono::steady_clock::now()](const char* what) mutable {
        const auto n = std::chrono::steady_clock::now();
        std::fprintf(stderr, "closing: %s took %.2f s\n", what, std::chrono::duration<double>(n - t).count());
        t = n;
    };
    const std::string text = report_text(sys, bios, pvr, stop, host_s, bytes, cfg.link_address,
                                         maple, pad_ptr, card_ptr, aica, g2, sysblock, dmac);
    std::fputs(text.c_str(), stdout);
    closing("the report");
    {
        const std::string rel = suggest_relocations(sys, bytes, cfg.link_address, cfg.load_address,
                                                    ipbin, cfg.relocations);
        if (!rel.empty())
            std::printf(
                "run-time copies of image code below the load address (candidate relocations):\n%s",
                rel.c_str());
        const std::string entries =
            suggest_entries(sys, cfg.link_address, bytes.size(), cfg.extra_functions);
        closing("looking for run-time copies");
        if (!suggest_config.empty()) {
            // One file, both halves, in the order they go into the TOML. Written even when empty
            // apart from a note, because "the run found nothing to add" is an answer and an
            // absent file is not.
            if (FILE* f = std::fopen(suggest_config.c_str(), "wb")) {
                std::fprintf(f, "# Suggested by %s from a run that stopped: %s.\n", argv[0], stop);
                if (entries.empty() && rel.empty())
                    std::fprintf(f,
                                 "# Nothing to add: every call target this run reached was "
                                 "already translated.\n");
                if (!entries.empty())
                    std::fputs(entries.c_str(), f);
                if (!rel.empty()) {
                    std::fprintf(f,
                                 "\n# Regions the program copied out of the image and ran from "
                                 "somewhere else.\n");
                    std::fputs(rel.c_str(), f);
                }
                std::fclose(f);
                std::printf("wrote %s: %s\n", suggest_config.c_str(),
                            entries.empty() && rel.empty()
                                ? "nothing to add"
                                : "config to paste into the game's TOML, then rebuild");
            } else {
                std::fprintf(stderr, "cannot write %s\n", suggest_config.c_str());
            }
        } else if (!entries.empty()) {
            std::printf(
                "call targets discovery never reached (--suggest-config FILE writes this "
                "as TOML):\n%s",
                entries.c_str());
        }
    }
    if (!flash_dump.empty()) {
        std::ofstream o(flash_dump, std::ios::binary);
        o.write(reinterpret_cast<const char*>(sys.memory.flash()), dream::hle::Flash::kSize);
    }
    if (!dump.empty()) {  // --dump ADDR:LEN: hex dump of guest memory at stop
        const auto colon = dump.find(':');
        const std::uint32_t da =
            static_cast<std::uint32_t>(std::strtoul(dump.substr(0, colon).c_str(), nullptr, 0));
        const std::uint32_t dl =
            static_cast<std::uint32_t>(std::strtoul(dump.substr(colon + 1).c_str(), nullptr, 0));
        for (std::uint32_t i = 0; i < dl; i += 16) {
            std::printf("%08x:", da + i);
            for (std::uint32_t j = 0; j < 16 && i + j < dl; j += 4)
                std::printf(" %08x", sys.memory.read32(da + i + j));
            std::printf("\n");
        }
    }
    if (!scif.transmitted.empty())
        std::printf("serial output (%zu bytes):\n%s\n", scif.transmitted.size(),
                    scif.transmitted.c_str());
    if (!sample_file.empty()) {
        std::ofstream o(sample_file);
        for (const auto& smp : samples) {
            char line[128];
            std::snprintf(line, sizeof line, "%llu %08x %08x %08x %08x %08x\n",
                          static_cast<unsigned long long>(smp.cycles), smp.pc, smp.r15, smp.r10,
                          smp.sr, smp.pr);
            o << line;
        }
    }
    if (!samples.empty() && sample_file.empty()) {
        std::printf("samples (first 40):\n");
        for (std::size_t i = 0; i < std::min<std::size_t>(samples.size(), 40); ++i)
            std::printf("  %12llu pc %08x r15 %08x r10 %08x sr %08x pr %08x\n",
                        static_cast<unsigned long long>(samples[i].cycles), samples[i].pc,
                        samples[i].r15, samples[i].r10, samples[i].sr, samples[i].pr);
        std::printf("samples (last %zu):\n", std::min<std::size_t>(samples.size(), 24));
        for (std::size_t i = samples.size() > 24 ? samples.size() - 24 : 0; i < samples.size(); ++i)
            std::printf("  %12llu pc %08x r15 %08x r10 %08x sr %08x pr %08x\n",
                        static_cast<unsigned long long>(samples[i].cycles), samples[i].pc,
                        samples[i].r15, samples[i].r10, samples[i].sr, samples[i].pr);
    }
    if (!report.empty()) {
        std::ofstream o(report);
        o << text;
    }
    if (stop_on_ta && !reached_ta && rc == 0)
        rc = 1;
    return rc;
}

// ---- crash reports (dreamcomp) ------------------------------------------------------------------
// A player's crash used to leave an empty log: stdout is buffered and dies with the process. Now
// stdout is unbuffered, and an unhandled exception on any thread prints what, where (module and
// offset, for the map file) and on which thread, and writes a minidump beside the bindings file
// (%APPDATA%/dream-recomp/dream-recomp/crash-<time>.dmp) for a debugger.
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commctrl.h>

void dreamcomp_name_this_thread(const wchar_t* name) {
    using SetName = HRESULT(WINAPI*)(HANDLE, PCWSTR);  // from Windows 10 on
    if (const HMODULE m = GetModuleHandleW(L"kernel32.dll"))
        if (const auto set = reinterpret_cast<SetName>(reinterpret_cast<void*>(GetProcAddress(m, "SetThreadDescription")))) set(GetCurrentThread(), name);
}

namespace {

#pragma pack(push, 4)  // as dbghelp.h declares MINIDUMP_EXCEPTION_INFORMATION
struct MiniDumpExceptionInfo {
    DWORD ThreadId;
    EXCEPTION_POINTERS* ExceptionPointers;
    BOOL ClientPointers;
};
#pragma pack(pop)
using MiniDumpWriteDumpFn = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, int, MiniDumpExceptionInfo*,
                                          void*, void*);

LONG WINAPI on_crash(EXCEPTION_POINTERS* ep) {
    static volatile LONG once = 0;
    if (InterlockedExchange(&once, 1) != 0)
        return EXCEPTION_CONTINUE_SEARCH;
    const EXCEPTION_RECORD* r = ep->ExceptionRecord;
    void* addr = r->ExceptionAddress;
    char module[MAX_PATH] = "?";
    HMODULE mod = nullptr;
    std::uintptr_t offset = 0;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCSTR>(addr), &mod)) {
        GetModuleFileNameA(mod, module, sizeof module);
        offset = reinterpret_cast<std::uintptr_t>(addr) - reinterpret_cast<std::uintptr_t>(mod);
    }
    std::fprintf(stderr,
                 "\ncrash: exception 0x%08lX at %p (%s + 0x%llx) on thread %lu",
                 static_cast<unsigned long>(r->ExceptionCode), addr, module,
                 static_cast<unsigned long long>(offset),
                 static_cast<unsigned long>(GetCurrentThreadId()));
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2)
        std::fprintf(stderr, ", %s of %p", r->ExceptionInformation[0] == 1 ? "write" : "read",
                     reinterpret_cast<void*>(r->ExceptionInformation[1]));
    std::fprintf(stderr, "\n");
    // The dump: where the bindings live, which every port has and the player can find.
    std::string dir = dream::render::vk::default_bindings_path();
    const auto slash = dir.find_last_of("/\\");
    dir = slash == std::string::npos ? std::string() : dir.substr(0, slash + 1);
    char name[64];
    std::snprintf(name, sizeof name, "crash-%llu.dmp",
                  static_cast<unsigned long long>(std::time(nullptr)));
    const std::string path = dir + name;
    if (HMODULE dbghelp = LoadLibraryA("dbghelp.dll")) {
        auto write = reinterpret_cast<MiniDumpWriteDumpFn>(
            reinterpret_cast<void*>(GetProcAddress(dbghelp, "MiniDumpWriteDump")));
        HANDLE file = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        if (write && file != INVALID_HANDLE_VALUE) {
            MiniDumpExceptionInfo info{GetCurrentThreadId(), ep, FALSE};
            // MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo: small, with stacks.
            if (write(GetCurrentProcess(), GetCurrentProcessId(), file, 0x40 | 0x1000, &info,
                      nullptr, nullptr))
                std::fprintf(stderr, "crash: minidump written to %s\n", path.c_str());
        }
        if (file != INVALID_HANDLE_VALUE)
            CloseHandle(file);
    }
    std::fflush(stderr);
    std::fflush(stdout);
    return EXCEPTION_EXECUTE_HANDLER;
}

}  // namespace

void install_crash_handler() {
    // Unbuffered: what was printed before a crash is in the log after it.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    SetUnhandledExceptionFilter(on_crash);
}

__declspec(noinline) void precise_sleep_until(std::chrono::steady_clock::time_point t) {
    // One high-resolution timer per thread (Windows 10 1803+); without one, plain sleep.
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
    thread_local HANDLE timer =
        CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    // DREAM_SPIN_MS=N busy-waits the last N ms of each wait. A laptop CPU clocks down while the
    // game thread sleeps, and emulating a frame then takes about twice as long (i5-1335U: 11 ms
    // against 5); spinning 3 ms keeps it up, for ~5 ms fresher input at the cost of power and
    // heat. Off by default (docs/PACING.md in dreamcomp).
    static const auto spin = std::chrono::microseconds(static_cast<long long>(
        (std::getenv("DREAM_SPIN_MS") ? std::atof(std::getenv("DREAM_SPIN_MS")) : 0.0) * 1000));
    if (spin.count() > 0) {
        const auto until = t - spin;
        if (until > std::chrono::steady_clock::now())
            precise_sleep_until(until);
        while (std::chrono::steady_clock::now() < t) {}
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (t <= now)
        return;
    if (!timer) {
        std::this_thread::sleep_until(t);
        return;
    }
    // Relative due time in 100 ns units (negative = relative).
    LARGE_INTEGER due;
    due.QuadPart = -static_cast<LONGLONG>(std::chrono::duration_cast<std::chrono::nanoseconds>(t - now).count() / 100);
    if (SetWaitableTimerEx(timer, &due, 0, nullptr, nullptr, nullptr, 0))
        WaitForSingleObject(timer, INFINITE);
    else
        std::this_thread::sleep_until(t);
}
// ---- host sampling profiler (dreamcomp) ------------------------------------------------------
// A sampler thread suspends the game thread about every `interval`, reads its registers, walks its
// stack with the x64 unwind tables (every non-leaf function has them, generated code included) and
// resumes it. Nothing is allocated while the thread is suspended: it may hold the heap lock. Stacks
// are aggregated as module-relative frames and written at stop as
//     <count> <module>+<offset>;<module>+<offset>;...      (innermost frame first)
// after a "module <name> <size>" line per module seen.
namespace {
struct HostProfiler {
    HANDLE thread = nullptr, sampler = nullptr;
    std::atomic<bool> stop{false};
    unsigned interval_us = 1000;
    std::string file;
    std::unordered_map<std::string, std::uint64_t> stacks;  // "frames" -> count
    std::uint64_t samples = 0, failed = 0;
    std::chrono::steady_clock::time_point started;
};
HostProfiler* g_prof = nullptr;

std::string module_frame(DWORD64 pc, std::unordered_map<DWORD64, std::string>& names) {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(pc), &mod) || !mod) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "?+%llx", static_cast<unsigned long long>(pc));
        return buf;
    }
    const DWORD64 base = reinterpret_cast<DWORD64>(mod);
    auto it = names.find(base);
    if (it == names.end()) {
        wchar_t wpath[MAX_PATH] = {};
        GetModuleFileNameW(mod, wpath, MAX_PATH);
        const wchar_t* slash = std::wcsrchr(wpath, L'\\');
        char name[MAX_PATH] = {};
        WideCharToMultiByte(CP_UTF8, 0, slash ? slash + 1 : wpath, -1, name, MAX_PATH - 1, nullptr, nullptr);
        it = names.emplace(base, name).first;
    }
    char buf[64];
    std::snprintf(buf, sizeof buf, "+%llx", static_cast<unsigned long long>(pc - base));
    return it->second + buf;
}

DWORD WINAPI sampler_main(void*) {
    HostProfiler& p = *g_prof;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    constexpr int kMaxFrames = 64;
    DWORD64 pcs[kMaxFrames];
    std::unordered_map<DWORD64, std::string> names;
    std::string key;
    while (!p.stop.load()) {
        LARGE_INTEGER due;
        due.QuadPart = -static_cast<LONGLONG>(p.interval_us) * 10;
        if (timer && SetWaitableTimerEx(timer, &due, 0, nullptr, nullptr, nullptr, 0))
            WaitForSingleObject(timer, INFINITE);
        else
            Sleep(1);
        if (SuspendThread(p.thread) == static_cast<DWORD>(-1)) {
            ++p.failed;
            continue;
        }
        int n = 0;
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        // GetThreadContext also waits for the suspension to take effect.
        if (GetThreadContext(p.thread, &ctx)) {
            while (n < kMaxFrames && ctx.Rip) {
                pcs[n++] = ctx.Rip;
                DWORD64 image = 0;
                PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(ctx.Rip, &image, nullptr);
                if (!fn) {
                    // A leaf function: the return address is on top of the stack.
                    ctx.Rip = *reinterpret_cast<DWORD64*>(ctx.Rsp);
                    ctx.Rsp += 8;
                    continue;
                }
                void* handler_data = nullptr;
                DWORD64 frame = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, ctx.Rip, fn, &ctx, &handler_data, &frame, nullptr);
            }
        }
        ResumeThread(p.thread);
        if (n == 0) {
            ++p.failed;
            continue;
        }
        // Resumed: now it is safe to allocate.
        key.clear();
        for (int i = 0; i < n; ++i) {
            if (i)
                key += ';';
            key += module_frame(pcs[i], names);
        }
        ++p.stacks[key];
        ++p.samples;
    }
    if (timer)
        CloseHandle(timer);
    return 0;
}
}  // namespace

std::uint64_t thread_cpu_cycles() {
    ULONG64 cycles = 0;
    QueryThreadCycleTime(GetCurrentThread(), &cycles);
    return cycles;
}

void host_profiler_start(const std::string& file, unsigned interval_us) {
    if (g_prof)
        return;
    g_prof = new HostProfiler;
    g_prof->file = file;
    g_prof->interval_us = std::max(100u, interval_us);
    g_prof->started = std::chrono::steady_clock::now();
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_prof->thread,
                    THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0);
    g_prof->sampler = CreateThread(nullptr, 0, sampler_main, nullptr, 0, nullptr);
    std::printf("profile: sampling the game thread every %u us into %s\n", g_prof->interval_us,
                file.c_str());
}

void host_profiler_stop() {
    if (!g_prof)
        return;
    HostProfiler& p = *g_prof;
    p.stop = true;
    if (p.sampler) {
        WaitForSingleObject(p.sampler, INFINITE);
        CloseHandle(p.sampler);
    }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - p.started).count();
    FILE* f = std::fopen(p.file.c_str(), "w");
    if (f) {
        std::fprintf(f, "# dreamcomp host profile: %llu samples over %.2f s, interval %u us, %llu failed\n",
                     static_cast<unsigned long long>(p.samples), secs, p.interval_us,
                     static_cast<unsigned long long>(p.failed));
        for (const auto& [stack, count] : p.stacks)
            std::fprintf(f, "%llu %s\n", static_cast<unsigned long long>(count), stack.c_str());
        std::fclose(f);
        std::printf("profile: %llu samples (%.0f per second, %llu failed) written to %s\n",
                    static_cast<unsigned long long>(p.samples),
                    secs > 0 ? static_cast<double>(p.samples) / secs : 0.0,
                    static_cast<unsigned long long>(p.failed), p.file.c_str());
    } else {
        std::fprintf(stderr, "profile: cannot write %s (%llu samples lost)\n", p.file.c_str(),
                     static_cast<unsigned long long>(p.samples));
    }
    if (p.thread)
        CloseHandle(p.thread);
    delete g_prof;
    g_prof = nullptr;
}
#else
void install_crash_handler() {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
}
void host_profiler_start(const std::string&, unsigned) {
    std::printf("profile: --profile is only implemented on Windows so far\n");
}
std::uint64_t thread_cpu_cycles() { return 0; }
void host_profiler_stop() {}
void precise_sleep_until(std::chrono::steady_clock::time_point t) {
    std::this_thread::sleep_until(t);
}
#endif

#ifdef _WIN32
std::string pc_display_language() {
    switch (PRIMARYLANGID(GetUserDefaultUILanguage())) {
        case LANG_GERMAN: return "de";
        case LANG_FRENCH: return "fr";
        case LANG_SPANISH: return "es";
        case LANG_ENGLISH: return "en";
        default: return "";
    }
}
#else
std::string pc_display_language() { return ""; }
#endif

