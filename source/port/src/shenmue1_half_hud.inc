// ---- The HUD at 60 (29 December 2026) ----
// What stands flat on the picture is drawn by tasks of their own, once a step, and the in-between picture shows it as the last step drew it. In 23 recorded sessions three things of it move, and
// until today they moved 30 times a second:
// * the disc around the clock turns with the view. The game works it out: the clock's own drawing (0x0C0AD932) is run in the half step, where the view is the in-between one. The clock's counting is no part of it.
// * the boxes that slide in from the left and out again: a choice, the screen for paying, the things carried, a list.
// * the sign on the title page that turns.
// The game moves the boxes and the sign by a number a step, and there is nothing in it to halve: they stand half way between the last step's place and the next one's, which the look ahead gets from the game itself
// (half_step_average = off: they stand where the last step drew them).
// Only the place is new. What a piece shows, its colour and its light are the last step's; what comes, goes, blinks, fades or jumps does so when the game does it; a piece that is not the same one in both steps
// stays where it was. Every in-between picture goes through half_between and the net as before; for that the look ahead has to show these pieces at their next place, so their tasks run in it.
// settings.ini: half_step_hud = on | off (default on). off: all of this is left out.
// Testing: DREAM_S1_HUD_LOG=FILE: one line for each piece of work; DREAM_S1_HUD_NOTE=0: a moved piece is not written down for flat_sides (known bad in a wide picture: it jumps in every in-between picture).
enum class HudKind { none, clock, box, title };
HudKind hud_kind(std::uint32_t fn) {
    switch (fn) {
    case 0x0c1828b0u: return HudKind::clock;
    case 0x0c17ce5cu:  // a choice ("Play / Don't Play")
    case 0x0c0fc3d0u:  // the screen for paying
    case 0x0c0e4be8u:  // the things carried
    case 0x0c0e7ec0u:  // a list of up to nine lines (in none of the sessions)
        return HudKind::box;
    case 0x0c184c76u: return HudKind::title;
    default: return HudKind::none;
    }
}
constexpr std::uint32_t kClockDrawing = 0x8C0AD932u, kClockDisc = 0x8C203C64u;  // the disc's record: +4 its angle (65536 = once round), +8 which way it runs after the view (0: it is there), +36 how far it is faded in
constexpr float kHudJump = 66.0f;  // points of the 640 x 480 screen: the boxes go up to 64 in a step; more is a jump
struct HudNext {
    std::uint32_t slot = 0, fn = 0;
    std::vector<std::uint32_t> words[5];  // what the task added to each list
};
struct HudPiece { std::uint32_t list = 0, head = 0, at = 0, n = 0; };  // a strip in such words: its list, where its header and its first corner stand, how many corners
struct Hud {
    std::vector<HudNext> next;      // of the look ahead
    std::size_t n = 0;              // how many of them count
    std::uint64_t pass = 0;         // the step they follow
    bool on = false, open = false;  // these tasks run in this look ahead; the last of `next` is running
    std::uint32_t task = 0;         // the one that is running, 0: another task
    std::uint32_t start[5] = {};    // the lists' ends when it began
    std::uint64_t waits_until = 0;  // after one of them did not come to its end
    HudNext own;                    // what the clock's drawing draws with the in-between view
    SlotCall half;                  // what the in-between picture shows of a task
    std::uint64_t disc = 0, disc_half = 0, disc_stood = 0, boxes = 0, boxes_stood = 0, signs = 0, failed = 0;
};
Hud g_hud;
std::FILE* hud_log() {
    static std::FILE* const f = [] { const char* e = std::getenv("DREAM_S1_HUD_LOG"); return e && *e ? std::fopen(e, "wb") : nullptr; }();
    return f;
}
void hud_ends(dream::Memory& m, std::uint32_t (&at)[5]) { for (std::uint32_t i = 1; i < 5; ++i) at[i] = m.read32(kListEnds + 4u * i); }
void hud_words(dream::Memory& m, const std::uint32_t (&from)[5], std::vector<std::uint32_t> (&words)[5]) {
    const std::uint8_t* const ram = static_cast<dream::mem::DcMemory&>(m).ram();
    for (std::uint32_t i = 1; i < 5; ++i) {
        words[i].clear();
        const std::uint32_t s = from[i] & 0x00FFFFFFu, e = m.read32(kListEnds + 4u * i) & 0x00FFFFFFu;
        if (!s || e <= s || e - s > kRedrawMax) continue;
        words[i].resize((e - s) / 4u);
        std::memcpy(words[i].data(), ram + s, words[i].size() * 4u);
    }
}
// The strips in what a task drew. False: something else is among them.
bool hud_pieces(const std::vector<std::uint32_t> (&words)[5], std::vector<HudPiece>& out) {
    out.clear();
    if (!words[1].empty() || !words[3].empty()) return false;
    for (const std::uint32_t l : {2u, 4u}) {
        const std::vector<std::uint32_t>& w = words[l];
        std::size_t head = ~std::size_t{0};
        for (std::size_t i = 0; i + 8 <= w.size();) {
            if (w[i] >> 29 == 4u) {
                if (((w[i] >> 4) & 3u) != 0u) return false;  // only colours of one word: every corner is eight words then
                head = i;
                i += 8;
                continue;
            }
            if (w[i] >> 29 != 7u || head == ~std::size_t{0}) return false;
            HudPiece p{l, static_cast<std::uint32_t>(head), static_cast<std::uint32_t>(i), 0};
            for (bool last = false; !last; i += 8) {
                if (i + 8 > w.size() || w[i] >> 29 != 7u) return false;
                ++p.n;
                last = (w[i] & 0x10000000u) != 0;
            }
            out.push_back(p);
        }
    }
    return !out.empty();
}
float hud_x(const std::vector<std::uint32_t> (&w)[5], const HudPiece& p, std::uint32_t v) { return std::bit_cast<float>(w[p.list][p.at + 8u * v + 1u]); }
float hud_y(const std::vector<std::uint32_t> (&w)[5], const HudPiece& p, std::uint32_t v) { return std::bit_cast<float>(w[p.list][p.at + 8u * v + 2u]); }
void hud_put(std::vector<std::uint32_t> (&w)[5], const HudPiece& p, std::uint32_t v, float x, float y) {
    w[p.list][p.at + 8u * v + 1u] = std::bit_cast<std::uint32_t>(x);
    w[p.list][p.at + 8u * v + 2u] = std::bit_cast<std::uint32_t>(y);
}
// The same piece in both: material, texture, number of corners, depth and part of the texture. Its colour may be another one.
bool hud_same(const std::vector<std::uint32_t> (&a)[5], const HudPiece& p, const std::vector<std::uint32_t> (&b)[5], const HudPiece& q) {
    if (p.list != q.list || p.n != q.n || !std::equal(&a[p.list][p.head], &a[p.list][p.head] + 4, &b[q.list][q.head])) return false;
    const bool textured = (a[p.list][p.head] & 8u) != 0;
    for (std::uint32_t v = 0; v < p.n; ++v)
        for (std::uint32_t i = 3; i < (textured ? 6u : 4u); ++i)
            if (a[p.list][p.at + 8u * v + i] != b[q.list][q.at + 8u * v + i]) return false;
    return true;
}
// hud_layout = fit in a wide picture: a finished picture's pieces are put to their side by the exact box they were drawn with (flat_sides). A piece that has been moved here is written down with its new box, too.
void hud_note(const std::vector<std::uint32_t> (&was)[5], const std::vector<std::uint32_t> (&now)[5], const HudPiece& p) {
    static const bool on = [] { const char* e = std::getenv("DREAM_S1_HUD_NOTE"); return !e || *e != '0'; }();
    if (!on || !(g_wide_view > 1.0f) || p.n != 4 || g_flat_pieces.size() >= 4096) return;
    const auto box = [&p](const std::vector<std::uint32_t> (&w)[5]) {
        FlatPiece f{1e9f, -1e9f, 1e9f, -1e9f};
        for (std::uint32_t v = 0; v < 4; ++v) {
            f.x0 = std::min(f.x0, hud_x(w, p, v)), f.x1 = std::max(f.x1, hud_x(w, p, v));
            f.y0 = std::min(f.y0, hud_y(w, p, v)), f.y1 = std::max(f.y1, hud_y(w, p, v));
        }
        return f;
    };
    const FlatPiece a = box(was);
    for (std::size_t i = g_flat_pieces.size(); i-- > 0;) {
        const FlatPiece& k = g_flat_pieces[i];
        if (k.x0 != a.x0 || k.x1 != a.x1 || k.y0 != a.y0 || k.y1 != a.y1) continue;
        FlatPiece h = box(now);
        h.side = k.side, h.joins = k.joins, h.at = g_flat_count;
        g_flat_pieces.push_back(h);
        return;
    }
}
// Half way for a box: all it is made of has to be the same in both steps and go the same way; what stands still in both may stand.
std::uint32_t hud_box(SlotCall& h, const HudNext& next) {
    static std::vector<HudPiece> a, b;
    static std::vector<char> goes;
    if (!hud_pieces(h.words, a) || !hud_pieces(next.words, b) || a.size() != b.size()) return 0;
    goes.assign(a.size(), 0);
    float dx = 0, dy = 0;
    std::uint32_t n = 0;
    for (std::size_t k = 0; k < a.size(); ++k) {
        if (!hud_same(h.words, a[k], next.words, b[k])) return 0;
        const float x = hud_x(next.words, b[k], 0) - hud_x(h.words, a[k], 0), y = hud_y(next.words, b[k], 0) - hud_y(h.words, a[k], 0);
        for (std::uint32_t v = 1; v < a[k].n; ++v)
            if (std::fabs(hud_x(next.words, b[k], v) - hud_x(h.words, a[k], v) - x) > 0.02f || std::fabs(hud_y(next.words, b[k], v) - hud_y(h.words, a[k], v) - y) > 0.02f) return 0;
        if (std::fabs(x) < 0.01f && std::fabs(y) < 0.01f) continue;
        if (n && (std::fabs(x - dx) > 0.05f || std::fabs(y - dy) > 0.05f)) return 0;
        dx = x, dy = y;
        goes[k] = 1;
        ++n;
    }
    if (!n || std::hypot(dx, dy) > kHudJump) return 0;
    static std::vector<std::uint32_t> was[5];
    for (std::uint32_t i = 1; i < 5; ++i) was[i] = h.words[i];
    for (std::size_t k = 0; k < a.size(); ++k) {
        if (!goes[k]) continue;
        for (std::uint32_t v = 0; v < a[k].n; ++v)
            hud_put(h.words, a[k], v, 0.5f * (hud_x(was, a[k], v) + hud_x(next.words, b[k], v)), 0.5f * (hud_y(was, a[k], v) + hud_y(next.words, b[k], v)));
        hud_note(was, h.words, a[k]);
    }
    if (std::FILE* const f = hud_log()) std::fprintf(f, "%llu box %08x %u of %zu pieces by %.3f %.3f, first at %.3f %.3f %.3f\n", g_vblank, next.fn, n, a.size(), static_cast<double>(dx), static_cast<double>(dy),
                                                     static_cast<double>(hud_x(was, a[0], 0)), static_cast<double>(hud_x(h.words, a[0], 0)), static_cast<double>(hud_x(next.words, b[0], 0)));
    return n;
}
// Half way for the title page's sign: a sheet that turns a little about its own middle and keeps its size. Everything else on that page stays.
std::uint32_t hud_sign(SlotCall& h, const HudNext& next) {
    static std::vector<HudPiece> a, b;
    if (!hud_pieces(h.words, a) || !hud_pieces(next.words, b)) return 0;
    const float wide = g_wide_view > 1.0f ? g_wide_view : 1.0f;  // a wide picture's points stand closer together sideways
    std::uint32_t n = 0;
    for (std::size_t k = 0; k < a.size(); ++k) {
        if (a[k].n != 4) continue;
        std::size_t rank = 0, to = b.size();
        for (std::size_t j = 0; j < k; ++j) rank += hud_same(h.words, a[j], h.words, a[k]);
        for (std::size_t j = 0; j < b.size(); ++j)
            if (hud_same(h.words, a[k], next.words, b[j]) && rank-- == 0) { to = j; break; }
        if (to == b.size()) continue;
        float ax = 0, ay = 0, bx = 0, by = 0, most = 0, other = 0;
        for (std::uint32_t v = 0; v < 4; ++v) ax += 0.25f * hud_x(h.words, a[k], v), ay += 0.25f * hud_y(h.words, a[k], v), bx += 0.25f * hud_x(next.words, b[to], v), by += 0.25f * hud_y(next.words, b[to], v);
        for (std::uint32_t v = 0; v < 4; ++v) {
            const float x0 = hud_x(h.words, a[k], v), y0 = hud_y(h.words, a[k], v), x1 = hud_x(next.words, b[to], v), y1 = hud_y(next.words, b[to], v);
            most = std::max(most, std::hypot(x1 - x0, y1 - y0));
            other = std::max(other, std::fabs(std::hypot((x1 - bx) * wide, y1 - by) - std::hypot((x0 - ax) * wide, y0 - ay)));
        }
        if (most < 0.01f || most > 8.0f || other > 0.1f || std::hypot(bx - ax, by - ay) > 0.5f) continue;
        for (std::uint32_t v = 0; v < 4; ++v)
            hud_put(h.words, a[k], v, 0.5f * (hud_x(h.words, a[k], v) + hud_x(next.words, b[to], v)), 0.5f * (hud_y(h.words, a[k], v) + hud_y(next.words, b[to], v)));
        ++n;
        if (std::FILE* const f = hud_log()) std::fprintf(f, "%llu sign piece %zu of %zu, corners by up to %.3f\n", g_vblank, k, a.size(), static_cast<double>(most));
    }
    return n;
}
// The clock's disc: the game's own drawing of the clock, seen from the in-between view. Of what it draws only the disc's corners are taken.
std::uint32_t hud_disc(SlotCall& h, const HudNext& next, dream::sh4::Ctx& c, dream::Memory& m) {
    static std::vector<HudPiece> a, b, o;
    if (g_half_camera_last || !hud_pieces(h.words, a) || a.size() < 4) return 0;
    std::uint32_t from[5];
    hud_ends(m, from);
    const std::uint32_t angle = m.read32(kClockDisc + 4u), way = m.read32(kClockDisc + 8u), in = m.read32(kClockDisc + 36u);
    dream::sh4::call_indirect(c, m, kClockDrawing);
    bool half = false;
    if (m.read32(kClockDisc + 8u) != 0) {  // it runs after the view by a fixed amount a step, 2 degrees: by half of it. So it begins half of it farther back and runs its step from there.
        const std::int32_t went = static_cast<std::int16_t>(m.read32(kClockDisc + 4u) - angle);
        for (std::uint32_t i = 1; i < 5; ++i) m.write32(kListEnds + 4u * i, from[i]);
        m.write32(kClockDisc + 4u, static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(static_cast<std::int32_t>(angle) - went / 2))));
        m.write32(kClockDisc + 8u, way);
        m.write32(kClockDisc + 36u, in);
        dream::sh4::call_indirect(c, m, kClockDrawing);
        half = true;
    }
    hud_words(m, from, g_hud.own.words);
    for (std::uint32_t i = 1; i < 5; ++i) m.write32(kListEnds + 4u * i, from[i]);
    if (!hud_pieces(g_hud.own.words, o) || !hud_pieces(next.words, b) || o.size() != a.size() || b.size() != a.size()) return 0;
    const std::size_t k = a.size() - 1;  // it is drawn last, over the dial and the hands
    if (a[k].n != 4 || !hud_same(h.words, a[k], g_hud.own.words, o[k]) || !hud_same(h.words, a[k], next.words, b[k])) return 0;
    float most = 0;
    bool on_way = true;
    for (std::uint32_t v = 0; v < 4; ++v) {
        const float x0 = hud_x(h.words, a[k], v), y0 = hud_y(h.words, a[k], v), x = hud_x(g_hud.own.words, o[k], v), y = hud_y(g_hud.own.words, o[k], v), x1 = hud_x(next.words, b[k], v), y1 = hud_y(next.words, b[k], v);
        const auto past = [](float p, float q, float r) { return std::max(std::min(p, r) - q, q - std::max(p, r)); };
        const float out = std::max(past(x0, x, x1), past(y0, y, y1));
        if (out > 1.5f && out > 0.2f * std::hypot(x1 - x0, y1 - y0)) on_way = false;  // a little stricter than half_between, which would refuse the whole picture for it
        most = std::max(most, std::hypot(x - x0, y - y0));
    }
    if (std::FILE* const f = hud_log())
        std::fprintf(f, "%llu disc %s corner %.3f %.3f | %.3f %.3f | %.3f %.3f by up to %.3f%s\n", g_vblank, half ? "after" : "with", static_cast<double>(hud_x(h.words, a[k], 0)), static_cast<double>(hud_y(h.words, a[k], 0)),
                     static_cast<double>(hud_x(g_hud.own.words, o[k], 0)), static_cast<double>(hud_y(g_hud.own.words, o[k], 0)), static_cast<double>(hud_x(next.words, b[k], 0)), static_cast<double>(hud_y(next.words, b[k], 0)),
                     static_cast<double>(most), !on_way ? " NOT ON ITS WAY, it stays" : "");
    if (!on_way) { ++g_hud.disc_stood; return 0; }
    if (most < 0.01f) return 0;
    for (std::uint32_t v = 0; v < 4; ++v) hud_put(h.words, a[k], v, hud_x(g_hud.own.words, o[k], v), hud_y(g_hud.own.words, o[k], v));  // (flat_in has written its new box down)
    g_hud.disc_half += half;
    return 1;
}
// The look ahead: does this task run in it? Only one that drew something that can move.
bool hud_runs(std::uint32_t fn, const SlotCall& s) {
    static std::vector<HudPiece> a;
    switch (hud_kind(fn)) {
    case HudKind::clock: return hud_pieces(s.words, a) && a.size() >= 4;  // the dial, the hands and the disc
    case HudKind::box: return g_half_average && !s.words[2].empty();
    case HudKind::title: return g_half_average && g_wide_clouds + 3 >= g_vblank;  // the title page itself, not the start menu, which the same task draws
    default: return false;
    }
}
void hud_open(std::uint32_t slot, std::uint32_t fn, dream::Memory& m) {
    if (g_hud.n == g_hud.next.size()) g_hud.next.emplace_back();
    HudNext& x = g_hud.next[g_hud.n++];
    x.slot = slot, x.fn = fn;
    hud_ends(m, g_hud.start);
    g_hud.open = true;
    g_hud.task = fn;
}
void hud_close(dream::Memory& m) {
    if (!std::exchange(g_hud.open, false)) return;
    hud_words(m, g_hud.start, g_hud.next[g_hud.n - 1].words);
    g_hud.task = 0;
}
// The half step: the in-between picture's words of such a task instead of the last step's. False: nothing of it moves.
bool hud_draw(std::uint32_t slot, std::uint32_t fn, SlotCall& s, dream::sh4::Ctx& c, dream::Memory& m) {
    if (!g_half_hud || g_hud.pass != g_pass) return false;
    const HudKind kind = hud_kind(fn);
    if (kind == HudKind::none) return false;
    const auto next = std::find_if(g_hud.next.begin(), g_hud.next.begin() + static_cast<std::ptrdiff_t>(g_hud.n), [&](const HudNext& x) { return x.slot == slot && x.fn == fn; });
    if (next == g_hud.next.begin() + static_cast<std::ptrdiff_t>(g_hud.n)) return false;
    SlotCall& h = g_hud.half;
    h.slot = s.slot, h.fn = s.fn, h.sent = s.sent;
    for (std::uint32_t i = 1; i < 5; ++i) h.words[i] = s.words[i], h.start[i] = s.start[i];
    if (kind == HudKind::clock) {
        if (!hud_disc(h, *next, c, m)) return false;
        ++g_hud.disc;
    } else if (kind == HudKind::box) {
        if (!hud_box(h, *next)) { g_hud.boxes_stood += h.words[2] != next->words[2]; return false; }
        ++g_hud.boxes;
    } else {
        if (!hud_sign(h, *next)) return false;
        ++g_hud.signs;
    }
    s.used = true;
    slot_draw(h, m);
    g_half_all_held = false;
    return true;
}
void hud_report() {
    if (g_hud.disc || g_hud.boxes || g_hud.signs || g_hud.failed)
        std::fprintf(stderr, "shenmue1: half steps, vblank %llu: the HUD: the clock's disc %llu times by its own code (%llu of them while it runs after the view, %llu times it stayed), boxes half way %llu times (%llu times they changed "
                     "otherwise and stayed), the title page's sign %llu times; %llu look aheads made again without these tasks\n", g_vblank, static_cast<unsigned long long>(g_hud.disc), static_cast<unsigned long long>(g_hud.disc_half),
                     static_cast<unsigned long long>(g_hud.disc_stood), static_cast<unsigned long long>(g_hud.boxes), static_cast<unsigned long long>(g_hud.boxes_stood), static_cast<unsigned long long>(g_hud.signs),
                     static_cast<unsigned long long>(g_hud.failed));
}
