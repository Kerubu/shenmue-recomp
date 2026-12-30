// Which extra pictures may be shown, by what the measure counts (dreamcomp, 2026-12-28).
//
// The rule of flash_net.h compares what has been shown with what the game's own pictures alone have come to, memory by memory, and holds an extra picture back as soon as the two could come apart. While the view turns they always could: of 100 extra pictures of
// a turn it showed about 20. This class asks only for what the measure (flash_check.h) counts, turns of large areas:
//   everywhere    an extra picture must not add a turn of an area of `firm` or more: one that neither the game's own pictures nor what is shown without it would have, now or with the game's next picture. The level may be short of the turn without it by
//                 `loose` (the turn comes a little earlier, or a level creeps past the mark).
//   strict fields where an area of `sign` has turned `alert` times within the last second in the game's own pictures, or will have turned `guess` times within a second if the view goes on as it does: nothing is loose, areas count from `low` on, and an
//                 extreme must not be pushed out either, because the next turn is counted from it.
//   wide fields   from `wide` per cent of the picture's sides on (92 cm from the picture and more): only `wloose` may be missing for a turn, and in every one of them, strict or not, no extreme of an area of `firm` or more may be pushed out by more than `give`.
//                 A push long before a series cannot be known as harmful, and there a series that the game itself ends just under the limit must not end over it.
// How the view goes on: the way from the game's last picture to its next one (the look-ahead knows it) is measured, and the pictures to come are the next one pushed on by it, mirrored at the sides. This is worked out only when a picture does what a strict field
// must not have, and only for the fields where it does.
//
// Red is left to the rule of flash_net.h, as strict as ever: wherever a saturated red is about, its red part decides too. (Its part for the light must not: one red point on the screen would bring back everything it holds.) A picture that stands out by itself is held as before.
// It is no proof: a level can still end a little farther out than without extra pictures, because single points remember them. How much comes through is measured over whole sessions.
#pragma once
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#ifndef DREAM_FLASH_NET_GIVEN
#include "flash_net.h"
#endif

