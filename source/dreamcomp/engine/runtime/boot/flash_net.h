// The safety net for extra pictures (dreamcomp, 2026-12-25): a picture that a port puts between two of the game's own (host_controls().extra_picture_safe) is
// shown only when it adds no flashing of its own. An option.
//
// What counts as a flash is the definition of flash_check.h (WCAG 2.2: relative luminance up and down by 0.10, more than three times in a second, by area of a
// field; the same for saturated red). There a field's level is the number of its points that are on their bright side; when the level has gone the other way by
// an area, that is a turn for this area, and seven turns within a second are a flash too many. Two records of it are kept while the game runs, from the pictures
// that reached the window, reduced to 240 x 180 points: one of the game's own pictures alone, which is what the game shows without extra pictures, and one of
// everything shown. An extra picture is tried on the second record together with the picture that will follow it (the port hands over what it expects), and stays
// away (the last one simply stands until the game's next one comes) when in some field of one of eight sizes
//   level, red  some area would then have more than `few` turns in the last second, and be ahead both of what the game's own pictures alone have come to with the
//               next one, for an area smaller by no more than the measure itself is uncertain by, and of what is shown without the extra picture. Ahead: it has
//               more turns; from `strict` turns on also when one of them is younger than its counterpart, or the level has come farther back towards the next one.
//               Areas up to the largest that the game's own pictures have flashed with in the last half second, and that uncertainty more, are no matter
//   flash       the same for the extra picture's own vblank: its seventh turn, where the others have none
//   swing       in a field where some area has turned twice in the last second: the level would lie the uncertainty or more outside the way from the last picture's to the
//               next one's, or the next one's would be off by as much because of the extra picture (a point's side depends on what was shown before)
//   apart       more than so many per mille of the points would remember another way of their last change than without any extra picture, once the next one has been
//               seen, and more of them because of this extra picture. Both records are the measure's memory, and nothing that has been shown can be taken out of it: a
//               small difference that stays behind can move a turn by a few vblanks a second or more later, among pictures that are all the game's own, and seven of
//               them then lie within a second in one record and just not in the other. So the memories are kept together, to `apart` of a
//               field, wherever a large area has turned `busy` times within the last second: there a flash too many is near
//   single      a quarter of the points or more would be brighter than in both pictures around it, or darker than in both: one picture that stands out by itself is
//               no flash by the definition, but none may come from us
// Two rules (FlashNetRule): the one above, which holds for every distance from the screen, and `far_away` (dreamcomp, 2026-12-26) for somebody who sits at
// least 1.7 times the picture's width away: there the picture is small, a field of 10 degrees covers 27 per cent of its sides or more, only fields of these sizes
// are looked at, and in them only areas from 15 per cent on, ten points under the public limit. It lets more extra pictures through. For somebody who sits closer it
// is worse than the game without extra pictures.
// The uncertainty was measured on the game at 30 before any figure of the 60 pictures was looked at. What the net cannot know: whether the next picture will be the
// expected one, and what the ones after it bring. That the rule holds over whole sessions is shown by measuring them (flash_check.h).
#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <utility>
#include <vector>

#include "flash_check.h"

namespace dream::boot {

struct FlashNetRule {
    std::array<std::uint16_t, 8> light{25, 50, 50, 50, 25, 50, 50, 25}, red{20, 50, 50, 50, 25, 50, 50, 25};  // how uncertain the measure is, per mille of a field, for each size (FlashNet::kSizes)
    unsigned few = 3;     // so many turns in the last second are never a matter
    unsigned quick = 10;  // ... unless they come at this distance (in vblanks) or closer on average, so that seven of them would fit into a second (0: no such rule)
    unsigned from = 2;    // ... which counts from so many turns on
    bool hard = true;     // ... with the strict comparison (else only the number of turns is compared)
    unsigned big = 150;   // ... and only for areas of at least this share of the field, per mille
    unsigned limit = 250;  // over this share of a field, per mille (the public limit), the uncertainty is no excuse: no larger area than the game's own pictures flash with
    unsigned apart = 10;  // so many points of a field, per mille, may at most remember another way than without extra pictures (0: no such rule)
    unsigned near = 0;    // ... where a point also counts when its last extreme lies so far off, per mille of white (0: only the way of its last change counts)
    unsigned busy = 4;    // ... in fields where an area of `big` or more has turned at least so often in the last second (0: in every field)
    unsigned one = 0;     // ... at most so many where such an area has turned, but less often (0: no bound there)
    unsigned none = 0;    // ... and where none has (0: no bound there)
    unsigned far = 0;     // ... and all this only in fields of this size or more, per cent of the picture's sides (0: in all)
    unsigned swing = 100;  // how much of the floor the level may lie outside the way from the last picture's to the next one's, per cent
    unsigned calm = 2;    // ... in a field where some area has turned so often in the last second
    unsigned strict = 5;  // from so many on it counts too when they were, and how far the level has come back since
    bool backs = false;   // ... how far it has come back counts from the second quick turn on already (`quick`, `from`), not only from `strict` turns on
    unsigned late = 2;    // by so many vblanks a turn may be younger than its counterpart
    unsigned span = 30;   // so many vblanks an area with which the game's own pictures flashed goes on counting
    unsigned least = 0;   // fields smaller than this, per cent of the picture's sides, are not looked at (0: all sizes)
    unsigned low = 0;     // areas smaller than this, per mille of a field, are not compared (0: all)

