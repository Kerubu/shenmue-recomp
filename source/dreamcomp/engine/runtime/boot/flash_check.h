// DREAM_GATE_FLASH=FILE (dreamcomp, testing): how much of the picture flashes, by the public definition (WCAG 2.2, "general flash and red flash thresholds").
//
// A change counts when the relative luminance (linear, 0 to 1) of a point goes up or down by 0.10 or more from its last peak or valley and the darker
// side is below 0.80; two opposing changes are a flash. A red change goes to or from a saturated red (R/(R+G+B) of 0.8 or more, linear) and is larger than
// 0.2 in the CIE 1976 u'v' plane; the red must have R-G-B of 0.0625 or more (the older definition's limit), black counts as neutral. Over the limit is
// more than three flashes within one second on more than a quarter of a 10 degree field.
//
// Every picture that reached the window is reduced to 240 x 180 points (means), so patterns finer than 0.25 degree do not count. Two sizes of field:
// a third by a third of the picture (the standard's 341 x 256 of 1024 x 768), and kNear by kNear of it (default 17 %, DREAM_GATE_FLASH_NEAR=NN): a 4:3 picture
// that fills a 70 x 39 cm monitor, seen from 50 cm. Further sizes for other distances: DREAM_GATE_FLASH_FIELDS=NN,NN,... with DREAM_GATE_FLASH_MORE=FILE,
// a line a picture: vblank, then for each size together, flashes a second x 10, x, y, red together. For each size, the worst field at this moment:
//   any       points that had more than three flashes in the last second, whenever each of them changed. Never less than what the definition counts; a
//             pattern that only moves past turns its points too
//   together  the largest area that got brighter as a whole and darker again, more than three times in the last second: points that change the other
//             way at the same time are taken off, so a moving pattern does not count, a blinking thing does
//   at once   the largest area that changed within one picture, either way, seven times or more in the last second (a blinking checkerboard; very fast movement)
// One line a picture: vblank; mean luminance; points gone up and down in this picture; then for each size any, x, y, together, flashes a second x 10, x, y,
// at once; then red any and red together for each size. Shares in per mille (of the field, of the picture for the points), places in per cent of the picture.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

namespace dream::boot {

class FlashCheck {
public:
    static constexpr unsigned kBase = 240, kMost = 320, kH = 180, kTurns = 7, kSecond = 60, kStepXY = 4;
    // Points across: 240 for the 4:3 picture, more for a wider one (320 at 16:9), so that a point is as large on the screen; the fields' sizes are shares of the 4:3 picture's 240 in both.
    static inline unsigned kW = kBase, kPoints = kBase * kH;
    // The picture's shape has changed: true if everything counted in points has to be made anew.
    static bool shape(float aspect) {
        const unsigned w = std::clamp(static_cast<unsigned>(aspect * kH + 0.5f), kBase, kMost);
        if (w == kW) return false;
        kW = w, kPoints = w * kH;
        return true;
    }
    static constexpr float kStep = 0.10f, kBright = 0.80f;
    static constexpr std::array<std::uint16_t, 32> kArea = {10,  20,  30,  40,  50,  75,  100, 125, 150, 175, 200, 225, 250, 275, 300, 325,
                                                            350, 375, 400, 425, 450, 475, 500, 550, 600, 650, 700, 750, 800, 850, 900, 950};

    struct Share {
        unsigned share = 0, x = 0, y = 0, rate = 0;  // per mille of the field, per cent of the picture, flashes a second x 10
    };
    struct Field {
        Share any, together, at_once, red_any, red_together;
    };
    struct Result {
        unsigned light = 0, up = 0, down = 0;  // per mille
        Field third, near;
        std::vector<Field> more;
    };

