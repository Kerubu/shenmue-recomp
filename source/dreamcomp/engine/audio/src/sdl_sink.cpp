// See sink.h.
#include "dream/audio/sink.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace dream::audio {

namespace {

// DREAM_AUDIO_POSTMIX=<file> (dreamcomp, diagnostics): what SDL actually hands the device, as raw
// float samples, plus the time between device callbacks. Tells a defect in our samples from one
// in delivery to Windows.
struct Postmix {
    FILE* raw = nullptr;
    std::uint64_t last_ns = 0, calls = 0, late = 0, max_gap_us = 0, frames = 0;
    int channels = 2, freq = 44100;
};
Postmix g_postmix;

// The gain of the held sound (Sink::hold), moved a little with every frame the device takes, so that nothing jumps.
struct Fade {
    std::atomic<float> to{1.0f};
    std::atomic<bool> silent{false};
    float gain = 1.0f;  // the audio thread's
};
Fade g_fade;

void SDLCALL postmix_cb(void*, const SDL_AudioSpec* spec, float* buffer, int buflen) {
    if (const float to = g_fade.to.load(); g_fade.gain != to || to != 1.0f) {
        const float step = 1.0f / (0.030f * static_cast<float>(spec->freq));
        for (float *p = buffer, *const end = buffer + static_cast<std::size_t>(buflen) / sizeof(float); p < end; p += spec->channels) {
            g_fade.gain = to < g_fade.gain ? std::max(to, g_fade.gain - step) : std::min(to, g_fade.gain + step);
            for (int c = 0; c < spec->channels; ++c) p[c] *= g_fade.gain;
        }
        g_fade.silent = g_fade.gain == 0.0f;
    }
    const std::uint64_t now = SDL_GetTicksNS();
    g_postmix.channels = spec->channels;
    g_postmix.freq = spec->freq;
    const std::uint64_t n = static_cast<std::uint64_t>(buflen) / sizeof(float) / spec->channels;
    if (g_postmix.last_ns) {
        const std::uint64_t gap_us = (now - g_postmix.last_ns) / 1000;
        const std::uint64_t due_us = n * 1000000ull / static_cast<std::uint64_t>(spec->freq);
        if (gap_us > due_us + due_us / 2) ++g_postmix.late;
        if (gap_us > g_postmix.max_gap_us) g_postmix.max_gap_us = gap_us;
    }
    g_postmix.last_ns = now;
    ++g_postmix.calls;
    g_postmix.frames += n;
    if (g_postmix.raw) std::fwrite(buffer, 1, static_cast<std::size_t>(buflen), g_postmix.raw);
}

}  // namespace

Sink::~Sink() {
    close();
}

bool Sink::open(unsigned rate) {
    close();
    rate_ = rate;
    // SDL_Init is safe to call again when the window has already initialised the video subsystem;
    // each subsystem is counted separately.
    // Device period (dreamcomp): SDL's default lets Windows ask for ~10 ms at a time, and the
    // audio thread then has to win the CPU every 10 ms while the game, the GPU driver and the
    // presenter are all busy; a missed turn is a crackle even with plenty queued. A larger period
    // (2048 frames, ~43 ms) gives it room. DREAM_AUDIO_FRAMES=<n> overrides; 0 keeps SDL's default.
    {
        const char* e = std::getenv("DREAM_AUDIO_FRAMES");
        const std::string frames = e ? e : "2048";
        if (frames != "0")
            SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, frames.c_str());
    }
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        error_ = std::string("SDL_InitSubSystem(audio): ") + SDL_GetError();
        return false;
    }
    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_S16;
    spec.channels = 2;
    spec.freq = static_cast<int>(rate);
    stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (!stream_) {
        error_ = std::string("SDL_OpenAudioDeviceStream: ") + SDL_GetError();
        return false;
    }
    // A device opened this way starts paused, so that an application can queue something before
    // the first sample is due.
    if (!SDL_ResumeAudioStreamDevice(stream_)) {
        error_ = std::string("SDL_ResumeAudioStreamDevice: ") + SDL_GetError();
        close();
        return false;
    }
    block_.reserve(kBlockFrames * 2);
    held_ = left_out_ = device_paused_ = false;
    rise_ = 0;
    sent_ = 0;
    g_fade.to = 1.0f;
    g_fade.gain = 1.0f;
    if (const char* pm = std::getenv("DREAM_AUDIO_POSTMIX")) {
        g_postmix.raw = std::fopen(pm, "wb");
        SDL_SetAudioPostmixCallback(SDL_GetAudioStreamDevice(stream_), postmix_cb, nullptr);
    }
    {
        SDL_AudioSpec dev{};
        int frames = 0;
        if (SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(stream_), &dev, &frames))
            std::printf("audio: device %d Hz, %d channels, %d frames per period\n", dev.freq,
                        dev.channels, frames);
    }
    return true;
}