    static FlashNetRule far_away() {
        FlashNetRule r;
        r.least = 27, r.low = 150, r.calm = 99;  // calm: `swing` never applies
        return r;
    }
};

// Which points of a picture each of the 240 x 180 means is made of (dreamcomp, 2026-12-25): the ones the window shows there, as often as it shows them. The
// measurement (flash_check.h) reads the window. A picture of 640 x 480 shows some of its points once and some twice in a window of 960 x 720, and means over whole
// points of the picture lay up to half a mean beside the ones that are measured: two seconds of the test sessions went past the net that way.
struct FlashPoints {
    static constexpr unsigned kH = FlashCheck::kH;
    static inline const unsigned& kW = FlashCheck::kW;
    struct Axis {
        std::vector<std::uint32_t> first, count;  // for each mean: its first point, how many
        std::vector<float> weight;                // `most` for each mean, together 1 (less where the window shows a bar)
        unsigned most = 0;
    };
    std::uint32_t w = 0, h = 0, ww = 0, wh = 0;  // the picture's size and the window's
    double sx = 1, sy = 1;  // the share of the window's sides that the picture takes (Presenter::draw_set)
    bool smooth = false;
    Axis x, y;

    bool fits(std::uint32_t pw, std::uint32_t ph, std::uint32_t vw, std::uint32_t vh, double kx, double ky, bool s) const {
        return pw == w && ph == h && vw == ww && vh == wh && kx == sx && ky == sy && s == smooth;
    }
    static FlashPoints make(std::uint32_t w, std::uint32_t h, std::uint32_t ww, std::uint32_t wh, double sx, double sy, bool smooth) {
        FlashPoints p;
        p.w = w, p.h = h, p.ww = ww, p.wh = wh, p.sx = sx, p.sy = sy, p.smooth = smooth;
        p.x = axis(kW, w, ww, sx, smooth), p.y = axis(kH, h, wh, sy, smooth);
        return p;
    }

private:
    static Axis axis(unsigned means, std::uint32_t source, std::uint32_t window, double scale, bool smooth) {
        if (window * scale <= window - 1.0) window = std::max(means, static_cast<std::uint32_t>(std::lround(window * scale))), scale = 1.0;  // bars: the means lie in the picture alone
        const double drawn = window * scale;
        const int taps = std::clamp(static_cast<int>(std::ceil(source / drawn - 0.05)), 1, 4);  // present.frag
        std::vector<std::vector<std::pair<std::uint32_t, double>>> sums(means);
        Axis a;
        for (unsigned g = 0; g < means; ++g) {
            const std::uint32_t p0 = static_cast<std::uint32_t>(std::uint64_t{window} * g / means), p1 = std::max(p0 + 1, static_cast<std::uint32_t>(std::uint64_t{window} * (g + 1) / means));
            auto& s = sums[g];
            const auto add = [&](double at, double part) {
                const std::uint32_t i = static_cast<std::uint32_t>(std::clamp(at, 0.0, source - 1.0));
                for (auto& [k, v] : s)
                    if (k == i) return void(v += part);
                s.push_back({i, part});
            };
            for (std::uint32_t q = p0; q < p1; ++q) {
                const double u = ((q + 0.5) / window - 0.5) / scale + 0.5;
                if (u < 0 || u > 1) continue;  // a bar of less than a point
                for (int k = 0; k < taps; ++k) {
                    const double at = u * source + k - 0.5 * (taps - 1), part = 1.0 / (taps * static_cast<double>(p1 - p0));
                    if (!smooth) add(std::floor(at), part);
                    else add(std::floor(at - 0.5), part * (1 - (at - 0.5 - std::floor(at - 0.5)))), add(std::floor(at - 0.5) + 1, part * (at - 0.5 - std::floor(at - 0.5)));
                }
            }
            std::sort(s.begin(), s.end());
            if (s.empty()) s.push_back({0, 0.0});
            a.most = std::max(a.most, s.back().first - s.front().first + 1);
        }
        a.weight.assign(std::size_t{means} * a.most, 0.0f);
        for (unsigned g = 0; g < means; ++g) {
            a.first.push_back(sums[g].front().first), a.count.push_back(sums[g].back().first - sums[g].front().first + 1);
            for (const auto& [k, v] : sums[g]) a.weight[std::size_t{g} * a.most + k - a.first[g]] = static_cast<float>(v);
        }
        return a;
    }
};

class FlashNet {
public:
    static inline const unsigned &kW = FlashCheck::kW, &kPoints = FlashCheck::kPoints;
    static constexpr unsigned kBase = FlashCheck::kBase, kMost = FlashCheck::kMost, kH = FlashCheck::kH, kStepXY = FlashCheck::kStepXY;
    static constexpr unsigned kSecond = FlashCheck::kSecond, kTurns = FlashCheck::kTurns, kAreas = 32;
    static constexpr unsigned kSingle = 250;                                    // per mille of a field
    static constexpr std::array<unsigned, 8> kSizes = {0, 17, 22, 25, 29, 32, 27, 40};  // fields, per cent of the picture's sides; 0 = a third
    static constexpr unsigned kFields = static_cast<unsigned>(kSizes.size());
    static_assert(FlashCheck::kArea.size() == kAreas);
    using Rule = FlashNetRule;