namespace dream::boot {

struct FlashSweepRule {  // areas in per mille of a field, times in vblanks
    unsigned firm = 251, loose = 50;
    unsigned sign = 170, alert = 4, guess = 4, low = 150;
    unsigned wide = 33, wloose = 5, give = 8, walert = 4, wguess = 4;
    unsigned foresee = 30;  // so many pictures of the game's own are looked ahead (two vblanks each)
    unsigned grid = 8;      // points from one field to the next
    unsigned all = 0;   // 1: every size of field the measure has (DREAM_GATE_WIDE_SIZES in the tests)
    unsigned fold = 0;  // see make75.py
    unsigned para = 0;  // fold = 2: the rule of the version before on a thread of its own
    unsigned gap = 0, slack = 25, wslack = 12, storm = 0, starea = 251, stsize = 40, stwin = 60;  // see make73.py
    unsigned wlow = 0, wsign = 0;  // `low` and `sign` for the fields from `wide` on (0: the same as for the smaller ones)
    unsigned sgive = 0;     // the same as `give` for the fields below `wide` (0: not asked)
    unsigned add = 0;       // no turn that only the extra picture brings, once the field has had so many of that area within the last second with it (0: not asked)
    unsigned seven = 0;     // from so many per mille on: no seventh turn within a second that only the extra picture brings, or brings so early (0: not asked)
    unsigned bar = 0, bsize = 17, bcount = 7;  // instead of all that follows the storms: no `bcount`-th turn within a second of an area of more than `bar` per mille that only the extra picture brings, in fields from `bsize` per cent on (0: not asked)
    unsigned seen = 0;      // strict too where an area of `sign` has turned so many times within the last second in what has been shown (0: only the game's own pictures count)
    unsigned tight = 0;     // so many per mille of a strict field's points may be pushed out all the same, or turn early
    std::vector<unsigned> sizes{17, 22, 27, 33, 40, 60};  // fields, per cent of the picture's sides
    static FlashSweepRule careful() { FlashSweepRule r; r.all = 1, r.fold = 2, r.para = 1, r.seven = 100, r.storm = 4, r.stsize = 17; return r; }
    // Less strict: what the rule of the version before holds back is shown unless the game itself flickers strongly there, or an area of more than a fifth of a field would come near the seventh turn within a second by it.
    static FlashSweepRule more() { FlashSweepRule r; r.all = 1, r.fold = 2, r.para = 1, r.storm = 4, r.stsize = 29, r.bar = 200, r.bsize = 17, r.bcount = 6; return r; }
    // What the measure itself counts is the only question about brightness, whether the player steers or not: what the rule of the version before holds back is shown unless, with it or with the game's next picture behind it, the seventh
    // turn within a second of more than a quarter of a field of 17 per cent and more would come that would not come without it, or the game alone has seven there. A picture that stands out alone, and red, stay with that rule (2026-12-30).
    static FlashSweepRule limit() { FlashSweepRule r; r.all = 1, r.fold = 2, r.para = 1, r.bar = 250, r.bsize = 17, r.bcount = 7; return r; }
    // The drawn picture exactly where the rule of the version before shows it; this class's own look is for the mixed one alone.
    static FlashSweepRule gaps() { FlashSweepRule r = careful(); r.fold = 3, r.para = 0; return r; }
    // The same record, for a picture mixed with the game's two around it (mix_pictures.h): at most a quarter of their mean.
    FlashSweepRule mixed() const { FlashSweepRule r = *this; r.tight = 10; return r; }
    // Testing: "alert=5/give=8" puts these numbers in the place of the others. false: a word it does not know, or no number.
    bool set(const char* text) {
        const std::pair<const char*, unsigned*> word[] = {{"bar", &bar}, {"bsize", &bsize}, {"bcount", &bcount}, {"firm", &firm}, {"loose", &loose}, {"sign", &sign}, {"alert", &alert}, {"guess", &guess}, {"low", &low}, {"wide", &wide}, {"wloose", &wloose}, {"give", &give}, {"walert", &walert}, {"wguess", &wguess}, {"foresee", &foresee}, {"grid", &grid}, {"tight", &tight}, {"seen", &seen}, {"seven", &seven}, {"sgive", &sgive}, {"all", &all}, {"fold", &fold}, {"para", &para}, {"gap", &gap}, {"slack", &slack}, {"wslack", &wslack}, {"storm", &storm}, {"starea", &starea}, {"stsize", &stsize}, {"stwin", &stwin}, {"wlow", &wlow}, {"wsign", &wsign}, {"add", &add}};
        while (*text) {
            const char* const e = std::strchr(text, '=');
            unsigned* to = nullptr;
            for (const auto& [name, at] : word)
                if (e && std::strlen(name) == static_cast<std::size_t>(e - text) && !std::strncmp(name, text, static_cast<std::size_t>(e - text))) to = at;
            if (!to || e[1] < '0' || e[1] > '9') return false;
            char* end = nullptr;
            *to = static_cast<unsigned>(std::strtoul(e + 1, &end, 10)), text = *end == '/' ? end + 1 : end;
            if (*end && *end != '/') return false;
        }
        return grid >= 1 && foresee >= 1;
    }
};

class FlashSweep : public FlashNet {
public:
    static constexpr std::array<std::uint16_t, kAreas> kSweepArea = {10, 20, 30, 40, 50, 75, 100, 125, 150, 175, 200, 210, 220, 230, 240, 251, 255, 260, 265, 270, 275, 280, 290, 300, 325, 350, 375, 400, 450, 500, 550, 600};  // 251: just over the limit

    explicit FlashSweep(const Rule& rule = {}, const FlashSweepRule& sweep = {}) : FlashNet(rule), rule_(sweep) {
        from_ = 1;
        if (rule_.all) rule_.sizes = {17, 18, 21, 22, 25, 26, 27, 28, 29, 30, 32, 33, 36, 39, 40, 45, 51, 60, 75, 100};
        for (const unsigned s : rule_.sizes) {
            Field z;
            z.w = s == 33 && rule_.all ? kBase / 3 : kBase * s / 100, z.h = s == 33 && rule_.all ? kH / 3 : kH * s / 100, z.nx = (kW - z.w) / rule_.grid + 1, z.ny = (kH - z.h) / rule_.grid + 1, z.share = s;
            for (unsigned a = 0; a < kAreas; ++a) z.area[a] = static_cast<std::int16_t>(std::max(1, static_cast<int>((z.w * z.h * kSweepArea[a] + (kSweepArea[a] % 5 ? 999 : 0)) / 1000)));
            field_.push_back(z);
        }
        begin(game_), begin(seen_);
        if (rule_.fold) begin(fold_), was_ = std::make_unique<FlashNet>(rule);
    }

    void steered(bool on) { steered_ = on; }  // false: the rule of the version before decides alone about the drawn picture (fold = 2)
    void use(const FlashSweepRule& r) { rule_ = r; }  // other numbers from here on, the same record (the sizes and the grid stay)

    void real(const Small& s, std::uint64_t vblank) override {
        if (rule_.fold) beside([&] { settle(), was_->real(s, vblank), see(fold_, s.light.data(), FlashNet::time(vblank)); });
        FlashNet::real(s, vblank);
        see(game_, s.light.data(), time(vblank)), see(seen_, s.light.data(), time(vblank));
        if (rule_.fold) done(), asked_ = false;
    }
    void extra(const Small& s, std::uint64_t vblank) override {
        const bool his = rule_.fold >= 2 && asked_ && before_fine_;  // the version before would have shown it too
        if (his) beside([&] { was_->extra(s, vblank), see(fold_, s.light.data(), time(vblank)); });
        FlashNet::extra(s, vblank);
        see(seen_, s.light.data(), time(vblank));
        if (his) done(), before_fine_ = false;
    }
    bool matters(const Small&, std::uint64_t) const override { return true; }

