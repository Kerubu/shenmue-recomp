// What the debug keys show over the game (dreamcomp, 2026-12-27): the frame rate (F10), the controller as the game gets it (F5) and short messages. One layer of
// 640 x 480 of its own, which is only there when a port has switched the debug keys on. This is only the drawing and its timing, so that both can be tested on their
// own; the launcher hands the layer to the graphics card.
//
// Nothing here may flash. Everything stands on a dark ground that is not seen through. What follows the buttons, the triggers and the stick lies between two greys
// whose luminance differs by less than a tenth (0x3F: 0.050, 0x69: 0.141), which WCAG 2.2 (2.3.1) does not count as a change at all. The numbers change at most four
// times a second, the frame rate twice. A display goes on or off at most every 0.4 s. Nothing moves or blinks. A message and the sign (a line that stands for as long as
// something is switched on) come and go softly, in a quarter of a second, and another text comes only when nothing of the last one is to be seen any more.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "dream/render/overlay.h"

namespace dream::boot {

class Displays {
public:
    using Time = std::chrono::steady_clock::time_point;
    static constexpr unsigned kWidth = 640, kHeight = 480;
    static constexpr std::chrono::milliseconds kApart{400}, kNumbersApart{250}, kRateApart{500};

    // Player 1's controller as the game reads it: Maple's bits, 0 = pressed.
    struct Pad {
        std::uint16_t buttons = 0xFFFF;
        std::uint8_t left = 0, right = 0, x = 0x80, y = 0x80;
        bool operator==(const Pad& o) const { return buttons == o.buttons && left == o.left && right == o.right && x == o.x && y == o.y; }
    };

    // The keys. Pressed twice within kApart it is as if they had not been pressed.
    void rate_key() { rate_.wanted = !rate_.wanted; }
    void pad_key() { pad_.wanted = !pad_.wanted; }

    // Once for every vblank whose picture went to the window: `id` is another number for every new picture, `guest` the console's own time in seconds. Not while the
    // game is held: then the numbers stay as they are.
    void picture(std::uint64_t id, double guest, Time now) {
        if (began_ == Time{}) {
            began_ = now, guest_ = guest, last_ = id, fresh_ = 0;
            return;
        }
        if (id != last_) ++fresh_, last_ = id;
        const double t = std::chrono::duration<double>(now - began_).count();
        if (now - began_ < kRateApart) return;
        // Over the last second or so: this half of it and the one before.
        const Half h{t, guest - guest_, fresh_};
        const double all = h.seconds + before_.seconds;
        fps_ = static_cast<int>((h.fresh + before_.fresh) / all + 0.5);
        speed_ = static_cast<int>((h.guest + before_.guest) / all * 100.0 + 0.5);
        before_ = h;
        began_ = now, guest_ = guest, fresh_ = 0;
    }
    // How much of the sound was lost so far, any number that grows with it: the frame rate's line says for ten seconds after each piece that the sound skips.
    void sound(std::uint64_t lost, Time now) {
        if (lost != std::exchange(sound_lost_, lost)) sound_until_ = now + std::chrono::seconds(10);
        sound_skips_ = now < sound_until_;
    }
    // The measuring begins again: after a hold, after the game went on from another place. The numbers stay until there are new ones.
    void afresh() {
        began_ = Time{};
        before_ = {};
    }

    void pad(const Pad& p) { state_ = p; }

    // One to three lines (capitals, digits and ! % ( ) + , - . / : < = > only), for about three seconds.
    void say(std::vector<std::string> lines) {
        next_ = std::move(lines);
        waits_ = !next_.empty();
    }

    // One line in the top left corner that stands for as long as something is switched on which must not be forgotten; empty: away with it.
    void sign(const std::string& line) { sign_next_ = line; }

    // The layer as it has to be now, or null while nothing is up. `changed`: it is another one than at the last call.
    const std::uint32_t* layer(Time now, bool& changed) {
        changed = false;
        rate_.tick(now);
        pad_.tick(now);
        sign_tick(now);
        message_tick(now);
        if (!(numbers_ == state_) && now - numbers_at_ >= kNumbersApart) numbers_ = state_, numbers_at_ = now;
        if (!rate_.on && !pad_.on && message_.empty() && sign_share() == 0) {
            drawn_.clear();
            return nullptr;
        }
        const std::string wanted = signature();
        if (wanted != drawn_) {
            drawn_ = wanted;
            px_.assign(std::size_t{kWidth} * kHeight, 0u);
            draw(px_.data());
            changed = true;
        }
        return px_.data();
    }