    struct Small {  // a picture as 240 x 180 means, linear
        std::vector<float> light, r, g, b;
        bool red = false;  // some point is a saturated red
    };
    // px: RGBA, eight bits each, of the size the points were made for, row 0 at the top
    static const std::array<float, 256>& linears() {
        static const std::array<float, 256> table = [] {
            std::array<float, 256> t{};
            for (int i = 0; i < 256; ++i) {
                const double v = i / 255.0;
                t[static_cast<std::size_t>(i)] = static_cast<float>(v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4));
            }
            return t;
        }();
        return table;
    }
    // The same means, worked out by the graphics card (render/vk/small_picture.h, dreamcomp, 2026-12-29): kPoints reds, as many greens, then blues.
    static void take(const float* means, Small& s) {
        s.light.resize(kPoints);
        s.r.assign(means, means + kPoints), s.g.assign(means + kPoints, means + 2 * std::size_t{kPoints}), s.b.assign(means + 2 * std::size_t{kPoints}, means + 3 * std::size_t{kPoints});
        finish(s);
    }
    static void reduce(const std::uint32_t* px, const FlashPoints& points, Small& s) {
        const std::array<float, 256>& linear = linears();
        s.light.resize(kPoints), s.r.resize(kPoints), s.g.resize(kPoints), s.b.resize(kPoints);
        const std::size_t w = points.w, n = w * 3;
        const FlashPoints::Axis &ax = points.x, &ay = points.y;
        std::vector<float> rows(n * (ay.most + 1)), sum(n);  // the last rows made linear (kept, because two means can share one)
        std::vector<std::uint32_t> held(ay.most + 1, ~0u);
        for (unsigned gy = 0; gy < kH; ++gy) {
            std::fill(sum.begin(), sum.end(), 0.0f);
            for (std::uint32_t k = 0; k < ay.count[gy]; ++k) {
                const float part = ay.weight[std::size_t{gy} * ay.most + k];
                if (part == 0) continue;
                const std::uint32_t y = ay.first[gy] + k, at = y % (ay.most + 1);
                float* __restrict row = rows.data() + at * n;
                if (held[at] != y) {
                    const std::uint32_t* p = px + std::size_t{y} * w;
                    for (std::size_t x = 0; x < w; ++x) row[x * 3] = linear[p[x] & 255], row[x * 3 + 1] = linear[p[x] >> 8 & 255], row[x * 3 + 2] = linear[p[x] >> 16 & 255];
                    held[at] = y;
                }
                float* __restrict q = sum.data();
                for (std::size_t x = 0; x < n; ++x) q[x] += row[x] * part;
            }
            for (unsigned gx = 0; gx < kW; ++gx) {
                float R = 0, G = 0, B = 0;
                const float *q = sum.data() + std::size_t{ax.first[gx]} * 3, *part = ax.weight.data() + std::size_t{gx} * ax.most;
                for (std::uint32_t k = 0; k < ax.count[gx]; ++k, q += 3) R += q[0] * part[k], G += q[1] * part[k], B += q[2] * part[k];
                const std::size_t i = gy * kW + gx;
                s.r[i] = R, s.g[i] = G, s.b[i] = B;
            }
        }
        finish(s);
    }
    static void finish(Small& s) {  // brightness and red, from the three means
        int red = 0;
        const float *__restrict r = s.r.data(), *__restrict g = s.g.data(), *__restrict b = s.b.data();
        float* __restrict light = s.light.data();
        for (std::size_t i = 0; i < kPoints; ++i) {
            const float R = r[i], G = g[i], B = b[i];
            light[i] = 0.2126f * R + 0.7152f * G + 0.0722f * B;
            red |= (R >= 0.8f * (R + G + B)) & (R - G - B >= 0.0625f);
        }
        s.red = red != 0;
    }

    virtual ~FlashNet() = default;
    explicit FlashNet(const Rule& rule = {}) : rule_(rule) {
        for (unsigned s = 0; s < kFields; ++s) {
            Size& z = size_[s];
            z.w = kSizes[s] ? kBase * kSizes[s] / 100 : kBase / 3, z.h = kSizes[s] ? kH * kSizes[s] / 100 : kH / 3;
            z.nx = (kW - z.w) / kStepXY + 1, z.ny = (kH - z.h) / kStepXY + 1;
            for (unsigned a = 0; a < kAreas; ++a) z.area[a] = static_cast<std::int16_t>(std::max(1, static_cast<int>(z.w * z.h * FlashCheck::kArea[a] / 1000)));
            for (unsigned k = 0; k < 2; ++k)
                for (unsigned a = 0; a < kAreas; ++a) {
                    unsigned m = a;
                    while (m > 0 && FlashCheck::kArea[a] <= rule_.limit && FlashCheck::kArea[m - 1] + floor(s, k) >= FlashCheck::kArea[a]) --m;
                    z.like[k][a] = static_cast<std::uint8_t>(m);
                }
        }
        while (large_ + 1 < kAreas && FlashCheck::kArea[large_] < rule_.big) ++large_;
        own_.begin(size_), shown_.begin(size_);
    }