    // shift: the points and with them the fields lie so many points further to the right and down (a second measurement of the same pictures: how much
    // the figures depend on where the grid happens to lie). Past the edge the last column and row are read again.
    explicit FlashCheck(float shift = 0) : shift_(shift) {
        unsigned near = 17;
        if (const char* e = std::getenv("DREAM_GATE_FLASH_NEAR")) near = std::clamp(std::atoi(e), 5, 100);
        size_.push_back({kBase / 3, kH / 3});
        size_.push_back({std::max(1u, kBase * near / 100), std::max(1u, kH * near / 100)});
        if (const char* e = std::getenv("DREAM_GATE_FLASH_FIELDS"))
            for (char* end = nullptr; *e; e = *end == ',' ? end + 1 : end) {
                const unsigned n = static_cast<unsigned>(std::strtoul(e, &end, 10));
                if (end == e || n < 5 || n > 100) break;
                size_.push_back({kBase * n / 100, kH * n / 100});
            }
        nx_.resize(size_.size()), ny_.resize(size_.size()), level_.resize(size_.size()), once_.resize(size_.size());
        for (std::size_t s = 0; s < size_.size(); ++s) {
            nx_[s] = (kW - size_[s].w) / kStepXY + 1;
            ny_[s] = (kH - size_[s].h) / kStepXY + 1;
            for (auto& g : level_[s]) g.resize(std::size_t(nx_[s]) * ny_[s] * kArea.size());
            for (auto& g : once_[s]) g.resize(std::size_t(nx_[s]) * ny_[s] * kArea.size());
        }
        point_.resize(kW * kH);
        lum_.resize(kW * kH);
        for (auto& c : rgb_) c.resize(kW * kH);
        red_.resize(kW * kH);
        for (auto& v : sum_) v.assign((kW + 1) * (kH + 1), 0);
    }