    bool rate_on() const { return rate_.on; }
    bool pad_on() const { return pad_.on; }
    int down() const { return sign_share() > 0 ? 64 : rate_.on ? 32 : 0; }  // how much lower the marks of the pause keys and the messages stand while the frame rate or the sign is up
    int fps() const { return fps_; }
    int speed() const { return speed_; }

private:
    struct Switch {
        bool wanted = false, on = false;
        Time changed{};
        void tick(Time now) {
            if (wanted != on && now - changed >= kApart) on = wanted, changed = now;
        }
    };
    struct Half {
        double seconds = 0, guest = 0;
        unsigned fresh = 0;
    };

    static constexpr std::uint32_t kGround = 0xFF101010u, kRest = 0xFF3F3F3Fu, kLit = 0xFF696969u, kText = 0xFFA0A0A0u;  // four greys

    std::string rate_line() const {
        char b[48];
        if (fps_ < 0) return "--- FPS  SPEED ---%";
        std::snprintf(b, sizeof b, "%3d FPS  SPEED %3d%%%s", std::min(fps_, 999), std::clamp(speed_, 0, 999), sound_skips_ ? "  SOUND SKIPS" : "");
        return b;
    }
    std::string numbers_line() const {
        char b[48];
        std::snprintf(b, sizeof b, "X%+04d Y%+04d L%03u R%03u", numbers_.x - 128, numbers_.y - 128, unsigned{numbers_.left}, unsigned{numbers_.right});
        return b;
    }
    // Where things stand in the controller's box, in pixels: a movement too small to be seen draws nothing anew.
    int dot(std::uint8_t v) const { return v * 34 / 255; }
    int bar(std::uint8_t v) const { return v * 29 / 255; }
    std::string signature() const {
        std::string s;
        if (rate_.on) s += "R" + rate_line();
        if (pad_.on) {
            char b[64];
            std::snprintf(b, sizeof b, "P%04x %d %d %d %d ", unsigned{state_.buttons}, dot(state_.x), dot(state_.y), bar(state_.left), bar(state_.right));
            s += b + numbers_line();
        }
        if (sign_share() > 0) s += "S" + std::to_string(sign_share()) + sign_;
        if (message_share() > 0) s += "M" + std::to_string(message_share());
        for (const std::string& l : message_) s += "\n" + l;
        return s;
    }

    static constexpr double kSoft = 0.25;  // seconds from nothing to all of it, and back
    static double soft_step(Time now, Time& last) {  // how much of that has gone by since the last call: nothing at the first one, and a picture that comes late makes no jump
        const double t = last == Time{} ? 0.0 : std::min(std::chrono::duration<double>(now - last).count(), 0.05) / kSoft;
        last = now;
        return t;
    }
    // The sign's place is always the same one, below the frame rate's. A message that stands there goes first.
    static constexpr int kSignY = 40, kSignHeight = 22;
    int sign_share() const { return static_cast<int>(sign_level_ * 255.0 + 0.5); }  // of 255
    void sign_tick(Time now) {
        const double t = soft_step(now, sign_at_);
        const bool room = sign_level_ > 0.0 || message_.empty() || message_y_ >= kSignY + kSignHeight;
        if (!sign_next_.empty() && !room) until_ = std::min(until_, now);
        if (sign_level_ <= 0.0 && room) sign_ = sign_next_;
        const bool up = room && !sign_.empty() && sign_ == sign_next_;
        sign_level_ = std::clamp(sign_level_ + (up ? t : -t), 0.0, 1.0);
    }
    int message_share() const { return static_cast<int>(message_level_ * 255.0 + 0.5); }
    void message_tick(Time now) {
        const double t = soft_step(now, message_at_);
        if (waits_ && (next_ == message_ || message_level_ <= 0.0)) {
            if (next_ != message_) message_ = next_, message_y_ = 48 + down();
            until_ = now + std::chrono::milliseconds(1750 + 750 * static_cast<int>(message_.size()));
            waits_ = false;
        }
        const bool up = !waits_ && !message_.empty() && now < until_;
        message_level_ = std::clamp(message_level_ + (up ? t : -t), 0.0, 1.0);
        if (!up && !waits_ && message_level_ <= 0.0) message_.clear();
    }