    // A picture of the game's own has been shown at this vblank; an extra one has.
    virtual void real(const Small& s, std::uint64_t vblank) {
        const std::uint32_t now = time(vblank);
        if (s.red) red_at_ = now;
        own_.see(s, now, size_, red_on(now), gate(), from_), shown_.see(s, now, size_, red_on(now), gate(), from_);
        last_ = s;
        have_ = true;
    }
    virtual void extra(const Small& s, std::uint64_t vblank) {
        const std::uint32_t now = time(vblank);
        if (s.red) red_at_ = now;
        shown_.see(s, now, size_, red_on(now), gate(), from_);
    }

    // Can it matter at all? Only where some area of some field has turned often enough already, or a quarter of some field's points change by enough to stand out.
    // (Otherwise the next picture need not be drawn.)
    virtual bool matters(const Small& h, std::uint64_t vblank) const {
        if (!have_ || rule_.apart) return true;
        const std::uint32_t now = time(vblank);
        if (shown_.often[0] >= now || ((red_on(now) || h.red) && shown_.often[1] >= now)) return true;
        const float *__restrict a = last_.light.data(), *__restrict x = h.light.data();
        point_.resize(kPoints);
        int* __restrict to = point_.data();
        for (std::size_t i = 0; i < kPoints; ++i) {
            const float A = a[i], X = x[i], lo = A < X ? A : X, hi = A < X ? X : A;
            to[i] = (hi - lo >= FlashCheck::kStep) & (lo < FlashCheck::kBright);
        }
        fill(sum_[kx], point_);
        for (unsigned s = 0; s < 2; ++s) {
            levels(sum_[kx], size_[s], level_[kx]);
            const int least = static_cast<int>(size_[s].w * size_[s].h * kSingle / 1000);
            for (const int c : level_[kx]) if (c >= least) return true;
        }
        return false;
    }