    // the 240 x 180 means of the last picture
    const std::vector<float>& means() const { return lum_; }
    const std::vector<float>& colour(unsigned k) const { return rgb_[k]; }  // the same in red, green, blue
    // what it remembers, read only (flash_same.h): the way a point's last change went (1 brighter, -1 darker, 0 none yet), the same for red; the points of a field of size s
    int side(std::size_t point) const { return point_[point].dir; }
    int red_side(std::size_t point) const { return red_[point].state; }
    std::pair<std::size_t, std::size_t> field(std::size_t s) const { return {size_[s].w, size_[s].h}; }
    // px: RGB, eight bits each, w x h
    Result picture(const std::uint8_t* px, std::uint32_t w, std::uint32_t h, std::uint64_t vblank) {
        static const std::array<float, 256> linear = [] {
            std::array<float, 256> t{};
            for (int i = 0; i < 256; ++i) {
                const double s = i / 255.0;
                t[static_cast<std::size_t>(i)] = static_cast<float>(s <= 0.04045 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4));
            }
            return t;
        }();
        const std::uint32_t now = static_cast<std::uint32_t>(vblank) + 1;
        const std::uint32_t sx = static_cast<std::uint32_t>(shift_ * static_cast<float>(w) / kW + 0.5f), sy = static_cast<std::uint32_t>(shift_ * static_cast<float>(h) / kH + 0.5f);
        Result r;
        double light = 0;
        unsigned up = 0, down = 0;
        bool red_now = false;
        for (unsigned gy = 0; gy < kH; ++gy) {
            const std::uint32_t y0 = std::min(h * gy / kH + sy, h - 1), y1 = std::min(std::max(y0 + 1, h * (gy + 1) / kH + sy), h);
            std::array<int, kKinds> row{};
            for (unsigned gx = 0; gx < kW; ++gx) {
                const std::uint32_t x0 = std::min(w * gx / kW + sx, w - 1), x1 = std::min(std::max(x0 + 1, w * (gx + 1) / kW + sx), w);
                float R = 0, G = 0, B = 0;
                for (std::uint32_t y = y0; y < y1; ++y) {
                    const std::uint8_t* p = px + (static_cast<std::size_t>(y) * w + x0) * 3;
                    for (std::uint32_t x = x0; x < x1; ++x, p += 3) R += linear[p[0]], G += linear[p[1]], B += linear[p[2]];
                }
                const float n = 1.0f / static_cast<float>((y1 - y0) * (x1 - x0));
                R *= n, G *= n, B *= n;
                const float v = 0.2126f * R + 0.7152f * G + 0.0722f * B;
                light += v;
                lum_[gy * kW + gx] = v;
                rgb_[0][gy * kW + gx] = R, rgb_[1][gy * kW + gx] = G, rgb_[2][gy * kW + gx] = B;
                const int turned = point_[gy * kW + gx].see(v, now), reddened = red_[gy * kW + gx].see(R, G, B, now);
                up += turned > 0;
                down += turned < 0;
                red_now |= reddened != 0;
                const std::array<int, kKinds> add = {point_[gy * kW + gx].t.fast(now), point_[gy * kW + gx].level, turned != 0,
                                                     red_[gy * kW + gx].t.fast(now), red_[gy * kW + gx].level};
                for (unsigned k = 0; k < kKinds; ++k) {
                    row[k] += add[k];
                    sum_[k][(gy + 1) * (kW + 1) + gx + 1] = sum_[k][gy * (kW + 1) + gx + 1] + row[k];
                }
            }
        }
        if (red_now) red_seen_ = now;
        const bool red = red_seen_ && now - red_seen_ <= kSecond;
        r.light = static_cast<unsigned>(light * 1000 / (kW * kH) + 0.5);
        r.up = up * 1000 / (kW * kH);
        r.down = down * 1000 / (kW * kH);
        r.more.resize(size_.size() - 2);
        for (std::size_t s = 0; s < size_.size(); ++s) {
            Field& f = s == 0 ? r.third : s == 1 ? r.near : r.more[s - 2];
            const unsigned ww = size_[s].w, wh = size_[s].h, all = ww * wh;
            std::size_t at = 0;
            for (unsigned j = 0; j < ny_[s]; ++j)
                for (unsigned i = 0; i < nx_[s]; ++i, at += kArea.size()) {
                    const unsigned x = i * kStepXY, y = j * kStepXY;
                    const auto count = [&](unsigned k) {
                        const auto& q = sum_[k];
                        return q[(y + wh) * (kW + 1) + x + ww] - q[y * (kW + 1) + x + ww] - q[(y + wh) * (kW + 1) + x] + q[y * (kW + 1) + x];
                    };
                    const auto best = [&](Share& b, unsigned share, unsigned rate) {
                        if (share > b.share) b = {share, x * 100 / kW, y * 100 / kH, rate};
                    };
                    best(f.any, static_cast<unsigned>(count(kFast)) * 1000 / all, 0);
                    const int level = count(kLevel), once = count(kOnce);
                    for (std::size_t a = 0; a < kArea.size(); ++a) {
                        const int area = std::max(1, static_cast<int>(all * kArea[a] / 1000));
                        Swing& g = level_[s][0][at + a];
                        g.see(level, area, now);
                        if (g.t.fast(now)) best(f.together, kArea[a], g.t.rate());
                        Times& o = once_[s][0][at + a];
                        if (once >= area) o.note(now);
                        if (o.fast(now)) best(f.at_once, kArea[a], o.rate());
                    }
                    if (!red) continue;
                    best(f.red_any, static_cast<unsigned>(count(kRedFast)) * 1000 / all, 0);
                    const int red_level = count(kRedLevel);
                    for (std::size_t a = 0; a < kArea.size(); ++a) {
                        Swing& g = level_[s][1][at + a];
                        g.see(red_level, std::max(1, static_cast<int>(all * kArea[a] / 1000)), now);
                        if (g.t.fast(now)) best(f.red_together, kArea[a], g.t.rate());
                    }
                }
        }
        return r;
    }

    const std::vector<float>& luminance() const { return lum_; }  // of the last picture's points

    static void write(std::FILE* f, std::uint64_t vblank, const Result& r) {
        std::fprintf(f, "%llu %u %u %u", static_cast<unsigned long long>(vblank), r.light, r.up, r.down);
        for (const Field* q : {&r.third, &r.near})
            std::fprintf(f, " %u %u %u %u %u %u %u %u", q->any.share, q->any.x, q->any.y, q->together.share, q->together.rate, q->together.x, q->together.y, q->at_once.share);
        std::fprintf(f, " %u %u %u %u\n", r.third.red_any.share, r.third.red_together.share, r.near.red_any.share, r.near.red_together.share);
        std::fflush(f);
    }

    static void write_more(std::FILE* f, std::uint64_t vblank, const Result& r) {
        std::fprintf(f, "%llu", static_cast<unsigned long long>(vblank));
        for (const Field& q : r.more) std::fprintf(f, " %u %u %u %u %u", q.together.share, q.together.rate, q.together.x, q.together.y, q.red_together.share);
        std::fputc('\n', f);
    }

private:
    enum Kind : unsigned { kFast, kLevel, kOnce, kRedFast, kRedLevel, kKinds };

