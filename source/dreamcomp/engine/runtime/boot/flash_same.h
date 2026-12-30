// DREAM_GATE_SAME=FILE with DREAM_GATE_SAME_AT=V[,V...] (dreamcomp, testing): single seconds of a run with extra pictures measured again (flash_check.h), with
// the same memory for both games at their start.
//
// The measure remembers every point's last extremes and every field's. Extra pictures shown a second or more earlier move that memory by a few points, and a second
// in which nothing but the game's own pictures is shown can then come out higher than without extra pictures. Here both games start from one memory, so what is
// still higher was added by the pictures of that second. Seven starting points S = V-75, V-70, ... V-45 (after the first picture at S or later); at each the memory
// of the game's own pictures alone (a) and the one of everything shown (b); from there on one measure sees everything shown and one the game's own pictures alone.
//
// Two lines for each V and S: V, the picture the memory was taken after, a|b, then for the eight figures (the six field sizes, red in the first two; per mille of the
// field, `together`) the highest one shown in the 60 vblanks behind it, the game's own highest there and 30 vblanks farther (a: also in the 30 before), and how many
// points of that very field (where the highest one shown lies) have another side in the two memories (per mille). Then the largest number of such points in any
// field of the six sizes, and "above" with the sizes that lie above by more than kFloor, or "none".
#pragma once
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "flash_check.h"

namespace dream::boot {

class FlashSame {
public:
    static constexpr std::array<unsigned, 8> kFloor = {25, 50, 50, 50, 25, 50, 20, 50};
    static constexpr unsigned kSpan = 60, kAround = 30;

    static std::unique_ptr<FlashSame> from_environment() {
        const char *f = std::getenv("DREAM_GATE_SAME"), *a = std::getenv("DREAM_GATE_SAME_AT");
        if (!f || !*f || !a || !*a) return nullptr;
        return std::unique_ptr<FlashSame>(new FlashSame(f, a));
    }
    ~FlashSame() {
        if (out_) std::fclose(out_);
    }
    // A picture that has reached the window; `shown` has seen it already.
    void picture(const std::uint8_t* px, std::uint32_t w, std::uint32_t h, std::uint64_t vblank, bool between, const FlashCheck& shown) {
        const std::uint32_t v = static_cast<std::uint32_t>(vblank);
        if (!between) {
            before_.push_back({v, eight(own_.picture(px, w, h, vblank))});
            while (before_.size() > 2 * kAround + 2) before_.pop_front();
        }
        for (std::size_t i = 0; i < forks_.size();) {
            Fork& f = *forks_[i];
            for (Side& m : f.side) {
                if (v <= f.from + kSpan) most(m.shown_most, eight(m.shown->picture(px, w, h, vblank)));
                if (!between) most(m.own_most, eight(m.own->picture(px, w, h, vblank)));
            }
            if (v < f.from + kSpan + kAround) { ++i; continue; }
            write(f);
            forks_.erase(forks_.begin() + static_cast<std::ptrdiff_t>(i));
        }
        while (!at_.empty() && v >= at_.front().second) {
            fork(at_.front().first, v, shown);
            at_.pop_front();
        }
    }

private:
    struct One {
        unsigned share = 0, x = 0, y = 0;
    };
    using Eight = std::array<One, 8>;
    struct Side {
        std::unique_ptr<FlashCheck> shown, own;
        Eight shown_most{}, own_most{};
    };
    struct Fork {
        std::uint32_t second = 0, from = 0;
        std::array<Side, 2> side;  // the game's own memory, the memory of everything shown
        std::array<std::vector<int>, 2> other;  // sums of the points with another side (brightness, red), one row and column larger than the grid
    };

