// DREAM_GATE_BETWEEN=FILE (dreamcomp, testing): what an in-between picture shows that neither of the two pictures around it shows.
//
// Every picture is there as 240 x 180 points of relative luminance (flash_check.h). A point of the in-between picture is outside when it is brighter than both
// neighbours, or darker than both, by the 0.10 that counts as a change there (darker side below 0.80). Such a point is one more change than the game at 30
// has. Two things can make it:
//   something that moves    a shift d exists, at most kFar points long, with before(p - d) = in between(p) = after(p + d): what is seen here stood on one side
//                           before and stands on the other side afterwards. A game that draws 60 pictures a second shows the same. Compared are 3 x 3 points
//                           around p, or as many more (up to 13 x 13) as it takes to have something in them that can be recognised; where everything around p
//                           is evenly lit nothing can be, and the point counts as not explained.
//   anything else           no such shift. `even`: the place is evenly lit in both neighbours (5 x 5 points within 0.05) and only the in-between picture differs.
// In a picture with more than kMostLooked points outside only every so many of them is looked at, and stands for the others.
// One line for each in-between picture: its vblank; points outside, brighter, darker, not explained by movement, of these even (all in 1/10,000 of the picture);
// then for a third of the picture and for 17 % of it the field with the most points outside (1/1000 of the field, place in per cent), and the same for the points
// not explained by movement; then the box around the largest connected piece that movement does not explain (points, per cent of the picture) and its mean excess.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "flash_check.h"

namespace dream::boot {

class BetweenCheck {
public:
    struct Width { operator int() const { return static_cast<int>(FlashCheck::kW); } };  // the picture's shape decides (FlashCheck::shape)
    static constexpr Width kW{};
    static constexpr int kBase = static_cast<int>(FlashCheck::kBase), kH = static_cast<int>(FlashCheck::kH), kFar = 14, kMostLooked = 1500;

    void picture(std::FILE* f, const std::vector<float>& now, bool extra, std::uint64_t vblank) {
        if (extra) {
            if (have_a_) h_ = now, h_at_ = vblank, have_h_ = true;
            return;
        }
        if (have_h_ && vblank <= h_at_ + 2) judge(f, now);
        have_h_ = false;
        a_ = now;
        have_a_ = true;
    }

    // For the test: 0 inside, 1 outside and movement explains it, 2 outside and nothing does, 3 the same on an evenly lit place.
    const std::vector<std::uint8_t>& kinds() const { return kind_; }
    void judge(std::FILE* f, const std::vector<float>& b) {
        kind_.assign(static_cast<std::size_t>(kW) * kH, 0);
        unsigned out = 0, up = 0, bad = 0, even = 0;
        std::vector<std::size_t> found;
        for (std::size_t i = 0; i < kind_.size(); ++i) {
            const float lo = std::min(a_[i], b[i]), hi = std::max(a_[i], b[i]), v = h_[i];
            const bool above = v - hi >= FlashCheck::kStep && hi < FlashCheck::kBright, below = lo - v >= FlashCheck::kStep && v < FlashCheck::kBright;
            if (!above && !below) continue;
            up += above;
            found.push_back(i);
        }
        out = static_cast<unsigned>(found.size());
        const std::size_t each = found.size() / kMostLooked + 1;
        for (std::size_t k = 0; k < found.size(); k += each) {
            const int x = static_cast<int>(found[k] % kW), y = static_cast<int>(found[k] / kW);
            const std::uint8_t kind = moved(b, x, y) ? 1 : flat(a_, x, y) && flat(b, x, y) ? 3 : 2;
            for (std::size_t q = k; q < std::min(k + each, found.size()); ++q) kind_[found[q]] = kind, bad += kind >= 2, even += kind == 3;
        }
        if (!f) return;
        const auto part = [](unsigned n) { return n * 10000u / (kW * kH); };
        std::fprintf(f, "%llu %u %u %u %u %u", static_cast<unsigned long long>(h_at_), part(out), part(up), part(out - up), part(bad), part(even));
        for (const int least : {1, 2}) {
            std::vector<int> sum(static_cast<std::size_t>(kW + 1) * (kH + 1), 0);
            for (int y = 0; y < kH; ++y)
                for (int x = 0, row = 0; x < kW; ++x) {
                    row += kind_[static_cast<std::size_t>(y) * kW + x] >= least;
                    sum[static_cast<std::size_t>(y + 1) * (kW + 1) + x + 1] = sum[static_cast<std::size_t>(y) * (kW + 1) + x + 1] + row;
                }
            for (const int size : {33, 17}) {
                const int w = size == 33 ? kBase / 3 : kBase * size / 100, h = size == 33 ? kH / 3 : kH * size / 100;
                int most = 0, mx = 0, my = 0;
                for (int y = 0; y + h <= kH; y += 4)
                    for (int x = 0; x + w <= kW; x += 4) {
                        const int n = sum[static_cast<std::size_t>(y + h) * (kW + 1) + x + w] - sum[static_cast<std::size_t>(y) * (kW + 1) + x + w] - sum[static_cast<std::size_t>(y + h) * (kW + 1) + x] +
                                      sum[static_cast<std::size_t>(y) * (kW + 1) + x];
                        if (n > most) most = n, mx = x, my = y;
                    }
                std::fprintf(f, " %d %d %d", most * 1000 / (w * h), mx * 100 / kW, my * 100 / kH);
            }
        }
        // the largest connected piece that movement does not explain
        std::vector<std::uint8_t> seen(kind_.size(), 0);
        std::vector<std::size_t> todo;
        int n_best = 0, box[4] = {};
        double excess = 0;
        for (std::size_t s = 0; s < kind_.size(); ++s) {
            if (kind_[s] < 2 || seen[s]) continue;
            int n = 0, x0 = kW, y0 = kH, x1 = 0, y1 = 0;
            double sum = 0;
            seen[s] = 1;
            todo.assign(1, s);
            while (!todo.empty()) {
                const std::size_t i = todo.back();
                todo.pop_back();
                const int x = static_cast<int>(i % kW), y = static_cast<int>(i / kW);
                ++n, x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
                sum += h_[i] > std::max(a_[i], b[i]) ? h_[i] - std::max(a_[i], b[i]) : h_[i] - std::min(a_[i], b[i]);
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int u = x + dx, w = y + dy;
                        if (u < 0 || w < 0 || u >= kW || w >= kH) continue;
                        const std::size_t j = static_cast<std::size_t>(w) * kW + u;
                        if (kind_[j] >= 2 && !seen[j]) seen[j] = 1, todo.push_back(j);
                    }
            }
            if (n > n_best) n_best = n, box[0] = x0, box[1] = y0, box[2] = x1, box[3] = y1, excess = sum / n;
        }
        std::fprintf(f, " %d %d %d %d %d %.3f\n", n_best, box[0] * 100 / kW, box[1] * 100 / kH, (box[2] + 1) * 100 / kW, (box[3] + 1) * 100 / kH, excess);
        std::fflush(f);
    }