    enum class Why : std::uint8_t { fine, level, red, single, flash, swing, apart, forecast, kinds };
    struct Verdict {
        Why why = Why::fine;
        unsigned share = 0, size = 0, x = 0, y = 0;  // per mille of the field; which size (kSizes); where its corner is (per cent)
    };
    // h: the extra picture that would be shown at this vblank; b: the picture that is expected at the next one
    virtual Verdict look(const Small& h, const Small& b, std::uint64_t vblank) const {
        if (!have_) return {};
        if (const Verdict v = stands_out(h, b); v.why != Why::fine) return v;
        const std::uint32_t now = time(vblank);
        for (unsigned k = from_; rule_.apart && k < (red_on(now) || h.red || b.red ? 2u : 1u); ++k)
            if (const Verdict v = comes_apart(h, b, k, now); v.why != Why::fine) return v;
        for (unsigned k = from_; k < (red_on(now) || h.red || b.red ? 2u : 1u); ++k) {
            if (shown_.often[k] < now) continue;
            scratch_.take(shown_, k);
            scratch_.step(h, k), fill(sum_[kx], scratch_.level);
            scratch_.step(b, k), fill(sum_[ky], scratch_.level);
            scratch_.take(shown_, k);
            scratch_.step(b, k), fill(sum_[ko], scratch_.level);
            bool own = false;  // sum_[kg]: the game's own pictures with the next one
            for (unsigned s = 0; s < kFields; ++s) {
                if (share_of(s) < rule_.least) continue;
                const Size& z = size_[s];
                const unsigned at = own_.flashed(s, k, now + 1, rule_.span), base = std::max(at, std::min(at + floor(s, k), rule_.limit));
                unsigned first = 0;
                while (first < kAreas && (FlashCheck::kArea[first] <= base || FlashCheck::kArea[first] < rule_.low)) ++first;
                for (const Kind q : {kx, ky, ko}) levels(sum_[q], z, level_[q]);
                const int *x = level_[kx].data(), *y = level_[ky].data(), *o = level_[ko].data(), *was = shown_.level[s][k].data();
                const std::uint32_t* often = shown_.often_at[s][k].data();
                const int least = std::max(1, static_cast<int>(z.w * z.h * floor(s, k) * rule_.swing / 100000));
                for (unsigned p = 0; p < z.nx * z.ny; ++p) {
                    const int lo = std::min(was[p], y[p]), hi = std::max(was[p], y[p]), out = std::max({x[p] - hi, lo - x[p], std::abs(y[p] - o[p])});
                    if (out >= least && often[p] >= now && shown_.turns[s][k][p].most(now) >= rule_.calm) return {Why::swing, static_cast<unsigned>(out) * 1000 / (z.w * z.h), kSizes[s], p % z.nx * kStepXY * 100 / kW, p / z.nx * kStepXY * 100 / kH};
                }
                if (first == kAreas) continue;
                for (unsigned p = 0; p < z.nx * z.ny; ++p) {
                    if (often[p] < now || (x[p] == was[p] && y[p] == o[p])) continue;
                    Ways one = shown_.ways[s][k][p], none = one;
                    Turned t1, t2, t0;
                    step(one, x[p], z.area, t1);
                    Ways two = one;
                    step(two, y[p], z.area, t2);
                    step(none, o[p], z.area, t0);
                    std::uint32_t todo = 0;  // the areas for which the extra picture makes something go farther
                    {
                        std::array<std::uint8_t, kAreas> more;
                        for (unsigned n = 0; n < kAreas; ++n)
                            more[n] = (t1[n] != 0) | (t2[n] != t0[n]) | (two.dir[n] != none.dir[n]) | (back(two, n, y[p]) > back(none, n, o[p]));
                        for (unsigned n = first; n < kAreas; ++n) todo |= static_cast<std::uint32_t>(more[n]) << n;
                    }
                    if (!todo) continue;
                    const Turns& turns = shown_.turns[s][k][p];
                    Ways g{};
                    Turned tg{};
                    int level = 0;
                    bool ready = false;
                    for (; todo; todo &= todo - 1) {
                        const unsigned n = static_cast<unsigned>(std::countr_zero(todo));
                        const std::uint64_t had = turns.at(n, now), m1 = had | (t1[n] != 0), m2 = (m1 << 1 | (t2[n] != 0)) & kLastSecond, m0 = (had << 1 | (t0[n] != 0)) & kLastSecond;
                        const unsigned n1 = many(m1 & kLastSecond);
                        if (std::max(n1, many(m2)) <= rule_.few && !quick(m1 & kLastSecond, n) && !quick(m2, n)) continue;
                        const int r2 = back(two, n, y[p]);
                        const bool often = many(m2) >= rule_.strict, strict = often || (rule_.hard && quick(m2, n)), backs = often || (strict && rule_.backs);
                        bool ok = under(m2, two.dir[n], r2, m0, none.dir[n], back(none, n, o[p]), 0, z.area[n], strict, backs);
                        bool flash = t1[n] && n1 >= kTurns && many(had & kLastSecond) < kTurns && many(m0) < kTurns;
                        if (!ok || flash) {
                            if (!own) own = true, scratch_.take(own_, k), scratch_.step(b, k), fill(sum_[kg], scratch_.level);
                            if (!ready) ready = true, level = z.count(sum_[kg], p), g = own_.ways[s][k][p], step(g, level, z.area, tg);
                            const Turns& of = own_.turns[s][k][p];
                            for (unsigned m = n + 1; m-- > z.like[k][n] && (!ok || flash);) {
                                const std::uint64_t mg = of.at(m, now) << 1 | (tg[m] != 0);
                                if (many(mg & kLastSecond) >= kTurns) flash = false;
                                ok = ok || under(m2, two.dir[n], r2, mg, g.dir[m], back(g, m, level), z.area[n] - z.area[m], z.area[n], strict, backs);
                            }
                        }
                        if (ok && !flash) continue;
                        return {ok ? Why::flash : k ? Why::red : Why::level, FlashCheck::kArea[n], kSizes[s], p % z.nx * kStepXY * 100 / kW, p / z.nx * kStepXY * 100 / kH};
                    }
                }
            }
        }
        return {};
    }

protected:  // flash_forecast.h builds on it
    friend class FlashWide;  // the measure for many sizes follows its points with the same steps (flash_wide.h)
    static constexpr std::uint64_t kLastSecond = ~0ull >> (64 - kSecond);
    enum Kind : unsigned { kx, ky, ko, kg, kKinds };  // the levels after the extra picture, after the next one behind it, after the next one at once; the game's own after the next one