    struct Times {  // the last seven changes
        std::array<std::uint32_t, kTurns> t{};
        std::uint8_t at = 0;
        void note(std::uint32_t now) {
            t[at] = now;
            at = static_cast<std::uint8_t>((at + 1) % kTurns);
        }
        bool fast(std::uint32_t now) const { return t[at] != 0 && now - t[at] < kSecond; }  // seven within a second: more than three pairs
        unsigned rate() const {  // flashes a second x 10, from the span of the last seven changes (three pairs)
            const std::uint32_t last = t[(at + kTurns - 1) % kTurns], span = last - t[at];
            return span ? 3 * kSecond * 10 / span : 0;
        }
    };
    struct Point {
        float low = 0, high = 0;  // since the last change: only the side it went to is used
        std::int8_t dir = 0, level = 0;
        bool seen = false;
        Times t;
        int see(float v, std::uint32_t now) {
            if (!seen) {
                seen = true;
                low = high = v;
                return 0;
            }
            int d = 0;
            if (dir <= 0) {
                low = std::min(low, v);
                if (v - low >= kStep && low < kBright) d = 1;
            }
            if (dir >= 0) {
                high = std::max(high, v);
                if (high - v >= kStep && v < kBright) d = -1;
            }
            if (d) {
                dir = static_cast<std::int8_t>(d);
                level = static_cast<std::int8_t>(level + d);
                low = high = v;
                t.note(now);
            }
            return d;
        }
    };
    struct Red {
        float u = 0, v = 0;       // the colour the next one is compared with: the reddest of a red spell, the least red of another
        std::int8_t state = 0, level = 0;  // 1 red, -1 not
        Times t;
        static float from_red(float a, float b) { return std::hypot(a - 0.4507f, b - 0.5229f); }
        int see(float R, float G, float B, std::uint32_t now) {
            const float X = 0.4124f * R + 0.3576f * G + 0.1805f * B, Y = 0.2126f * R + 0.7152f * G + 0.0722f * B, Z = 0.0193f * R + 0.1192f * G + 0.9505f * B;
            const float d = X + 15 * Y + 3 * Z, cu = d < 0.01f ? 0.1978f : 4 * X / d, cv = d < 0.01f ? 0.4683f : 9 * Y / d;
            const bool is_red = R >= 0.8f * (R + G + B) && R - G - B >= 0.0625f;
            if (state == 0) {
                state = is_red ? 1 : -1;
                u = cu, v = cv;
                return 0;
            }
            if (is_red == (state > 0)) {
                if ((from_red(cu, cv) < from_red(u, v)) == is_red) u = cu, v = cv;
                return 0;
            }
            if (std::hypot(cu - u, cv - v) <= 0.2f) return 0;
            state = is_red ? 1 : -1;
            level = static_cast<std::int8_t>(level + state);
            u = cu, v = cv;
            t.note(now);
            return state;
        }
    };
    struct Swing {  // the number of a field's points that stand on their bright side, followed from peak to valley
        int edge = 0;
        std::int8_t dir = 0;
        Times t;
        void see(int level, int area, std::uint32_t now) {
            if (dir > 0 ? level > edge : dir < 0 && level < edge) {
                edge = level;
                return;
            }
            const int d = level - edge;
            if (dir <= 0 && d >= area) dir = 1;
            else if (dir >= 0 && -d >= area) dir = -1;
            else return;
            edge = level;
            t.note(now);
        }
    };
    struct Size {
        unsigned w = 0, h = 0;
    };
    std::vector<Size> size_;
    std::vector<unsigned> nx_, ny_;
    std::vector<Point> point_;
    std::vector<Red> red_;
    std::array<std::vector<int>, kKinds> sum_;
    std::vector<std::array<std::vector<Swing>, 2>> level_;  // [size][general, red], the areas of a field side by side
    std::vector<std::array<std::vector<Times>, 1>> once_;
    std::uint32_t red_seen_ = 0;
    std::vector<float> lum_;
    std::array<std::vector<float>, 3> rgb_;
    float shift_ = 0;
};

}  // namespace dream::boot