    std::vector<float> a_, h_;

private:
    static float at(const std::vector<float>& p, int x, int y) { return p[static_cast<std::size_t>(std::clamp(y, 0, kH - 1)) * kW + std::clamp(x, 0, kW - 1)]; }
    static bool flat(const std::vector<float>& p, int x, int y) {
        float lo = 1e9f, hi = -1e9f;
        for (int dy = -2; dy <= 2; ++dy)
            for (int dx = -2; dx <= 2; ++dx) lo = std::min(lo, at(p, x + dx, y + dy)), hi = std::max(hi, at(p, x + dx, y + dy));
        return hi - lo < 0.05f;
    }
    bool moved(const std::vector<float>& b, int x, int y) const {
        const float v = at(h_, x, y);
        int r = 0;  // half the side of what is compared
        for (const int t : {1, 2, 3, 4, 6}) {
            float lo = 1e9f, hi = -1e9f;
            for (int j = -t; j <= t; ++j)
                for (int i = -t; i <= t; ++i) lo = std::min(lo, at(h_, x + i, y + j)), hi = std::max(hi, at(h_, x + i, y + j));
            if (hi - lo >= FlashCheck::kStep) { r = t; break; }
        }
        if (!r) return false;
        const float most = 2.0f * static_cast<float>((2 * r + 1) * (2 * r + 1)) * 0.05f;
        for (int dy = -kFar; dy <= kFar; ++dy)
            for (int dx = -kFar; dx <= kFar; ++dx) {
                if (std::fabs(at(a_, x - dx, y - dy) - v) > 0.06f || std::fabs(at(b, x + dx, y + dy) - v) > 0.06f) continue;
                float wrong = 0;
                for (int j = -r; j <= r && wrong <= most; ++j)
                    for (int i = -r; i <= r; ++i) {
                        const float q = at(h_, x + i, y + j);
                        wrong += std::fabs(at(a_, x - dx + i, y - dy + j) - q) + std::fabs(at(b, x + dx + i, y + dy + j) - q);
                    }
                if (wrong <= most) return true;
            }
        return false;
    }
    std::vector<std::uint8_t> kind_;
    std::uint64_t h_at_ = 0;
    bool have_a_ = false, have_h_ = false;
};

}  // namespace dream::boot
