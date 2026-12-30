// A stretch in which the game only waits for the pace of a device (dreamcomp): a memory card that takes one piece of a file per picture, for
// example. While it is on, the launcher does not wait for real time: the game takes exactly the steps it takes otherwise, only sooner. The picture
// that is on the screen stays there. The sound hardware keeps real time all the while: it makes as much as is played, so a song goes on where it
// is and nothing jumps when the wait is over (sound_extra_cycles below, set at every vblank by SoundPace in boot_main.cpp).
#pragma once

#include <cstdint>
#include <functional>

namespace dream::host {

// `set` is given by the launcher once its window is open; empty otherwise (headless), so callers check before calling. Game thread, from a vblank on.
// `on`: such a stretch runs. It begins a vblank or two after it was asked for, once the window shows a picture of the game's own.
struct FastWait {
    std::function<void(bool on)> set;
    bool on = false;
    bool whole_sound = false;  // the sound hardware keeps step with the game in it (the game starts its sound anew: orders to it must not get lost); it makes far more than can be played, so none of it is played
};

inline FastWait& fast_wait() {
    static FastWait f;
    return f;
}

// So many cycles of the main processor more than usual lie between two samples of the sound hardware: 0, except while a fast wait is on. Game thread.
inline std::uint64_t& sound_extra_cycles() {
    static std::uint64_t n = 0;
    return n;
}

}  // namespace dream::host