    struct Size {
        unsigned w = 0, h = 0, nx = 0, ny = 0;
        std::array<std::int16_t, kAreas> area{};                     // points
        std::array<std::array<std::uint8_t, kAreas>, 2> like{};      // the smallest area that the measure may mix up with this one
        int count(const std::vector<int>& q, unsigned p) const {
            const std::size_t x = p % nx * kStepXY, y = p / nx * kStepXY;
            return q[(y + h) * (kW + 1) + x + w] - q[y * (kW + 1) + x + w] - q[(y + h) * (kW + 1) + x] + q[y * (kW + 1) + x];
        }
    };
    struct Ways { std::array<std::int16_t, kAreas> edge{}, dir{}; };  // for each area: the level's last extreme, and which way it went
    using Turned = std::array<std::int16_t, kAreas>;
    struct Turns {  // of each area in the last 64 vblanks, the youngest at bit 0 of the mask = at `last`
        std::array<std::uint64_t, kAreas> mask{};
        std::array<std::uint32_t, kAreas> last{};
        std::uint64_t at(unsigned n, std::uint32_t now) const {  // bit j: a turn at now - j
            const std::uint32_t by = now - last[n];
            return last[n] && by < 64 ? mask[n] << by : 0;
        }
        unsigned most(std::uint32_t now, unsigned first = 0) const {  // the most turns of an area (from this one up) in the last second, this vblank not counted
            unsigned c = 0;
            for (unsigned n = first; n < kAreas; ++n) c = std::max(c, many(at(n, now) & kLastSecond));
            return c;
        }
    };
    // How many points of a field would remember something else than without any extra picture, once the expected picture has been seen too: with this one shown, and without it.
    Verdict comes_apart(const Small& h, const Small& b, unsigned k, std::uint32_t now) const {
        scratch_.take(own_, k), scratch_.step(b, k);
        low_ = scratch_.a, high_ = scratch_.b, way_ = scratch_.c;
        const auto count = [&](std::vector<int>& sum) {
            const float *__restrict d = scratch_.c.data(), *__restrict e = way_.data(), *__restrict lo = scratch_.a.data(), *__restrict hi = scratch_.b.data(), *__restrict lo2 = low_.data(), *__restrict hi2 = high_.data();
            int* __restrict to = scratch_.level.data();
            if (k || !rule_.near) for (std::size_t i = 0; i < kPoints; ++i) to[i] = d[i] != e[i];
            else {
                const float gap = static_cast<float>(rule_.near) / 1000.0f;
                for (std::size_t i = 0; i < kPoints; ++i) to[i] = (d[i] != e[i]) | ((d[i] > 0) & (std::fabs(hi[i] - hi2[i]) >= gap)) | ((d[i] < 0) & (std::fabs(lo[i] - lo2[i]) >= gap));
            }
            fill(sum, scratch_.level);
        };
        scratch_.take(shown_, k), scratch_.step(h, k), scratch_.step(b, k), count(sum_[kx]);
        scratch_.take(shown_, k), scratch_.step(b, k), count(sum_[ky]);
        for (unsigned s = 0; s < kFields; ++s) {
            if (share_of(s) < std::max(rule_.least, rule_.far)) continue;
            const Size& z = size_[s];
            const int most = static_cast<int>(z.w * z.h * rule_.apart / 1000);
            const auto allowed = [&](unsigned p) {
                if (!rule_.busy) return most;
                const unsigned c = shown_.turns[s][k][p].most(now, large_), a = c >= rule_.busy ? rule_.apart : c ? rule_.one : rule_.none;
                return a ? static_cast<int>(z.w * z.h * a / 1000) : 1 << 30;
            };
            levels(sum_[kx], z, level_[kx]);
            if (*std::max_element(level_[kx].begin(), level_[kx].end()) <= most) continue;
            levels(sum_[ky], z, level_[ky]);
            for (unsigned p = 0; p < z.nx * z.ny; ++p)
                if (const int n = level_[kx][p]; n > most && n > level_[ky][p] && n > allowed(p))
                    return {Why::apart, static_cast<unsigned>(n) * 1000 / (z.w * z.h), kSizes[s], p % z.nx * kStepXY * 100 / kW, p / z.nx * kStepXY * 100 / kH};
        }
        return {};
    }
    static std::uint32_t time(std::uint64_t vblank) { return static_cast<std::uint32_t>(vblank) + 1; }  // never 0
    static unsigned many(std::uint64_t m) { return static_cast<unsigned>(std::popcount(m)); }
    static int back(const Ways& q, unsigned n, int level) { return q.dir[n] > 0 ? q.edge[n] - level : q.dir[n] < 0 ? level - q.edge[n] : 0; }  // how far the level has come back from its extreme
    virtual unsigned gate() const { return std::max(1u, std::min({rule_.few, rule_.calm + 1, rule_.quick ? rule_.from - 1 : rule_.few})); }
    bool quick(std::uint64_t ms, unsigned n) const {
        const unsigned c = many(ms);
        return rule_.quick && FlashCheck::kArea[n] >= rule_.big && c >= rule_.from && static_cast<unsigned>(std::bit_width(ms) - 1 - std::countr_zero(ms)) <= rule_.quick * (c - 1);
    }
    unsigned floor(unsigned s, unsigned k) const { return k ? rule_.red[s] : rule_.light[s]; }
    static constexpr unsigned share_of(unsigned s) { return kSizes[s] ? kSizes[s] : 33u; }  // per cent of the picture's sides

    // Turns ms, the last way ds and how far back rs, against mg, dg, rg: is the first not ahead of the second? `slack`: how much smaller the second one's area is.
    bool under(std::uint64_t ms, int ds, int rs, std::uint64_t mg, int dg, int rg, int slack, int area, bool strict, bool backs) const {
        if (ds == 0) return true;
        if (dg == 0) return ms == 0;
        if (backs && (ds == dg ? rs - rg > slack : rs + rg > area)) return false;
        if (ds != dg) mg &= mg - 1;  // the second one has turned already, the first has not
        const int late = strict ? static_cast<int>(rule_.late) : 64;
        for (; ms; ms &= ms - 1, mg &= mg - 1)
            if (!mg || std::countr_zero(ms) + late < std::countr_zero(mg)) return false;
        return true;
    }
    static bool step(Ways& q, int level, const std::array<std::int16_t, kAreas>& area, Turned& turned) {
        std::int16_t *__restrict edge = q.edge.data(), *__restrict way = q.dir.data(), *__restrict to = turned.data();
        const std::int16_t* __restrict least = area.data();
        const std::int16_t l = static_cast<std::int16_t>(level);
        std::int16_t any = 0;
        for (unsigned a = 0; a < kAreas; ++a) {
            const std::int16_t e = edge[a], w = way[a], d = static_cast<std::int16_t>(l - e), m = static_cast<std::int16_t>(-d);
            const bool on = (w > 0 & d > 0) | (w < 0 & d < 0), up = (w <= 0) & (d >= least[a]), dn = (w >= 0) & (m >= least[a]);
            const std::int16_t t = up ? std::int16_t(1) : dn ? std::int16_t(-1) : std::int16_t(0);
            to[a] = t;
            way[a] = (up | dn) ? t : w;
            edge[a] = (on | up | dn) ? l : e;
            any |= t;
        }
        return any != 0;
    }