    Verdict look(const Small& h, const Small& b, std::uint64_t vblank) const override {
        if (!have_) return {};
        const std::uint32_t now = time(vblank);
        if (rule_.fold && !asked_) {  // the first one offered after a picture of the game's own is the drawn one
            asked_ = true, before_ = h, before_at_ = vblank;
            if (rule_.para && rule_.fold == 2 && steered_) {  // both at once: this class's own look as if the version before held the picture back
                before_fine_ = false;
                bool fine = false;
                enough_ = false;
                beside([&] { if (was_->look(h, b, vblank).why == Why::fine) fine = true, enough_ = true; });  // fine: what this class would say is not asked for any more
                const Verdict v = own_look(h, b, vblank);
                done();
                before_fine_ = fine, enough_ = false;
                return fine ? Verdict{} : v;
            }
            const Verdict w = was_->look(h, b, vblank);
            before_fine_ = w.why == Why::fine;
            if (before_fine_ && rule_.fold >= 2) return {};
            if (rule_.fold == 3 || !steered_) return w;  // the drawn picture: never beside that version
        }
        return own_look(h, b, vblank);
    }
    Verdict own_look(const Small& h, const Small& b, std::uint64_t vblank) const {
        const std::uint32_t now = time(vblank);
        Verdict v = FlashNet::look(h, b, vblank);  // does it stand out; and red
        if (v.why != Why::fine) {
            if (v.why != Why::single) v.why = Why::red;
            return v;
        }
        v = adds_turn(h.light, b.light, now);
        if (v.why != Why::fine || doubt_.empty() || enough_) return v;
        const Way w = way_of(last_.light, b.light);
        return foresee(b.light, w.x, w.y, now);
    }

