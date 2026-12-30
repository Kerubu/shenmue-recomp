// Audio output (WP2.5).
//
// The AICA produces one stereo sample per 44.1 kHz tick of the guest's virtual clock. The host's
// sound device consumes samples on its own real clock and never waits. Those two clocks are not the
// same clock, and everything awkward about audio output follows from that: run the guest faster
// than real time and samples pile up, slower and the device runs dry.
//
// This is deliberately a queue and not a resampler. The launcher already paces the guest against
// the wall clock in windowed mode, so the two rates agree to within the jitter of a frame; the sink
// only has to absorb that jitter and say plainly when it could not. A title that needs more than
// that will show up as a non-zero dropped or starved count, which is the signal to do something
// cleverer rather than a reason to do it now.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct SDL_AudioStream;

namespace dream::audio {

class Sink {
public:
    Sink() = default;
    ~Sink();
    Sink(const Sink&) = delete;
    Sink& operator=(const Sink&) = delete;

    // Opens the default playback device as 16-bit stereo at `rate`. False with error() set when
    // there is no device, which is an ordinary outcome on a build machine and not a failure worth
    // stopping a run for.
    bool open(unsigned rate = 44100);
    void close();
    bool is_open() const noexcept { return stream_ != nullptr; }

    // One stereo sample from the AICA. Buffered until a block is worth sending.
    void push(std::int16_t left, std::int16_t right);
    // Sends whatever is buffered, whether or not it fills a block. For the end of a run.
    void flush();

    // Holding the sound (dreamcomp; the launcher holds the game, runtime/boot/pause_keys.h). `hold`: down to nothing within 30 ms, on the
    // device's own side, then the device stands still (`hold_tick`, called now and then while it is held). `go_on`: from the sample at which the
    // hold began, up from nothing within 30 ms. Samples pushed while it is held (single pictures) are left out; then there is nothing to
    // go back to, and the sound starts afresh, as late behind the picture as ever, up from nothing as well.
    void hold();
    void hold_tick();
    void go_on();
    bool held() const noexcept { return held_; }
    // While it is held: the game goes on from another place (a save state). Nothing of the old sound is heard again, `go_on` starts afresh. Waits until it is down.
    void forget();

    // How many samples the device still has to play. The launcher uses it to tell "the guest is
    // ahead" from "the guest is behind" when it reports.
    unsigned queued_samples() const;

    // How full the queue is allowed to get before samples are dropped. Roughly a fifth of a second
    // at 44.1 kHz: enough to ride out a slow frame, short enough that sound stays in step with the
    // picture.
    unsigned high_water = 10240;

    // Dynamic rate control (dreamcomp): the guest's clock and the sound card's never agree
    // exactly, so the queue drifts until it overflows (a dropped block, a click) or runs dry (an
    // underrun, a crackle). Each block nudges SDL's playback ratio by at most `max_skew` (0.5 %,
    // far below what anyone hears as pitch) to hold the queue at `target` samples. Dropping is
    // kept for the case rate control cannot fix, such as the guest having been paused.
    unsigned target = 4096;   // ~70 ms at 44.1 kHz: room for a slow frame, short enough for sync
    float max_skew = 0.005f;  // a 3 % try (2026-12-20) was heard as wrong pitch
    bool rate_control = true;

    // Cushion (dreamcomp): when the queue falls below `low_water` the device is about to run dry
    // between the guest's bursts of samples (one video frame's worth at a time), which is heard as
    // choppy sound even though no block finds the queue completely empty. The queue is then topped
    // up to `target` with silence once, which is heard as one short gap instead of continuous
    // chop. DREAM_AUDIO_NO_CUSHION=1 turns it off.
    unsigned low_water = 1024;
    float queue_avg = 0.0f;
    std::uint64_t ratio_changes = 0;
    std::uint64_t cushions = 0, depth_hist[5] = {};  // queue depth at each block: <512 <1024 <2048 <4096 more
    std::uint64_t pushed = 0, dropped = 0, blocks = 0, underruns = 0;
    float ratio = 1.0f;  // the playback ratio last set
    const std::string& error() const noexcept { return error_; }

private:
    static constexpr std::size_t kBlockFrames = 512;  // stereo frames per send
    static constexpr unsigned kFadeFrames = 1323;      // 30 ms at 44.1 kHz
    static constexpr std::size_t kKept = 16384;        // the last samples sent, kept for `go_on`: more than `high_water`
    std::vector<std::int16_t> kept_ = std::vector<std::int16_t>(kKept * 2);
    std::uint64_t sent_ = 0, hold_from_ = 0;  // samples sent so far; the first one that was not heard when the hold began
    bool held_ = false, left_out_ = false, device_paused_ = false;
    unsigned rise_ = 0;  // samples still to be brought up after a fresh start

    SDL_AudioStream* stream_ = nullptr;
    std::vector<std::int16_t> block_;
    unsigned rate_ = 44100;
    std::string error_;
};

}  // namespace dream::audio
