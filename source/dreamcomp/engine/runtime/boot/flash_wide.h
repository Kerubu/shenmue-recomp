// DREAM_GATE_WIDE=FILE (testing; dreamcomp, 2026-12-26): what flash_check.h calls "together" and "red together", for fields of many sizes at once, in steps
// fine enough to tell "more than a quarter" from "a quarter", and for two records of the same run: the game's own pictures alone, which is what the game shows
// without extra pictures, and everything shown. So a run is held against the game at 30 without a second one, at every distance from the screen.
// DREAM_GATE_WIDE_SIZES=NN,NN,... fields in per cent of the picture's sides, 33 = a third by a third (default: from 17 to 60).
// DREAM_GATE_WIDE_STEPS=check: the steps of flash_check.h, to hold the two measures against each other (they have to agree in every picture).
// A line for every vblank and size where one of the four values is above 0: vblank, size, brightness of the own pictures, of everything shown, red of the
// own pictures, of everything shown; per mille of the field, the largest area that got brighter as a whole and darker again more than three times in the
// last second. 251 stands for "more than a quarter".
// It works on a thread of its own, in order, so that a run at normal speed keeps its pace (DREAM_GATE_WIDE_THREAD=0: on the caller's).
#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "flash_check.h"
#include "flash_net.h"

namespace dream::boot {

class FlashWide {
public:
    static inline const unsigned& kW = FlashCheck::kW;
    static constexpr unsigned kBase = FlashCheck::kBase, kH = FlashCheck::kH, kStepXY = FlashCheck::kStepXY, kAreas = 32;
    static std::unique_ptr<FlashWide> from_environment() {
        const char* f = std::getenv("DREAM_GATE_WIDE");
        std::FILE* out = f && *f ? std::fopen(f, "w") : nullptr;
        if (!out) return nullptr;
        std::vector<unsigned> sizes;
        if (const char* e = std::getenv("DREAM_GATE_WIDE_SIZES"))
            for (char* end = nullptr; *e; e = *end == ',' ? end + 1 : end) {
                const unsigned n = static_cast<unsigned>(std::strtoul(e, &end, 10));
                if (end == e || n < 5 || n > 100) break;
                sizes.push_back(n);
            }
        if (sizes.empty()) sizes = {17, 18, 21, 22, 25, 26, 27, 28, 29, 30, 32, 33, 36, 39, 40, 45, 51, 60};
        const char* s = std::getenv("DREAM_GATE_WIDE_STEPS");
        return std::make_unique<FlashWide>(out, sizes, s && !std::strcmp(s, "check"));
    }
    FlashWide(std::FILE* out, const std::vector<unsigned>& sizes, bool check) : out_(out) {
        static constexpr std::array<std::uint16_t, kAreas> fine = {10,  20,  30,  40,  50,  75,  100, 125, 150, 175, 200, 210, 220, 230, 240, 251,
                                                                   255, 260, 265, 270, 275, 280, 290, 300, 325, 350, 375, 400, 450, 500, 550, 600};
        areas_ = check ? FlashCheck::kArea : fine;
        for (const unsigned n : sizes) {
            Size z;
            z.share = n, z.w = n == 33 ? kBase / 3 : kBase * n / 100, z.h = n == 33 ? kH / 3 : kH * n / 100;
            for (unsigned a = 0; a < kAreas; ++a)  // 25.1 % and the like: the next whole point above, so that a quarter itself is not "more than a quarter"
                z.area[a] = std::max(1, static_cast<int>((z.w * z.h * areas_[a] + (areas_[a] % 5 ? 999 : 0)) / 1000));
            size_.push_back(z);
        }
        anew(), running = this;
        if (const char* t = std::getenv("DREAM_GATE_WIDE_THREAD"); !t || std::strcmp(t, "0")) aside_ = std::thread([this] { work(); });
    }
    // A change of the picture's shape: drain() before FlashCheck::shape(), so that every picture handed over is measured with the points it has; anew() after it. What was known of the last second is lost with it.
    static inline FlashWide* running = nullptr;
    void drain() {
        if (!aside_.joinable()) return;
        std::unique_lock g(lock_);
        less_.wait(g, [this] { return items_.empty() && !busy_; });
    }
    void anew() {
        for (Size& z : size_) z.nx = (kW - z.w) / kStepXY + 1, z.ny = (kH - z.h) / kStepXY + 1;
        for (auto& r : record_) {
            r.seen = false;
            for (auto& p : r.part) {
                p.side.assign(std::size_t{kW} * kH, 0), p.fields.clear(), p.until.clear();
                for (const Size& z : size_) p.fields.emplace_back(std::size_t{z.nx} * z.ny), p.until.push_back({});
            }
        }
    }
    ~FlashWide() {
        running = nullptr;
        if (aside_.joinable()) {
            { const std::lock_guard g(lock_); end_ = true; }
            more_.notify_one(), aside_.join();
        }
        std::fclose(out_);
    }
    FlashWide(const FlashWide&) = delete;
    FlashWide& operator=(const FlashWide&) = delete;