void Sink::close() {
    if (stream_ && g_postmix.calls) {
        SDL_SetAudioPostmixCallback(SDL_GetAudioStreamDevice(stream_), nullptr, nullptr);
        std::printf("audio: device callbacks %llu (%llu frames, %d Hz x%d), %llu late by half a "
                    "period or more, longest gap %llu us\n",
                    static_cast<unsigned long long>(g_postmix.calls),
                    static_cast<unsigned long long>(g_postmix.frames), g_postmix.freq,
                    g_postmix.channels, static_cast<unsigned long long>(g_postmix.late),
                    static_cast<unsigned long long>(g_postmix.max_gap_us));
        if (g_postmix.raw) {
            std::fclose(g_postmix.raw);
            g_postmix.raw = nullptr;
        }
        g_postmix = Postmix{};
    }
    if (stream_) {
        SDL_DestroyAudioStream(stream_);
        stream_ = nullptr;
    }
    block_.clear();
}

unsigned Sink::queued_samples() const {
    if (!stream_)
        return 0;
    const int bytes = SDL_GetAudioStreamQueued(stream_);
    if (bytes <= 0)
        return 0;
    return static_cast<unsigned>(bytes) / 4u;  // 16-bit stereo
}

void Sink::push(std::int16_t left, std::int16_t right) {
    if (!stream_)
        return;
    // DREAM_AUDIO_LEVEL_LOG=1 (testing, dreamcomp): the peak and RMS of what the game sends, per
    // 100 ms of its sound, for the first 60 s, so a silent stretch shows in a log without ears.
    {
        static const bool level_log = std::getenv("DREAM_AUDIO_LEVEL_LOG") != nullptr;
        static unsigned n = 0, chunk = 0;
        static int peak = 0;
        static double sq = 0;
        if (level_log && chunk < 600) {
            const int a = std::max(std::abs(static_cast<int>(left)), std::abs(static_cast<int>(right)));
            peak = std::max(peak, a);
            sq += static_cast<double>(left) * left + static_cast<double>(right) * right;
            if (++n == rate_ / 10) {
                std::fprintf(stderr, "audio level %5.1f s: peak %5d rms %7.1f\n", chunk / 10.0, peak,
                             std::sqrt(sq / (2.0 * n)));
                n = 0;
                peak = 0;
                sq = 0;
                ++chunk;
            }
        }
    }
    if (held_) {
        left_out_ = true;
        return;
    }
    if (rise_) {
        const float g = 1.0f - static_cast<float>(rise_--) / static_cast<float>(kFadeFrames);
        left = static_cast<std::int16_t>(static_cast<float>(left) * g);
        right = static_cast<std::int16_t>(static_cast<float>(right) * g);
    }
    block_.push_back(left);
    block_.push_back(right);
    ++pushed;
    if (block_.size() < kBlockFrames * 2)
        return;
    unsigned queued = queued_samples();
    // Ran dry since the last block (not counting the very first fill): something was audible.
    if (queued == 0 && blocks > 0)
        ++underruns;
    ++depth_hist[queued < 512 ? 0 : queued < 1024 ? 1 : queued < 2048 ? 2 : queued < 4096 ? 3 : 4];
    // Off by default (dreamcomp, 2026-12-20): each top-up is ~70 ms of silence, which the player
    // heard as the sound cutting out for 2-3 frames. DREAM_AUDIO_CUSHION=1 turns it back on.
    static const bool cushion = std::getenv("DREAM_AUDIO_CUSHION") != nullptr;
    if (cushion && queued < low_water && target > queued) {
        const std::vector<std::int16_t> silence(static_cast<std::size_t>(target - queued) * 2, 0);
        SDL_PutAudioStreamData(stream_, silence.data(),
                               static_cast<int>(silence.size() * sizeof(std::int16_t)));
        ++cushions;
        queued = target;
    }
    // Rate control on the queue's average depth, changed at most every 32 blocks (dreamcomp).
    // The queue is sawtooth-shaped (the guest hands over a frame of sound at a time), so judging
    // each block on its own moved the playback ratio nearly every 12 ms, and every change restarts
    // SDL's resampler mid-waveform: heard as a steady crackle. DREAM_AUDIO_OLD_RATE=1 keeps the old
    // per-block control; DREAM_AUDIO_NO_RATE=1 turns rate control off.
    static const bool old_rate = std::getenv("DREAM_AUDIO_OLD_RATE") != nullptr;
    static const bool no_rate = std::getenv("DREAM_AUDIO_NO_RATE") != nullptr;
    queue_avg = blocks == 0 ? static_cast<float>(queued)
                            : queue_avg + (static_cast<float>(queued) - queue_avg) / 32.0f;
    if (rate_control && !no_rate && target > 0 && (old_rate || blocks % 32 == 0)) {
        // Proportional control on the queue error, clamped. Above target: play slightly faster.
        const float depth = old_rate ? static_cast<float>(queued) : queue_avg;
        const float error = (depth - static_cast<float>(target)) / static_cast<float>(target);
        float r = 1.0f + std::clamp(error * max_skew, -max_skew, max_skew);
        if (std::abs(r - ratio) > (old_rate ? 0.0002f : 0.0005f)) {
            SDL_SetAudioStreamFrequencyRatio(stream_, r);
            ratio = r;
            ++ratio_changes;
        }
    }
    // The guest is far ahead of the device: throw this block away rather than let the delay
    // between what is on screen and what is heard grow without limit. Dropping is audible once,
    // whereas a queue that only grows is audible for the rest of the run.
    if (queued > high_water) {
        if (std::getenv("DREAM_AUDIO_TRACE"))
            std::fprintf(stderr, "audio: drop at %llu ms, %u queued\n",
                         static_cast<unsigned long long>(SDL_GetTicks()), queued);
        dropped += kBlockFrames;
        block_.clear();
        return;
    }
    flush();
}