    struct Record {  // every point: its last extremes and direction; the colour a red change is measured from, and its side; on its bright (red) side 1 more than on the other
        std::vector<float> low, high, dir, u, v, state;
        std::array<std::vector<int>, 2> side;
        template <class T> using Each = std::array<std::array<std::vector<T>, 2>, kFields>;  // size, brightness or red, field
        Each<int> level;
        Each<Ways> ways;
        Each<Turns> turns;
        Each<std::uint32_t> often_at;                 // the last vblank at which some area still has few - 1 turns behind it (with two more there are more than few)
        std::array<std::uint32_t, 2> often{};         // ... in any field
        std::array<std::array<std::array<std::uint32_t, kAreas>, 2>, kFields> flashes{};  // the last vblank at which an area flashes somewhere
        std::vector<int> sum, now_;
        bool seen = false;
        void begin(const std::array<Size, kFields>& size) {
            for (auto* q : {&low, &high, &dir, &u, &v, &state}) q->assign(kPoints, 0);
            for (auto& q : side) q.assign(kPoints, 0);
            for (unsigned s = 0; s < kFields; ++s)
                for (unsigned k = 0; k < 2; ++k) {
                    const std::size_t n = std::size_t{size[s].nx} * size[s].ny;
                    level[s][k].assign(n, 0), ways[s][k].assign(n, {}), turns[s][k].assign(n, {}), often_at[s][k].assign(n, 0);
                }
        }
        unsigned flashed(unsigned s, unsigned k, std::uint32_t now, unsigned span) const {  // the largest area that flashes, or did within `span`
            for (unsigned a = kAreas; a-- > 0;) if (flashes[s][k][a] && flashes[s][k][a] + span >= now) return FlashCheck::kArea[a];
            return 0;
        }
        void see(const Small& p, std::uint32_t now, const std::array<Size, kFields>& size, bool red, unsigned few, unsigned from) {
            if (from) {}  // red only
            else if (!seen) seen = true, low = high = p.light;
            else light_step(p.light.data(), low.data(), high.data(), dir.data(), side[0].data());
            red_step(p, u.data(), v.data(), state.data(), side[1].data());
            Turned turned;
            for (unsigned k = from; k < (red ? 2u : 1u); ++k) {
                fill(sum, side[k]);
                for (unsigned s = 0; s < kFields; ++s) {
                    levels(sum, size[s], now_);
                    int* was = level[s][k].data();
                    for (std::size_t f = 0; f < now_.size(); ++f) {
                        if (now_[f] == was[f]) continue;
                        was[f] = now_[f];
                        if (!step(ways[s][k][f], now_[f], size[s].area, turned)) continue;
                        Turns& t = turns[s][k][f];
                        for (unsigned a = 0; a < kAreas; ++a) {
                            if (!turned[a]) continue;
                            std::uint64_t m = t.mask[a] = t.at(a, now) | 1;
                            t.last[a] = now;
                            const auto until = [&](unsigned n) {  // the n-th youngest turn goes out of the last second behind this vblank (0: there are not so many)
                                std::uint64_t q = m;
                                for (unsigned i = 1; i < n && q; ++i) q &= q - 1;
                                return q && static_cast<unsigned>(std::countr_zero(q)) < kSecond ? now - static_cast<std::uint32_t>(std::countr_zero(q)) + kSecond - 1 : 0u;
                            };
                            flashes[s][k][a] = std::max(flashes[s][k][a], until(kTurns));
                            often_at[s][k][f] = std::max(often_at[s][k][f], few > 1 ? until(few - 1) : ~0u);
                            often[k] = std::max(often[k], often_at[s][k][f]);
                        }
                    }
                }
            }
        }
    };
    struct Scratch {  // one of the two parts of a record's points, to try pictures on
        std::vector<float> a, b, c;
        std::vector<int> level;
        void take(const Record& r, unsigned k) { a = k ? r.u : r.low, b = k ? r.v : r.high, c = k ? r.state : r.dir, level = r.side[k]; }
        void step(const Small& p, unsigned k) {
            if (k) red_step(p, a.data(), b.data(), c.data(), level.data());
            else light_step(p.light.data(), a.data(), b.data(), c.data(), level.data());
        }
    };
    static void light_step(const float* __restrict x, float* __restrict lo, float* __restrict hi, float* __restrict way, int* __restrict lev) {
        for (std::size_t i = 0; i < kPoints; ++i) {
            const float d = way[i], v = x[i], l0 = lo[i], h0 = hi[i], l = ((d <= 0) & (v < l0)) ? v : l0, h = ((d >= 0) & (v > h0)) ? v : h0;
            const int up = (d <= 0) & (v - l >= FlashCheck::kStep) & (l < FlashCheck::kBright), dn = (d >= 0) & (h - v >= FlashCheck::kStep) & (v < FlashCheck::kBright);
            const int t = dn ? -1 : up;
            way[i] = t ? static_cast<float>(t) : d, lo[i] = t ? v : l, hi[i] = t ? v : h, lev[i] += t;
        }
    }
    static void red_step(const Small& p, float* __restrict pu, float* __restrict pv, float* __restrict side, int* __restrict lev) {
        const float *__restrict r = p.r.data(), *__restrict g = p.g.data(), *__restrict b = p.b.data();
        for (std::size_t i = 0; i < kPoints; ++i) {
            const float R = r[i], G = g[i], B = b[i];
            const float X = 0.4124f * R + 0.3576f * G + 0.1805f * B, Y = 0.2126f * R + 0.7152f * G + 0.0722f * B, Z = 0.0193f * R + 0.1192f * G + 0.9505f * B;
            const float d = X + 15 * Y + 3 * Z, by = d < 0.01f ? 1.0f : d, cu = d < 0.01f ? 0.1978f : 4 * X / by, cv = d < 0.01f ? 0.4683f : 9 * Y / by;
            const float ou = pu[i], ov = pv[i], st = side[i];
            const int red = (R >= 0.8f * (R + G + B)) & (R - G - B >= 0.0625f), none = st == 0, same = !none & (red == (st > 0));
            const float dc = (cu - 0.4507f) * (cu - 0.4507f) + (cv - 0.5229f) * (cv - 0.5229f), dp = (ou - 0.4507f) * (ou - 0.4507f) + (ov - 0.5229f) * (ov - 0.5229f);
            const int turn = !none & !same & ((cu - ou) * (cu - ou) + (cv - ov) * (cv - ov) > 0.2f * 0.2f), take = none | turn | (same & ((dc < dp) == red));
            const int to = red ? 1 : -1;
            pu[i] = take ? cu : ou, pv[i] = take ? cv : ov, side[i] = none | turn ? static_cast<float>(to) : st, lev[i] += turn ? to : 0;
        }
    }