    FlashSame(const char* file, const char* at) : out_(std::fopen(file, "w")) {
        for (char* end = nullptr; *at; at = *end == ',' ? end + 1 : end) {
            const std::uint32_t v = static_cast<std::uint32_t>(std::strtoul(at, &end, 10));
            if (end == at) break;
            for (std::uint32_t back = 75; back >= 45; back -= 5)
                if (v > back) at_.push_back({v, v - back});
        }
        std::sort(at_.begin(), at_.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
    }
    static Eight eight(const FlashCheck::Result& r) {
        Eight q{};
        const auto one = [](const FlashCheck::Share& s) { return One{s.share, s.x, s.y}; };
        q[0] = one(r.third.together), q[1] = one(r.near.together), q[6] = one(r.third.red_together), q[7] = one(r.near.red_together);
        for (std::size_t i = 0; i < 4 && i < r.more.size(); ++i) q[2 + i] = one(r.more[i].together);
        return q;
    }
    static void most(Eight& a, const Eight& b) {
        for (std::size_t i = 0; i < a.size(); ++i)
            if (b[i].share > a[i].share) a[i] = b[i];
    }
    void fork(std::uint32_t second, std::uint32_t now, const FlashCheck& shown) {
        auto f = std::make_unique<Fork>();
        f->second = second, f->from = now;
        const FlashCheck* memory[2] = {&own_, &shown};
        for (std::size_t m = 0; m < 2; ++m) f->side[m].shown = std::make_unique<FlashCheck>(*memory[m]), f->side[m].own = std::make_unique<FlashCheck>(*memory[m]);
        for (const auto& [v, q] : before_)
            if (v + kAround >= now) most(f->side[0].own_most, q);
        const std::size_t W = FlashCheck::kW, H = FlashCheck::kH;
        for (int k = 0; k < 2; ++k) {
            auto& q = f->other[static_cast<std::size_t>(k)];
            q.assign((W + 1) * (H + 1), 0);
            for (std::size_t y = 0; y < H; ++y)
                for (std::size_t x = 0, row = 0; x < W; ++x) {
                    row += k ? own_.red_side(y * W + x) != shown.red_side(y * W + x) : own_.side(y * W + x) != shown.side(y * W + x);
                    q[(y + 1) * (W + 1) + x + 1] = q[y * (W + 1) + x + 1] + static_cast<int>(row);
                }
        }
        forks_.push_back(std::move(f));
    }
    // per mille of the field of this size at (x, y)
    unsigned other(const Fork& f, std::size_t s, bool red, std::size_t x, std::size_t y) const {
        const auto [w, h] = own_.field(s);
        const auto& q = f.other[red];
        const std::size_t W = FlashCheck::kW + 1;
        const int n = q[(y + h) * W + x + w] - q[y * W + x + w] - q[(y + h) * W + x] + q[y * W + x];
        return static_cast<unsigned>((static_cast<std::size_t>(n) * 1000 + w * h / 2) / (w * h));
    }
    void write(const Fork& f) {
        if (!out_) return;
        static const char* const name[] = {"third", "17", "22", "25", "29", "32", "red-third", "red-17"};
        const auto place = [](unsigned cent, std::size_t size) {  // the measure names places in whole per cent of the picture; its fields begin at every fourth point
            for (std::size_t p = 0; p < size; p += FlashCheck::kStepXY)
                if (p * 100 / size == cent) return p;
            return std::size_t(0);
        };
        for (std::size_t m = 0; m < 2; ++m) {
            const Side& d = f.side[m];
            std::string over;
            std::fprintf(out_, "%u %u %c", f.second, f.from, m ? 'b' : 'a');
            for (std::size_t i = 0; i < 8; ++i) {
                const One& q = d.shown_most[i];
                const std::size_t s = i < 6 ? i : i - 6;
                std::fprintf(out_, " %u/%u/%u", q.share, d.own_most[i].share, q.share ? other(f, s, i >= 6, place(q.x, FlashCheck::kW), place(q.y, FlashCheck::kH)) : 0);
                if (q.share > d.own_most[i].share + kFloor[i]) over += std::string(" ") + name[i];
            }
            std::fprintf(out_, " anywhere");
            for (std::size_t s = 0; s < 6; ++s) {
                const auto [w, h] = own_.field(s);
                unsigned worst = 0;
                for (std::size_t y = 0; y + h <= FlashCheck::kH; y += FlashCheck::kStepXY)
                    for (std::size_t x = 0; x + w <= FlashCheck::kW; x += FlashCheck::kStepXY) worst = std::max(worst, other(f, s, false, x, y));
                std::fprintf(out_, " %u", worst);
            }
            std::fprintf(out_, " above%s\n", over.empty() ? " none" : over.c_str());
        }
        std::fflush(out_);
    }

    std::FILE* out_;
    std::deque<std::pair<std::uint32_t, std::uint32_t>> at_;  // the second, the starting point
    FlashCheck own_;
    std::deque<std::pair<std::uint32_t, Eight>> before_;  // the game's own figures in the last second
    std::vector<std::unique_ptr<Fork>> forks_;
};

}  // namespace dream::boot