void Sink::flush() {
    if (!stream_ || block_.empty())
        return;
    SDL_PutAudioStreamData(stream_, block_.data(),
                           static_cast<int>(block_.size() * sizeof(std::int16_t)));
    ++blocks;
    for (std::size_t i = 0; i + 1 < block_.size(); i += 2, ++sent_) {
        kept_[sent_ % kKept * 2] = block_[i];
        kept_[sent_ % kKept * 2 + 1] = block_[i + 1];
    }
    block_.clear();
}

void Sink::hold() {
    if (!stream_ || held_)
        return;
    flush();
    held_ = true;
    left_out_ = false;
    hold_from_ = sent_ - std::min<std::uint64_t>(queued_samples(), std::min<std::uint64_t>(sent_, kKept));
    g_fade.silent = false;
    g_fade.to = 0.0f;
    SDL_SetAudioPostmixCallback(SDL_GetAudioStreamDevice(stream_), postmix_cb, nullptr);
}

void Sink::hold_tick() {
    if (!held_ || device_paused_ || !g_fade.silent)
        return;
    SDL_PauseAudioStreamDevice(stream_);
    device_paused_ = true;
}

void Sink::forget() {
    if (!held_)
        return;
    for (int i = 0; i < 30 && !device_paused_ && !g_fade.silent; ++i)
        SDL_Delay(5);  // the device takes its next 43 ms at a time, and the way down needs 30
    left_out_ = true;
}

void Sink::go_on() {
    if (!held_)
        return;
    held_ = false;
    SDL_ClearAudioStream(stream_);
    std::vector<std::int16_t> again;
    if (!left_out_) {
        for (std::uint64_t i = hold_from_; i < sent_; ++i) {
            again.push_back(kept_[i % kKept * 2]);
            again.push_back(kept_[i % kKept * 2 + 1]);
        }
    } else {
        again.assign(static_cast<std::size_t>(target) * 2, 0);
        rise_ = kFadeFrames;
    }
    if (!again.empty())
        SDL_PutAudioStreamData(stream_, again.data(), static_cast<int>(again.size() * sizeof(std::int16_t)));
    if (device_paused_)
        SDL_ResumeAudioStreamDevice(stream_);
    device_paused_ = false;
    g_fade.to = 1.0f;
}

}  // namespace dream::audio