    static void fill(std::vector<int>& q, const std::vector<int>& f) {  // sums over the rectangle from the corner
        q.resize((kW + 1) * (kH + 1));
        const int* p = f.data();
        for (unsigned y = 0; y < kH; ++y) {
            const int* above = q.data() + y * (kW + 1) + 1;
            int* to = q.data() + (y + 1) * (kW + 1) + 1;
            for (int x = 0, row = 0; x < static_cast<int>(kW); ++x) row += *p++, to[x] = above[x] + row;
        }
    }
    static void levels(const std::vector<int>& q, const Size& z, std::vector<int>& to) {  // every field of one size
        to.resize(std::size_t{z.nx} * z.ny);
        int* __restrict out = to.data();
        for (unsigned y = 0; y < z.ny; ++y, out += z.nx) {
            const int *__restrict top = q.data() + std::size_t{y} * kStepXY * (kW + 1), *__restrict low = top + std::size_t{z.h} * (kW + 1);
            const std::size_t w = z.w;
            for (std::size_t x = 0; x < z.nx; ++x) out[x] = low[x * kStepXY + w] - low[x * kStepXY] - top[x * kStepXY + w] + top[x * kStepXY];
        }
    }
    // Is a quarter of a field brighter than in both pictures around it, or darker than in both?
    Verdict stands_out(const Small& h, const Small& b) const {
        const float *__restrict a = last_.light.data(), *__restrict x = h.light.data(), *__restrict c = b.light.data();
        point_.resize(kPoints);
        int* __restrict to = point_.data();
        for (std::size_t i = 0; i < kPoints; ++i) {
            const float A = a[i], C = c[i], X = x[i], lo = A < C ? A : C, hi = A < C ? C : A;
            to[i] = ((X - hi >= FlashCheck::kStep) & (hi < FlashCheck::kBright)) | ((lo - X >= FlashCheck::kStep) & (X < FlashCheck::kBright));
        }
        fill(sum_[kx], point_);
        Verdict v;
        for (unsigned s = 0; s < 2; ++s) {  // a third, 17 %
            const Size& z = size_[s];
            levels(sum_[kx], z, level_[kx]);
            for (unsigned p = 0; p < z.nx * z.ny; ++p) {
                const unsigned share = static_cast<unsigned>(level_[kx][p]) * 1000 / (z.w * z.h);
                if (share >= kSingle && share > v.share) v = {Why::single, share, kSizes[s], p % z.nx * kStepXY * 100 / kW, p / z.nx * kStepXY * 100 / kH};
            }
        }
        return v;
    }
    bool red_on(std::uint32_t now) const { return red_at_ && now - red_at_ <= kSecond; }

    Rule rule_;
    unsigned from_ = 0;  // 1: this rule follows and judges red only (flash_sweep.h judges the light)
    std::array<Size, kFields> size_{};
    Record own_, shown_;
    Small last_;
    bool have_ = false;
    std::uint32_t red_at_ = 0;  // when a saturated red was seen last
    mutable Scratch scratch_;
    mutable std::array<std::vector<int>, kKinds> sum_, level_;
    mutable std::vector<int> point_;
    mutable std::vector<float> low_, high_, way_;
    unsigned large_ = 0;  // the first area of `big` or more
};

}  // namespace dream::boot
