// dreamcomp: two keys for looking closely at a picture. F6 holds the game and lets it go on; F7, while it is held, shows one picture more.
// Off unless a port switches them on (host_controls().set_pause_keys). This is only the decision when to hold and when to go on, so that it can be
// tested on its own; the launcher does the holding.
//
// The game is held between two of its vblanks. No cycle of the guest passes meanwhile, so its clock and timers, its memory, the recording of the
// presses and its sound stay exactly where they are: a run with holds in it is the same run as one without.
//
// Whatever is pressed, and however quickly, nothing changes sooner than kApart after the last change that the keys made: five changes a second are at most
// two and a half flashes a second, less than the three that WCAG 2.2 (2.3.1) allows, also when every picture alternates between bright and dark.
// While the game runs its pictures come at its own pace, never faster.
#pragma once
#include <chrono>

namespace dream::boot {

class PauseKeys {
public:
    using Time = std::chrono::steady_clock::time_point;
    static constexpr std::chrono::milliseconds kApart{200};
    static constexpr std::chrono::milliseconds kMarkAfter{300};  // the mark comes when the hold has lasted this long, so that quick presses do not make it blink
    static constexpr unsigned kMostVblanks = 30;                 // a step that finds no new picture (a loading time) ends after half a second

    // The keys. `repeat`: the keyboard sends it again because the key is held down.
    void pause_key(bool repeat) {
        if (!repeat)
            wish_ = !wish_;
        if (!wish_)
            step_ = false;
    }
    void step_key(bool repeat) {
        if (!wish_ || step_)
            return;
        step_ = true;
        from_repeat_ = repeat;
    }
    void step_key_up() {  // a key let go shows no further picture
        if (from_repeat_)
            step_ = false;
    }
    void off() { wish_ = step_ = stepping_ = false; }  // the port's setting was switched off

    // Once a vblank, after its picture went to the window. `fresh`: that was a new picture. `free`: nothing has to be finished first (the memory
    // card is not being written). True: the game is held here.
    bool vblank(Time now, bool fresh, bool free) {
        if (stepping_) {
            ++vblanks_;
            if (!wish_) {  // F6 while the step ran: it goes on for good
                stepping_ = held_ = false;
                last_ = now;
                return false;
            }
            if ((!fresh && vblanks_ < kMostVblanks) || !free)
                return false;
            stepping_ = false;
            last_ = now;
            return true;
        }
        if (!wish_ || !free || now - last_ < kApart)
            return false;
        held_ = true;
        last_ = since_ = now;
        return true;
    }

    // Asked again and again while the game is held. True: it goes on, for one picture (stepping()) or for good.
    bool go_on(Time now) {
        if (now - last_ < kApart)
            return false;
        if (!wish_) {
            held_ = false;
            last_ = now;
            return true;
        }
        if (!step_)
            return false;
        step_ = false;
        stepping_ = true;
        vblanks_ = 0;
        return true;
    }

    bool held() const { return held_; }          // from the first hold until the game goes on for good, steps included
    bool stepping() const { return stepping_; }  // one picture is being looked for
    bool waiting() const { return wish_ && !held_; }  // asked for, but something has to be finished first
    bool mark(Time now) const { return held_ && now - since_ >= kMarkAfter; }

private:
    bool wish_ = false, held_ = false, step_ = false, from_repeat_ = false, stepping_ = false;
    unsigned vblanks_ = 0;
    Time last_{}, since_{};
};

}  // namespace dream::boot