    static void rect(std::uint32_t* px, int x, int y, int w, int h, std::uint32_t colour) {
        if (w > 0 && h > 0) dream::render::fill_rect(px, kWidth, kWidth, kHeight, x, y, w, h, colour);
    }
    static void text(std::uint32_t* px, int x, int y, const std::string& s, unsigned scale, std::uint32_t colour) {
        dream::render::TextStyle style;
        style.fg = colour;
        style.bg = 0;
        style.scale = scale;
        dream::render::draw_text(px, kWidth, kWidth, kHeight, x, y, s, style);
    }
    // The layer is laid over the picture with its colours times the share already: a part of it that is only partly there.
    static void soft(std::uint32_t* px, int x0, int y0, int w, int h, int share) {
        for (int y = std::max(y0, 0); share < 255 && y < std::min(y0 + h, static_cast<int>(kHeight)); ++y)
            for (int x = std::max(x0, 0); x < std::min(x0 + w, static_cast<int>(kWidth)); ++x) {
                std::uint32_t& p = px[static_cast<std::size_t>(y) * kWidth + static_cast<std::size_t>(x)];
                std::uint32_t q = 0;
                for (unsigned c = 0; c < 32; c += 8) q |= ((p >> c & 255u) * static_cast<unsigned>(share) / 255u) << c;
                p = q;
            }
    }
    void draw(std::uint32_t* px) const {
        if (rate_.on) {
            const std::string s = rate_line();
            rect(px, 8, 8, static_cast<int>(dream::render::text_width(s, 2)) + 6, 22, kGround);
            text(px, 12, 12, s, 2, kText);
        }
        if (const int share = sign_share(); share > 0) {
            const int w = static_cast<int>(dream::render::text_width(sign_, 2)) + 6;
            rect(px, 8, kSignY, w, kSignHeight, kGround);
            text(px, 12, kSignY + 4, sign_, 2, kText);
            soft(px, 8, kSignY, w, kSignHeight, share);
        }
        if (pad_.on) draw_pad(px, static_cast<int>(kWidth) - 8 - 146, 8);
        if (const int share = message_share(); share > 0 && !message_.empty()) {
            unsigned w = 0;
            for (const std::string& l : message_) w = std::max(w, dream::render::text_width(l, 2));
            const int wide = static_cast<int>(w) + 6, high = static_cast<int>(message_.size()) * 18 + 4;
            rect(px, 8, message_y_, wide, high, kGround);
            for (std::size_t i = 0; i < message_.size(); ++i) text(px, 12, message_y_ + 4 + static_cast<int>(i) * 18, message_[i], 2, kText);
            soft(px, 8, message_y_, wide, high, share);
        }
    }
    void draw_pad(std::uint32_t* px, int x0, int y0) const {
        rect(px, x0, y0, 146, 64, kGround);
        rect(px, x0 + 6, y0 + 6, 40, 40, kRest);
        rect(px, x0 + 6 + dot(state_.x), y0 + 6 + dot(state_.y), 6, 6, kLit);
        rect(px, x0 + 54, y0 + 5, 29, 4, kRest);
        rect(px, x0 + 54, y0 + 5, bar(state_.left), 4, kLit);
        rect(px, x0 + 108, y0 + 5, 29, 4, kRest);
        rect(px, x0 + 108, y0 + 5, bar(state_.right), 4, kLit);
        struct Key {
            std::uint16_t bit;
            int x, y;
            const char* name;
        };
        static constexpr Key kKeys[] = {{0x0010, 64, 12, ""}, {0x0040, 54, 22, ""}, {0x0080, 74, 22, ""}, {0x0020, 64, 32, ""}, {0x0008, 91, 32, "S"},
                                        {0x0200, 118, 12, "Y"}, {0x0400, 108, 22, "X"}, {0x0002, 128, 22, "B"}, {0x0004, 118, 32, "A"}};
        for (const Key& k : kKeys) {
            rect(px, x0 + k.x, y0 + k.y, 9, 9, state_.buttons & k.bit ? kRest : kLit);
            if (*k.name) text(px, x0 + k.x + 2, y0 + k.y + 1, k.name, 1, kGround);
        }
        text(px, x0 + 8, y0 + 52, numbers_line(), 1, kText);
    }

    Switch rate_, pad_;
    Time began_{};
    double guest_ = 0;
    std::uint64_t last_ = 0;
    unsigned fresh_ = 0;
    Half before_;
    int fps_ = -1, speed_ = 0;
    std::uint64_t sound_lost_ = 0;
    Time sound_until_{};
    bool sound_skips_ = false;
    Pad state_, numbers_;
    Time numbers_at_{};
    std::vector<std::string> message_, next_;
    std::string sign_, sign_next_;  // the one that is to be seen, the one that is wanted
    double sign_level_ = 0.0, message_level_ = 0.0;
    Time sign_at_{}, message_at_{};
    bool waits_ = false;
    Time until_{};
    int message_y_ = 48;
    std::string drawn_;
    std::vector<std::uint32_t> px_;
};

}  // namespace dream::boot