    // The picture that `check` has just looked at.
    void picture(const FlashCheck& check, bool extra, std::uint64_t vblank) {
        Item i;
        i.small.light = check.means(), i.small.r = check.colour(0), i.small.g = check.colour(1), i.small.b = check.colour(2);
        i.extra = extra, i.v = static_cast<std::uint32_t>(vblank);
        if (!aside_.joinable()) return take(i);
        std::unique_lock g(lock_);
        less_.wait(g, [this] { return items_.size() < 600; });  // about 700 KB each
        items_.push_back(std::move(i));
        g.unlock(), more_.notify_one();
    }

private:
    struct Item { FlashNet::Small small; bool extra = false; std::uint32_t v = 0; };
    void take(Item& i) {
        for (; seen_ && at_ < i.v; ++at_) write(at_);
        at_ = i.v, seen_ = true;
        std::swap(small_, i.small);
        if (!i.extra) see(record_[0], i.v + 1);
        see(record_[1], i.v + 1);
    }
    void work() {
        for (std::unique_lock g(lock_);;) {
            more_.wait(g, [this] { return end_ || !items_.empty(); });
            if (items_.empty()) return;  // everything handed over is done
            Item i = std::move(items_.front());
            items_.pop_front(), busy_ = true;
            g.unlock(), less_.notify_one(), take(i), g.lock();
            if (busy_ = false; items_.empty()) less_.notify_all();  // drain()
        }
    }
    struct Size { unsigned share = 0, w = 0, h = 0, nx = 0, ny = 0; std::array<std::int32_t, kAreas> area{}; };
    struct Field {  // a field's level (points on their bright or red side), and for each area its last extreme, the way it went, its turns in the last 64 vblanks
        int level = 0;
        std::array<std::int32_t, kAreas> edge{}, dir{};
        std::array<std::uint64_t, kAreas> mask{};
        std::array<std::uint32_t, kAreas> last{};
    };
    struct Part {
        std::vector<int> side;
        std::vector<std::vector<Field>> fields;                       // for each size
        std::vector<std::array<std::uint32_t, kAreas>> until;         // the last vblank + 1 at which an area flashes somewhere
    };
    struct Record {
        bool seen = false;
        std::vector<float> low, high, way, u, v, state;
        std::array<Part, 2> part;  // brightness, red
    };
    void see(Record& r, std::uint32_t now) {
        if (!r.seen) {
            r.seen = true, r.low = r.high = small_.light;
            for (auto* q : {&r.way, &r.u, &r.v, &r.state}) q->assign(std::size_t{kW} * kH, 0.0f);
        } else {
            FlashNet::light_step(small_.light.data(), r.low.data(), r.high.data(), r.way.data(), r.part[0].side.data());
        }
        FlashNet::red_step(small_, r.u.data(), r.v.data(), r.state.data(), r.part[1].side.data());
        for (Part& p : r.part) {
            FlashNet::fill(sum_, p.side);
            for (std::size_t s = 0; s < size_.size(); ++s) fields(size_[s], p.fields[s], p.until[s], now);
        }
    }
    void fields(const Size& z, std::vector<Field>& all, std::array<std::uint32_t, kAreas>& until, std::uint32_t now) {
        const std::size_t S = kW + 1;
        std::size_t f = 0;
        for (unsigned fy = 0; fy < z.ny; ++fy)
            for (unsigned fx = 0; fx < z.nx; ++fx, ++f) {
                const std::size_t x = fx * kStepXY, y = fy * kStepXY;
                const int l = sum_[(y + z.h) * S + x + z.w] - sum_[y * S + x + z.w] - sum_[(y + z.h) * S + x] + sum_[y * S + x];
                Field& q = all[f];
                if (l == q.level) continue;
                q.level = l;
                std::array<std::int32_t, kAreas> t;
                std::int32_t any = 0;
                for (unsigned a = 0; a < kAreas; ++a) {
                    const std::int32_t d = l - q.edge[a], w = q.dir[a];
                    const bool on = (w > 0 & d > 0) | (w < 0 & d < 0), up = (w <= 0) & (d >= z.area[a]), dn = (w >= 0) & (-d >= z.area[a]);
                    t[a] = up ? 1 : dn ? -1 : 0;
                    q.dir[a] = (up | dn) ? t[a] : w;
                    q.edge[a] = (on | up | dn) ? l : q.edge[a];
                    any |= t[a];
                }
                if (!any) continue;
                for (unsigned a = 0; a < kAreas; ++a) {
                    if (!t[a]) continue;
                    const std::uint32_t by = now - q.last[a];
                    std::uint64_t m = (q.last[a] && by < 64 ? q.mask[a] << by : 0) | 1;
                    q.mask[a] = m, q.last[a] = now;
                    for (unsigned i = 1; i < FlashCheck::kTurns && m; ++i) m &= m - 1;  // the seventh youngest turn
                    if (const unsigned ago = m ? static_cast<unsigned>(std::countr_zero(m)) : 64u; ago < FlashCheck::kSecond) until[a] = std::max(until[a], now - ago + FlashCheck::kSecond - 1);
                }
            }
    }
    void write(std::uint32_t v) {
        for (std::size_t s = 0; s < size_.size(); ++s) {
            std::array<unsigned, 4> q{};
            for (unsigned k = 0; k < 2; ++k)
                for (unsigned r = 0; r < 2; ++r)
                    for (unsigned a = kAreas; a-- > 0;)
                        if (record_[r].part[k].until[s][a] >= v + 1) { q[k * 2 + r] = areas_[a]; break; }
            if (q[0] | q[1] | q[2] | q[3]) std::fprintf(out_, "%u %u %u %u %u %u\n", v, size_[s].share, q[0], q[1], q[2], q[3]);
        }
    }

    std::FILE* out_;
    std::array<std::uint16_t, kAreas> areas_{};
    std::vector<Size> size_;
    std::array<Record, 2> record_;  // the game's own pictures, everything shown
    FlashNet::Small small_;
    std::vector<int> sum_;
    std::uint32_t at_ = 0;
    bool seen_ = false, busy_ = false;

    std::mutex lock_;
    std::condition_variable more_, less_;  // a picture has come, there is room for one
    std::deque<Item> items_;
    bool end_ = false;
    std::thread aside_;
};

}  // namespace dream::boot