    struct Way { float x = 0, y = 0; };  // how far the contents move from one picture to another, in points
    static Way way_of(const std::vector<float>& a, const std::vector<float>& c) {
        const int W = static_cast<int>(kW), H = kH, w = W / 4, h = H / 4;
        static thread_local std::vector<float> A, C;
        const auto quarter = [=](const std::vector<float>& from, std::vector<float>& to) {
            to.assign(static_cast<std::size_t>(w) * h, 0);
            for (int y = 0; y < H; ++y) {
                const float* p = &from[std::size_t(y) * W];
                float* q = &to[std::size_t(y / 4) * w];
                for (int x = 0; x < w; ++x) q[x] += (p[x * 4] + p[x * 4 + 1] + p[x * 4 + 2] + p[x * 4 + 3]) / 16;
            }
        };
        quarter(a, A), quarter(c, C);
        const auto coarse = [&](int dx, int dy) {
            const int x0 = std::max(0, -dx), x1 = std::min(w, w - dx), y0 = std::max(0, -dy), y1 = std::min(h, h - dy);
            double s = 0;
            for (int y = y0; y < y1; ++y) s += apart(&A[std::size_t(y) * w + x0], &C[std::size_t(y + dy) * w + x0 + dx], x1 - x0);
            return s / ((x1 - x0) * (y1 - y0));
        };
        const auto fine = [&](int dx, int dy) {
            const int x0 = std::max(0, -dx), x1 = std::min(W, W - dx), y0 = std::max(0, -dy), y1 = std::min(H, H - dy);
            double s = 0;
            int n = 0;
            for (int y = y0; y < y1; y += 2) s += apart(&a[std::size_t(y) * W + x0], &c[std::size_t(y + dy) * W + x0 + dx], x1 - x0), n += x1 - x0;
            return s / n;
        };
        const double still = fine(0, 0);
        Way r;
        if (still < 0.0008) return r;
        int bx = 0, by = 0, fx = 0, fy = 0;
        double best = coarse(0, 0), f = still;
        for (int dy = -6; dy <= 6; ++dy)
            for (int dx = -24; dx <= 24; ++dx)
                if (const double s = coarse(dx, dy) * (1 + 0.002 * (std::abs(dx) + std::abs(dy))); s < best) best = s, bx = dx, by = dy;
        for (int dy = by * 4 - 4; dy <= by * 4 + 4; ++dy)
            for (int dx = bx * 4 - 4; dx <= bx * 4 + 4; ++dx)
                if (const double s = fine(dx, dy); s < f) f = s, fx = dx, fy = dy;
        const auto between = [](double l, double m, double q) { const double d = l - 2 * m + q; return d > 1e-9 ? std::clamp(0.5 * (l - q) / d, -0.5, 0.5) : 0.0; };
        r.x = static_cast<float>(fx + between(fine(fx - 1, fy), f, fine(fx + 1, fy))), r.y = static_cast<float>(fy + between(fine(fx, fy - 1), f, fine(fx, fy + 1)));
        return r;
    }

private:
    // What the folder's version would have shown goes into its record as soon as the next picture of the game's own comes.
    void settle() {
        if (rule_.fold >= 2) before_fine_ = false;  // it was not shown: that version would not have shown it either
        if (!asked_ || !before_fine_) return;
        was_->extra(before_, before_at_), see(fold_, before_.light.data(), time(before_at_));
        before_fine_ = false;
    }
    // One more thread, one piece at a time (para).
    class Beside {
    public:
        ~Beside() {
            if (!thread_.joinable()) return;
            { const std::lock_guard lock(mutex_); stop_ = true; }
            wake_.notify_all(), thread_.join();
        }
        void start(std::function<void()> piece) {
            if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
            { const std::lock_guard lock(mutex_); piece_ = std::move(piece); }
            wake_.notify_all();
        }
        void wait() {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return !piece_; });
        }
    private:
        void run() {
            std::unique_lock lock(mutex_);
            for (;;) {
                wake_.wait(lock, [this] { return stop_ || piece_; });
                if (stop_) return;
                lock.unlock();
                piece_();
                lock.lock();
                piece_ = nullptr;
                wake_.notify_all();
            }
        }
        std::mutex mutex_;
        std::condition_variable wake_;
        std::function<void()> piece_;
        bool stop_ = false;
        std::thread thread_;
    };
    void beside(std::function<void()> piece) const { if (rule_.para) beside_.start(std::move(piece)); else piece(); }
    void done() const { if (rule_.para) beside_.wait(); }
    struct Field { unsigned w = 0, h = 0, nx = 0, ny = 0, share = 0; std::array<std::int16_t, kAreas> area{}; };
    struct Path {  // the measure over a row of pictures (as Record, for the fields of this class, brightness only)
        struct Of { std::vector<int> level; std::vector<Ways> ways; std::vector<Turns> turns; };
        std::vector<float> low, high, dir;
        std::vector<int> side;
        std::vector<Of> of;
        bool any = false;
    };

    void begin(Path& q) const {
        for (auto* v : {&q.low, &q.high, &q.dir}) v->assign(kPoints, 0);
        q.side.assign(kPoints, 0), q.of.resize(field_.size());
        for (std::size_t z = 0; z < field_.size(); ++z) { const std::size_t n = std::size_t{field_[z].nx} * field_[z].ny; q.of[z].level.assign(n, 0), q.of[z].ways.assign(n, {}), q.of[z].turns.assign(n, {}); }
    }
    static float apart(const float* __restrict p, const float* __restrict q, int n) {
        std::array<float, 8> s{};
        int x = 0;
        for (; x + 8 <= n; x += 8) for (int k = 0; k < 8; ++k) s[k] += std::fabs(p[x + k] - q[x + k]);
        float r = s[0] + s[1] + s[2] + s[3] + s[4] + s[5] + s[6] + s[7];
        for (; x < n; ++x) r += std::fabs(p[x] - q[x]);
        return r;
    }
    static bool turn(Ways& q, int level, const std::array<std::int16_t, kAreas>& area, Turned& turned) {
        std::int16_t *__restrict edge = q.edge.data(), *__restrict way = q.dir.data(), *__restrict to = turned.data();
        const std::int16_t* __restrict least = area.data();
        const std::int16_t l = static_cast<std::int16_t>(level);
        std::int16_t any = 0;
        for (unsigned a = 0; a < kAreas; ++a) {
            const std::int16_t e = edge[a], w = way[a], d = static_cast<std::int16_t>(l - e), m = static_cast<std::int16_t>(e - l);
            const std::int16_t up = static_cast<std::int16_t>(-((w <= 0) & (d >= least[a]))), dn = static_cast<std::int16_t>(-((w >= 0) & (m >= least[a]))), on = static_cast<std::int16_t>(-(((w > 0) & (d > 0)) | ((w < 0) & (d < 0))));
            const std::int16_t t = static_cast<std::int16_t>(dn - up), any_way = static_cast<std::int16_t>(up | dn), move = static_cast<std::int16_t>(any_way | on);
            to[a] = t, way[a] = static_cast<std::int16_t>((w & ~any_way) | (t & any_way)), edge[a] = static_cast<std::int16_t>((e & ~move) | (l & move)), any = static_cast<std::int16_t>(any | t);
        }
        return any != 0;
    }
    // Calls each(size, field, level) for every field of every size: how many points of it are on their bright side.
    static std::vector<int>& columns() { static thread_local std::vector<int> c(std::size_t{kMost} * (kH + 1), 0); return c; }  // sums down the columns
    static void down(const std::vector<int>& side) {
        std::vector<int>& down = columns();
        for (unsigned y = 0; y < kH; ++y) {
            const int *__restrict a = down.data() + std::size_t{y} * kW, *__restrict f = side.data() + std::size_t{y} * kW;
            int* __restrict to = down.data() + std::size_t{y + 1} * kW;
            for (unsigned x = 0; x < kW; ++x) to[x] = a[x] + f[x];
        }
    }
    static int level_of(const Field& z, unsigned X, unsigned Y) {  // after down()
        const int *top = columns().data() + std::size_t{Y} * kW + X, *low = top + std::size_t{z.h} * kW;
        int l = 0;
        for (unsigned x = 0; x < z.w; ++x) l += low[x] - top[x];
        return l;
    }
    template <class Each> void levels(const std::vector<int>& side, Each&& each) const {
        down(side);
        const std::vector<int>& down = columns();
        std::array<int, kMost + 1> line;
        for (std::size_t s = 0; s < field_.size(); ++s) {
            const Field& z = field_[s];
            for (unsigned fy = 0, f = 0; fy < z.ny; ++fy) {
                const int *top = down.data() + std::size_t{fy} * rule_.grid * kW, *low = top + std::size_t{z.h} * kW;
                line[0] = 0;
                for (unsigned x = 0; x < kW; ++x) line[x + 1] = line[x] + low[x] - top[x];
                for (unsigned fx = 0; fx < z.nx; ++fx, ++f) each(s, f, line[fx * rule_.grid + z.w] - line[fx * rule_.grid]);
            }
        }
    }
    void see(Path& q, const float* x, std::uint32_t now) const {
        if (!q.any) q.any = true, q.low.assign(x, x + kPoints), q.high = q.low;
        else light_step(x, q.low.data(), q.high.data(), q.dir.data(), q.side.data());
        Turned turned;
        levels(q.side, [&](std::size_t s, unsigned f, int l) {
            typename Path::Of& o = q.of[s];
            if (l == o.level[f]) return;
            o.level[f] = l;
            if (!turn(o.ways[f], l, field_[s].area, turned)) return;
            Turns& t = o.turns[f];
            for (unsigned a = 0; a < kAreas; ++a)
                if (turned[a]) t.mask[a] = t.at(a, now) | 1, t.last[a] = now;
        });
    }
    static void push_on(const std::vector<float>& c, float sx, float sy, std::vector<float>& e) {  // e(x, y) = c(x - sx, y - sy), mirrored at the sides
        const auto mirror = [](int i, int n) { const int p = 2 * n; i %= p; if (i < 0) i += p; return i < n ? i : p - 1 - i; };
        const int ix = static_cast<int>(std::lround(sx)), iy = static_cast<int>(std::lround(sy)), W = kW, H = kH;
        e.resize(kPoints);
        std::array<int, kMost> from;
        for (int x = 0; x < W; ++x) from[x] = mirror(x - ix, W);
        const int a = std::clamp(ix, 0, W), b = std::clamp(W + std::min(ix, 0), 0, W);  // in here from[x] = x - ix
        for (int y = 0; y < H; ++y) {
            const float* q = &c[std::size_t(mirror(y - iy, H)) * W];
            float* t = &e[std::size_t(y) * W];
            if (std::abs(ix) >= W) { for (int x = 0; x < W; ++x) t[x] = q[from[x]]; continue; }
            for (int x = 0; x < a; ++x) t[x] = q[from[x]];
            std::copy(q + a - ix, q + b - ix, t + a);
            for (int x = b; x < W; ++x) t[x] = q[from[x]];
        }
    }
    static int last_second(std::uint64_t turns) { return std::popcount(turns & ((1ull << kSecond) - 1)); }
    unsigned sign_of(const Field& z) const { return area_from(z.share >= rule_.wide && rule_.wsign ? rule_.wsign : rule_.sign); }
    static unsigned area_from(unsigned share) { unsigned a = 0; while (a + 1 < kAreas && kSweepArea[a] < share) ++a; return a; }
    // The fields in doubt (adds_turn): will one of them have had `guess` turns of an area of `sign` within a second, if the game's own pictures go on by (x, y)?
    Verdict foresee(const std::vector<float>& b, float x, float y, std::uint32_t now) const {
        struct One { unsigned field, area; int level; std::int16_t edge, dir; std::uint32_t last; std::uint64_t mask; Verdict v; };
        static thread_local std::vector<float> lo, hi, dir, e;
        static thread_local std::vector<int> side;
        static thread_local std::vector<std::vector<One>> of;
        lo = game_.low, hi = game_.high, dir = game_.dir, side = game_.side;
        of.resize(field_.size());
        for (auto& q : of) q.clear();
        for (const Doubt& d : doubt_) {
            const typename Path::Of& g = game_.of[d.size];
            const unsigned a = d.area;
            of[d.size].push_back({d.field, a, g.level[d.field], g.ways[d.field].edge[a], g.ways[d.field].dir[a], g.turns[d.field].last[a], g.turns[d.field].mask[a], d.v});
        }
        const auto had = [](const One& o, std::uint32_t at) { return o.last && at - o.last < 64 ? o.mask << (at - o.last) : 0; };
        for (unsigned i = 0; i <= rule_.foresee && !enough_; ++i) {
            if (i) push_on(b, x * i, y * i, e);
            const std::uint32_t at = now + 1 + 2 * i;
            light_step(i ? e.data() : b.data(), lo.data(), hi.data(), dir.data(), side.data());
            down(side);
            for (std::size_t s = 0; s < field_.size(); ++s)
                for (One& o : of[s]) {
                    const Field& z = field_[s];
                    const unsigned a = o.area;
                    const int l = level_of(z, o.field % z.nx * rule_.grid, o.field / z.nx * rule_.grid);
                    const bool moved = l != o.level;
                    if (!moved && i) continue;
                    o.level = l;
                    int c = i ? 0 : last_second(had(o, at));
                    if (moved) {
                        const int least = z.area[a], d = l - o.edge, w = o.dir;
                        const bool up = w <= 0 && d >= least, dn = w >= 0 && -d >= least;
                        if (up || dn) o.mask = had(o, at) | 1, o.last = at, o.dir = static_cast<std::int16_t>(up ? 1 : -1), o.edge = static_cast<std::int16_t>(l), c = std::max(c, last_second(o.mask));
                        else if (w * d > 0) o.edge = static_cast<std::int16_t>(l);
                    }
                    if (c >= static_cast<int>(z.share >= rule_.wide ? rule_.wguess : rule_.guess)) return o.v;
                }
        }
        return {};
    }
    Verdict adds_turn(const std::vector<float>& h, const std::vector<float>& b, std::uint32_t now) const {
        static thread_local std::vector<float> lo, hi, dir;
        static thread_local std::vector<int> side, with1, with2, without, own, was1, was2;
        const auto sums = [&](const Path& q, const std::vector<float>* first, std::vector<int>& mid, std::vector<int>& end) {
            lo = q.low, hi = q.high, dir = q.dir, side = q.side;
            if (first) light_step(first->data(), lo.data(), hi.data(), dir.data(), side.data()), fill(mid, side);
            light_step(b.data(), lo.data(), hi.data(), dir.data(), side.data()), fill(end, side);
        };
        sums(seen_, &h, with1, with2), sums(seen_, nullptr, with1, without), sums(game_, nullptr, with1, own);
        const bool folds = rule_.fold && asked_;
        if (folds) sums(fold_, before_fine_ ? &before_.light : nullptr, was1, was2);
        const auto at = [](const std::vector<int>& s, const Field& z, unsigned X, unsigned Y) { const std::size_t S = kW + 1; return s[(Y + z.h) * S + X + z.w] - s[Y * S + X + z.w] - s[(Y + z.h) * S + X] + s[Y * S + X]; };
        const unsigned large = area_from(rule_.firm);
        doubt_.clear();
        if (rule_.storm) {
            const unsigned sa = area_from(rule_.starea);
            const std::uint64_t win = rule_.stwin >= 63 ? ~0ull : (1ull << (rule_.stwin + 1)) - 1;
            for (std::size_t s = 0; s < field_.size(); ++s) {
                const Field& z = field_[s];
                if (z.share < rule_.stsize) continue;
                for (unsigned fy = 0, f = 0; fy < z.ny; ++fy)
                    for (unsigned fx = 0; fx < z.nx; ++fx, ++f) {
                        std::uint64_t m = game_.of[s].turns[f].at(sa, now + 1) & win;
                        const int have = std::popcount(m);
                        if (have + 1 < static_cast<int>(rule_.storm)) continue;
                        bool more = false;
                        if (const int o2 = at(own, z, fx * rule_.grid, fy * rule_.grid); o2 != game_.of[s].level[f]) {
                            const Ways& q = game_.of[s].ways[f];
                            const int d = o2 - q.edge[sa], w = q.dir[sa];
                            more = (w <= 0 && d >= z.area[sa]) || (w >= 0 && -d >= z.area[sa]);
                        }
                        if (have + more >= static_cast<int>(rule_.storm)) return {Why::forecast, kSweepArea[sa], z.share, fx * rule_.grid, fy * rule_.grid};
                    }
            }
        }
        if (rule_.bar) {
            const unsigned ab = area_from(rule_.bar + 1);
            for (std::size_t s = 0; s < field_.size() && !enough_; ++s) {
                const Field& z = field_[s];
                if (z.share < rule_.bsize) continue;
                for (unsigned fy = 0, f = 0; fy < z.ny; ++fy)
                    for (unsigned fx = 0; fx < z.nx; ++fx, ++f) {
                        const unsigned X = fx * rule_.grid, Y = fy * rule_.grid;
                        if (last_second(game_.of[s].turns[f].at(ab, now)) >= static_cast<int>(kTurns)) return {Why::forecast, kSweepArea[ab], z.share, X, Y};
                        const int l0 = seen_.of[s].level[f], l1 = at(with1, z, X, Y), l2 = at(with2, z, X, Y);
                        if (l1 == l0 && l2 == l1) continue;
                        Turned t1{}, t2{}, nn{};
                        Ways w = seen_.of[s].ways[f], wn = w;
                        if (l1 != l0) turn(w, l1, z.area, t1);
                        if (l2 != l1) turn(w, l2, z.area, t2);
                        if (const int n2 = at(without, z, X, Y); n2 != l0) turn(wn, n2, z.area, nn);
                        for (unsigned a = ab; a < kAreas; ++a) {
                            if (!t1[a] && !t2[a]) continue;
                            const std::uint64_t past = seen_.of[s].turns[f].at(a, now), h1 = past | (t1[a] ? 1u : 0u), h2 = h1 << 1 | (t2[a] ? 1u : 0u);
                            const int c = std::max(last_second(h1), last_second(h2));
                            if (c < static_cast<int>(rule_.bcount) || last_second(past << 1 | (nn[a] ? 1u : 0u)) >= c) continue;
                            return {Why::flash, kSweepArea[a], z.share, X, Y};
                        }
                    }
            }
            return {};
        }
        for (std::size_t s = 0; s < field_.size() && !enough_; ++s) {
            const Field& z = field_[s];
            const int points = static_cast<int>(z.w * z.h);
            const bool wide = z.share >= rule_.wide;
            const unsigned low = std::min(large, area_from(wide && rule_.wlow ? rule_.wlow : rule_.low)), sign = sign_of(z);
            for (unsigned fy = 0, f = 0; fy < z.ny; ++fy)
                for (unsigned fx = 0; fx < z.nx; ++fx, ++f) {
                    const unsigned X = fx * rule_.grid, Y = fy * rule_.grid;
                    const int l0 = seen_.of[s].level[f], l1 = at(with1, z, X, Y), l2 = at(with2, z, X, Y);
                    if (l1 == l0 && l2 == l1) continue;
                    const bool strict = last_second(game_.of[s].turns[f].at(sign, now)) >= static_cast<int>(wide ? rule_.walert : rule_.alert) || (rule_.seen && last_second(seen_.of[s].turns[f].at(sign, now)) >= static_cast<int>(rule_.seen));
                    const int short_of = points * static_cast<int>(wide ? rule_.wloose : rule_.loose) / 1000;
                    Turned t1{}, t2{}, nn{}, no_{};
                    Ways w = seen_.of[s].ways[f];
                    if (l1 != l0) turn(w, l1, z.area, t1);
                    if (l2 != l1) turn(w, l2, z.area, t2);
                    const int n2 = at(without, z, X, Y), o2 = at(own, z, X, Y);
                    Ways wn = seen_.of[s].ways[f], wo = game_.of[s].ways[f];
                    if (n2 != l0) turn(wn, n2, z.area, nn);
                    if (o2 != game_.of[s].level[f]) turn(wo, o2, z.area, no_);
                    Ways wf = wo;
                    Turned f1{}, f2{};
                    int k2 = o2;
                    if (folds) {
                        wf = fold_.of[s].ways[f];
                        const int k0 = fold_.of[s].level[f], k1 = before_fine_ ? at(was1, z, X, Y) : k0;
                        k2 = at(was2, z, X, Y);
                        if (k1 != k0) turn(wf, k1, z.area, f1);
                        if (k2 != k1) turn(wf, k2, z.area, f2);
                    }
                    bool noted = false;
                    if (rule_.seven)
                        for (unsigned a = area_from(rule_.seven); a < kAreas; ++a) {
                            if (!t1[a] && !t2[a]) continue;
                            const std::uint64_t past = seen_.of[s].turns[f].at(a, now), h1 = past | (t1[a] ? 1u : 0u), h2 = h1 << 1 | (t2[a] ? 1u : 0u);
                            if (last_second(h1) < static_cast<int>(kTurns) && last_second(h2) < static_cast<int>(kTurns)) continue;
                            if (last_second(past << 1 | (nn[a] ? 1u : 0u)) >= static_cast<int>(kTurns) || last_second(game_.of[s].turns[f].at(a, now + 1) | (no_[a] ? 1u : 0u)) >= static_cast<int>(kTurns)) continue;
                            if (folds && last_second((fold_.of[s].turns[f].at(a, now) | (f1[a] ? 1u : 0u)) << 1 | (f2[a] ? 1u : 0u)) >= static_cast<int>(kTurns)) continue;
                            return {Why::flash, kSweepArea[a], z.share, X, Y};
                        }
                    if (rule_.add)
                        for (unsigned a = area_from(rule_.seven); a < kAreas; ++a) {
                            const int t = t1[a] ? t1[a] : t2[a];
                            if (!t) continue;
                            const auto lacks = [&](const Ways& q, int l) { return q.dir[a] == t ? -points : z.area[a] - t * (l - q.edge[a]); };
                            if (std::min(lacks(wn, n2), lacks(wo, o2)) <= 0) continue;  // it comes anyway
                            if (last_second(seen_.of[s].turns[f].at(a, now)) + 1 >= static_cast<int>(rule_.add)) return {Why::kinds, kSweepArea[a], z.share, X, Y};
                        }
                    for (unsigned a = low; a < kAreas; ++a) {
                        const int t = t1[a] ? t1[a] : t2[a];
                        bool no = false, out = false;  // refused in a strict field, refused in any
                        int by = 0;                    // so many points beyond what there would be without the extra picture
                        if (t) {
                            const auto lacks = [&](const Ways& q, int l) { return q.dir[a] == t ? -points : z.area[a] - t * (l - q.edge[a]); };  // so many points are missing for the same turn without the extra picture
                            const int least = std::min({lacks(wn, n2), lacks(wo, o2), folds ? lacks(wf, k2) : points});
                            by = least, out = a >= large && least > short_of;
                        } else if (const int d = w.dir[a]; d && d == wo.dir[a] && d == wn.dir[a])  // no turn, but the extreme from which the next one counts would lie farther out
                            by = std::min({d * (w.edge[a] - wn.edge[a]), d * (w.edge[a] - wo.edge[a]), folds && d == wf.dir[a] ? d * (w.edge[a] - wf.edge[a]) : points});
                        if (rule_.gap) {
                            if (out || ((wide || rule_.sgive) && a >= large && by * 1000 > points * static_cast<int>(wide ? rule_.give : rule_.sgive))) return {Why::swing, kSweepArea[a], z.share, X, Y};
                            if (by <= 0) continue;
                            const int e = (by * 1000 + points - 1) / points;
                            if (a < large && e <= static_cast<int>(wide ? rule_.wslack : rule_.slack)) continue;
                            const unsigned at_least = static_cast<unsigned>(std::max(static_cast<int>(kSweepArea[sign]), a < large ? 0 : 250 - 2 * e - static_cast<int>(rule_.gap)));
                            unsigned c = sign;
                            while (c + 1 < kAreas && kSweepArea[c + 1] <= at_least) ++c;
                            if (last_second(game_.of[s].turns[f].at(c, now)) >= static_cast<int>(wide ? rule_.walert : rule_.alert)) return {Why::swing, kSweepArea[a], z.share, X, Y};
                            if (!noted || c < doubt_.back().area) {
                                if (noted) doubt_.back().area = c; else noted = true, doubt_.push_back({static_cast<unsigned>(s), f, c, {Why::swing, kSweepArea[a], z.share, X, Y}});
                            }
                            continue;
                        }
                        no = by * 1000 > points * static_cast<int>(rule_.tight), out = out || ((wide || rule_.sgive) && a >= large && by * 1000 > points * static_cast<int>(wide ? rule_.give : rule_.sgive));
                        if (out || (no && strict)) return {Why::swing, kSweepArea[a], z.share, X, Y};
                        if (no && !noted) noted = true, doubt_.push_back({static_cast<unsigned>(s), f, sign, {Why::swing, kSweepArea[a], z.share, X, Y}});
                    }
                }
        }
        return {};
    }

    FlashSweepRule rule_;
    std::vector<Field> field_;
    Path game_, seen_;           // the game's own pictures alone, and everything that is shown
    Path fold_;                  // fold: what the version in the folder would have shown
    std::unique_ptr<FlashNet> was_;
    mutable Beside beside_;
    mutable Small before_;
    mutable std::uint64_t before_at_ = 0;
    mutable bool before_fine_ = false, asked_ = false;
    bool steered_ = true;
    mutable std::atomic<bool> enough_{false};  // para: the version before shows the picture, so the look going on is not needed
    struct Doubt { unsigned size, field, area; Verdict v; };
    mutable std::vector<Doubt> doubt_;  // fields where the last picture looked at does what only a strict field must not have
};

}  // namespace dream::boot
