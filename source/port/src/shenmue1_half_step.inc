// ---- The half step (2026-12-24: "the game draws each picture") ---------------
// The game runs exactly as at 30: its rules, timers and button presses are not touched. After each step of
// it, before the first task of the next one begins, the game's own code is run once more on the side, by
// half a step (System::run_aside): the clock stands still, no device is written, and everything it changed
// is put back, as if it had never run. The display list it builds is drawn as the picture for the second of
// the two vblanks the game's own picture stands for (host_controls().extra_picture). No picture and no pose
// is blended: the game works out both.
// * The state it starts from is the one the next step will start from, with the pad reading the next step
//   will get, so what the next step is going to decide, the half step decides the same way.
// * Tasks with a proper half step (kHalfTasks) run in it; what counts whole steps in them is halved
//   (kHalfParts, half_* below). Every other task draws again what it drew in the last step.
// * If anything goes wrong in it, there is no in-between picture, as at 30, and the log says why.
// * The in-between picture is shown only if it lies between its neighbours: the same tasks are run on the side once more, by a whole step with
//   nothing halved, which gives what the next picture will show of them, and the three are compared piece by piece (half_between). The look
//   ahead decides whether the picture is shown, nothing else.
// settings.ini: half_step = on | off (default off). It needs frame_rate = 30.
// half_step_camera = between | last (default between): where the in-between picture is seen from. between: half way from the view of the last
// picture to the one the camera's own code works out for the next step (half_camera_middle). last: from the last picture's place.
// half_step_average = on | off (default on): some things have no half step in the game's code: nothing in them could be halved. on: they stand half way between two results
// that the game itself worked out, the last step's and the next one's (the look ahead's). No picture is ever mixed with another. They are: the view, wherever a rule or a script
// moves it that has no half step (half_camera_middle); hair, braids, ribbons and belts (hang_half); loose clothing (cloth_half); the trail behind a blow (half_trail); what a script puts somewhere, and the points it holds hands
// and heads at (half_placed, half_points), and what it turns, like the leaf of a door (half_turned); snow and rain (half_weather); a joint where a motion's curve leaves the way between two of its frames (half_joint). off: they stay as
// the last step left them; the camera has half steps of its own for walking and for paths, and where it has none there is no in-between picture. The boxes of the HUD that slide and the title page's sign
// belong here too (half_step_hud = on | off, default on; shenmue1_half_hud.inc, with the clock's disc, which the game works out itself).
const std::uint32_t kHalfTasks[] = {0x0c0aaa50u, 0x0c09ec10u, 0x0c12faceu, 0x0c0a4874u, 0x0c0a48cau, 0x0c0a47acu, 0x0c099816u, 0x0c1376b2u, 0x0c18bc6cu, 0x0c153524u, 0x0c1c1832u, 0x0c114d54u};
// (0c171356: the number displays of the arcade's machines and the lit letters of the QTE ones: a list that scripts fill and this part draws, seen from the present view.)
const std::uint32_t kHalfParts[] = {0x0c0a62dcu, 0x0c1136bcu, 0x0c0ac1ccu, 0x0c0a2e98u, 0x0c0d9492u, 0x0c0ddefcu, 0x0c0bbb60u, 0x0c171356u, 0x0c0ee1bau, 0x0c1834d0u};
constexpr std::uint32_t kClothPart = 0x0c0ae758u;  // runs in the look ahead alone (cloth_half)
constexpr std::uint32_t kCameraTask = 0x0c09ec10u;
constexpr std::uint64_t kHalfCycles = 200'000'000ull / 60 * 4;  // longer than four vblanks: it is stuck
constexpr std::uint32_t kListStarts = 0x8C22BB08u;              // where the lists of this step's picture begin

struct HalfDone {};  // thrown when the runner comes round to the root task again
// Thrown when a task turns out, while it runs, to be under a rule that has no half step yet: the half step is made again with that
// task held, and so are the next ones for a while.
struct HalfHold {};
// Thrown when the camera goes to a new shot in the step that is worked out: there is no in-between picture this time, the last one stays, as at 30.
// The old view with the rest of the picture already the new shot's is neither of the two (what is shown there, how it is lit).
struct HalfShot { std::uint32_t why; };
struct HalfHeld { std::uint32_t task = 0, why = 0; std::uint64_t until = 0, times = 0; };
HalfHeld g_half_held[8];
struct HalfStats {
    std::uint64_t steps = 0, ran = 0, drawn = 0, turned_down = 0, cycles = 0, pages = 0, words = 0, stores = 0, open = 0, interpreted = 0;
    std::uint32_t pages_max = 0;
    double run_us = 0, run_max = 0, draw_us = 0, draw_max = 0;
    std::vector<std::pair<std::string, std::uint64_t>> no;  // why there was no in-between picture
};
HalfStats g_hs;
bool g_half_root = false;       // the root task has begun; the next task the runner calls is the step's first
std::size_t g_half_next = 0;    // the calls of the last step up to here are drawn or passed
std::uint32_t g_half_start[5] = {};
std::vector<std::uint32_t> g_half_list;  // the list of the in-between picture
std::uint64_t g_half_renders = 0;        // renders so far, when the last step began
[[noreturn]] void half_root() { throw HalfDone{}; }
// task: the task that has to wait, or one object of the people's task; for this half step and the next `steps` ones.
HalfHeld& half_held(std::uint32_t task, std::uint32_t why) {
    HalfHeld* to = &g_half_held[0];
    for (HalfHeld& h : g_half_held) {
        if (h.task == task && h.why == why) { to = &h; break; }
        if (!h.task) { to = &h; break; }
    }
    if (to->task != task || to->why != why) *to = {task, why};
    return *to;
}
[[noreturn]] void half_hold(std::uint32_t task, std::uint32_t why, std::uint64_t steps) {
    if (task == 0x0c09ec10u) throw HalfShot{why};
    half_held(task, why).until = g_hs.steps + steps;
    throw HalfHold{};
}
// The same after the run, for this half step only. False: too many at once.
std::vector<std::uint32_t> g_half_waiting;  // the people who wait in this half step
bool half_wait(std::uint32_t object) {
    if (g_half_waiting.size() >= 32) return false;
    g_half_waiting.push_back(object);
    return true;
}
bool half_is_held(std::uint32_t task) {
    if (std::find(g_half_waiting.begin(), g_half_waiting.end(), task) != g_half_waiting.end()) return true;
    for (HalfHeld& h : g_half_held) if (h.task == task && h.until >= g_hs.steps) { h.times += !g_half_whole; return true; }
    return false;
}
float half_f(dream::Memory& m, std::uint32_t a) { const std::uint32_t w = m.read32(a); float v; std::memcpy(&v, &w, 4); return v; }
void half_put(dream::Memory& m, std::uint32_t a, float v) { std::uint32_t w; std::memcpy(&w, &v, 4); m.write32(a, w); }
// The camera's ways without a half step of their own, seen from the state the step starts from. 0: none. 1: a new view, it waits for the next step.
// The others: looking around, following someone, shaking, views that scripts steer. They have dozens of filters, counts and turns.
// There the camera's task works out its whole next step, as the game will, and the half step shows the view half way there: its place, its
// target, its angles. The game's next step ends where this one was going, so the view is always between the two.
bool g_half_camera_whole = false;
std::uint64_t g_camera_rule_pass = ~0ull;  // the last step in which one of the two rules ran
void half_camera_rule() {
    if (g_half_whole) return;
    if (!g_half) { if (g_half_on) g_camera_rule_pass = g_pass; return; }
    if (g_half_camera_whole) return;
    g_camera_rule_pass = g_pass;  // it begins now: the half step is made again, with a whole step of the camera
    throw HalfHold{};
}
std::uint32_t half_camera_waits(dream::Memory& m) {
    const auto w = [&](std::uint32_t a) { return m.read32(a); };
    if (w(0x8C203670u) & 3u) return 1;  // a mode has just begun: a new view
    switch (w(0x8C203674u)) {
    case 0:
        if (w(0x8C226FBCu)) return 2;                              // looking around
        if (w(0x8C2ABA5Cu)) return 3;                              // walking camera, its fast rates
        if (m.read8(0x8C226FCBu)) return 4;                        // walking camera, its count
        break;
    case 7: case 10: case 16: case 17: return 100u + w(0x8C203674u);
    default: break;
    }
    if (w(0x8C2037E4u)) return 5;
    if (w(0x8C22816Cu) | w(0x8C228170u)) return 6;
    if (w(0x8C2264E4u)) return 7;
    if (g_camera_rule_pass == g_pass) return 8;                    // one of two rules on top of the mode (0c14cb0c, 0c14d5be)
    return 0;
}
// The ways that have a half step of their own (walking, paths) take it. Until 2026-12-25 they were put half way like the others, because a rule that changes within the step (a path that
// ends, a floor, a person in the way) is in the look ahead's view only; now that is seen by holding the two against each other (half_view_on_way), and only then the middle is taken.
// Testing: DREAM_S1_HALF_CAMERA=between takes the middle everywhere, as before.
bool half_camera_always() {
    static const bool middle = [] { const char* e = std::getenv("DREAM_S1_HALF_CAMERA"); return e && std::strcmp(e, "between") == 0; }();
    return middle && g_half_average;
}
unsigned long long g_view_ways[3] = {};  // by its own half step, half way for want of one, half way because its own left the way
std::vector<std::pair<std::uint32_t, std::uint64_t>> g_half_camera_waited;
constexpr std::uint32_t kViewWithout = 0x8C09EC10u;  // half_step_average = off: the view moves by something that has no half step

// What the camera's task made of the view. If it is a cut and not a movement, there is no in-between picture (HalfShot): none may show a place
// between two shots. The game marks a new shot itself (ShotMark below); a step that carries a mark is one unless the view goes on just as in the
// step before. Whatever carries no mark is judged by its size (over 51,000 steps of three sessions, a script of mine):
// * more than half a metre away half way, or turned by more than a sixteenth of a circle;
// * a view that stood still in the last step and now goes more than 10 cm or 2 degrees at once. A movement that begins so fast begins one
//   picture later, from a view that stood still;
// * a step of more than 30 cm or 10 degrees that differs from the one before by as much.
// The two marks of a path's piece (8C21A31C, 8C17DF20) stand for more than new shots: a shaking camera has a key in every step, and the step right behind
// a cut passes the cut's second key. Where the view stays where it was, both in this half step and in the look ahead's next picture (10 cm, 2 degrees, the
// opening and the roll half a degree), there are no two shots to stand between, and these two marks alone are no cut (2026-12-30).
struct HalfView {
    bool on = false;
    float eye[3] = {}, target[3] = {}, beside[3] = {}, ryo = 0;  // beside: up, back and to the side of the view; ryo: how solid Ryo is drawn
    std::uint32_t angle[6] = {}, person = 0;                     // three for the opening, the roll, a turn on the spot, its direction
};
constexpr std::uint32_t kViewAngles[6] = {0x8C20371Cu, 0x8C203720u, 0x8C203724u, 0x8C203728u, 0x8C2037B8u, 0x8C2036D8u};
HalfView g_half_view, g_half_view_from;  // the last picture's, and the one the half step starts from
HalfView g_half_view_to;                 // half_step_camera = last: where the camera's task went, before the last picture's view was put back
// The game's own marks of a new shot, as they stand after the camera's task:
// * the camera's mode, and the objects its place and its target hang on (a script hands it to another object);
// * in a mode that follows a path: whether one runs, its data, its clock, and for each of its eight curves (place, target, roll, opening) the first
//   key of the present piece. Two keys with the same time end a piece (0x8C08F148), and the next piece is another shot.
struct ShotMark {
    std::uint32_t mode = 0, hangs[2] = {}, path[2] = {}, first[8] = {};
    std::int32_t clock = 0;
    bool follows = false;
};
constexpr std::uint32_t kPathCurve = 0x8C21A318u;  // 28 bytes each: +0 keys, +4 first key of the piece, +12 times in seconds, +16 values
ShotMark shot_mark(dream::Memory& m) {
    ShotMark s;
    s.mode = m.read32(0x8C203674u);
    s.hangs[0] = m.read32(0x8C203678u);
    s.hangs[1] = m.read32(0x8C20369Cu);
    s.follows = s.mode == 6 || s.mode == 8 || s.mode == 14;
    if (!s.follows) return s;
    s.path[0] = m.read32(0x8C21D660u);
    s.path[1] = m.read32(0x8C21A310u);
    s.clock = static_cast<std::int32_t>(m.read32(0x8C21A308u));
    for (std::uint32_t i = 0; i < 8; ++i) s.first[i] = m.read32(kPathCurve + 28u * i + 4u);
    return s;
}
// The mark between the last step and the present one: 0, or the address the log names. Two keys less than 0.04 s apart (0x8C17DF20) count too: there
// the game holds the first one's value until the second one's time and draws nothing between them.
std::uint32_t new_shot(dream::Memory& m, const ShotMark& was) {
    const ShotMark now = shot_mark(m);
    if (now.mode != was.mode) return 0x8C203674u;
    if (now.hangs[0] != was.hangs[0] || now.hangs[1] != was.hangs[1]) return 0x8C203678u;
    if (!now.follows) return 0;
    if (now.path[0] != was.path[0] || now.path[1] != was.path[1] || now.clock < was.clock) return 0x8C21A310u;
    const float from = static_cast<float>(was.clock) / 60.0f, to = static_cast<float>(now.clock) / 60.0f;
    for (std::uint32_t i = 0; i < 8; ++i) {
        if (now.first[i] != was.first[i]) return 0x8C21A31Cu;
        const std::uint32_t at = kPathCurve + 28u * i, keys = m.read32(at), times = m.read32(at + 12u), values = m.read32(at + 16u);
        const auto ram = [](std::uint32_t p) { return (p & 3u) == 0 && ((p & 0x1FFFFFFFu) >> 24) == 0x0Cu; };
        if (keys < 2 || keys > 20000 || !ram(times) || !ram(values)) continue;
        std::uint32_t lo = 0, hi = keys;  // the first key later than the last step
        while (lo < hi) { const std::uint32_t k = (lo + hi) / 2; if (half_f(m, times + 4u * k) > from) hi = k; else lo = k + 1; }
        for (std::uint32_t k = lo; k < keys && k > 0 && half_f(m, times + 4u * k) <= to; ++k)
            if (half_f(m, times + 4u * k) - half_f(m, times + 4u * k - 4u) < 0.04f && half_f(m, values + 4u * k) != half_f(m, values + 4u * k - 4u)) return 0x8C17DF20u;
    }
    return 0;
}
// What the last step was drawn with. A script may move the view after the camera's task has run: then the words hold the next picture's.
struct ViewShown { std::uint64_t pass = ~0ull; HalfView view; ShotMark mark; };
ViewShown g_view_shown, g_view_before;  // the last step's and the one before it
ViewShown g_view_next;                  // the look ahead's
unsigned long long g_view_scripts[2] = {};  // times a view that a script moves was put half way, and was kept
unsigned long long g_view_follows[2] = {};  // times the look ahead's view was the end of the way for a view the camera's own code moves, and was not
HalfView half_view(dream::Memory& m) {
    HalfView v{true};
    for (std::uint32_t i = 0; i < 3; ++i) {
        v.eye[i] = half_f(m, 0x8C2036C0u + 4u * i);
        v.target[i] = half_f(m, 0x8C2036CCu + 4u * i);
        v.beside[i] = half_f(m, 0x8C2037BCu + 4u * i);
    }
    for (int i = 0; i < 6; ++i) v.angle[i] = m.read32(kViewAngles[i]);
    v.person = m.read32(0x8C2038B0u) | 0x80000000u;
    v.ryo = (v.person >> 24) == 0x8Cu ? half_f(m, v.person + 72u) : 0.0f;
    return v;
}
std::uint32_t half_angle(std::uint32_t before, std::uint32_t now);
// A turn written as three angles is, in the game (0x0c091868), one about x, then y, then z. Every turn can be written in two ways, and where the angle about y
// is near a quarter of a circle the other two run away together while the thing hardly turns (Ryo while he aims at the darts machine). So the way from one turn
// to the next, and half of it, are worked out on the turn itself.
struct HalfTurn { double at[3][3]; };  // rows
HalfTurn turn_of(const std::uint32_t* a) {
    double s[3], c[3];
    for (int i = 0; i < 3; ++i) { const double w = static_cast<std::int16_t>(a[i]) * (3.14159265358979323846 / 32768.0); s[i] = std::sin(w); c[i] = std::cos(w); }
    return {{{c[1] * c[2], s[0] * s[1] * c[2] - c[0] * s[2], c[0] * s[1] * c[2] + s[0] * s[2]},
             {c[1] * s[2], s[0] * s[1] * s[2] + c[0] * c[2], c[0] * s[1] * s[2] - s[0] * c[2]},
             {-s[1], s[0] * c[1], c[0] * c[1]}}};
}
HalfTurn turn_after(const HalfTurn& a, const HalfTurn& b, bool from_a) {  // a * b, or with from_a the turn that leads from a to b: a backwards * b
    HalfTurn o{};
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) for (int k = 0; k < 3; ++k) o.at[i][j] += (from_a ? a.at[k][i] : a.at[i][k]) * b.at[k][j];
    return o;
}
bool turn_way(const HalfTurn& a, const HalfTurn& b, double (&way)[3]) {  // axis * angle (radians) from a to b; false: more than an eighth of a circle
    const HalfTurn q = turn_after(a, b, true);
    const double c = std::clamp(0.5 * (q.at[0][0] + q.at[1][1] + q.at[2][2] - 1.0), -1.0, 1.0), angle = std::acos(c), sine = std::sin(angle);
    const double by = angle < 1e-4 ? 0.5 : 0.5 * angle / std::max(sine, 1e-9);
    way[0] = by * (q.at[2][1] - q.at[1][2]);
    way[1] = by * (q.at[0][2] - q.at[2][0]);
    way[2] = by * (q.at[1][0] - q.at[0][1]);
    return angle <= 3.14159265358979323846 / 4;
}
// Half way from the turn a to the turn b, written as three angles near a's. False: it is a jump.
bool turn_middle(const std::uint32_t* a, const std::uint32_t* b, std::uint32_t* to) {
    const HalfTurn from = turn_of(a);
    double w[3];
    if (!turn_way(from, turn_of(b), w)) return false;
    double l = 0;
    for (double& x : w) { x *= 0.5; l += x * x; }
    l = std::sqrt(l);
    const double s = l < 1e-9 ? 1.0 : std::sin(l) / l, k = l < 1e-9 ? 0.5 : (1.0 - std::cos(l)) / (l * l), c = std::cos(l);
    const HalfTurn by{{{c + k * w[0] * w[0], k * w[0] * w[1] - s * w[2], k * w[0] * w[2] + s * w[1]},
                       {k * w[1] * w[0] + s * w[2], c + k * w[1] * w[1], k * w[1] * w[2] - s * w[0]},
                       {k * w[2] * w[0] - s * w[1], k * w[2] * w[1] + s * w[0], c + k * w[2] * w[2]}}};
    const HalfTurn h = turn_after(from, by, false);
    constexpr double unit = 32768.0 / 3.14159265358979323846;
    const auto apart = [](int x, std::uint32_t y) { return std::abs(static_cast<int>(static_cast<std::int16_t>(x - static_cast<int>(y)))); };
    int best = 1 << 30, found[3] = {};
    for (int way = 0; way < 2; ++way) {  // the two ways to write it
        const double sign = way ? -1.0 : 1.0, flat = sign * std::hypot(h.at[0][0], h.at[1][0]);
        const double y = std::atan2(-h.at[2][0], flat);
        double x = std::hypot(h.at[2][1], h.at[2][2]) < 1e-3 ? static_cast<std::int16_t>(a[0]) / unit : std::atan2(sign * h.at[2][1], sign * h.at[2][2]);
        const int ix = static_cast<int>(std::lround(x * unit)), iy = static_cast<int>(std::lround(y * unit));
        const std::uint32_t flatter[3] = {static_cast<std::uint32_t>(ix), static_cast<std::uint32_t>(iy), 0u};
        const HalfTurn p = turn_of(flatter);  // what is left for the angle about z, with the two others as they are written
        const double c0 = h.at[0][0] * p.at[0][0] + h.at[0][1] * p.at[0][1] + h.at[0][2] * p.at[0][2], s0 = h.at[1][0] * p.at[0][0] + h.at[1][1] * p.at[0][1] + h.at[1][2] * p.at[0][2];
        const int iz = static_cast<int>(std::lround(std::atan2(s0, c0) * unit));
        const int d = apart(ix, a[0]) + apart(iy, a[1]) + apart(iz, a[2]);
        if (d < best) { best = d; found[0] = ix; found[1] = iy; found[2] = iz; }
    }
    for (int i = 0; i < 3; ++i) to[i] = a[i] + static_cast<std::uint32_t>(static_cast<int>(static_cast<std::int16_t>(found[i] - static_cast<int>(a[i]))));
    return true;
}
// The numbers of the program that the walking camera reads, and the pace: for a whole step of the camera as the game has them, else halved.
void half_camera_numbers(dream::Memory& m, bool whole);
// The camera's task has worked out its whole next step (g_half_camera_whole), and nothing has been drawn from it yet: back to half way
// between the last picture's view and this one. The rest of the task, which draws, is half a step again.
bool half_same_view(const HalfView& a, const HalfView& b) {
    return std::memcmp(a.eye, b.eye, sizeof a.eye) == 0 && std::memcmp(a.target, b.target, sizeof a.target) == 0;
}
// A movement going on: the step b -> c is like the step a -> b, to half of the larger of the two and a little.
bool half_goes_on(const float (&a)[3], const float (&b)[3], const float (&c)[3], float least) {
    float x = 0, y = 0, d = 0;
    for (int i = 0; i < 3; ++i) {
        const float p = b[i] - a[i], q = c[i] - b[i];
        x += p * p; y += q * q; d += (q - p) * (q - p);
    }
    return std::sqrt(d) <= least + 0.5f * std::sqrt(std::max(x, y));
}
bool half_goes_on(std::uint32_t a, std::uint32_t b, std::uint32_t c) {  // the same for a turn, to 0.2 degrees
    const int last = static_cast<std::int16_t>(b - a), step = static_cast<std::int16_t>(c - b);
    return 2 * std::abs(step - last) <= 72 + std::max(std::abs(step), std::abs(last));
}
// The same for a turn written as three angles.
bool half_turn_goes_on(const std::uint32_t* a, const std::uint32_t* b, const std::uint32_t* c) {
    const HalfTurn ta = turn_of(a), tb = turn_of(b), tc = turn_of(c);
    double p[3], q[3], x = 0, y = 0, d = 0;
    if (!turn_way(ta, tb, p) || !turn_way(tb, tc, q)) return false;
    for (int i = 0; i < 3; ++i) { x += p[i] * p[i]; y += q[i] * q[i]; d += (q[i] - p[i]) * (q[i] - p[i]); }
    return std::sqrt(d) <= 0.0035 + 0.5 * std::sqrt(std::max(x, y));
}
// Does the camera's own half step stand half way between the last picture's view and the look ahead's? To a sixth of the way, and 2 millimetres or a tenth of a degree.
bool half_view_on_way(const HalfView& was, const HalfView& now, const HalfView& to) {
    const auto way = [](const HalfView& v, float (&o)[3]) {
        float l = 0;
        for (int i = 0; i < 3; ++i) { o[i] = v.target[i] - v.eye[i]; l += o[i] * o[i]; }
        for (float& x : o) x /= std::max(std::sqrt(l), 1e-6f);
    };
    float w[3][3], eye = 0, eye_step = 0, dir = 0, dir_step = 0;
    way(was, w[0]); way(now, w[1]); way(to, w[2]);
    for (int i = 0; i < 3; ++i) {
        const float e = now.eye[i] - 0.5f * (was.eye[i] + to.eye[i]), es = to.eye[i] - was.eye[i], d = w[1][i] - 0.5f * (w[0][i] + w[2][i]), ds = w[2][i] - w[0][i];
        eye += e * e; eye_step += es * es; dir += d * d; dir_step += ds * ds;
    }
    if (std::sqrt(eye) > 0.002f + std::sqrt(eye_step) / 6.0f || std::sqrt(dir) > 0.00175f + std::sqrt(dir_step) / 6.0f) return false;
    for (int i = 0; i < 4; ++i) {
        const int step = static_cast<std::int16_t>(to.angle[i] - was.angle[i]), half = static_cast<std::int16_t>(now.angle[i] - was.angle[i]);
        if (std::abs(2 * half - step) > 36 + std::abs(step) / 3) return false;
    }
    return true;
}
// In talks and cut scenes, and while Ryo aims at the darts machine, a script sets the view. The half step runs no scripts, so its view is still the last
// picture's. The look ahead has run them: its view is the next picture's. The in-between picture stands half way to it when that is a movement going
// on, which is: this step like the last one (to half of it, and half a centimetre or a fifth of a degree). A first step, a last one, and above all a
// cut, keep the last picture's view.
bool half_script_view(const HalfView& was, unsigned long long (&counts)[2]) {
    const HalfView& to = g_view_next.view;
    if (g_view_next.pass != g_pass || g_view_shown.pass != g_pass || g_view_before.pass + 1 != g_pass) return false;
    bool same = half_same_view(to, was);
    for (int i = 0; i < 4; ++i) same = same && to.angle[i] == was.angle[i];
    if (same) return false;
    const auto kept = [&] { ++counts[1]; return false; };
    const ShotMark &now = g_view_next.mark, &then = g_view_shown.mark;
    if (now.mode != then.mode || now.hangs[0] != then.hangs[0] || now.hangs[1] != then.hangs[1]) return kept();
    const HalfView& old = g_view_before.view;
    const auto way = [](const HalfView& v, float (&o)[3]) {
        float l = 0;
        for (int i = 0; i < 3; ++i) { o[i] = v.target[i] - v.eye[i]; l += o[i] * o[i]; }
        if (!(l > 1e-8f)) return false;
        for (float& x : o) x /= std::sqrt(l);
        return true;
    };
    float w0[3], w1[3], w2[3];
    if (!way(old, w0) || !way(was, w1) || !way(to, w2)) return kept();
    if (!half_goes_on(old.eye, was.eye, to.eye, 0.005f) || !half_goes_on(w0, w1, w2, 0.0035f)) return kept();
    for (int i = 0; i < 4; ++i) if (!half_goes_on(old.angle[i], was.angle[i], to.angle[i])) return kept();
    ++counts[0];
    return true;
}
HalfView g_view_half;                       // the view the present half step is drawn with (for the log)
unsigned long long g_view_half_at = ~0ull;  // its vblank
void half_camera_middle(dream::sh4::Ctx& c, dream::Memory& m) {
    if (!g_half) {
        if (g_half_on) {
            if (g_view_shown.pass != g_pass) g_view_before = g_view_shown;
            g_view_shown = {g_pass, half_view(m), shot_mark(m)};
        }
        return;
    }
    if (g_half_whole) g_view_next = {g_pass, half_view(m), shot_mark(m)};
    if (g_half_whole && !g_half_camera_last) return;
    struct Note { dream::Memory& m; ~Note() { if (g_half_whole) return; g_view_half = half_view(m); g_view_half_at = g_vblank; } } note{m};
    if (!g_half_view.on) return;
    const bool whole = std::exchange(g_half_camera_whole, false);
    if (whole) half_camera_numbers(m, false);
    const HalfView was = g_half_view;
    HalfView now = half_view(m);
    if (!g_half_average && !g_half_camera_last) {
        const bool same = half_same_view(now, was), own = !whole && !same && !half_same_view(now, g_half_view_from);
        if (!own && (!same || (g_view_next.pass == g_pass && !half_same_view(g_view_next.view, was)))) throw HalfShot{kViewWithout};
        return;
    }
    bool script = !g_half_camera_last && half_same_view(now, was) && half_script_view(was, g_view_scripts);
    // What the camera follows may stand half way already (the dart in flight, a person whom a script puts somewhere): then its own code has gone a part of
    // the way only. The whole of it is the look ahead's view, when that goes on as in the step before.
    if (!script && whole && !g_half_camera_last && !half_same_view(now, was) && g_view_next.pass == g_pass && !half_same_view(now, g_view_next.view)) script = half_script_view(was, g_view_follows);
    if (script) now = g_view_next.view;
    if (g_half_camera_last) {
        g_half_view_to = now;
        if (half_same_view(now, was)) return;
    } else if (!script && !whole && (half_same_view(now, was) || !half_same_view(now, g_half_view_from))) {
        if (g_view_next.pass == g_pass && !half_view_on_way(was, now, g_view_next.view)) {  // a rule changes in this step: again, with a whole step of the camera
            ++g_view_ways[2];
            g_camera_rule_pass = g_pass;
            throw HalfHold{};
        }
        if (!half_same_view(now, was)) ++g_view_ways[0];
        return;
    }
    if (!g_half_camera_last) ++g_view_ways[1];
    const float part = g_half_camera_last ? 0.0f : 0.5f;
    const auto mid = [part](float a, float b) { return a + part * (b - a); };
    // The view is set as the game's own rules set it: three words each, handed to two functions (which do nothing while a byte says so).
    constexpr std::uint32_t eye = 0x8C221FA8u, target = 0x8C221FC0u, locked = 0x8C2037D4u;  // the words of the rule 0c14cb0c, which has run
    for (std::uint32_t i = 0; i < 3; ++i) {
        half_put(m, eye + 4u * i, mid(was.eye[i], now.eye[i]));
        half_put(m, target + 4u * i, mid(was.target[i], now.target[i]));
        half_put(m, 0x8C2037BCu + 4u * i, mid(was.beside[i], now.beside[i]));
    }
    for (int i = 0; i < 6; ++i)
        if (now.angle[i] != was.angle[i]) m.write32(kViewAngles[i], g_half_camera_last ? was.angle[i] : half_angle(was.angle[i], now.angle[i]));
    if (now.person == was.person && (now.person >> 24) == 0x8Cu) half_put(m, now.person + 72u, mid(was.ryo, now.ryo));
    const dream::sh4::Ctx entry = c;
    const std::uint8_t lock = m.read8(locked);
    if (lock) m.write8(locked, 0);
    c.r[4] = eye;
    dream::sh4::call_indirect(c, m, 0x8C09F1FCu);
    c.r[4] = target;
    dream::sh4::call_indirect(c, m, 0x8C09F27Cu);
    if (lock) m.write8(locked, lock);
    const auto cycles = c.cycles;
    const auto next = c.next_event;
    c = entry;
    c.cycles = cycles;
    c.next_event = next;
}
void half_view_check(dream::Memory& m) {
    if (g_half_camera_whole) { g_half_camera_whole = false; half_camera_numbers(m, false); }
    const HalfView was = std::exchange(g_half_view, HalfView{}), to = std::exchange(g_half_view_to, HalfView{});
    if (!was.on) return;
    const HalfView now = to.on ? to : half_view(m);
    float away = 0, ab = 0, aa = 0, bb = 0;
    for (int i = 0; i < 3; ++i) {
        const float a = was.target[i] - was.eye[i], b = now.target[i] - now.eye[i], d = now.eye[i] - was.eye[i];
        away += d * d; ab += a * b; aa += a * a; bb += b * b;
    }
    const bool far_off = away > 0.25f || (aa > 0 && bb > 0 && ab < 0.92388f * std::sqrt(aa * bb));
    if (g_view_shown.pass != g_pass || !(aa > 0) || !(bb > 0)) {
        if (far_off) half_hold(0x0c09ec10u, 0x8C2036C0u, 0);
        return;
    }
    const std::uint32_t mark = new_shot(m, g_view_shown.mark);
    const HalfView& old = g_view_before.pass + 1 == g_pass ? g_view_before.view : was;  // without a step before it the view counts as having stood still
    float oo = 0;
    for (int i = 0; i < 3; ++i) oo += (old.target[i] - old.eye[i]) * (old.target[i] - old.eye[i]);
    if (!(oo > 0)) {
        if (far_off) half_hold(0x0c09ec10u, 0x8C2036C0u, 0);
        return;
    }
    float eye_last = 0, way_last = 0, eye_now = 0, way_now = 0, eye_more = 0, way_more = 0;  // squares; "now": the whole step, twice the half one
    for (int i = 0; i < 3; ++i) {
        const float way = (was.target[i] - was.eye[i]) / std::sqrt(aa);
        const float ep = was.eye[i] - old.eye[i], en = 2.0f * (now.eye[i] - was.eye[i]);
        const float wp = way - (old.target[i] - old.eye[i]) / std::sqrt(oo), wn = 2.0f * ((now.target[i] - now.eye[i]) / std::sqrt(bb) - way);
        eye_last += ep * ep; way_last += wp * wp; eye_now += en * en; way_now += wn * wn;
        eye_more += (en - ep) * (en - ep); way_more += (wn - wp) * (wn - wp);
    }
    const auto sq = [](float v) { return v * v; };
    // a movement may run on through a mark: then the step is like the one before, to a quarter of it
    bool other = (eye_more > sq(0.01f) && eye_more > sq(0.25f) * eye_now) || (way_more > sq(0.0035f) && way_more > sq(0.25f) * way_now);
    for (int i = 0; i < 4; ++i) {  // the opening and the roll: half a degree
        const int last = static_cast<std::int16_t>(was.angle[i] - old.angle[i]), step = 2 * static_cast<std::int16_t>(now.angle[i] - was.angle[i]);
        other = other || (std::abs(step - last) > 91 && 4 * std::abs(step - last) > std::abs(step));
    }
    const HalfView& next = g_view_next.view;  // the next picture's view: where a cut's half step has not left the old shot yet, only this one shows the cut
    float nn = 0, eye_next = 0, way_next = 0;
    for (int i = 0; i < 3; ++i) nn += (next.target[i] - next.eye[i]) * (next.target[i] - next.eye[i]);
    bool stays = g_view_next.pass == g_pass && nn > 0;
    for (int i = 0; stays && i < 3; ++i) {
        const float e = next.eye[i] - was.eye[i], w = (next.target[i] - next.eye[i]) / std::sqrt(nn) - (was.target[i] - was.eye[i]) / std::sqrt(aa);
        eye_next += e * e; way_next += w * w;
    }
    stays = stays && std::max(eye_now, eye_next) <= sq(0.1f) && std::max(way_now, way_next) <= sq(0.0349f);
    for (int i = 0; i < 4; ++i)
        stays = stays && std::abs(2 * static_cast<std::int16_t>(now.angle[i] - was.angle[i])) <= 91 && std::abs(static_cast<std::int16_t>(next.angle[i] - was.angle[i])) <= 91;
    static const bool may_stay = [] { const char* e = std::getenv("DREAM_S1_SHOT_STAYS"); return !e || *e != '0'; }();  // testing: 0 = as before 2026-12-30
    stays = stays && may_stay && (mark == 0x8C21A31Cu || mark == 0x8C17DF20u);
    // The step right behind a cut, and one whose way changes a little where a piece of the path ends (dreamcomp, 2026-12-30). Measured against the jump of the cut, the first step behind it looked like another
    // cut, and with the small changes that made 10 of the 30 steps taken for a new shot in the fight in the dojo. The view goes on when the half step has it in the middle of the look ahead's way and that way
    // is short: half a metre and 10 degrees at most. A cut whose half step has not left the old shot yet is far in the look ahead.
    float eye_off = 0, way_off = 0;  // squares: how far twice the half step is from the look ahead's whole one
    bool goes = g_view_next.pass == g_pass && nn > 0 && !far_off && std::max(eye_now, eye_next) <= sq(0.5f) && std::max(way_now, way_next) <= sq(0.1745f);
    for (int i = 0; goes && i < 3; ++i) {
        const float way = (was.target[i] - was.eye[i]) / std::sqrt(aa);
        const float e = 2.0f * (now.eye[i] - was.eye[i]) - (next.eye[i] - was.eye[i]);
        const float w = 2.0f * ((now.target[i] - now.eye[i]) / std::sqrt(bb) - way) - ((next.target[i] - next.eye[i]) / std::sqrt(nn) - way);
        eye_off += e * e; way_off += w * w;
    }
    goes = goes && std::sqrt(eye_off) <= 0.02f + 0.25f * std::sqrt(eye_next) && std::sqrt(way_off) <= 0.0087f + 0.35f * std::sqrt(way_next);
    const bool behind = eye_last > sq(1.0f) || way_last > sq(0.7654f);  // the last step went farther than a view moves
    goes = goes && (behind || (eye_more <= sq(0.1f) && way_more <= sq(0.0349f)));
    for (int i = 0; i < 4; ++i) {
        const int half = 2 * static_cast<std::int16_t>(now.angle[i] - was.angle[i]), whole = static_cast<std::int16_t>(next.angle[i] - was.angle[i]), last = static_cast<std::int16_t>(was.angle[i] - old.angle[i]);
        goes = goes && std::abs(half - whole) <= 91 + std::abs(whole) / 4 && (behind || std::abs(half - last) <= 364);
    }
    static const bool may_go = [] { const char* e = std::getenv("DREAM_S1_SHOT_GOES"); return !e || *e != '0'; }();  // testing: 0 = as before
    goes = goes && may_go;
    static std::FILE* const list = [] { const char* e = std::getenv("DREAM_S1_SHOT_LOG"); return e && *e ? std::fopen(e, "wb") : nullptr; }();  // testing: every step that is far, or carries a mark
    if (list && !g_half_whole && (far_off || mark))
        std::fprintf(list, "%llu %s %08x eye: last %.4f now %.4f differs %.4f | way: last %.4f now %.4f differs %.4f | next: eye %.4f way %.4f | %s%s%s\n", g_vblank, far_off ? "far" : "near", mark, std::sqrt(eye_last), std::sqrt(eye_now), std::sqrt(eye_more),
                     std::sqrt(way_last), std::sqrt(way_now), std::sqrt(way_more), std::sqrt(eye_next), std::sqrt(way_next), other ? "another way" : "goes on", other && stays ? ", stays" : "", other && goes ? ", in the middle" : "");
    // A step that goes on as the one before went is no cut, however far it goes: the film behind the title page flies a metre a step for seven seconds, and until 2026-12-29 each of those steps was taken for one.
    static const bool far_goes_on = [] { const char* e = std::getenv("DREAM_S1_FAR_GOES_ON"); return !e || *e != '0'; }();  // testing: 0 = as before
    if (far_off && (other || !far_goes_on)) half_hold(0x0c09ec10u, 0x8C2036C0u, 0);
    if (mark && other && !stays && !goes) half_hold(0x0c09ec10u, mark, 0);
    if (eye_last < sq(0.001f) && way_last < sq(0.001f) && (eye_now > sq(0.1f) || way_now > sq(0.0349f))) half_hold(0x0c09ec10u, 0x8C2036C4u, 0);
    if (!goes && ((eye_now > sq(0.3f) && eye_more > sq(0.3f)) || (way_now > sq(0.1745f) && way_more > sq(0.1745f)))) half_hold(0x0c09ec10u, 0x8C2036C8u, 0);
}

// Testing: DREAM_S1_HALF_TASKS=none | addr,... | +addr,... (instead of, or besides, kHalfTasks); the same for DREAM_S1_HALF_PARTS.
struct HalfList {
    std::vector<std::uint32_t> fns;
    HalfList(const char* env, const std::uint32_t* from, std::size_t n) {
        const char* e = std::getenv(env);
        if (!e || *e == '+') for (std::size_t i = 0; i < n; ++i) if (from[i]) fns.push_back(from[i]);
        if (!e || std::strcmp(e, "none") == 0) return;
        for (const std::uint32_t f : task_list(env)) fns.push_back(f);
    }
    bool has(std::uint32_t fn) const { return std::find(fns.begin(), fns.end(), fn) != fns.end(); }
};
const HalfList& half_tasks() { static const HalfList l("DREAM_S1_HALF_TASKS", kHalfTasks, std::size(kHalfTasks)); return l; }
const HalfList& half_parts() { static const HalfList l("DREAM_S1_HALF_PARTS", kHalfParts, std::size(kHalfParts)); return l; }

// ---- What a half step is, for each kind of rule the game has ----
// * A time or a place that moves on by an amount each step: half the amount.
// * x += (goal - x) * k on every step: k' = 1 - sqrt(1 - k), so that two half steps come out where the whole one does.
// * A count of steps left (a change of motion): the weight half a step before the next one's.
float half_filter(float k) { return !(k > 0.0f) ? k : k >= 1.0f ? 1.0f : 1.0f - std::sqrt(1.0f - k); }
// Numbers in the program itself, changed for the length of the half step (the side run puts the memory back).
struct HalfNumber { std::uint32_t at; float was; bool filter; const char* what; };
const HalfNumber kHalfNumbers[] = {
    {0x8C10DF2Cu, 0.0625f, false, "a person's weight +324 goes up by this"},
    {0x8C10DF30u, -0.0625f, false, "... and down"},
    {0x8C10E810u, 0.05f, false, "a person's weight +332 goes up by this"},
    {0x8C10E814u, -0.05f, false, "... and down"},
    {0x8C189A94u, 0.032f, false, "walking camera: how much faster than in the step before it may follow"},
    {0x8C189A98u, -0.032f, false, "... in the other direction"},
    {0x8C1891A4u, 0.1f, true, "walking camera: its distance"},
    {0x8C1891ACu, 0.09f, true, "walking camera: Ryo's weight +72"},
    {0x8C189314u, 0.075f, true, "walking camera: its turn"},
};
void half_numbers(dream::Memory& m) {
    for (const HalfNumber& n : kHalfNumbers) {
        const float v = half_f(m, n.at);
        if (std::fabs(v - n.was) > 1e-6f) throw dream::sh4::SideStop{"a number of the program is not the expected one", n.at};
        half_put(m, n.at, n.filter ? half_filter(v) : 0.5f * v);
    }
}
void half_camera_numbers(dream::Memory& m, bool whole) {
    m.write32(kPace, whole ? 2u : 1u);
    for (const HalfNumber& n : kHalfNumbers)
        if (std::strncmp(n.what, "walking camera", 14) == 0 || n.at == 0x8C189A98u) half_put(m, n.at, whole ? n.was : n.filter ? half_filter(n.was) : 0.5f * n.was);
}
// An angle (65536 = once round) that a rule turned in the step: half of the turn. More than an eighth of a circle at once is a
// new direction and not a turn: it waits for the next step.
std::uint32_t half_angle(std::uint32_t before, std::uint32_t now) {
    const int by = static_cast<std::int16_t>(now - before);
    if (by > 8192 || by < -8192) return before;
    return before + static_cast<std::uint32_t>(by / 2);
}
// Testing, DREAM_S1_HALF_MOTION=FILE: Ryo's motion record at every call that works out a pose or a weight.
void half_motion_log(const char* what, dream::sh4::Ctx& c, dream::Memory& m) {
    static std::FILE* f = [] { const char* e = std::getenv("DREAM_S1_HALF_MOTION"); return e ? std::fopen(e, "wb") : nullptr; }();
    if (!f || g_half_whole) return;
    const std::uint32_t r = m.read32(0x8C2038B4u) | 0x80000000u;
    if ((r >> 24) != 0x8Cu) return;
    const auto h = [&](std::uint32_t o) { return static_cast<unsigned>(m.read16(r + o)); };
    const auto g = [&](std::uint32_t o) { return static_cast<double>(half_f(m, r + o)); };
    if (std::strcmp(what, "pose") == 0)  // what the function is given, whoever it is for
        std::fprintf(f, "%c %llu G bones %08x place %08x t %.4f prev %.4f carry %.4f start %.3f end %.3f back %u mode %u r7 %08x\n", g_half ? 'H' : 'N', g_vblank, c.r[4], c.r[5], static_cast<double>(c.fr[4]),
                     static_cast<double>(half_f(m, 0x8C2A2BB4u)), static_cast<double>(half_f(m, 0x8C2A2BC0u)), static_cast<double>(half_f(m, 0x8C2A2BBCu)), static_cast<double>(half_f(m, 0x8C2A2BB8u)), m.read32(0x8C2A2BCCu), c.r[6], c.r[7]);
    std::fprintf(f, "%c %llu %s from %08x r4 %08x r5 %08x fr4 %.4f | flags %08x way %02x motion %u before %u wanted %u loop %04x count %u/%u t %.4f prev %.4f carry %.4f start %.3f end %.3f by %.4f | old t %.4f prev %.4f end %.3f | w324 %.4f w332 %.4f\n",
                 g_half ? 'H' : 'N', g_vblank, what, c.pr & 0x1FFFFFFFu, c.r[4], c.r[5], static_cast<double>(c.fr[4]), m.read32(r), m.read8(r + 90u), h(104), h(106), h(102), h(108), h(120), h(122),
                 g(240), g(244), g(248), g(232), g(236), g(220), g(260), g(264), g(256), g(324), g(332));
}
// What each motion showed in the last step (key: where its times or bones are; data: which motion it is).
struct PoseShown { std::uint32_t data = 0; std::uint64_t pass = 0; float t = 0, prev = 0; };
std::unordered_map<std::uint32_t, PoseShown> g_pose_shown;
void pose_shown(std::uint32_t key, std::uint32_t data, float t, float prev) {
    if (!g_half_on) return;
    if (g_pose_shown.size() > 4096) g_pose_shown.clear();
    g_pose_shown[key] = {data, g_pass, t, prev};
}
std::uint32_t g_half_object = 0;  // the object of the people's task that is being run
std::size_t g_half_slot = ~std::size_t{0};  // where it stands among the calls of the last step
struct HalfPieces { std::vector<std::pair<std::uint32_t, unsigned long long>> drawn; unsigned long long unknown = 0; };
HalfPieces g_half_pieces;  // for the log: what parts that wait drew again; objects held for a part of an unknown kind
// The time a motion is shown at in the half step: half way from the time the last step showed (prev) to the time the next one
// will. carry > 0: the motion came to its end on the way and began again; carry is the part up to the end.
// prev < 0: the whole way from the motion's beginning is wanted, not the part since the step before. Scenes ask for that in every step
// (the person stands where the motion puts them): half way between the two times. Else it is the first time after a beginning: a motion
// that went on from its last picture to its first one stays at its last; one that has just begun shows its first picture if it comes in
// through a change of motion (blends), else its object waits for the next step.
struct HalfSpan { float from = -1, to = -1, at = -1; bool round = false; };  // the time the last step showed, the one the next step will show, and the half step's between them; round: the motion came to its end on the way and began again
HalfSpan g_half_span;                   // of the motion whose pose is worked out now
std::uint32_t g_half_root_joint = 0;    // and the joint its whole body hangs from
void half_time(float& t, float& prev, float& carry, float start, float end, bool backwards, std::uint32_t key, std::uint32_t data, bool blends) {
    struct Span {
        float& t;
        float from, to;
        bool round = false;
        ~Span() { g_half_span = {from, to, t, round}; }
    } span{t, prev, t};
    if (!backwards && carry > 0.0f) {
        span.round = true;
        const float last = std::ceil(end), half = 0.5f * (carry + (t - start));
        span.from = last - carry;
        if (half < carry) { prev = last - carry; t = prev + half; carry = 0.0f; }
        else t = start + (half - carry);
    } else if (prev >= 0.0f) {
        t = prev + 0.5f * (t - prev);
    } else if (const auto at = g_pose_shown.find(key); at != g_pose_shown.end() && at->second.pass == g_pass && at->second.data == data) {
        const PoseShown& last = at->second;
        span.from = last.t;
        if (last.prev < 0.0f) t = (backwards ? t <= last.t : t >= last.t) ? last.t + 0.5f * (t - last.t) : last.t;
        else t = prev = last.t;
    } else if (!blends && g_half_object) {
        half_hold(g_half_object, 0x0c105854u, 0);
    }
}
std::vector<std::uint32_t> g_change_begins;  // whose change of motion begins in the step that the look ahead has worked out
void half_motion_pose(dream::sh4::Ctx& c, dream::Memory& m) {
    if (g_half_whole) {
        const std::uint32_t r = m.read32(0x8C2A2BA8u);
        if (g_half_object && ((r & 0x1FFFFFFFu) >> 24) == 0x0Cu && (m.read32(r) & 0x00010000u) && m.read16(r + 122u) && m.read16(r + 120u) == m.read16(r + 122u)) g_change_begins.push_back(g_half_object);
        return;
    }
    const std::uint32_t data = m.read32(c.r[4] + 28u) ^ m.read32(c.r[4] + 32u);  // where the motion's own numbers are
    if (!g_half) { pose_shown(c.r[4], data, c.fr[4], half_f(m, 0x8C2A2BB4u)); return; }
    g_half_root_joint = c.r[4] & 0x1FFFFFFFu;
    float t = c.fr[4], prev = half_f(m, 0x8C2A2BB4u), carry = half_f(m, 0x8C2A2BC0u);
    half_time(t, prev, carry, half_f(m, 0x8C2A2BBCu), half_f(m, 0x8C2A2BB8u), m.read32(0x8C2A2BCCu) != 0, c.r[4], data, m.read8(m.read32(0x8C2A2BA8u) + 90u) != 0);
    c.fr[4] = t;
    half_put(m, 0x8C2A2BB4u, prev);
    half_put(m, 0x8C2A2BC0u, carry);
}
void half_motion_pose_b(dream::sh4::Ctx& c, dream::Memory& m) {
    if (g_half_whole) return;
    const std::uint32_t r = c.r[4], data = m.read16(r + 104u);
    if (!g_half) { pose_shown(r, data, half_f(m, r + 240u), half_f(m, r + 244u)); return; }
    float t = half_f(m, r + 240u), prev = half_f(m, r + 244u), carry = half_f(m, r + 248u);
    half_time(t, prev, carry, half_f(m, r + 232u), half_f(m, r + 236u), (m.read32(r) & 32u) != 0, r, data, m.read8(r + 90u) != 0);
    half_put(m, r + 240u, t);
    half_put(m, r + 244u, prev);
    half_put(m, r + 248u, carry);
}
// A joint's curves between two frames. A motion's keys lie on whole frames, and most motions of the 30 game show whole frames only. In between a curve may
// run anywhere: two keys next to each other can hold the same turn written in another way (170 and -190 degrees, or all three angles turned over),
// or have slopes that were meant for longer gaps. So at a time between two frames the joint is worked out at both of them as well: what the
// curve gives is used where it lies between the two (a degree, half a centimetre or a quarter of the way beyond is allowed), else the way from
// one to the other in proportion. More than 90 degrees or half a metre in one frame is a jump: it waits at the first of the two. A hand or a foot is
// not the whole body, and a blow takes it further in a frame (measured: 1.02 m): there it is a jump from 1.5 m on.
// Many blows go by 0.9 of a frame a step. There the game's own pictures stand between two frames as well, and the joint is held against the two pictures
// around the half step instead of against two frames of which nobody sees one (until 2026-12-27 it was, so in a fast blow a leg or an arm stood at such
// a frame, and whoever struck stood still for that picture: half_people_wait).
struct HalfJoints { unsigned long long angles = 0, angles_put = 0, places = 0, places_put = 0, turned_over = 0, waits = 0; };
HalfJoints g_half_joints;
// Testing, DREAM_S1_HALF_JOINTS=FILE (and DREAM_S1_HALF_JOINTS_AT=V0:V1): every joint that is worked out between two frames, one line each: A its angles, L its place, - a time that is a whole frame.
//   A vblank object joint time | at the frame (or the picture) before | after | the curve in between | the way (written the other way: over) | waits, put in proportion or the curve's
std::FILE* half_joints_log() {
    static std::FILE* f = [] { const char* e = std::getenv("DREAM_S1_HALF_JOINTS"); return e && *e ? std::fopen(e, "wb") : nullptr; }();
    static const std::pair<unsigned long long, unsigned long long> at = [] {
        const char* e = std::getenv("DREAM_S1_HALF_JOINTS_AT");
        char* end = nullptr;
        const unsigned long long a = e ? std::strtoull(e, &end, 10) : 0ull;
        return std::pair{a, e && end && *end == ':' ? std::strtoull(end + 1, nullptr, 10) : ~0ull};
    }();
    return f && g_vblank >= at.first && g_vblank <= at.second ? f : nullptr;
}
bool half_joint(dream::sh4::Ctx& c, dream::Memory& m, bool place) {
    static bool inside = false;
    static const int way = [] { const char* e = std::getenv("DREAM_S1_HALF_JOINT_RULE"); return !e ? -1 : std::string_view(e) == "old" ? 1 : 0; }();  // testing: old: as it was up to h212
    const bool old = way < 0 ? !g_half_blows : way != 0;
    if (!g_half || g_half_whole || inside) return false;
    const float t = c.fr[4];
    float lo = std::floor(t), hi = lo + 1.0f, part = t - lo;
    if (half_joints_log() && lo == t) std::fprintf(half_joints_log(), "- %llu %08x %08x %c %.4f\n", g_vblank, g_half_object, c.r[4], place ? 'L' : 'A', static_cast<double>(t));
    if (!(t > 0.0f) || !(t < 1e6f) || lo == t) return false;
    const std::uint32_t joint = c.r[4], curves = m.read32(joint + (place ? 28u : 32u));
    if (!curves || !m.read16(curves)) return false;  // no curves: where it stands by itself
    const HalfSpan span = old ? HalfSpan{} : g_half_span;
    const bool pictures = span.from >= 0.0f && span.to >= 0.0f && (std::floor(span.from) != span.from || std::floor(span.to) != span.to);
    if (pictures && t == span.from) return false;  // what the last step showed: as the game works it out
    // The joint the whole body hangs from goes back to where it began when its motion begins again, and the person's own place has taken over the way it went (found 2026-12-29: at the end of each round of a turn
    // on the spot Ryo stood more than a metre beside his way, and waited). There the two frames around the time are its neighbours, as in a motion of whole frames, not the two pictures.
    // Every place that a motion gives goes along with that joint: feet, hands, chest and head (found 2026-12-30: at the end of each stride of a run they were held against those of the next stride, three metres back, so they stayed
    // behind and Ryo stood still for one picture).
    static const bool old_stride = [] { const char* e = std::getenv("DREAM_S1_HALF_STRIDE"); return e && *e == 'o'; }();  // testing: old: as before 2026-12-30
    const bool between = pictures && t == span.at && !(span.round && ((place && !old_stride) || (joint & 0x1FFFFFFFu) == g_half_root_joint));
    if (between) { lo = span.from; hi = span.to; part = 0.5f; }
    const dream::sh4::Ctx entry = c;
    struct In { In() { inside = true; } ~In() { inside = false; } };
    const auto at = [&](float time) {
        const auto cycles = c.cycles, next = c.next_event;
        c = entry;
        c.cycles = cycles;
        c.next_event = next;
        c.fr[4] = time;
        const In in;
        try {
            dream::sh4::call_indirect(c, m, place ? 0x8C093BA4u : 0x8C093C78u);
        } catch (const dream::sh4::NonLocalReturn& n) {
            if ((n.pc & 0x1FFFFFFFu) != (entry.pr & 0x1FFFFFFFu)) dream::sh4::resume_guest(c, m, n.pc, entry.pr);
        }
    };
    if (place) {
        ++g_half_joints.places;
        float a[3], b[3], h[3], far_ = 0;
        at(lo);        for (std::uint32_t i = 0; i < 3; ++i) a[i] = half_f(m, joint + 16u + 4u * i);
        at(hi);        for (std::uint32_t i = 0; i < 3; ++i) b[i] = half_f(m, joint + 16u + 4u * i);
        at(t);         for (std::uint32_t i = 0; i < 3; ++i) h[i] = half_f(m, joint + 16u + 4u * i);
        bool good = true;
        for (int i = 0; i < 3; ++i) {
            const float d = b[i] - a[i], x = h[i] - a[i], more = std::max(0.005f, 0.25f * std::fabs(d));
            good = good && x >= std::min(0.0f, d) - more && x <= std::max(0.0f, d) + more;
            far_ = std::max(far_, std::fabs(d));
        }
        const float jump = old || (joint & 0x1FFFFFFFu) == g_half_root_joint ? 0.5f : 1.5f;
        if (std::FILE* f = half_joints_log())
            std::fprintf(f, "L %llu %08x %08x %.4f | %.4f %.4f %.4f | %.4f %.4f %.4f | %.4f %.4f %.4f | %s%s\n", g_vblank, g_half_object, joint, static_cast<double>(t), double(a[0]), double(a[1]), double(a[2]), double(b[0]), double(b[1]), double(b[2]),
                         double(h[0]), double(h[1]), double(h[2]), far_ > jump ? "waits" : good ? "curve" : "put", between ? " between two pictures" : "");
        if (far_ > jump) { ++g_half_joints.waits; for (std::uint32_t i = 0; i < 3; ++i) half_put(m, joint + 16u + 4u * i, a[i]); }
        else if (!good) { ++g_half_joints.places_put; for (std::uint32_t i = 0; i < 3; ++i) half_put(m, joint + 16u + 4u * i, g_half_average ? a[i] + part * (b[i] - a[i]) : a[i]); }
        return true;
    }
    ++g_half_joints.angles;
    int a[3], b[3], h[3], d[3], over[3], far_ = 0, far_over = 0;
    const auto wrap = [](int x) { return static_cast<int>(static_cast<std::int16_t>(x)); };
    at(lo);        for (std::uint32_t i = 0; i < 3; ++i) a[i] = m.read16(joint + 10u + 2u * i);
    at(hi);        for (std::uint32_t i = 0; i < 3; ++i) b[i] = m.read16(joint + 10u + 2u * i);
    at(t);         for (std::uint32_t i = 0; i < 3; ++i) h[i] = m.read16(joint + 10u + 2u * i);
    for (int i = 0; i < 3; ++i) {
        d[i] = wrap(b[i] - a[i]);
        over[i] = i == 1 ? wrap(0x8000 - b[i] - a[i]) : wrap(b[i] + 0x8000 - a[i]);  // the same turn, written the other way
        far_ = std::max(far_, std::abs(d[i]));
        far_over = std::max(far_over, std::abs(over[i]));
    }
    const bool turned_over = far_over < far_;
    if (turned_over) { ++g_half_joints.turned_over; far_ = far_over; for (int i = 0; i < 3; ++i) d[i] = over[i]; }
    bool good = true;
    for (int i = 0; i < 3; ++i) {
        const int x = wrap(h[i] - a[i]), more = std::max(182, std::abs(d[i]) / 4);
        good = good && x >= std::min(0, d[i]) - more && x <= std::max(0, d[i]) + more;
    }
    const bool waits = far_ > 0x4000 && !(between && good);  // between two pictures of the game's own that turn further than that, its own curve on the way from one to the other is the way
    if (std::FILE* f = half_joints_log())
        std::fprintf(f, "A %llu %08x %08x %.4f | %d %d %d | %d %d %d | %d %d %d | %d %d %d%s | %s%s\n", g_vblank, g_half_object, joint, static_cast<double>(t), wrap(a[0]), wrap(a[1]), wrap(a[2]), wrap(b[0]), wrap(b[1]), wrap(b[2]), wrap(h[0]), wrap(h[1]),
                     wrap(h[2]), d[0], d[1], d[2], turned_over ? " over" : "", waits ? "waits" : good ? "curve" : "put", between ? " between two pictures" : "");
    if (waits) { ++g_half_joints.waits; for (std::uint32_t i = 0; i < 3; ++i) m.write16(joint + 10u + 2u * i, static_cast<std::uint16_t>(a[i])); return true; }
    if (!good) {
        ++g_half_joints.angles_put;
        for (std::uint32_t i = 0; i < 3; ++i) m.write16(joint + 10u + 2u * i, static_cast<std::uint16_t>(a[i] + (g_half_average ? static_cast<int>(std::lround(part * static_cast<float>(d[i]))) : 0)));
    }
    return true;
}
// A change of motion: the count of steps has just gone down by one; the weight is (steps done) / (all steps). The second motion's own counts
// (called from 0c11016c) are left: see half_bone_weight.
void half_blend_weight(dream::sh4::Ctx& c) {
    const std::uint32_t from = c.pr & 0x1FFFFFFFu;
    if (from != 0x0C10DB4Au && from != 0x0C10F652u && from != 0x0C10F856u && from != 0x0C10FAF8u) return;
    if (static_cast<std::int32_t>(c.r[4]) < 1) return;
    c.r[4] = 2u * c.r[4] - 1u;
    c.r[5] = 2u * c.r[5];
}
struct HalfLayer { std::uint32_t record = 0; float weight = 0; };
HalfLayer g_half_layer;
void half_motion_layer2(dream::sh4::Ctx& c, dream::Memory& m) {
    if (g_half_whole) return;
    const std::uint32_t r = c.r[4], data = m.read16(r + 114u);
    if (!g_half) { pose_shown(r + 292u, data, half_f(m, r + 292u), half_f(m, r + 296u)); return; }
    g_half_layer = {r, half_f(m, r + 744u)};
    float t = half_f(m, r + 292u), prev = half_f(m, r + 296u), carry = half_f(m, r + 288u);
    half_time(t, prev, carry, half_f(m, r + 280u), half_f(m, r + 284u), (m.read32(r) & 0x40u) != 0 && t < prev, r + 292u, data, true);
    half_put(m, r + 292u, t);
}
void half_bone_weight(dream::sh4::Ctx& c, dream::Memory& m) {
    if (!g_half_layer.record || c.r[4] != m.read32(g_half_layer.record + 196u)) return;
    const HalfLayer l = std::exchange(g_half_layer, HalfLayer{});
    const float w = l.weight + 0.5f * ((1.0f - c.fr[4]) - l.weight);
    c.fr[4] = 1.0f - w;
    half_put(m, l.record + 744u, w);
}
void half_camera_filter(dream::sh4::Ctx& c, dream::Memory& m) {
    if (g_half_camera_whole) return;
    const std::uint32_t own = c.r[15] - 64u;  // the rates are used for two filters: changed in a copy, below the stack
    for (std::uint32_t i = 0; i < 3; ++i) {
        half_put(m, own + 4u * i, half_filter(half_f(m, c.r[7] + 4u * i)));
        half_put(m, c.r[6] + 4u * i, 0.5f * half_f(m, c.r[6] + 4u * i));
    }
    c.r[7] = own;
}
// The camera's last step: what is seen follows the wanted eye and target by six factors (1 while walking).
bool g_half_camera_done = false;
void half_camera_view(dream::Memory& m) {
    if (std::exchange(g_half_camera_done, true)) return;
    for (std::uint32_t i = 0; i < 6; ++i) half_put(m, 0x8C2037A0u + 4u * i, half_filter(half_f(m, 0x8C2037A0u + 4u * i)));
}
struct HalfPath { std::uint32_t object = 0, heading = 0; };
HalfPath g_half_path;
void half_path_begin(dream::sh4::Ctx& c, dream::Memory& m) { g_half_path = {c.r[4], m.read32(c.r[4] + 24u)}; }
void half_path_end(dream::Memory& m) {
    const HalfPath p = std::exchange(g_half_path, HalfPath{});
    if (!p.object) return;
    const std::uint32_t now = m.read32(p.object + 24u);
    if (now != p.heading) m.write32(p.object + 24u, half_angle(p.heading, now));
}

// A change of motion of the ways 7, 10 and 11: the weights of all limbs come from (all - left) / all, read from the record (left has just
// gone down by one), or from a count (+124) that starts here.
std::unordered_map<std::uint32_t, std::uint64_t> g_change_shown;  // whose change of motion was mixed so in which step
void half_change_blend(dream::sh4::Ctx& c, dream::Memory& m) {
    if (g_half_whole) return;
    const std::uint32_t r = c.r[4], left = m.read16(r + 120u), all = m.read16(r + 122u);
    if (!g_half) { if (g_half_on) { if (g_change_shown.size() > 1024) g_change_shown.clear(); g_change_shown[r] = g_pass; } return; }
    if (all > 0x3FFFu || left > 0x3FFFu) return;
    m.write16(r + 120u, static_cast<std::uint16_t>(all ? 2u * left + 1u : 0u));
    m.write16(r + 122u, static_cast<std::uint16_t>(2u * all));
    m.write16(r + 124u, static_cast<std::uint16_t>(2u * m.read16(r + 124u)));
}
// ... The step in which the count got to 1 showed the last mixed picture, and the next step shows the new motion alone. The picture between
// them is still mixed: the change goes on for this half step (r = the motion record; nothing new has begun since).
void half_change_last(dream::Memory& m, std::uint32_t r) {
    const std::uint32_t way = m.read8(r + 90u);
    if ((way != 7u && way != 11u) || m.read8(r + 89u) != way || m.read16(r + 120u) != 1u) return;
    const std::uint32_t flags = m.read32(r);
    if (flags & 0x10010000u) return;
    const auto at = g_change_shown.find(r);
    if (at == g_change_shown.end() || at->second != g_pass) return;
    m.write32(r, flags | 0x00010000u);
}
// Walls and floor push the body: every bone moves by that. In a change of motion of the ways 7 and 11 the body's place in the world comes from
// the old pose and from where the feet stand, not from the person's place, so what is seen is that place and the push of one whole step on top.
// The half step's own push is half of the next step's (the walls part works out the whole one); half of the last step's belongs to it.
struct BodyPush { std::uint64_t pass = 0; float by[3] = {}; };
std::unordered_map<std::uint32_t, BodyPush> g_body_push;
void half_body_push(dream::sh4::Ctx& c) {
    if (g_half_whole) return;
    if (!g_half_on && !g_half) return;
    const std::uint32_t r = c.r[4];
    if (!g_half) {
        if (g_body_push.size() > 1024) g_body_push.clear();
        g_body_push[r] = {g_pass, {c.fr[4], c.fr[5], c.fr[6]}};
        return;
    }
    if (const std::uint32_t from = c.pr & 0x1FFFFFFFu; from == 0x0C0A35EEu || from == 0x0C0A3710u)
        for (int i = 0; i < 3; ++i) c.fr[4 + i] *= 0.5f;
    const std::uint32_t way = g_sys->memory.read8(r + 90u);
    const auto at = g_body_push.find(r);
    if ((way != 7u && way != 11u) || at == g_body_push.end() || at->second.pass != g_pass) return;
    for (int i = 0; i < 3; ++i) c.fr[4 + i] += 0.5f * at->second.by[i];
}
// A scene moves someone along its curves (task 0c153524: 70 tracks of 16 bytes at +152 of the scene, 0c2246f0; the kind 0c154318 takes place,
// angles and look-at point from fn_0c1790c6 at the time count / 30, and the count goes up by one). In the half step only the tracks that moved
// someone in the last step and are still going on are run, half a step on from what that step showed; everything else the
// scene does in a step (motions that start, views, sounds, words) waits for the next step. A jump along the curve waits too.
struct SceneShown { std::uint64_t pass = 0; std::uint32_t out[9] = {}; };
std::unordered_map<std::uint32_t, SceneShown> g_scene_shown;
// The look ahead runs the whole of it (g_half_scene_whole): the scripts begin the people's next motions, and only then is their next step known.
bool g_half_scene_whole = false;
struct HalfScene { std::uint32_t curves = 0, out = 0, count = 0; };
HalfScene g_half_scene;
void half_scene_begin(dream::sh4::Ctx& c, dream::Memory& m) {
    if (g_half_whole) return;
    if (!g_half_on && !g_half) return;
    g_half_scene = {c.r[4], c.r[5], m.read32(c.r[4])};
    if (!g_half || !g_half_scene.count) return;
    if (half_f(m, 0x8C1791F4u) == 30.0f) half_put(m, 0x8C1791F4u, 60.0f);
    else if (half_f(m, 0x8C1791F4u) != 60.0f) throw dream::sh4::SideStop{"a number of the program is not the expected one", 0x8C1791F4u};
    m.write32(c.r[4], 2u * g_half_scene.count - 1u);
}
void half_scene_end(dream::Memory& m) {
    const HalfScene h = std::exchange(g_half_scene, HalfScene{});
    if (!h.curves) return;
    if (!g_half) {
        if (g_scene_shown.size() > 1024) g_scene_shown.clear();
        SceneShown& s = g_scene_shown[h.curves];
        s.pass = g_pass;
        for (std::uint32_t i = 0; i < 9; ++i) s.out[i] = m.read32(h.out + 4u * i);
        return;
    }
    m.write32(h.curves, h.count + 1u);
    const auto at = g_scene_shown.find(h.curves);
    if (at == g_scene_shown.end()) return;
    const SceneShown& s = at->second;
    float away = 0;
    for (std::uint32_t i = 0; i < 3; ++i) {
        float was;
        std::memcpy(&was, &s.out[i], 4);
        away = std::max(away, std::fabs(half_f(m, h.out + 4u * i) - was));
    }
    if (away > 0.5f) for (std::uint32_t i = 0; i < 9; ++i) m.write32(h.out + 4u * i, s.out[i]);
    else
        for (std::uint32_t i = 3; i < 6; ++i) {
            const int by = static_cast<std::int16_t>(m.read32(h.out + 4u * i) - s.out[i]);
            if (by > 4096 || by < -4096) m.write32(h.out + 4u * i, s.out[i]);
        }
}
void half_track_way(dream::Memory& m, std::uint32_t slot, const SceneShown& was);
void half_scene(dream::sh4::Ctx& c, dream::Memory& m) {
    const std::uint32_t scene = m.read32(0x8C2246F0u);
    if ((scene & 0x1F000000u) != 0x0C000000u || m.read8(scene + 4u) != 1u) return;
    for (std::uint32_t t = scene + 152u; t < scene + 152u + 70u * 16u; t += 16u) {
        const std::uint32_t to = m.read32(t + 8u), slot = m.read32(t + 12u);
        if (!to || (m.read32(t + 4u) & 0x1FFFFFFFu) != 0x0C154318u) continue;
        const auto at = g_scene_shown.find(slot + 64u);
        if (at == g_scene_shown.end() || at->second.pass != g_pass) continue;
        const SceneShown was = at->second;
        c.r[4] = 1u; c.r[5] = to; c.r[6] = slot;
        dream::sh4::call_indirect(c, m, 0x8C154318u);
        if (!g_half_whole) half_track_way(m, slot, was);
    }
}
// Looking at something or someone: whatever rule turned the trunk or the head in this step, half of that turn. The rule itself is asked in the look ahead: in the half step the
// neck stands half way, so the wanted turn is half of the way already where the head keeps up with it, and half of that was a quarter (found 2026-12-25: Ryo's face lagged behind).
struct HalfLook { std::uint32_t out[2] = {}, was[2] = {}, record = 0; };
HalfLook g_half_look;
struct LookNext { std::uint32_t record = 0, out = 0, to = 0; bool used = false; };
std::vector<LookNext> g_look_next;  // what the rules came to in the look ahead, in the order they were asked
std::uint64_t g_looks[2] = {};      // half of the look ahead's turn; of the half step's own, because the look ahead did not ask it
void half_look_turn(dream::sh4::Ctx& c, dream::Memory& m) {
    g_half_look = {};
    if ((c.pr & 0x1FFFFFFFu) == 0x0C1063BEu) return;  // fn_0c10631a only counts in how many steps it would be there
    g_half_look.record = m.read32(0x8C2A2BA8u);
    g_half_look.out[0] = c.r[6];
    g_half_look.was[0] = m.read16(m.read32(c.r[4] + 16u));
}
void half_look_follow(dream::sh4::Ctx& c, dream::Memory& m) {
    const std::uint32_t r = m.read32(0x8C2A2BA8u);  // the person's motion record
    g_half_look = {{c.r[6], c.r[7]}, {m.read16(r + 134u), m.read16(r + 144u)}, r};
}
void half_look_end(dream::Memory& m) {
    const HalfLook l = std::exchange(g_half_look, HalfLook{});
    for (int i = 0; i < 2; ++i) {
        if (!l.out[i]) continue;
        std::uint32_t to = m.read16(l.out[i]);
        if (g_half_whole) { g_look_next.push_back({l.record, l.out[i], to}); continue; }
        const auto n = std::find_if(g_look_next.begin(), g_look_next.end(), [&](const LookNext& x) { return !x.used && x.record == l.record && x.out == l.out[i]; });
        if (n != g_look_next.end()) { n->used = true; to = n->to; }
        ++g_looks[n == g_look_next.end()];
        m.write16(l.out[i], static_cast<std::uint16_t>(half_angle(l.was[i], to)));
    }
}
// A hand's ten finger angles. They are 16-bit turns kept in 32-bit words: the game cuts both ends of the way to 16 bits when it shares it out over the steps (0c0d8ff6), and at the end puts in the goal as its table
// writes it, which may be the same turn written another way (65536 more or less). So half of what is left is half of the 16-bit difference. Half of the 32-bit one was a finger turned round by 180 degrees for one
// picture, each time a hand arrived at a new shape that way (seen by a player, 2026-12-27; in every version up to h210).
std::uint32_t half_amount(std::uint32_t by) { return static_cast<std::uint32_t>(static_cast<std::int32_t>(by) / 2); }
std::uint32_t half_finger(std::uint32_t now, std::uint32_t goal) { return now + static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(goal - now)) / 2); }
std::uint64_t g_finger_steps[2] = {};  // steps in which a hand arrived at its shape; of them those in which the old way of taking the half would have turned a finger round
void half_hand_arrives(std::uint32_t record, unsigned fingers);  // (testing: the check of the hands)
void half_hand(dream::sh4::Ctx& c, dream::Memory& m) {
    static const bool old = [] { const char* e = std::getenv("DREAM_S1_HALF_FINGERS"); return e && std::string_view(e) == "old"; }();  // testing: as up to h210, a known-bad case for the check
    const std::uint32_t r = c.r[4];
    const bool on = static_cast<std::int32_t>(m.read32(r + 12u)) > 0;  // the count has just gone down by one
    unsigned round = 0;
    for (std::uint32_t i = 0; i < 40u; i += 4u) {
        const std::uint32_t now = m.read32(r + 16u + i);
        if (on) { m.write32(r + 96u + i, half_amount(m.read32(r + 96u + i))); continue; }
        const std::uint32_t goal = m.read32(r + 56u + i), before = now + half_amount(goal - now), half = half_finger(now, goal);
        if (static_cast<std::uint16_t>(before) != static_cast<std::uint16_t>(half)) round |= 1u << (i / 4u);
        m.write32(r + 56u + i, old ? before : half);
    }
    if (!on) { ++g_finger_steps[0]; if (round) ++g_finger_steps[1], half_hand_arrives(r, round); }
}
// The sky: its texture moves on by an amount a step, and its waves by an amount of their phases.
void half_sky(dream::sh4::Ctx& c, dream::Memory& m) {
    if (c.r[4]) for (const std::uint32_t o : {4u, 6u}) m.write16(c.r[4] + o, static_cast<std::uint16_t>(static_cast<std::int16_t>(m.read16(c.r[4] + o)) / 2));
}
void half_waves(dream::sh4::Ctx& c, dream::Memory& m) {
    const std::int32_t at = static_cast<std::int16_t>(3688 * static_cast<std::int32_t>(c.r[4]));  // as the game works it out: 16 bits
    const std::uint32_t w = 0x8C2281B0u + static_cast<std::uint32_t>(at) + 96u;
    for (std::uint32_t i = 0; i < 64u; ++i)
        for (const std::uint32_t o : {8u, 16u}) half_put(m, w + 20u * i + o, 0.5f * half_f(m, w + 20u * i + o));
}

// The weather (fn_0c094c60, r4 = its first node: +0 the next one; three lists of particles at +8, +132 and +232: flags, +4 the particles,
// +16 how many). A particle (32 bytes, 44 in the third list): +0 flags (0x80000000 seen), +4 the function that moves it by one step, called just
// before it is drawn, +8 its place, and in the third list +20 its three angles. In the half step all of them are moved first and put half way
// back, and the game draws them without moving them (its own flag 0x10000000 of the list). One that comes, goes or jumps to the
// other side of the cloud in this step stays as the last step showed it.
void half_weather(dream::sh4::Ctx& c, dream::Memory& m) {
    const dream::sh4::Ctx entry = c;
    constexpr std::uint32_t kSeen = 0x80000000u, kNotDrawn = 0x20000000u, kStill = 0x10000000u;
    constexpr float kJump = 1.5f;  // metres in one step
    int nodes = 0;
    for (std::uint32_t node = entry.r[4]; (node & 0x1F000000u) == 0x0C000000u && nodes < 256; node = m.read32(node), ++nodes) {
        for (const auto [at, size] : {std::pair{8u, 32u}, std::pair{132u, 32u}, std::pair{232u, 44u}}) {
            const std::uint32_t list = node + at, flags = m.read32(list), first = m.read32(list + 4u), count = m.read32(list + 16u);
            if (!(flags & kSeen) || !first || !count || (flags & kStill)) continue;
            m.write32(list, flags | kStill);
            if ((flags & kNotDrawn) || !g_half_average) continue;  // (half_step_average = off: they are where the last step showed them)
            for (std::uint32_t p = first, i = 0; i < count; p += size, ++i) {
                std::uint32_t was[8];
                for (std::uint32_t k = 0; k < 8; ++k) was[k] = m.read32(p + 4u * k);
                if (!(was[0] & kSeen)) continue;
                c.r[4] = p;
                c.r[5] = node;
                dream::sh4::call_indirect(c, m, was[1] | 0x80000000u);
                float a[3], b[3], far_ = 0;
                std::memcpy(a, &was[2], sizeof a);
                for (std::uint32_t k = 0; k < 3; ++k) {
                    b[k] = half_f(m, p + 8u + 4u * k);
                    far_ = std::max(far_, std::fabs(b[k] - a[k]));
                }
                if (!(m.read32(p) & kSeen) || !(far_ < kJump)) {
                    for (std::uint32_t k = 0; k < 8; ++k) m.write32(p + 4u * k, was[k]);
                    continue;
                }
                for (std::uint32_t k = 0; k < 3; ++k) half_put(m, p + 8u + 4u * k, a[k] + 0.5f * (b[k] - a[k]));
                if (size == 44u) for (std::uint32_t k = 5; k < 8; ++k) m.write32(p + 4u * k, half_angle(was[k], m.read32(p + 4u * k)));
            }
        }
    }
    const auto cycles = c.cycles, event = c.next_event;
    c = entry;
    c.cycles = cycles;
    c.next_event = event;
}

// The mix of walking and running (0 .. 1): fn_0c140dc0 has just worked out the next step's.
void half_walk_mix(dream::sh4::Ctx& c, dream::Memory& m) {
    if ((c.pr & 0x1FFFFFFFu) != 0x0C140F3Eu) return;
    const float was = half_f(m, c.r[4] + 328u);
    c.fr[4] = was + 0.5f * (c.fr[4] - was);
}
// Walls and floor (part 0c0a2e98, r4 = the object, r5 = the part's record). A step that runs into a wall is taken back completely, half of
// that step may still have room: Ryo stood up to 9 cm further into the wall in every half step for as long as he pushed against it. So this
// part is given the whole step (the object's +40, +44, +48, twice the half step's) and its record as it is (the push it is under, the pace at
// which it goes up or down to another floor), and the person moves by half of what it leaves (half_part_end; the push of the body by half too).
// A script may lift the person off the floor (+256; on stairs): it sets that before every step, and the part puts it back to 0. The half
// step has the last step's.
struct FloorLift { std::uint64_t pass = ~0ull; float by = 0; };
std::unordered_map<std::uint32_t, FloorLift> g_floor_lift;
void half_walls_seen(dream::Memory& m, std::uint32_t record) {
    if (g_floor_lift.size() > 1024) g_floor_lift.clear();
    g_floor_lift[record] = {g_pass, half_f(m, record + 256u)};
}
void half_walls(dream::Memory& m, std::uint32_t object, std::uint32_t record) {
    if (const auto at = g_floor_lift.find(record); at != g_floor_lift.end() && at->second.pass == g_pass && half_f(m, record + 256u) == 0.0f)
        half_put(m, record + 256u, at->second.by);
    if (g_half_whole) return;
    for (const std::uint32_t o : {40u, 44u, 48u}) half_put(m, object + o, 2.0f * half_f(m, object + o));
}
// The points a person's eyes, hands and feet are held at: eight for the head, trunk and limbs, in two lists of pointers in the movement part's
// record (+8, in the person's own frame of reference; +48, in the world's), set before the pose by whoever wants it so (a scene's script holds
// two people's elbows and hands this way) and forgotten after it (0c10c466). Those who set them are not run in a half step: the
// arms hung as the bare motion has them, up to 160 degrees away from where they are held. The half step is given the last step's, unless it has set
// the same one itself (a scene's look). Where the look ahead has the same point held in the same list and it moves on, it is held half way between the two (found 2026-12-25: Ryo's
// hands stood still in the close view of the opening scene while his arms went on): in the record's own room for it (+852, 12 bytes each), which the pointers mostly name anyway.
struct HeldSet { std::uint64_t pass = ~0ull; std::uint32_t at[16] = {}; float place[8][3] = {}; };  // the pointers of both lists, and the places they name
struct HeldPoints { HeldSet before, last, next; };
std::unordered_map<std::uint32_t, HeldPoints> g_held_points;
unsigned long long g_held_points_put = 0, g_held_points_half = 0;
bool held_set(dream::Memory& m, std::uint32_t record, HeldSet& s) {
    s = {};
    s.pass = g_pass;
    bool any = false;
    for (std::uint32_t i = 0; i < 16; ++i) { s.at[i] = m.read32(record + (i < 8 ? 8u : 16u) + 4u * i); any = any || s.at[i]; }
    for (std::uint32_t i = 0; any && i < 8; ++i) {
        const std::uint32_t a = s.at[i] ? s.at[i] : s.at[i + 8];
        if (((a >> 24) & 0x1Fu) == 0x0Cu && !(a & 3u)) for (std::uint32_t k = 0; k < 3; ++k) s.place[i][k] = half_f(m, a + 4u * k);
    }
    return any;
}
void half_points_seen(dream::Memory& m, std::uint32_t record) {
    HeldSet s;
    const auto it = g_held_points.find(record);
    if (!held_set(m, record, s)) { if (it != g_held_points.end()) g_held_points.erase(it); return; }
    if (it != g_held_points.end()) { it->second.before = it->second.last; it->second.last = s; return; }
    if (g_held_points.size() > 1024) g_held_points.clear();
    g_held_points[record].last = s;
}
void half_points(dream::Memory& m, std::uint32_t record) {
    const auto it = g_held_points.find(record);
    if (it == g_held_points.end() || it->second.last.pass != g_pass) return;
    HeldPoints& p = it->second;
    if (g_half_whole) held_set(m, record, p.next);
    for (std::uint32_t i = 0; i < 8; ++i) {
        const std::uint32_t own = record + 8u + 4u * i, world = record + 48u + 4u * i, a = p.last.at[i], b = p.last.at[i + 8];
        if ((!a && !b) || m.read32(own) || m.read32(world)) continue;
        m.write32(own, a);
        m.write32(world, b);
        if (g_half_whole) continue;
        ++g_held_points_put;
        const auto same = [&](const HeldSet& q) { return !q.at[i] == !a && !q.at[i + 8] == !b; };
        if (!g_half_average || (a && b) || p.next.pass != g_pass || p.before.pass + 1 != g_pass || !same(p.next) || !same(p.before)) continue;
        if (std::memcmp(p.last.place[i], p.next.place[i], sizeof p.last.place[i]) == 0 || !half_goes_on(p.before.place[i], p.last.place[i], p.next.place[i], 0.005f)) continue;
        const std::uint32_t room = record + 852u + 12u * i;
        for (std::uint32_t k = 0; k < 3; ++k) half_put(m, room + 4u * k, 0.5f * (p.last.place[i][k] + p.next.place[i][k]));
        m.write32(a ? own : world, room);
        ++g_held_points_half;
    }
}
// ---- What a script puts somewhere ----
// In talks, cut scenes and at the arcade's machines a script sets an object's place and turn once in every step (its command 0x0c157d24 and others: the hand with the dart, the
// dart in flight, whoever is led about). It hands over a finished place: there is no speed or time in it that could be halved, and the half step runs no scripts. The look ahead has
// run them. So the object stands half way between the place of the last step and the one that the next step gives it, both worked out by the game, if that is a movement going on
// (as for a view that a script moves). What appears, jumps, begins or ends stays where the last step had it. The arm that reaches for it, the light and the drawing are then worked out
// by the game from there. It is done before the camera's task, which may look at the object, and not for one that the half step has moved itself (a scene's track).
struct Placed {
    std::uint32_t object = 0, flag = 0;  // +132 of the object: its place has been set in this step, its speed is not added
    bool before = false, next = false;
    std::uint32_t at[3][7] = {};         // the step before, the last one, the next one: place, angles, the object it hangs on
    float speed[3] = {};                 // what the scripts add to its way in the next step (+40), before its own parts run
};
std::vector<Placed> g_placed;
std::uint64_t g_placed_pass = ~0ull, g_placed_put[2] = {}, g_placed_led = 0;  // half way, kept; given half of the way a script adds
bool g_placed_done = false;
void placed_read(dream::Memory& m, std::uint32_t object, std::uint32_t (&to)[7]) {
    for (std::uint32_t i = 0; i < 6; ++i) to[i] = m.read32(object + 8u + 4u * i);
    to[6] = m.read32(object + 4u);
}
void half_placed_seen(dream::Memory& m) {  // the game's own step has ended
    static std::vector<Placed> old;
    old.swap(g_placed);
    g_placed.clear();
    const bool follows = g_placed_pass + 1 == g_pass;
    g_placed_pass = g_pass;
    std::size_t from = 0;
    std::uint32_t rec = kRing;
    for (int n = 0; n < 300; ++n) {
        const std::uint32_t o = m.read32(rec + 60u) | 0x80000000u;
        if ((m.read32(rec) & 0x1FFFFFFFu) == 0x0c0aaa50u && ((o >> 24) & 0x1Fu) == 0x0Cu) {
            Placed p;
            p.object = o;
            placed_read(m, o, p.at[1]);
            for (std::size_t k = 0; follows && k < old.size(); ++k) {
                const Placed& q = old[(from + k) % old.size()];
                if (q.object != o) continue;
                std::memcpy(p.at[0], q.at[1], sizeof p.at[0]);
                p.before = true;
                from += k + 1;
                break;
            }
            g_placed.push_back(p);
        }
        const std::uint32_t next = m.read32(rec + 12u) & 0x1FFFFFFFu;
        if (next == (kRing & 0x1FFFFFFFu) || (next >> 24) != 0x0Cu) break;
        rec = next | 0x80000000u;
    }
}
void half_placed(dream::Memory& m) {
    if (g_half_whole) {
        for (Placed& p : g_placed) {
            placed_read(m, p.object, p.at[2]);
            p.flag = m.read32(p.object + 132u);
            for (std::uint32_t i = 0; i < 3; ++i) p.speed[i] = half_f(m, p.object + 40u + 4u * i);
            p.next = true;
        }
        return;
    }
    for (const Placed& p : g_placed) {
        // A script may lead a person who walks a little farther or less far than the walk goes: it adds that to the step (0x0c0ab1f6). Half of it, like the walk.
        if (p.next && !p.flag && (p.speed[0] != 0 || p.speed[1] != 0 || p.speed[2] != 0) && half_f(m, p.object + 40u) == 0 && half_f(m, p.object + 44u) == 0 && half_f(m, p.object + 48u) == 0) {
            for (std::uint32_t i = 0; i < 3; ++i) half_put(m, p.object + 40u + 4u * i, 0.5f * p.speed[i]);
            ++g_placed_led;
        }
        if (!p.next || std::memcmp(p.at[1], p.at[2], sizeof p.at[1]) == 0) continue;
        std::uint32_t now[7];
        placed_read(m, p.object, now);
        if (std::memcmp(now, p.at[1], sizeof now) != 0) continue;
        float at[3][3];
        std::memcpy(at[0], p.at[0], 12); std::memcpy(at[1], p.at[1], 12); std::memcpy(at[2], p.at[2], 12);
        bool on = g_half_average && p.before && p.at[0][6] == p.at[1][6] && p.at[1][6] == p.at[2][6] && half_goes_on(at[0], at[1], at[2], 0.005f);
        on = on && half_turn_goes_on(p.at[0] + 3, p.at[1] + 3, p.at[2] + 3);
        ++g_placed_put[on ? 0 : 1];
        if (!on) continue;
        for (std::uint32_t i = 0; i < 3; ++i) half_put(m, p.object + 8u + 4u * i, 0.5f * (at[1][i] + at[2][i]));
        std::uint32_t turn[3] = {p.at[1][3], half_angle(p.at[1][4], p.at[2][4]), p.at[1][5]};  // most things only turn on the spot
        if ((p.at[1][3] != p.at[2][3] || p.at[1][5] != p.at[2][5]) && !turn_middle(p.at[1] + 3, p.at[2] + 3, turn)) continue;
        for (std::uint32_t i = 0; i < 3; ++i) if (turn[i] != p.at[1][3u + i]) m.write32(p.object + 20u + 4u * i, turn[i]);
        if (p.flag) m.write32(p.object + 132u, p.flag);
    }
}
// A scene's track sets its person's place in every step (0x0c0ab00e; the mark at +132 stays off), and the way of the person's motion comes on top of it at the end of the step. So where a
// step leaves the person is the track's place and one whole way, and half way between two steps is the track's place at half time and one whole way: half of it the movement part adds here,
// the other half is what is put on the place now (found 2026-12-25: a girl who stands still in the opening scene stood 5 mm beside her place in every in-between picture, for 1.3 seconds).
std::uint64_t g_track_ways = 0;
float g_track_most = 0;
void half_track_way(dream::Memory& m, std::uint32_t slot, const SceneShown& was) {
    std::uint32_t put[3];
    for (std::uint32_t i = 0; i < 3; ++i) put[i] = m.read32(slot + 24u + 4u * i);
    for (const Placed& p : g_placed) {
        if (m.read32(p.object + 8u) != put[0] || m.read32(p.object + 12u) != put[1] || m.read32(p.object + 16u) != put[2]) continue;
        float left[3], set[3], most = 0;
        std::memcpy(left, p.at[1], sizeof left);
        std::memcpy(set, was.out, sizeof set);
        for (int i = 0; i < 3; ++i) most = std::max(most, std::fabs(left[i] - set[i]));
        if (most > 2e-5f && most <= 0.5f) {
            for (std::uint32_t i = 0; i < 3; ++i) half_put(m, p.object + 8u + 4u * i, half_f(m, p.object + 8u + 4u * i) + 0.5f * (left[i] - set[i]));
            ++g_track_ways;
            g_track_most = std::max(g_track_most, most);
        }
        return;
    }
}
// ---- What a script turns ----
// The leaf of a door that Ryo opens is a joint of the door's drawing tree, and the scene's script gives it its angle once in every step (found 2026-12-25 at the front door: 1.4 degrees a
// step, and the hand on its handle went half way without it). As above: a finished angle, nothing in it that could be halved, so it stands half way between the last step's and the look
// ahead's if that is a movement going on. The joints of everything that is drawn as an object, but not of people, whose poses the movement part works out. (An object that an animation of its
// own moves is posed later in the step, half way by its own rule: here its joints are still the last step's.)
struct Turned {
    std::uint32_t joint = 0;
    bool before = false, next = false;
    std::uint32_t at[3][6] = {};  // the step before, the last one, the next one: angles, place in the tree
};
std::vector<Turned> g_turned;
std::uint64_t g_turned_pass = ~0ull, g_turned_put[2] = {};  // half way, kept
bool half_person(dream::Memory& m, std::uint32_t object) {  // it has a movement part
    int n = 0;
    for (std::uint32_t p = m.read32(object + 152u); ((p >> 24) & 0x1Fu) == 0x0Cu && n < 64; p = m.read32(p + 12u), ++n)
        if ((m.read32(p + 20u) & 0x1FFFFFFFu) == 0x0c1136bcu) return true;
    return false;
}
void turned_read(dream::Memory& m, std::uint32_t joint, std::uint32_t (&to)[6]) {
    for (std::uint32_t i = 0; i < 3; ++i) { to[i] = m.read32(joint + 8u + 4u * i); to[3u + i] = m.read32(joint + 32u + 4u * i); }
}
void half_turned_seen(dream::Memory& m) {  // the game's own step has ended
    static std::vector<Turned> old;
    old.swap(g_turned);
    g_turned.clear();
    const bool follows = g_turned_pass + 1 == g_pass;
    g_turned_pass = g_pass;
    const auto ram = [](std::uint32_t a) { return ((a >> 24) & 0x1Fu) == 0x0Cu && (a & 3u) == 0; };
    const std::uint32_t rec = m.read32(0x8C219030u), base = ram(rec) ? m.read32((rec & 0x1FFFFFFFu) + 0x8000003Cu) : 0u;  // the lists of everything there is (0x0c0f0e40)
    if (!ram(base)) return;
    std::size_t from = 0;
    int objects = 0;
    std::vector<std::uint32_t> todo;
    for (std::uint32_t l = 0; l < 13; ++l)
        for (std::uint32_t n = m.read32(base + 1380u + 4u * l); ram(n) && objects < 1024; n = m.read32(n), ++objects) {
            const std::uint32_t o = m.read32(n + 4u);
            if (!ram(o) || m.read32(o) != 0x50574543u || half_person(m, o)) continue;
            todo.assign(1, m.read32(o + 64u));
            for (int k = 0; !todo.empty() && k < 64; ++k) {
                const std::uint32_t j = todo.back();
                todo.pop_back();
                if (!ram(j)) continue;
                Turned t;
                t.joint = j;
                turned_read(m, j, t.at[1]);
                for (std::size_t i = 0; follows && i < old.size(); ++i) {
                    const Turned& q = old[(from + i) % old.size()];
                    if (q.joint != j) continue;
                    std::memcpy(t.at[0], q.at[1], sizeof t.at[0]);
                    t.before = true;
                    from += i + 1;
                    break;
                }
                g_turned.push_back(t);
                todo.push_back(m.read32(j + 48u));
                todo.push_back(m.read32(j + 44u));
            }
        }
}
void half_turned(dream::Memory& m) {  // the scripts have run (in the look ahead), the camera has not
    for (Turned& t : g_turned) {
        if (g_half_whole) { turned_read(m, t.joint, t.at[2]); t.next = true; continue; }
        if (!t.next || std::memcmp(t.at[1], t.at[2], sizeof t.at[1]) == 0) continue;
        std::uint32_t now[6];
        turned_read(m, t.joint, now);
        if (std::memcmp(now, t.at[1], sizeof now) != 0) continue;
        float at[3][3];
        for (int i = 0; i < 3; ++i) std::memcpy(at[i], t.at[i] + 3, 12);
        const bool on = g_half_average && t.before && half_goes_on(at[0], at[1], at[2], 0.005f) && half_turn_goes_on(t.at[0], t.at[1], t.at[2]);
        ++g_turned_put[on ? 0 : 1];
        if (!on) continue;
        int turns = 0;
        for (int i = 0; i < 3; ++i) turns += t.at[1][i] != t.at[2][i];
        std::uint32_t turn[3] = {t.at[1][0], t.at[1][1], t.at[1][2]};
        if (turns == 1) { for (int i = 0; i < 3; ++i) turn[i] = half_angle(t.at[1][i], t.at[2][i]); }  // about one line only
        else if (turns && !turn_middle(t.at[1], t.at[2], turn)) continue;
        for (std::uint32_t i = 0; i < 3; ++i) {
            if (turn[i] != t.at[1][i]) m.write32(t.joint + 8u + 4u * i, turn[i]);
            if (t.at[1][3u + i] != t.at[2][3u + i]) half_put(m, t.joint + 32u + 4u * i, 0.5f * (at[1][i] + at[2][i]));
        }
    }
}
// ---- Where a person's pose stands ----
// The movement part works the pose out from where the object stands when the part begins (its record's +336, its turn +396) and only then adds the walk's way to the object's speed; what the
// walls take off it, and the floor's height, their part puts right in the finished pose too. The people's task adds the speed to the place at the end. So what others add to a step (a
// script that leads the person on, a line they are led along) shows in the next picture only. When the half step begins, the place holds all of it already: the pose stood a whole step ahead
// by that share (found 2026-12-25: Ryo, led to the darts machine, at 0.75 of the way). So it is worked out from a place that lacks half of what others added in the last step; the object
// itself stands where it stood. Somebody who is led like a thing walks on the spot for the speed: there the pose shows the walk's way all the same. The same for a turn that others made after the pose; where the movement part turns the person itself, it is not known here which of the two the pose shows,
// and the turn is left as it is.
struct PoseBase {
    std::uint64_t pass = ~0ull;
    bool ended = false;
    std::uint32_t parent = 0, turn[3] = {}, turned[3] = {};
    float at[3] = {}, shown[3] = {}, from[3] = {};  // the place when the movement part begins; how far the pose has come from there; the place and the speed when a part begins
    std::uint32_t record = 0;  // the motion record, and where the pose's first joint stood when the movement part had ended, or the walls' part after it
    float root[3] = {};
};
std::unordered_map<std::uint32_t, PoseBase> g_pose_bases;
struct HalfBase { std::uint32_t object = 0, turn[3] = {}; float by[3] = {}; };
HalfBase g_half_base;                  // the person whose movement part runs now, and what was taken off
std::uint64_t g_pose_shift[3] = {};    // by half, by all of it (a jump), turned by half
bool half_pose_root(dream::Memory& m, std::uint32_t record, float (&to)[3]) {
    const std::uint32_t at = record ? m.read32((record + 176u) | 0x80000000u) & 0x1FFFFFFFu : 0u;
    if ((at >> 24) != 0x0Cu) return false;
    for (std::uint32_t i = 0; i < 3; ++i) to[i] = half_f(m, (at + 48u + 4u * i) | 0x80000000u);
    return true;
}
void half_base_seen(dream::Memory& m, std::uint32_t object) {  // the game's own step: the movement part begins
    if (g_pose_bases.size() > 1024) g_pose_bases.clear();
    PoseBase& b = g_pose_bases[object & 0x1FFFFFFFu];
    b.pass = g_pass;
    b.ended = false;
    b.parent = m.read32(object + 4u);
    for (std::uint32_t i = 0; i < 3; ++i) {
        b.at[i] = half_f(m, object + 8u + 4u * i);
        b.turn[i] = m.read32(object + 20u + 4u * i);
        b.from[i] = b.at[i] + half_f(m, object + 40u + 4u * i);
        b.shown[i] = 0;
    }
}
void half_base_walls(dream::Memory& m, std::uint32_t object, bool ends) {  // ... the walls' part begins, or ends
    const auto it = g_pose_bases.find(object & 0x1FFFFFFFu);
    if (it == g_pose_bases.end() || it->second.pass != g_pass || !it->second.ended) return;
    PoseBase& b = it->second;
    for (std::uint32_t i = 0; i < 3; ++i) {
        const float now = half_f(m, object + 8u + 4u * i) + half_f(m, object + 40u + 4u * i);
        if (ends) b.shown[i] += now - b.from[i];
        else b.from[i] = now;
    }
    if (ends && !half_pose_root(m, b.record, b.root)) b.record = 0;
}
void half_base_ended(dream::Memory& m, std::uint32_t object, std::uint32_t data) {  // ... the movement part ends
    const auto it = g_pose_bases.find(object & 0x1FFFFFFFu);
    if (it == g_pose_bases.end() || it->second.pass != g_pass || it->second.ended) return;
    PoseBase& b = it->second;
    b.ended = true;
    for (std::uint32_t i = 0; i < 3; ++i) {
        b.shown[i] = half_f(m, object + 8u + 4u * i) + half_f(m, object + 40u + 4u * i) - b.from[i];
        if (!(m.read32(data) & 1u) && !b.parent) b.shown[i] += half_f(m, data + 20u + 384u + 4u * i);  // the pose shows the walk's way, but the speed does not get it (0x0c113e16)
        b.turned[i] = m.read32(object + 20u + 4u * i);
    }
    b.record = data + 20u;
    if (!half_pose_root(m, b.record, b.root)) b.record = 0;
}
std::uint64_t g_pose_pushed = 0;  // how often the pose had been moved with the place
void half_base(dream::Memory& m, std::uint32_t object) {  // the half step: the movement part begins
    const auto it = g_pose_bases.find(object & 0x1FFFFFFFu);
    if (it == g_pose_bases.end() || it->second.pass != g_pass || !it->second.ended) return;
    const PoseBase& b = it->second;
    const auto p = std::find_if(g_placed.begin(), g_placed.end(), [&](const Placed& x) { return ((x.object ^ object) & 0x1FFFFFFFu) == 0; });  // where the last step left it
    if (p == g_placed.end() || p->at[1][6] != b.parent) return;
    float by[3], most = 0;
    std::memcpy(by, p->at[1], sizeof by);
    for (std::uint32_t i = 0; i < 3; ++i) {
        by[i] -= b.at[i] + b.shown[i];
        most = std::max(most, std::fabs(by[i]));
    }
    // Who moves the place may move the finished pose with it: in a fight whoever is hit is pushed back at once, by up to a third of a metre (0x0c194502 the place, then every bone). The last picture shows that already,
    // nothing of it is left for the half step (until 2026-12-27 half of it was taken off, and whoever was hit stood that far in front, or waited).
    static const int push_way = [] { const char* e = std::getenv("DREAM_S1_HALF_PUSH"); return !e ? -1 : std::string_view(e) == "old" ? 1 : 0; }();  // testing: old: as it was up to h212
    const bool old_push = push_way < 0 ? !g_half_blows : push_way != 0;
    if (float now[3]; most > 2e-5f && !old_push && half_pose_root(m, b.record, now)) {
        float left = 0, all = 0;
        for (int i = 0; i < 3; ++i) { const float d = by[i] - (now[i] - b.root[i]); left += d * d; all += by[i] * by[i]; }
        if (left <= 0.0625f * all) {
            most = 0;
            for (int i = 0; i < 3; ++i) { by[i] -= now[i] - b.root[i]; most = std::max(most, std::fabs(by[i])); }
            ++g_pose_pushed;
        }
    }
    HalfBase h;
    if (most > 2e-5f) {
        const float part = most <= 0.5f ? 0.5f : 1.0f;
        for (std::uint32_t i = 0; i < 3; ++i) {
            h.by[i] = part * by[i];
            half_put(m, object + 8u + 4u * i, half_f(m, object + 8u + 4u * i) - h.by[i]);
        }
        h.object = object;
        ++g_pose_shift[part < 1.0f ? 0 : 1];
    }
    if (std::memcmp(b.turn, b.turned, sizeof b.turn) == 0)
        for (std::uint32_t i = 0; i < 3; ++i) {
            const int turn = static_cast<std::int16_t>(p->at[1][3u + i] - b.turned[i]);
            if (turn < 2 && turn > -2) continue;
            h.turn[i] = static_cast<std::uint32_t>(std::abs(turn) <= 8192 ? turn / 2 : turn);
            m.write32(object + 20u + 4u * i, m.read32(object + 20u + 4u * i) - h.turn[i]);
            h.object = object;
            g_pose_shift[2] += i == 1;
        }
    g_half_base = h;
}
void half_base_end(dream::Memory& m) {  // the object stands where it stood
    const HalfBase h = std::exchange(g_half_base, HalfBase{});
    if (!h.object) return;
    for (std::uint32_t i = 0; i < 3; ++i) {
        if (h.by[i] != 0) half_put(m, h.object + 8u + 4u * i, half_f(m, h.object + 8u + 4u * i) + h.by[i]);
        if (h.turn[i]) m.write32(h.object + 20u + 4u * i, m.read32(h.object + 20u + 4u * i) + h.turn[i]);
    }
}
// ---- Faces ----
// The part 'FACE' (0x0c0bbb60) leads the corners of a face to the next expression, and the eyelids down and up, by an equal way in each step (0x0c0903ec: r4 + 24 the list of which
// corner belongs to which of the two, r5 + 1 and + 3 the expression's state, r6 + 17 whether the lids move, r7 the face's table: +0 the corners' places and normals (24 bytes each), +4 their
// way in a step (12), +8 their goals (12), +12 how many, +14 and +16 the step and the steps of the expression, +18 and +20 of the lids). In the half step each corner goes half of its
// way; where the next step is the last one, half of what is left to the goal.
std::uint32_t g_face_done = 0;  // what the game's function answers when a goal is reached: 2 the expression, 1 the lids
std::uint64_t g_faces = 0;
void half_face(dream::sh4::Ctx& c, dream::Memory& m) {
    g_face_done = 0;
    const std::uint32_t t = c.r[7], n = m.read16(t + 12u), list = m.read32(c.r[4] + 24u), place = m.read32(t), way = m.read32(t + 4u), goal = m.read32(t + 8u);
    const auto ram = [](std::uint32_t a) { return ((a >> 24) & 0x1Fu) == 0x0Cu; };
    if (!ram(list) || !ram(place) || !ram(way) || !ram(goal) || n > 4096u) return;
    const auto last = [&](std::uint32_t a) { return static_cast<std::int16_t>(m.read16(a)) + 1 >= static_cast<std::int16_t>(m.read16(a + 2u)); };
    const std::uint8_t state = m.read8(c.r[5] + 1u);
    const bool goes[2] = {m.read8(c.r[6] + 17u) != 0, state != 0 && state != 3};  // the lids, the expression
    bool ends[2] = {goes[0] && last(t + 18u), goes[1] && last(t + 14u)};
    if (ends[1] && static_cast<std::int8_t>(m.read8(c.r[5] + 3u)) > 1) ends[1] = false;  // it does nothing in this step
    if (!goes[0] && !goes[1]) return;
    ++g_faces;
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint8_t g = m.read8(list + i);
        if (g > 1 || !goes[g]) continue;
        for (std::uint32_t k = 0; k < 3; ++k) {
            const std::uint32_t d = way + 12u * i + 4u * k;
            half_put(m, d, 0.5f * (ends[g] ? half_f(m, goal + 12u * i + 4u * k) - half_f(m, place + 24u * i + 4u * k) : half_f(m, d)));
        }
    }
    for (std::uint32_t g = 0; g < 2; ++g) {
        if (!ends[g]) continue;
        const std::uint32_t at = t + (g ? 14u : 18u);  // so that the game adds the way, as in the steps before
        m.write16(at, static_cast<std::uint16_t>(m.read16(at + 2u) - 2u));
        g_face_done |= g + 1u;
    }
}
void half_face_end(dream::sh4::Ctx& c) { c.r[0] |= std::exchange(g_face_done, 0u); }
// The camera on a path: the last step showed the clock before (clock - 2), the next one will show the clock. A path that has not
// been shown yet is a new view and waits for the next step. True: the function is not run.
bool half_camera_path(dream::Memory& m) {
    if (g_half_camera_whole) return false;
    const std::uint32_t clock = m.read32(0x8C21A308u);
    if (clock == 0 || static_cast<std::int32_t>(clock) < 0) return true;
    if (clock < 0x6FFFFFFFu) m.write32(0x8C21A308u, clock - 1u);
    return false;
}
// An animated object: the frame the last step showed is written down; the half step shows the one half way to the next step's.
// The game shows whole frames (except in one scene), so half way is between those. An animation that has just begun, or has gone
// round to its beginning, waits for the next step. True: the function is not run.
struct ObjectShown { std::uint32_t motion = 0; std::uint64_t pass = 0; float frame = 0; };
// Between two frames the game turns a joint only where it turns by less than 5 degrees (the word 910 at 0x0c183210): a greater turn may be the other way of writing the same angles, half a circle apart, and is left at the frame before. The wings of the
// title page's bird turn by up to 12.8 degrees a frame, and stood still in every in-between picture for it (found 2026-12-29). In the half step the turns up to kPoseMost are worked out as well, by the game's own formula from the game's own frames: a joint of
// which one angle goes farther than that stays as the game has it, with all three. The bound: each of the three angles is put half way by itself, and that is the true middle of the turn only as long as the angles are small. For turns of up to 15 degrees about all
// three axes at once, from any place, it is never more than 1.0 degree beside it (12.8 degrees: 0.7; 20: 1.7; 40: 6.9; 80: 27), and a half circle, where nobody could tell which way round, is far off.
constexpr int kPoseLimit = 910, kPoseMost = 2730;  // of 65536: 5 and 15 degrees
struct PoseJoint { std::uint32_t motion = 0, bone = 0, joint = 0; std::int32_t frame = 0; float part = 0; };
std::vector<PoseJoint> g_pose_joints;
bool g_pose_inside = false;
int pose_most() { static const int n = [] { const char* e = std::getenv("DREAM_S1_POSE_MOST"); return e && *e ? std::atoi(e) : kPoseMost; }(); return n; }  // testing: of 65536; 0 = as before
void half_pose_turns(dream::Memory& m, std::FILE* list) {
    for (const PoseJoint& j : g_pose_joints) {
        if (static_cast<std::int32_t>(j.joint) >= static_cast<std::int16_t>(m.read16(j.motion + 8u))) continue;  // the end of the list: the game does nothing
        const std::uint32_t r = j.motion + 12u + 32u * j.joint;
        std::int32_t from[3] = {}, by[3] = {}, most = 0;
        for (std::uint32_t k = 0; k < 3; ++k) {
            const std::uint32_t t = m.read16(r + 8u + 4u * k);
            if (!t) continue;
            const std::uint32_t at = j.motion + t + 2u * static_cast<std::uint32_t>(j.frame);
            from[k] = static_cast<std::int16_t>(m.read16(at));
            by[k] = static_cast<std::int16_t>(static_cast<std::int16_t>(m.read16(at + 2u)) - from[k]);
            most = std::max(most, std::abs(by[k]));
        }
        if (most < kPoseLimit) continue;
        if (list) std::fprintf(list, "%llu T motion %08x bone %08x joint %u frame %d turns %.1f %.1f %.1f %s\n", g_vblank, j.motion, j.bone, j.joint, j.frame, by[0] * 360 / 65536.0, by[1] * 360 / 65536.0, by[2] * 360 / 65536.0, most <= pose_most() ? "half way" : "stays");
        if (most > pose_most()) continue;
        for (std::uint32_t k = 0; k < 3; ++k)
            if (std::abs(by[k]) >= kPoseLimit) m.write32(j.bone + 8u + 4u * k, static_cast<std::uint32_t>(from[k] + static_cast<std::int16_t>(static_cast<std::int32_t>(static_cast<float>(by[k]) * j.part))));
    }
}
bool half_object_pose(dream::sh4::Ctx& c, dream::Memory& m) {
    static std::FILE* const list = [] { const char* e = std::getenv("DREAM_S1_POSE_LOG"); return e && *e ? std::fopen(e, "wb") : nullptr; }();  // testing: who sets the pose of an animated object, and at which frame
    if (list) std::fprintf(list, "%llu %s from %08x motion %08x bones %08x frame %.3f flags %04x\n", g_vblank, !g_half ? "N" : g_half_whole ? "W" : "H", c.pr, c.r[4], c.r[5],
                           static_cast<double>(static_cast<float>(static_cast<std::int32_t>(c.r[6])) + c.fr[4]), m.read16(c.r[14] + 28u));
    if (g_pose_inside) {  // a bone of the object below
        g_pose_joints.push_back({c.r[4], c.r[5], c.r[7], static_cast<std::int32_t>(c.r[6]), c.fr[4]});
        return false;
    }
    if ((c.pr & 0x1FFFFFFFu) != 0x0C183416u || g_half_whole) return false;  // it calls itself for the bones, and others set a pose directly
    static std::unordered_map<std::uint32_t, ObjectShown> shown;
    const float next = static_cast<float>(static_cast<std::int32_t>(c.r[6])) + c.fr[4];
    if (!g_half) {
        if (g_half_on) {
            if (shown.size() > 4096) shown.clear();
            shown[c.r[5]] = {c.r[4], g_pass, next};
        }
        return false;
    }
    const auto at = shown.find(c.r[5]);
    if (at == shown.end() || at->second.motion != c.r[4] || at->second.pass != g_pass) return true;
    const float last = at->second.frame;
    if (next != last && (next < last) != ((m.read16(c.r[14] + 28u) & 0x20u) != 0)) return true;
    const float t = last + 0.5f * (next - last), whole = std::floor(t);
    c.r[6] = static_cast<std::uint32_t>(static_cast<std::int32_t>(whole));
    c.fr[4] = t - whole;
    const auto fn = c.fr[4] > 0 && pose_most() > 0 ? dream::sh4::find_function(0x8C183024u, &m) : nullptr;
    if (!fn) return false;
    g_pose_joints.clear();
    g_pose_inside = true;
    fn(c, m);  // the game's own function, for the whole object
    g_pose_inside = false;
    half_pose_turns(m, list);
    return true;
}

// The people's task runs once for each object; only the objects with a part that runs in half steps are run (the others would
// lose what the step before left for the next one: place += velocity, the word +132).
// Does this object move on in a half step? One of its parts has to know how; and a part of a kind that has no hook (it could not be kept from
// running, and would do its whole step) holds the object.
bool part_known(std::uint32_t fn);  // shenmue1.cpp: this kind of part has a hook
// The one bicycle of the street whose rider is a single figure with it (kind 27; dreamcomp, 2026-12-30): neither drawn by the street's own task nor a person with a movement of his own, but an object with two small parts, which draw it
// where the street's task has put it. No part of it had a half step, so it was drawn again where the last step had left it, at 30 among all the others. Its parts are let run once more, as long as it goes on.
bool ride_thing(std::uint32_t object, dream::Memory& m);
bool half_object(std::uint32_t object, dream::Memory& m) {
    int n = 0;
    bool any = ride_thing(object, m);
    for (std::uint32_t p = m.read32(object + 152u); p && n < 64; p = m.read32(p + 12u), ++n) {
        const std::uint32_t fn = m.read32(p + 20u) & 0x1FFFFFFFu;
        if (half_parts().has(fn)) any = true;
        else if (fn && !part_known(fn)) {
            ++g_half_pieces.unknown;
            if (g_half_pieces.unknown == 1) std::fprintf(stderr, "shenmue1: half step: vblank %llu: a part of a kind without a hook, %08x: its object is held\n", g_vblank, fn);
            return false;
        }
    }
    return any;
}
// A part that waits draws again what it drew in the last step, at its place among the others (found 2026-12-25: the lit letters of the
// second QTE machine are drawn by a part, not by a drawing task; the object ran for the sake of another part, and they were missing).
void half_piece_draw(std::uint32_t fn, std::uint32_t part, dream::Memory& m) {
    static const bool off = [] { const char* e = std::getenv("DREAM_S1_HALF_PIECES"); return e && *e == '0'; }();  // testing: as before, to see that it is noticed
    if (off || g_half_slot >= g_slots_n) return;
    SlotCall& s = g_slots[g_half_slot];
    for (const SlotPiece& p : s.pieces)
        if (p.fn == fn && p.part == part) {
            const std::size_t words = slot_draw(s, m, &p);
            if (g_half_whole || !words) continue;
            auto at = std::find_if(g_half_pieces.drawn.begin(), g_half_pieces.drawn.end(), [&](const auto& x) { return x.first == fn; });
            if (at == g_half_pieces.drawn.end()) g_half_pieces.drawn.push_back({fn, 1u});
            else ++at->second;
        }
}
// Hair, braids, ribbons, belts: joints that hang from a person's body and swing by a small physics of their own (their data begin with 'OSAG';
// 0c13258c, the last act of the movement part). It works from the places of the step before, with a solver for each of 13 kinds of joint, and knows no
// half step: these things stood 0.8 to 0.9 of the way ahead in the in-between pictures while the head was half way (found 2026-12-25). So they are
// put half way between two results of the game's own: the last step's and the one the look ahead comes to. Both are taken as they hang from the
// body (from the finished matrix of the nearest joint above them that belongs to it), so that they stay on the head wherever the half step has it.
// The look ahead runs before the half step for that. Where it did not draw the person, or the two are far apart, they hang as in the last step.
struct Mat34 { float v[12] = {}; };  // three axes and a place: the rows of the game's finished matrices, without the fourth column
struct HangJoint { std::uint32_t joint = 0; Mat34 at; };
struct HangPerson { std::uint32_t object = 0; std::uint64_t pass = ~0ull; std::vector<HangJoint> joints; };
struct HalfHang {
    std::vector<HangPerson> last, next;
    unsigned long long people = 0, joints = 0, stayed = 0;
};
HalfHang g_hang;
bool mat_read(dream::Memory& m, std::uint32_t a, Mat34& o) {
    for (std::uint32_t r = 0; r < 4; ++r) {
        double l = 0;
        for (std::uint32_t x = 0; x < 3; ++x) {
            const float f = o.v[3 * r + x] = half_f(m, a + 16u * r + 4u * x);
            if (!std::isfinite(f)) return false;
            l += double(f) * f;
        }
        if (r < 3 && !(l > 1e-6 && l < 1e6)) return false;
    }
    return true;
}
bool mat_turned_back(const double* r, double* o) {  // the inverse of the three axes
    const double c0 = r[4] * r[8] - r[5] * r[7], c1 = r[5] * r[6] - r[3] * r[8], c2 = r[3] * r[7] - r[4] * r[6], d = r[0] * c0 + r[1] * c1 + r[2] * c2;
    if (!(std::fabs(d) > 1e-9)) return false;
    o[0] = c0 / d; o[1] = (r[2] * r[7] - r[1] * r[8]) / d; o[2] = (r[1] * r[5] - r[2] * r[4]) / d;
    o[3] = c1 / d; o[4] = (r[0] * r[8] - r[2] * r[6]) / d; o[5] = (r[2] * r[3] - r[0] * r[5]) / d;
    o[6] = c2 / d; o[7] = (r[1] * r[6] - r[0] * r[7]) / d; o[8] = (r[0] * r[4] - r[1] * r[3]) / d;
    return true;
}
bool mat_seen_from(const Mat34& w, const Mat34& from, Mat34& o) {  // w = o * from
    double r[9], b[9];
    for (int i = 0; i < 9; ++i) r[i] = from.v[i];
    if (!mat_turned_back(r, b)) return false;
    for (int i = 0; i < 4; ++i)
        for (int x = 0; x < 3; ++x) {
            double s = 0;
            for (int k = 0; k < 3; ++k) s += (double(w.v[3 * i + k]) - (i == 3 ? from.v[9 + k] : 0.0f)) * b[3 * k + x];
            o.v[3 * i + x] = static_cast<float>(s);
        }
    return true;
}
Mat34 mat_put_on(const Mat34& l, const Mat34& on) {
    Mat34 o;
    for (int i = 0; i < 4; ++i)
        for (int x = 0; x < 3; ++x) {
            double s = i == 3 ? on.v[9 + x] : 0.0f;
            for (int k = 0; k < 3; ++k) s += double(l.v[3 * i + k]) * on.v[3 * k + x];
            o.v[3 * i + x] = static_cast<float>(s);
        }
    return o;
}
// Half way between two: the turn half way (the turn nearest to the mean of both), each axis of the mean length, the place in the middle. False:
// more than half a metre or 120 degrees apart.
bool mat_half_way(const Mat34& a, const Mat34& b, Mat34& o) {
    double r[9], len[3], apart = 0, same = 0;
    for (int x = 9; x < 12; ++x) { const double e = double(a.v[x]) - b.v[x]; apart += e * e; o.v[x] = static_cast<float>(0.5 * (double(a.v[x]) + b.v[x])); }
    if (!(apart < 0.25)) return false;
    for (int i = 0; i < 3; ++i) {
        double la = 0, lb = 0, ab = 0;
        for (int x = 0; x < 3; ++x) { const double p = a.v[3 * i + x], q = b.v[3 * i + x]; la += p * p; lb += q * q; ab += p * q; }
        la = std::sqrt(la); lb = std::sqrt(lb);
        same += ab / (la * lb);
        len[i] = 0.5 * (la + lb);
        for (int x = 0; x < 3; ++x) r[3 * i + x] = 0.5 * (a.v[3 * i + x] / la + b.v[3 * i + x] / lb);
    }
    if (!(same > 0.0)) return false;  // 1 + 2 cos of the angle
    for (int n = 0; n < 12; ++n) {  // towards the nearest turn: the mean of it and of its inverse turned over
        double back[9], change = 0;
        if (!mat_turned_back(r, back)) return false;
        for (int i = 0; i < 3; ++i)
            for (int x = 0; x < 3; ++x) {
                const double t = 0.5 * (r[3 * i + x] + back[3 * x + i]);
                change += std::fabs(t - r[3 * i + x]);
                r[3 * i + x] = t;
            }
        if (change < 1e-7) break;
    }
    for (int i = 0; i < 9; ++i) o.v[i] = static_cast<float>(r[i] * len[i / 3]);
    return true;
}
// Every hanging joint of an object that has a finished matrix, with the body's matrix it hangs from (0: none above it).
template <class F> void hang_walk(dream::Memory& m, std::uint32_t object, F&& f) {
    const auto ram = [](std::uint32_t a) { return ((a >> 24) & 0x1Fu) == 0x0Cu; };
    bool has = false;
    int n = 0;
    for (std::uint32_t p = m.read32(object + 152u); ram(p) && n < 64 && !has; p = m.read32(p + 12u), ++n) has = (m.read32(p + 20u) & 0x1FFFFFFFu) == 0x0c132588u;
    if (!has) return;
    struct At { std::uint32_t joint, body; };
    At open[96];
    int left = 0, seen = 0;
    open[left++] = {m.read32(object + 64u), 0u};
    while (left > 0 && ++seen <= 512) {
        const At at = open[--left];
        if (!ram(at.joint)) continue;
        const std::uint32_t mat = m.read32(at.joint + 56u), data = m.read32(at.joint + 60u);
        const bool hangs = ram(data) && m.read32(data) == 0x4741534Fu;
        if (hangs && mat && (mat & 0x1FFFFFFFu) == ((data + 16u) & 0x1FFFFFFFu)) f(at.joint, mat, at.body);
        if (left + 2 > 96) return;
        open[left++] = {m.read32(at.joint + 48u), at.body};
        open[left++] = {m.read32(at.joint + 44u), !hangs && ram(mat) ? mat : at.body};
    }
}
// The physics of the hanging things (0x0c13258c, right before the person is drawn) has ended in the game's own step (into: last) or in the look ahead (next).
void hang_keep(dream::Memory& m, std::uint32_t object, std::vector<HangPerson>& into) {
    HangPerson q;
    q.object = object;
    q.pass = g_pass;
    hang_walk(m, object, [&](std::uint32_t joint, std::uint32_t mat, std::uint32_t body) {
        HangJoint j;
        Mat34 w, on;
        j.joint = joint;
        if (mat_read(m, mat, w) && (!body ? (j.at = w, true) : mat_read(m, body, on) && mat_seen_from(w, on, j.at))) q.joints.push_back(j);
    });
    const auto it = std::find_if(into.begin(), into.end(), [&](const HangPerson& p) { return p.object == object; });
    if (q.joints.empty()) { if (it != into.end()) into.erase(it); return; }
    if (it != into.end()) *it = std::move(q);
    else { if (into.size() > 256) into.clear(); into.push_back(std::move(q)); }
}
void hang_half(dream::Memory& m, std::uint32_t object) {
    const auto of = [&](const std::vector<HangPerson>& v) -> const HangPerson* {
        for (const HangPerson& p : v) if (p.object == object && p.pass == g_pass) return &p;
        return nullptr;
    };
    const HangPerson *last = of(g_hang.last), *next = of(g_hang.next);
    if (!last) return;
    ++g_hang.people;
    std::size_t n = 0;
    hang_walk(m, object, [&](std::uint32_t joint, std::uint32_t mat, std::uint32_t body) {
        const auto find = [&](const HangPerson& p) -> const Mat34* {
            for (std::size_t k = 0; k < p.joints.size(); ++k) if (const HangJoint& j = p.joints[(n + k) % p.joints.size()]; j.joint == joint) return &j.at;
            return nullptr;
        };
        const Mat34 *a = find(*last), *b = next ? find(*next) : nullptr;
        ++n;
        Mat34 on, h;
        if (!a || (body && !mat_read(m, body, on))) return;
        if (!g_half_average || !b || !mat_half_way(*a, *b, h)) { h = *a; ++g_hang.stayed; }
        if (body) h = mat_put_on(h, on);
        for (std::uint32_t r = 0; r < 4; ++r)
            for (std::uint32_t x = 0; x < 3; ++x) half_put(m, mat + 16u * r + 4u * x, h.v[3 * r + x]);
        ++g_hang.joints;
    });
}

// Testing, DREAM_S1_HALF_HANG=FILE: every hanging joint of every person as it stood in the half step, held against the game's own two steps around it. One line for a
// person and about ten seconds: the vblanks, the object, how many hanging joints and of which kinds (data +12), how far the person went in a step on average, how
// many times a joint moved by more than a millimetre, how that lies on the way (under a tenth, up to .35, half way, up to .9, the whole of it, beside it by more than
// a quarter of the way), and the largest distance from the middle.
struct HangSeen {
    struct Joint { std::uint32_t joint = 0, kind = 0; float own[3] = {}, half[3] = {}, body[3] = {}, half_body[3] = {}; std::uint64_t own_pass = ~0ull, half_pass = ~0ull; };
    std::uint32_t object = 0;
    unsigned long long from = 0, last = 0, steps = 0, moved = 0, lies[6] = {}, at = 0;
    double way = 0, part = 0, most = 0;
    float place[3] = {};
    std::vector<Joint> joints;
};
std::vector<HangSeen> g_hang_seen;
std::FILE* hang_file() {
    static std::FILE* f = [] { const char* e = std::getenv("DREAM_S1_HALF_HANG"); return e && *e ? std::fopen(e, "wb") : nullptr; }();
    return f;
}
void hang_tell(HangSeen& p) {
    if (p.moved) {
        std::fprintf(hang_file(), "%llu %llu %08x joints %zu kinds", p.from, p.last, p.object, p.joints.size());
        for (std::uint32_t k = 0; k < 256; ++k) if (const auto n = std::count_if(p.joints.begin(), p.joints.end(), [&](const HangSeen::Joint& j) { return j.kind == k; })) std::fprintf(hang_file(), " %u:%d", k, static_cast<int>(n));
        std::fprintf(hang_file(), " steps %llu way %.1f cm moved %llu part %.3f lies", p.steps, 100.0 * p.way / static_cast<double>(std::max(1ull, p.steps)), p.moved, p.part / static_cast<double>(p.moved));
        for (const auto n : p.lies) std::fprintf(hang_file(), " %.1f", 100.0 * static_cast<double>(n) / static_cast<double>(p.moved));
        std::fprintf(hang_file(), " most %.2f cm at %llu\n", 100.0 * p.most, p.at);
        std::fflush(hang_file());
    }
    p.from = 0; p.steps = p.moved = 0; p.way = p.part = p.most = 0;
    for (auto& n : p.lies) n = 0;
}
void hang_watch(dream::Memory& m, std::uint32_t object) {  // after the physics of a person: the game's own step, or the half step
    if (!hang_file() || g_half_whole) return;
    auto it = std::find_if(g_hang_seen.begin(), g_hang_seen.end(), [&](const HangSeen& p) { return p.object == object; });
    if (it == g_hang_seen.end()) { g_hang_seen.push_back({}); it = g_hang_seen.end() - 1; it->object = object; }
    HangSeen& p = *it;
    if (!g_half && p.from && g_vblank > p.from + 600) hang_tell(p);
    bool any = false;
    hang_walk(m, object, [&](std::uint32_t joint, std::uint32_t mat, std::uint32_t body) {
        auto j = std::find_if(p.joints.begin(), p.joints.end(), [&](const HangSeen::Joint& q) { return q.joint == joint; });
        if (j == p.joints.end()) { if (p.joints.size() > 512) p.joints.clear(); p.joints.push_back({}); j = p.joints.end() - 1; j->joint = joint; }
        j->kind = m.read32(m.read32(joint + 60u) + 12u) & 255u;
        float at[3], on[3] = {};
        for (std::uint32_t i = 0; i < 3; ++i) { at[i] = half_f(m, mat + 48u + 4u * i); if (body) on[i] = half_f(m, body + 48u + 4u * i); }
        if (g_half) { std::memcpy(j->half, at, sizeof at); std::memcpy(j->half_body, on, sizeof on); j->half_pass = g_pass; return; }
        if (j->own_pass + 1 == g_pass && j->half_pass + 1 == g_pass) {
            double ww = 0, wh = 0, off = 0;
            for (int i = 0; i < 3; ++i) { const double w = double(at[i]) - j->own[i], h = double(j->half[i]) - j->own[i], o = h - 0.5 * w; ww += w * w; wh += w * h; off += o * o; }
            off = std::sqrt(off);
            any = true;
            if (ww > 1e-6 && ww < 0.25) {
                const double part = wh / ww, beside = std::sqrt(std::max(0.0, off * off - (part - 0.5) * (part - 0.5) * ww));
                ++p.moved; p.part += part;
                const int lies = beside > 0.25 * std::sqrt(ww) ? 5 : part < 0.1 ? 0 : part < 0.35 ? 1 : part <= 0.65 ? 2 : part <= 0.9 ? 3 : 4;
                ++p.lies[lies];
                if (lies != 2 && off > 0.004) {  // more than 4 mm off the middle: one line, with the body's joint it hangs from
                    double bb = 0, bh = 0, bo = 0;
                    for (int i = 0; i < 3; ++i) { const double w = double(on[i]) - j->body[i], h = double(j->half_body[i]) - j->body[i], o = h - 0.5 * w; bb += w * w; bh += w * h; bo += o * o; }
                    std::fprintf(hang_file(), "D %llu %08x %08x kind %u way %.1f cm part %.2f off %.1f cm | body way %.1f cm part %.2f off %.1f cm\n", g_vblank, object, joint, j->kind,
                                 100.0 * std::sqrt(ww), part, 100.0 * off, 100.0 * std::sqrt(bb), bb > 0 ? bh / bb : 0.0, 100.0 * std::sqrt(bo));
                }
                if (off > p.most) { p.most = off; p.at = g_vblank; }
            }
        }
        std::memcpy(j->own, at, sizeof at);
        std::memcpy(j->body, on, sizeof on);
        j->own_pass = g_pass;
    });
    if (g_half) return;
    float place[3];
    double d = 0;
    for (std::uint32_t i = 0; i < 3; ++i) { place[i] = half_f(m, object + 8u + 4u * i); d += double(place[i] - p.place[i]) * (place[i] - p.place[i]); p.place[i] = place[i]; }
    if (any) { if (!p.from) p.from = g_vblank; p.last = g_vblank; ++p.steps; if (d < 0.25) p.way += std::sqrt(d); }
}
std::uint32_t g_hang_open = 0;  // the person whose hanging things are being worked out
void hang_done(dream::Memory& m) {
    const std::uint32_t object = std::exchange(g_hang_open, 0u);
    if (!object || !g_half_on) return;
    struct Watch { dream::Memory& m; std::uint32_t object; ~Watch() { hang_watch(m, object); } } watch{m, object};
    if (!g_half) hang_keep(m, object, g_hang.last);
    else if (g_half_whole) hang_keep(m, object, g_hang.next);
    else hang_half(m, object);
}

std::uint64_t g_trails = 0;
// ---- The trail of a blow ----
// The part 'FIGP' draws a person's last poses again, see-through, one behind the other (fights, the opening scene's robes). 0x0c09bd36 draws the person, moves the
// kept poses (15 joints of 64 bytes each) one step back, puts the present one in front, works out up to four more between each two by straight mixing, and draws them all.
// Its record: +16 kind (0: no trail), +17 steps kept (at most 8), +18 how many between two of them (at most 4), +19 = 1 once it has begun, +28 the poses; those of
// whole steps are the ones numbered n * (between + 1) - 1, n from 1. In the half step they would go back a whole step while the person goes half a one. So before they
// are moved, each is put half way to the next older one, by the mixing the game itself uses between them: then all of them go back half a step.
// (half_step_average = off: each is put where the next older one stands, and the game's own step back leaves the trail as the last picture had it.)
void half_trail(dream::Memory& m, std::uint32_t object) {
    if (!g_half || g_half_whole || (m.read8(0x8C20DF54u) & 2u)) return;  // (while the game is paused they do not move)
    std::uint32_t at = 0;
    unsigned n = 0;
    for (std::uint32_t p = m.read32(object + 152u); p && n < 64; p = m.read32(p + 12u), ++n)
        if (m.read32(p + 8u) == 0x50474946u) { at = p + 32u; break; }
    if (!at || !m.read8(at + 16u) || !m.read8(at + 19u)) return;  // (one that begins now starts with the present pose everywhere)
    const std::uint32_t steps = std::min<std::uint32_t>(m.read8(at + 17u), 8u), apart = std::min<std::uint32_t>(m.read8(at + 18u), 4u) + 1u;
    const auto f = [&](std::uint32_t a) { return std::bit_cast<float>(m.read32(a)); };
    for (std::uint32_t k = 1; k <= steps; ++k) {
        const std::uint32_t a = at + 28u + (k * apart - 1u) * 960u, b = a + apart * 960u;
        for (std::uint32_t i = 0; i < 960u; i += 4u) m.write32(a + i, !g_half_average ? m.read32(b + i) : std::bit_cast<std::uint32_t>(0.5f * (f(a + i) + f(b + i))));
    }
    ++g_trails;
}

// ---- Loose clothing ----
// The two fronts of an open jacket (Ryo's), a robe, a skirt: pieces of cloth of 12 to 49 points (part CLMD, 0x0c0ae758: its record is the group of up to four pieces, at +28).
// The part begins the step (it takes the mark 32 off each piece); when a piece's joint is drawn, 0x0c0ae936 works the cloth one step on (0x0c0aea0c: from the places and
// the speeds of the step before, the body pushes it out, the seams of two pieces are drawn together) and sets the mark again. A piece's record (the joint's +60): +0 marks,
// +8 how many points, +12 the points as they are drawn (place and normal, 24 bytes, seen from the joint), +16 the same in the world, +128 the group. The calculation is made for exactly
// one step. The part waited in both runs on the side, so the cloth kept the last step's shape in every in-between picture while the body went on, and the look ahead had the
// same fault and could not tell (found 2026-12-26: up to 30 points of the picture in close views). Now the part runs in the look ahead, and in the half step each point
// is put half way between the last step's shape and the look ahead's, both seen from the joint. 0x0c0b130c gives the shape to the cloth's inner side.
// (half_step_average = off, or a point more than half a metre away, or a piece that begins: it stays as the last step left it.)
struct ClothPiece { std::uint32_t data = 0; std::uint64_t pass = ~0ull; std::vector<float> v; };
struct HalfCloth { std::vector<ClothPiece> last, next; unsigned long long pieces = 0, stayed = 0; };
HalfCloth g_cloth;
std::uint32_t g_cloth_open = 0;
bool half_cloth_on() {  // DREAM_S1_HALF_CLOTH=0 (testing): as before, it waits
    static const bool on = [] { const char* e = std::getenv("DREAM_S1_HALF_CLOTH"); return !(e && *e == '0'); }();
    return on;
}
bool cloth_ram(std::uint32_t a) { return ((a >> 24) & 0x1Fu) == 0x0Cu && (a & 3u) == 0; }
ClothPiece* cloth_of(std::vector<ClothPiece>& v, std::uint32_t data) {
    for (ClothPiece& p : v) if (p.data == data) return &p;
    return nullptr;
}
// Testing, DREAM_S1_HALF_CLOTH_LOG=FILE: what every piece did in the game's own step, and what the look ahead had expected: the vblank, the piece, its points, how far they went on average
// and at most (mm, seen from the joint), and how far beside its real shape it was expected (-1: not worked out). Half of that is what the in-between picture was off.
void cloth_note(std::uint32_t data, const std::vector<float>& now) {
    static std::FILE* f = [] { const char* e = std::getenv("DREAM_S1_HALF_CLOTH_LOG"); return e ? std::fopen(e, "wb") : nullptr; }();
    if (!f) return;
    const ClothPiece *a = cloth_of(g_cloth.last, data), *b = cloth_of(g_cloth.next, data);
    if (!a || a->pass + 1 != g_pass || a->v.size() != now.size()) return;
    const auto off = [&](const std::vector<float>& v, double& mean, double& most) {
        mean = most = 0;
        for (std::size_t i = 0; i < now.size(); i += 6) {
            double d = 0;
            for (std::size_t x = 0; x < 3; ++x) d += double(now[i + x] - v[i + x]) * (now[i + x] - v[i + x]);
            d = 1000.0 * std::sqrt(d);
            mean += d * 6.0 / static_cast<double>(now.size());
            most = std::max(most, d);
        }
    };
    double way[2], beside[2] = {-1, -1};
    off(a->v, way[0], way[1]);
    if (b && b->pass == a->pass && b->v.size() == now.size()) off(b->v, beside[0], beside[1]);
    std::fprintf(f, "%llu %08x %zu went %.2f %.2f expected beside %.2f %.2f\n", g_vblank, data, now.size() / 6, way[0], way[1], beside[0], beside[1]);
}
void cloth_keep(dream::Memory& m, std::uint32_t data, std::vector<ClothPiece>& into) {
    const std::uint32_t n = m.read32(data + 8u), at = m.read32(data + 12u);
    if (!(m.read8(data) & 32u) || !n || n > 1024u || !cloth_ram(at)) return;
    std::vector<float> v(6u * n);
    for (std::uint32_t i = 0; i < 6u * n; ++i) v[i] = half_f(m, at + 4u * i);
    if (&into == &g_cloth.last) cloth_note(data, v);
    ClothPiece* p = cloth_of(into, data);
    if (!p) { if (into.size() > 256) into.clear(); into.push_back({}); p = &into.back(); p->data = data; }
    p->pass = g_pass;
    p->v.swap(v);
}
// A piece has gone a step on (or had already, or is too far away): in the game's own step and in the look ahead its shape is kept, with those of its group: a seam moves both sides.
void cloth_done(dream::Memory& m) {
    const std::uint32_t joint = std::exchange(g_cloth_open, 0u);
    if (!joint || !g_half_on || (g_half && !g_half_whole) || !half_cloth_on()) return;
    const std::uint32_t data = m.read32(joint + 60u), group = cloth_ram(data) ? m.read32(data + 128u) : 0u;
    if (!cloth_ram(group)) return;
    for (std::uint32_t i = 0; i < 4; ++i)
        if (const std::uint32_t p = m.read32(group + 28u + 4u * i); cloth_ram(p) && ((m.read32(p + 128u) ^ group) & 0x1FFFFFFFu) == 0) cloth_keep(m, p | 0x80000000u, g_half ? g_cloth.next : g_cloth.last);
}
void cloth_half(dream::sh4::Ctx& c, dream::Memory& m) {
    if (!g_half || g_half_whole || !half_cloth_on()) return;
    const std::uint32_t data = m.read32(c.r[4] + 60u);
    if (!cloth_ram(data)) return;
    const ClothPiece *a = cloth_of(g_cloth.last, data | 0x80000000u), *b = cloth_of(g_cloth.next, data | 0x80000000u);
    if (!a || a->pass != g_pass) return;
    ++g_cloth.pieces;
    const std::uint32_t at = m.read32(data + 12u);
    bool go = g_half_average && b && b->pass == g_pass && b->v.size() == a->v.size() && 6u * m.read32(data + 8u) == a->v.size() && cloth_ram(at);
    for (std::size_t i = 0; go && i < a->v.size(); i += 6) {
        double d = 0;
        for (std::size_t x = 0; x < 3; ++x) d += double(b->v[i + x] - a->v[i + x]) * (b->v[i + x] - a->v[i + x]);
        go = d < 0.25;
    }
    if (!go) { ++g_cloth.stayed; return; }
    for (std::uint32_t i = 0; i < a->v.size(); ++i) half_put(m, at + 4u * i, 0.5f * (a->v[i] + b->v[i]));
    const dream::sh4::Ctx entry = c;
    c.r[4] = data;
    dream::sh4::call_indirect(c, m, 0x8C0B130Cu);
    const auto cycles = c.cycles;
    const auto next = c.next_event;
    c = entry;
    c.cycles = cycles;
    c.next_event = next;
}

// ---- What stands behind a wall ----
// The game asks for every piece of scenery whether the walls hide it (0x0c0b514c: its middle in the view's space (r4) and its radius (fr4); 0x0c0b509c: the same for a
// place in the world), from a table of 192 columns across the picture with the distance of the nearest wall in each. The walls' ends are cut to whole columns: between
// two walls a column is open in one picture and closed in the next while the view hardly moves, and a piece behind it comes and goes. An in-between picture could
// have a piece that neither neighbour shows, or lack one that both show, for a sixtieth of a second (found 2026-12-25: 16 % of the picture, three times in ten steps).
// Where the last step and the look ahead got the same answer to the same question, the half step gets it too; the rest it answers itself.
class HideAnswers {
public:
    void clear() { if (++round_ == 0) { for (One& o : at_) o.round = 0; round_ = 1; } used_ = 0; }
    std::uint32_t add(std::uint64_t key, bool seen) {  // which time this question was asked, from 0
        One* const o = find(key, true);
        if (!o) return 64;
        const std::uint32_t n = o->n++;
        if (n < 64 && seen) o->seen |= 1ull << n;
        return n;
    }
    std::uint32_t asked(std::uint64_t key) { const One* const o = find(key, false); return o ? o->n : 0u; }
    int answer(std::uint64_t key, std::uint32_t n) { const One* const o = find(key, false); return o && n < o->n && n < 64 ? static_cast<int>(o->seen >> n & 1u) : -1; }
    template <class F> void each(F&& f) const { for (const One& o : at_) if (o.round == round_) for (std::uint32_t n = 0; n < o.n && n < 64; ++n) f(o.key, n, (o.seen >> n & 1u) != 0); }
    std::uint64_t pass = ~0ull;
private:
    struct One { std::uint64_t key = 0, seen = 0; std::uint32_t round = 0, n = 0; };
    One* find(std::uint64_t key, bool make) {
        for (std::uint32_t i = static_cast<std::uint32_t>(key >> 40) & (kSize - 1u), k = 0; k < 64; i = (i + 1u) & (kSize - 1u), ++k) {
            One& o = at_[i];
            if (o.round != round_) {
                if (!make || used_ > kSize / 2) return nullptr;
                o = {key, 0, round_, 0};
                ++used_;
                return &o;
            }
            if (o.key == key) return &o;
        }
        return nullptr;
    }
    static constexpr std::uint32_t kSize = 8192;
    std::vector<One> at_ = std::vector<One>(kSize);
    std::uint32_t round_ = 1, used_ = 0;
};
struct HalfHide {
    HideAnswers last, next, half;  // in the game's last step, in the look ahead, in the half step
    std::uint64_t open = 0;        // the question being answered now
    bool agree = false;            // there was a look ahead: where the last step and it gave the same answer, the half step gives it too
    std::uint64_t asked = 0, given = 0;
};
HalfHide& half_hide() { static HalfHide h; return h; }
bool half_hide_on() {  // DREAM_S1_HALF_HIDE=0 (testing): the half step answers everything itself
    static const bool on = [] { const char* e = std::getenv("DREAM_S1_HALF_HIDE"); return !(e && *e == '0'); }();
    return on;
}
// Who asks, about what: the caller and the registers it keeps (the record of the piece, its place in the list, how many are left).
bool hide_asked(std::uint32_t fn, dream::sh4::Ctx& c) {
    HalfHide& g = half_hide();
    g.open = 0;
    if (!g_half_on || !half_hide_on()) return false;
    std::uint64_t key = fn ^ static_cast<std::uint64_t>(c.pr) << 32;
    for (int r = 8; r <= 14; ++r) key = (key ^ c.r[r]) * 0x9E3779B97F4A7C15ull, key ^= key >> 29;
    if (g_half && !g_half_whole && g.agree) {
        const std::uint32_t n = g.half.asked(key);
        const int a = g.last.pass == g_pass ? g.last.answer(key, n) : -1, b = g.next.answer(key, n);
        if (a >= 0 && a == b) {
            g.half.add(key, a != 0);
            ++g.given;
            c.r[0] = static_cast<std::uint32_t>(a);
            return true;
        }
    }
    g.open = key;
    return false;
}
void hide_answered(dream::sh4::Ctx& c) {
    HalfHide& g = half_hide();
    const std::uint64_t key = std::exchange(g.open, 0ull);
    if (!key) return;
    HideAnswers& to = !g_half ? g.last : g_half_whole ? g.next : g.half;
    if (to.pass != g_pass) { to.clear(); to.pass = g_pass; }
    to.add(key, c.r[0] != 0);
    ++g.asked;
}

// A part of an object in the half step. True: it is not run.
// The decisions part 0c0a62dc (Ryo's: it reads the pad) turns Ryo by a whole step at the end of fn_0c140dc0: by 546 of 65536 a step
// while a turn goes on, by at most 364 towards a goal, or at once to where the stick points. Half a step turns half of that.
// The part 'LNWK' leads a person or a thing along a line of points. A thing (the fish in a pond) gets its direction and its speed for the step from it: worked
// out whole, then half of the turn and half of the way. A person mostly gets a motion and a direction to walk in, and goes by that motion: there it waits. In some scenes a person is led
// like a thing, by the part's own speed after the pose and the walls (found 2026-12-25: Ryo stood still in between for four seconds of the session of the 24th, 5 cm a step).
constexpr std::uint32_t kLinePart = 0x0c0ee1bau;
unsigned long long g_line_steps[2] = {};  // things led half a step on; people for whom it waited
// The scene's script may set the part going anew in every step, and the part stops itself again (the fish: +16 of the part is 0 between the steps). The look ahead, which runs the scripts,
// has done that step: half of its way and of its turn.
struct LineNext { std::uint32_t object = 0, heading = 0; float speed[3] = {}; };
std::vector<LineNext> g_line_next;
void half_line_next(dream::Memory& m, std::uint32_t object) {  // the half step: this object's turn has come, before its parts
    const auto n = std::find_if(g_line_next.begin(), g_line_next.end(), [&](const LineNext& x) { return ((x.object ^ object) & 0x1FFFFFFFu) == 0; });
    if (n == g_line_next.end()) return;
    int k = 0;
    for (std::uint32_t p = m.read32(object + 152u); p && k < 64; p = m.read32(p + 12u), ++k)
        if ((m.read32(p + 20u) & 0x1FFFFFFFu) == kLinePart && (m.read32(p + 16u) & 1u)) return;  // it runs by itself (half_part_enter)
    for (const std::uint32_t o : {40u, 44u, 48u}) if (half_f(m, object + o) != 0) return;
    for (std::uint32_t i = 0; i < 3; ++i) half_put(m, object + 40u + 4u * i, 0.5f * n->speed[i]);
    const std::uint32_t now = m.read32(object + 24u);
    if (now != n->heading) m.write32(object + 24u, half_angle(now, n->heading));
    ++g_line_steps[0];
}
bool half_line(dream::Memory& m, std::uint32_t object, std::uint32_t data) {  // its kind (+1): 0 to 2 a person who walks by a motion, else it sets the speed itself, a person's too
    const bool waits = half_person(m, object) && m.read8(data + 1u) < 3u;
    if (!g_half_whole) ++g_line_steps[waits];
    return !waits;
}
struct HalfPart { std::uint32_t fn = 0, object = 0, heading = 0; };
HalfPart g_half_part;
// The decisions part takes the direction in which the camera looks (0x8C2036D8, by fn_0c09f168), adds the stick's, and compares it with Ryo's own: from 45 degrees on he turns fast (728 of 65536 a step), below it slowly (262).
// The half step is half of what the next step will do, so it has to decide by the direction the next step will find there (the look ahead's), not by the one half way: with that one he turned slowly in the
// half step for as long as the angle stood near 45 degrees, up to fourteen pictures at a time (found 2026-12-29).
constexpr std::uint32_t kDecisionsPart = 0x0c0a62dcu, kCameraLooks = 0x8C2036D8u;
struct HalfLooks { std::uint64_t pass = ~0ull; std::uint32_t object = 0, next = 0, half = 0; bool put = false; };
HalfLooks g_half_looks;
void half_looks_enter(dream::Memory& m, std::uint32_t object) {
    static const bool as_before = [] { const char* e = std::getenv("DREAM_S1_HALF_LOOKS"); return e && *e == '0'; }();  // testing
    if (g_half_whole) { g_half_looks = {g_pass, object, m.read32(kCameraLooks)}; return; }
    if (as_before || g_half_looks.pass != g_pass || g_half_looks.object != object) return;
    g_half_looks.half = m.read32(kCameraLooks);
    if (g_half_looks.half == g_half_looks.next) return;
    m.write32(kCameraLooks, g_half_looks.next);
    g_half_looks.put = true;
}
void half_looks_end(dream::Memory& m) {
    if (std::exchange(g_half_looks.put, false)) m.write32(kCameraLooks, g_half_looks.half);
}
void half_part_end(dream::Memory& m) {
    const HalfPart p = std::exchange(g_half_part, HalfPart{});
    half_base_end(m);
    half_looks_end(m);
    if (g_half_whole) {
        if (p.fn == kLinePart) g_line_next.push_back({p.object, m.read32(p.object + 24u), {half_f(m, p.object + 40u), half_f(m, p.object + 44u), half_f(m, p.object + 48u)}});
        return;
    }
    if (p.fn == 0x0c0a2e98u || p.fn == kLinePart)
        for (const std::uint32_t o : {40u, 44u, 48u}) half_put(m, p.object + o, 0.5f * half_f(m, p.object + o));
    if (p.fn != 0x0c0a62dcu && p.fn != kLinePart) return;
    const std::uint32_t now = m.read32(p.object + 24u);
    if (now == p.heading) return;
    // Where a new motion begins, the game may turn the person to its direction at once, and the old pose is turned back by as much while the one goes over into the other: at the end of a quick turn by 179 degrees,
    // when Ryo sets off to the side by 48. Nobody sees that turn. Left out in the half step, a tenth of the new pose was mixed in turned round, and arms and legs stood up to 4 cm beside their way (found 2026-12-29).
    // So the whole of it belongs to the half step too. The fastest turns of the ordinary kind are 546 and 728 a step (3 and 4 degrees).
    if (p.fn == kDecisionsPart && std::abs(static_cast<int>(static_cast<std::int16_t>(now - p.heading))) > 1024 && std::find(g_change_begins.begin(), g_change_begins.end(), p.object & 0x1FFFFFFFu) != g_change_begins.end()) {
        static const bool as_before = [] { const char* e = std::getenv("DREAM_S1_HALF_LOOKS"); return e && *e == '0'; }();  // testing
        if (!as_before) return;
    }
    m.write32(p.object + 24u, half_angle(p.heading, now));
}
// ---- Hands seen from near ----
// The parts 'HNDL' and 'HNDR' (0x0c0ddefc, r4 = the object, r5 = the hand's record) work out the 71 joints of a hand from the wrist's finished matrix and leave them in the places
// of the world, and only then go on by one step. Kept from running, a hand stood where the last step had left it while the arm went half way (found 2026-12-25). In the half step
// it runs with the frame half way between the one shown last and the next (the game knows whole frames only), and with the last step's pose while one motion goes over into another.
// Record: +48 the motion, +73 and +74 going over (or not) and for how long, +928 the 71 joints' angles meanwhile, +2664 in use, +2666 the frame, +2676 which hand (< 0: none).
constexpr std::uint32_t kHandPart = 0x0c0ddefcu;
struct HandShown {
    std::uint64_t pass = ~0ull;
    std::uint32_t motion = 0, head[4] = {}, mix = 0;
    std::uint16_t frame = 0;
    std::array<std::uint32_t, 213> angles{};
};
std::unordered_map<std::uint32_t, HandShown>& hands_shown() { static std::unordered_map<std::uint32_t, HandShown> h; return h; }
std::uint64_t g_hands[3] = {};  // run half way, with the last step's pose, not run
bool hand_in_use(dream::Memory& m, std::uint32_t at) { return static_cast<std::int8_t>(m.read8(at + 2664u)) > 0 && static_cast<std::int32_t>(m.read32(at + 2676u)) >= 0; }
void half_hand_seen(dream::Memory& m, std::uint32_t at) {  // the game's own step, before the part runs
    if (!hand_in_use(m, at)) return;
    const std::uint32_t motion = m.read32(at + 48u);
    if (((motion & 0x1FFFFFFFu) >> 24) != 0x0Cu) return;
    auto& all = hands_shown();
    if (all.size() > 64) all.clear();
    HandShown& h = all[at];
    h.pass = g_pass;
    h.motion = motion;
    for (std::uint32_t i = 0; i < 4; ++i) h.head[i] = m.read32(motion + 4u * i);
    h.mix = m.read32(at + 72u);
    h.frame = m.read16(at + 2666u);
    for (std::uint32_t i = 0; i < 213; ++i) h.angles[i] = m.read32(at + 928u + 4u * i);
}
void half_hand_did(std::uint32_t at, int what);  // (testing: the check of the hands)
bool half_hand(dream::Memory& m, std::uint32_t at) {  // false: the part is not run
    if (!hand_in_use(m, at)) return true;
    const auto it = hands_shown().find(at);
    if (it == hands_shown().end() || it->second.pass != g_pass) { ++g_hands[2]; half_hand_did(at, 2); return false; }
    const HandShown& h = it->second;
    for (std::uint32_t i = 0; i < 4; ++i) if (m.read32(h.motion + 4u * i) != h.head[i]) { ++g_hands[2]; half_hand_did(at, 2); return false; }
    const auto mixing = [](std::uint32_t w) { return ((w >> 8) & 0xFFu) != 0; };
    const std::uint32_t mix = m.read32(at + 72u);
    const int last = static_cast<std::int16_t>(h.frame), next = static_cast<std::int16_t>(m.read16(at + 2666u));
    if (m.read32(at + 48u) == h.motion && !mixing(mix) && !mixing(h.mix)) {
        if (std::abs(next - last) <= 4) m.write16(at + 2666u, static_cast<std::uint16_t>(last + (next - last) / 2)); else m.write16(at + 2666u, h.frame);
        ++g_hands[0]; half_hand_did(at, 0);
        return true;
    }
    m.write32(at + 48u, h.motion);
    m.write32(at + 72u, (mix & 0x000000FFu) | (h.mix & 0xFFFFFF00u));
    m.write16(at + 2666u, h.frame);
    for (std::uint32_t i = 0; i < 213; ++i) m.write32(at + 928u + 4u * i, h.angles[i]);
    ++g_hands[1]; half_hand_did(at, 1);
    return true;
}
bool half_part_enter(std::uint32_t fn, dream::sh4::Ctx& c) {
    dream::Memory& m = g_sys->memory;
    half_part_end(m);
    if (fn == kClothPart && g_half_whole && half_cloth_on() && half_parts().has(0x0c1136bcu)) return false;
    if ((!half_parts().has(fn) && !ride_thing(c.r[4], m)) || (fn == kLinePart && !half_line(m, c.r[4], c.r[5]))) { half_piece_draw(fn, c.r[5], m); return true; }
    if (fn == kHandPart && !g_half_whole && !half_hand(m, c.r[5])) { half_piece_draw(fn, c.r[5], m); return true; }
    if (!g_half_whole || fn == kLinePart) g_half_part = {fn, c.r[4], m.read32(c.r[4] + 24u)};
    if (fn == kDecisionsPart) half_looks_enter(m, c.r[4]);
    if (fn == 0x0c0a2e98u) half_walls(m, c.r[4], c.r[5]);
    if (fn == 0x0c1136bcu) half_points(m, c.r[5] + 20u);
    if (g_half_whole) return false;
    if (fn == 0x0c1136bcu) half_base(m, c.r[4]);
    if (fn == 0x0c1136bcu) half_change_last(m, c.r[5] + 20u);
    return false;
}

void half_no(const char* why, std::uint32_t where = 0) {
    char text[160];
    if (where) std::snprintf(text, sizeof text, "%s (%08x)", why, where);
    else std::snprintf(text, sizeof text, "%s", why);
    if (const auto& hc = dream::host::host_controls(); hc.note) hc.note(std::string("no extra picture after this one: ") + text);
    static std::FILE* const list = [] { const char* e = std::getenv("DREAM_S1_HALF_NO"); return e && *e ? std::fopen(e, "wb") : nullptr; }();  // testing: every one of them, not only the first of its kind
    if (list) std::fprintf(list, "%llu %s\n", g_vblank, text);
    for (auto& w : g_hs.no) if (w.first == text) { ++w.second; return; }
    if (g_hs.no.size() >= 64) return;
    g_hs.no.push_back({text, 1});
    std::fprintf(stderr, "shenmue1: half step: vblank %llu: no in-between picture: %s\n", g_vblank, text);
}

// Testing, DREAM_S1_HALF_LOG=FILE: where everyone stands. One line for each object of the people's task (its record, place,
// angles, motion number, motion time) and one for the camera (eye, target, yaw), at the end of each step ("N") and of each half step ("H").
void half_log(char kind, dream::Memory& m) {
    static std::FILE* f = [] { const char* e = std::getenv("DREAM_S1_HALF_LOG"); return e ? std::fopen(e, "wb") : nullptr; }();
    if (!f) return;
    const auto w = [&](std::uint32_t a) { return m.read32(a | 0x80000000u); };
    const std::uint32_t ryo = w(0x0C2038B0u) & 0x1FFFFFFFu;
    // The view: the one the step was drawn with (a script may have moved the words since).
    std::uint32_t view[7] = {};
    for (std::uint32_t i = 0; i < 7; ++i) view[i] = w(0x0C2036C0u + 4u * i);
    if (kind == 'N' ? g_view_shown.pass == g_pass : g_view_half_at == g_vblank) {
        const HalfView& v = kind == 'N' ? g_view_shown.view : g_view_half;
        std::memcpy(view, v.eye, 12);
        std::memcpy(view + 3, v.target, 12);
        view[6] = v.angle[5];
    }
    std::fprintf(f, "%c %llu %u C %08x %08x %08x %08x %08x %08x %08x\n", kind, g_vblank, w(0x0C20DF48u), view[0], view[1], view[2], view[3], view[4],
                 view[5], view[6]);
    std::uint32_t rec = 0x0C1F4000u;
    for (int n = 0; n < 300; ++n) {
        if ((w(rec) & 0x1FFFFFFFu) == 0x0c0aaa50u) {
            const std::uint32_t o = w(rec + 60u) & 0x1FFFFFFFu;
            if ((o >> 24) == 0x0Cu) {
                std::uint32_t motion = 0, time = 0;  // the movement part's record
                for (std::uint32_t p = w(o + 152u) & 0x1FFFFFFFu, k = 0; (p >> 24) == 0x0Cu && k < 40; p = w(p + 12u) & 0x1FFFFFFFu, ++k)
                    if ((w(p + 20u) & 0x1FFFFFFFu) == 0x0c1136bcu) {
                        const std::uint32_t r = p + 32u + 20u;
                        motion = w(r + 4u); time = w(r + 240u);
                        break;
                    }
                std::fprintf(f, "%c %llu %u %s %08x %08x %08x %08x %08x %08x %08x %08x %08x\n", kind, g_vblank, w(0x0C20DF48u), o == ryo ? "R" : "P", o,
                             w(o + 8u), w(o + 12u), w(o + 16u), w(o + 20u), w(o + 24u), w(o + 28u), motion, time);
            }
        }
        const std::uint32_t next = w(rec + 12u) & 0x1FFFFFFFu;
        if (next == 0x0C1F4000u || next == rec || (next >> 24) != 0x0Cu) break;
        rec = next;
    }
}

// Testing, DREAM_S1_HALF_PEOPLE=FILE: every joint of every person in the runs on the side, held against the game's own two steps around them. A person's
// movement part (0c1136bc) leaves 37 finished joint matrices, in the places of the world, at *(record + 176).
//   W vblank ...  the look ahead worked a person out otherwise than the game's own step then did: a joint more than 1 cm or 2 degrees off
//   H vblank ...  the half step put a joint beside the way between the two steps: more than 1 cm or 2 degrees, and more than a quarter of the way
//   # vblank ...  sums so far: joints compared and how many of them were off, and of the joints that moved 5 mm or more in a step, how many the half
//                 step had about half way (0.25-0.75), still at the old place (below 0.1), already at the new one (above 0.9), elsewhere
struct HalfPerson { std::uint32_t object = 0, record = 0, motion = 0, way = 0; float j[37][12] = {}; bool good[37] = {}; };
struct HalfPeople {
    std::FILE* f = nullptr;
    bool asked = false, shown = false;
    std::vector<HalfPerson> last, half, whole, now;
    unsigned long long last_at = ~0ull, half_at = ~0ull, whole_at = ~0ull, waits = 0, unseen = 0;
    unsigned long long w_joints = 0, w_off = 0, w_people = 0, w_bad = 0, h_joints = 0, h_off = 0, h_people = 0, h_bad = 0, moved = 0, mid = 0, still = 0, early = 0, next_sum = 2000;
};
HalfPeople g_half_people;

void half_people_read(dream::Memory& m, std::vector<HalfPerson>& out) {
    out.clear();
    const auto w = [&](std::uint32_t a) { return m.read32(a | 0x80000000u); };
    std::uint32_t rec = 0x0C1F4000u;
    for (int n = 0; n < 300; ++n) {
        const std::uint32_t o = (w(rec) & 0x1FFFFFFFu) == 0x0c0aaa50u ? w(rec + 60u) & 0x1FFFFFFFu : 0u;
        if ((o >> 24) == 0x0Cu)
            for (std::uint32_t p = w(o + 152u) & 0x1FFFFFFFu, k = 0; (p >> 24) == 0x0Cu && k < 40; p = w(p + 12u) & 0x1FFFFFFFu, ++k) {
                if ((w(p + 20u) & 0x1FFFFFFFu) != 0x0c1136bcu) continue;
                const std::uint32_t r = p + 52u, at = w(r + 176u) & 0x1FFFFFFFu;
                if ((at >> 24) != 0x0Cu || at + 37u * 64u > 0x0D000000u) break;
                HalfPerson q;
                q.object = o; q.record = r; q.motion = w(r + 104u); q.way = w(r + 88u);
                for (std::uint32_t i = 0; i < 37; ++i) {
                    bool good = true;
                    for (std::uint32_t row = 0; row < 4; ++row) {
                        float v[3];
                        for (std::uint32_t x = 0; x < 3; ++x) v[x] = q.j[i][3 * row + x] = std::bit_cast<float>(w(at + 64u * i + 16u * row + 4u * x));
                        const float l = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
                        good = good && std::isfinite(l) && (row == 3 || (l > 0.25f && l < 4.0f));
                    }
                    q.good[i] = good;
                }
                out.push_back(q);
                break;
            }
        const std::uint32_t next = w(rec + 12u) & 0x1FFFFFFFu;
        if (next == 0x0C1F4000u || next == rec || (next >> 24) != 0x0Cu) break;
        rec = next;
    }
}
double half_people_far(const float* a, const float* b) { return std::sqrt(double(a[9] - b[9]) * (a[9] - b[9]) + double(a[10] - b[10]) * (a[10] - b[10]) + double(a[11] - b[11]) * (a[11] - b[11])); }
double half_people_turn(const float* a, const float* b) {
    double tr = 0;
    for (int r = 0; r < 3; ++r) {
        double ab = 0, aa = 0, bb = 0;
        for (int x = 0; x < 3; ++x) { ab += double(a[3 * r + x]) * b[3 * r + x]; aa += double(a[3 * r + x]) * a[3 * r + x]; bb += double(b[3 * r + x]) * b[3 * r + x]; }
        tr += ab / std::sqrt(aa * bb);
    }
    return std::acos(std::clamp((tr - 1.0) / 2.0, -1.0, 1.0)) * 57.29577951308232;
}
const HalfPerson* half_person(const std::vector<HalfPerson>& v, const HalfPerson& q) {
    for (const HalfPerson& x : v) if (x.object == q.object && x.record == q.record) return &x;
    return nullptr;
}
// How far a joint of the half step lies beside the way between two steps: metres, and degrees more than the way itself turns.
struct HalfBeside { double place, way, more, turn, along; };
HalfBeside half_beside(const float* B, const float* H, const float* N) {
    HalfBeside o{};
    o.way = half_people_far(B, N);
    if (o.way > 1e-6) for (int x = 9; x < 12; ++x) o.along += double(H[x] - B[x]) * (N[x] - B[x]) / (o.way * o.way);
    const double on = std::clamp(o.along, 0.0, 1.0);
    for (int x = 9; x < 12; ++x) { const double e = H[x] - (B[x] + on * (N[x] - B[x])); o.place += e * e; }
    o.place = std::sqrt(o.place);
    o.turn = half_people_turn(B, N);
    o.more = half_people_turn(B, H) + half_people_turn(H, N) - o.turn;
    return o;
}
// After the look ahead: whoever has a joint more than 4 cm or 20 degrees beside the way, and by more than half of the way itself, stays as the last step
// showed them this time (a motion that a script begins, one that is blended in at another weight). A foot's own arc in running is less than that.
// The same when the chest (joint 19) or the head (22) turns by more than 90 degrees in one step: that is a new pose and no movement, and nothing stands
// half way to it. Only these two are asked: the matrices of joints 18 and 21 before them change between two ways of writing the same place in the
// game's own steps (93 and 157 to 171 degrees while the person stands still and joints 19 and 22 do not turn at all), and those of a toe or an upper arm do too.
// For the same reason a joint that no piece of the model is drawn with counts by its place alone (about half of the 37 are only there to hang others on): nobody sees how it is turned.
std::uint64_t half_drawn_joints(dream::Memory& m, std::uint32_t object, std::uint32_t record) {  // one bit for each of the 37 (the model's tree: object + 64; a node: +4 its shape, +44 below, +48 beside, +56 its matrix)
    const auto w = [&](std::uint32_t a) { return m.read32(a | 0x80000000u); };
    const std::uint32_t at = w(record + 176u) & 0x1FFFFFFFu;
    std::uint64_t drawn = 0;
    std::uint32_t open[64];
    int left = 0, seen = 0;
    open[left++] = w(object + 64u) & 0x1FFFFFFFu;
    while (left > 0 && ++seen <= 512) {
        const std::uint32_t node = open[--left];
        if ((node >> 24) != 0x0Cu) continue;
        const std::uint32_t mat = w(node + 56u) & 0x1FFFFFFFu;
        if (w(node + 4u) && mat >= at && mat < at + 37u * 64u) drawn |= 1ull << ((mat - at) / 64u);
        if (left + 2 > 64) return ~0ull;
        open[left++] = w(node + 48u) & 0x1FFFFFFFu;
        open[left++] = w(node + 44u) & 0x1FFFFFFFu;
    }
    for (std::uint32_t p = w(object + 152u) & 0x1FFFFFFFu, k = 0; (p >> 24) == 0x0Cu && k < 60; p = w(p + 12u) & 0x1FFFFFFFu, ++k)
        if ((w(p + 20u) & 0x1FFFFFFFu) == kHandPart && hand_in_use(m, (p + 32u) | 0x80000000u)) drawn |= 1ull << 12 | 1ull << 18;  // the fine hands sit on the wrists
    return drawn;
}
int half_people_wait(dream::Memory& m) {
    static const int way = [] { const char* e = std::getenv("DREAM_S1_HALF_DRAWN"); return !e ? -1 : *e == '0' ? 1 : 0; }();  // testing: 0: every joint by its turn too, as it was up to h212
    const bool old = way < 0 ? !g_half_blows : way != 0;
    HalfPeople& g = g_half_people;
    if (g.last_at != g_vblank || g.half_at != g_vblank || g.whole_at != g_vblank) return 0;
    int n = 0;
    for (const HalfPerson& w : g.whole) {
        const HalfPerson *h = half_person(g.half, w), *b = half_person(g.last, w);
        if (!h || !b) continue;
        std::uint64_t drawn = old ? ~0ull : 0ull;  // 0: not looked up yet
        for (int i = 0; i < 37; ++i) {
            if (!w.good[i] || !h->good[i] || !b->good[i]) continue;
            const HalfBeside o = half_beside(b->j[i], h->j[i], w.j[i]);
            const bool place = o.place > 0.04 && o.place > 0.5 * o.way, turn = (o.more > 20.0 && o.more > 0.5 * o.turn) || ((i == 19 || i == 22) && o.turn > 90.0);
            if (!place && !turn) continue;
            if (!drawn) drawn = half_drawn_joints(m, w.object, w.record);
            if (!place && !(drawn >> i & 1ull)) { ++g.unseen; continue; }
            if (!half_wait(w.object)) return n;
            ++g.waits;
            if (g.f || g.waits <= 200)
                std::fprintf(g.f ? g.f : stderr, "%s %llu %08x %08x waits: joint %d is %.1f cm beside a way of %.1f, %.1f degrees beside %.1f; motion %08x -> %08x\n", g.f ? "P" : "shenmue1: half step: vblank", g_vblank, w.object, w.record, i,
                             o.place * 100, o.way * 100, o.more, o.turn, b->motion, w.motion);
            if (g.f)
                for (int k = 0; k < 37; ++k) {
                    const HalfBeside q = half_beside(b->j[k], h->j[k], w.j[k]);
                    std::fprintf(g.f, "Q %llu %08x %d place %.1f of %.1f along %.2f turn %.1f %.1f of %.1f\n", g_vblank, w.object, k, q.place * 100, q.way * 100, q.along, half_people_turn(b->j[k], h->j[k]), half_people_turn(h->j[k], w.j[k]), q.turn);
                }
            ++n;
            break;
        }
    }
    return n;
}
// ---- Small things ----
// The comparison of the pictures (half_between) goes by share of the screen: what is wrong on less than kHalfWrongMost of it passes. So a finger could stand turned round for one picture and nothing noticed it (up to
// h210, whenever a hand came to a new shape; found 2026-12-27 through somebody who looked). So the pieces of everybody's model are looked at one by one too, wherever they are and however small: every node of the model's
// tree (object + 64) that has a shape, by its three angles (+8) and its place (+32) as seen from the node it hangs on, and the 71 joints of a fine hand as seen from the wrist; in the last step, the half step and the look
// ahead. The body's 37 joints are looked at in the places of the world (half_people_wait), what hangs by physics is put half way from its matrices (hang_half).
// Whoever has a piece turned by more than 45 degrees beside its way, or 4 cm (a finger's joint: 2.5 cm), and by more than half of the way itself, stays as the last step showed them this time.
//   DREAM_S1_HALF_SMALL=FILE (testing): K vblank object node which | beside by degrees, of a way of | by cm, of a way of | shown or not   every piece that stood more than 10 degrees or 1 cm and more than a quarter of the
//     way beside the way between the game's own two steps, as the next one then was; # sums. DREAM_S1_HALF_SMALL_WAIT=0: nobody waits for it.
struct HalfNode { std::uint32_t object = 0, node = 0; std::uint16_t turn[3] = {}; bool finger = false; float at[3] = {}; };
struct HalfSmall {
    std::FILE* f = nullptr;
    bool asked = false, waits_on = true, shown = false;
    std::vector<HalfNode> last, half, whole, now;
    unsigned long long last_at = ~0ull, half_at = ~0ull, whole_at = ~0ull, steps = 0, nodes = 0, moved = 0, waits = 0, off10 = 0, off45 = 0, shown45 = 0, next_sum = 2000;
    double us = 0, us_max = 0, us_now = 0;
};
HalfSmall g_half_small;
void half_small_read(dream::Memory& m, std::vector<HalfNode>& out) {
    out.clear();
    const auto w = [&](std::uint32_t a) { return m.read32(a | 0x80000000u); };
    const auto f = [&](std::uint32_t a) { return std::bit_cast<float>(w(a)); };
    std::uint32_t rec = 0x0C1F4000u;
    for (int n = 0; n < 300; ++n) {
        const std::uint32_t o = (w(rec) & 0x1FFFFFFFu) == 0x0c0aaa50u ? w(rec + 60u) & 0x1FFFFFFFu : 0u;
        if ((o >> 24) == 0x0Cu) {
            std::uint32_t open[64];
            int left = 0, seen = 0;
            open[left++] = w(o + 64u) & 0x1FFFFFFFu;
            while (left > 0 && ++seen <= 512) {
                const std::uint32_t node = open[--left];
                if ((node >> 24) != 0x0Cu) continue;
                if (w(node + 4u)) {
                    HalfNode q;
                    q.object = o; q.node = node;
                    for (std::uint32_t i = 0; i < 3; ++i) { q.turn[i] = static_cast<std::uint16_t>(w(node + 8u + 4u * i)); q.at[i] = f(node + 32u + 4u * i); }
                    out.push_back(q);
                }
                if (left + 2 > 64) break;
                open[left++] = w(node + 48u) & 0x1FFFFFFFu;
                open[left++] = w(node + 44u) & 0x1FFFFFFFu;
            }
            for (std::uint32_t p = w(o + 152u) & 0x1FFFFFFFu, k = 0; (p >> 24) == 0x0Cu && k < 60; p = w(p + 12u) & 0x1FFFFFFFu, ++k) {
                if ((w(p + 20u) & 0x1FFFFFFFu) != kHandPart || !hand_in_use(m, (p + 32u) | 0x80000000u)) continue;
                const std::uint32_t joints = p + 32u + 1780u;
                const float wrist[3] = {f(joints), f(joints + 4u), f(joints + 8u)};
                for (std::uint32_t i = 1; i < 71; ++i) {
                    HalfNode q;
                    q.object = o; q.node = joints + 12u * i; q.finger = true;
                    for (std::uint32_t x = 0; x < 3; ++x) q.at[x] = f(q.node + 4u * x) - wrist[x];
                    out.push_back(q);
                }
            }
        }
        const std::uint32_t next = w(rec + 12u) & 0x1FFFFFFFu;
        if (next == 0x0C1F4000u || next == rec || (next >> 24) != 0x0Cu) break;
        rec = next;
    }
}
struct HalfSmallOff { double turn = 0, turn_way = 0, place = 0, way = 0; bool moves = false; };
HalfSmallOff half_small_off(const HalfNode& b, const HalfNode& h, const HalfNode& n) {
    HalfSmallOff o;
    int sum = 0;
    double d2 = 0, bh = 0;
    for (int i = 0; i < 3; ++i) {
        sum += std::abs(static_cast<std::int16_t>(h.turn[i] - b.turn[i])) + std::abs(static_cast<std::int16_t>(n.turn[i] - h.turn[i]));
        d2 += double(n.at[i] - b.at[i]) * (n.at[i] - b.at[i]);
        bh += double(h.at[i] - b.at[i]) * (h.at[i] - b.at[i]);
    }
    o.moves = sum > 36 || d2 > 1e-8 || bh > 1e-8;
    if (sum > 1820) {  // ten degrees in all: a sum of its three angles is never less than the turn itself
        const auto turn = [](const HalfNode& x) { const std::uint32_t a[3] = {x.turn[0], x.turn[1], x.turn[2]}; return turn_of(a); };
        const auto far_ = [](const HalfTurn& x, const HalfTurn& y) { double w[3]; turn_way(x, y, w); return std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]) * 57.29577951308232; };
        const HalfTurn B = turn(b), H = turn(h), N = turn(n);
        o.turn_way = far_(B, N);
        o.turn = far_(B, H) + far_(H, N) - o.turn_way;
    }
    if (d2 > 1e-8 || bh > 1e-8) {
        double along = 0;
        if (d2 > 1e-12) for (int i = 0; i < 3; ++i) along += double(h.at[i] - b.at[i]) * (n.at[i] - b.at[i]) / d2;
        along = std::clamp(along, 0.0, 1.0);
        for (int i = 0; i < 3; ++i) { const double e = h.at[i] - (b.at[i] + along * (n.at[i] - b.at[i])); o.place += e * e; }
        o.place = std::sqrt(o.place);
        o.way = std::sqrt(d2);
    }
    return o;
}
const HalfNode* half_small_same(const std::vector<HalfNode>& v, std::size_t i, const HalfNode& q) {  // the same piece in another reading: mostly at the same place in the list
    if (i < v.size() && v[i].node == q.node && v[i].object == q.object) return &v[i];
    for (const HalfNode& x : v) if (x.node == q.node && x.object == q.object) return &x;
    return nullptr;
}
int half_small_wait() {
    HalfSmall& g = g_half_small;
    if (g.last_at != g_vblank || g.half_at != g_vblank || g.whole_at != g_vblank) return 0;
    const auto t0 = std::chrono::steady_clock::now();
    int n = 0;
    for (std::size_t i = 0; i < g.whole.size(); ++i) {
        const HalfNode& w = g.whole[i];
        const HalfNode *h = half_small_same(g.half, i, w), *b = half_small_same(g.last, i, w);
        if (!h || !b) continue;
        const HalfSmallOff o = half_small_off(*b, *h, w);
        if (!(o.turn > 45.0 && o.turn > 0.5 * o.turn_way) && !(o.place > (w.finger ? 0.025 : 0.04) && o.place > 0.5 * o.way)) continue;
        if (std::find(g_half_waiting.begin(), g_half_waiting.end(), w.object) != g_half_waiting.end()) continue;
        if (!g.waits_on || !half_wait(w.object)) break;
        ++g.waits;
        ++n;
        if (g_half_people.f || g.waits <= 200)
            std::fprintf(g_half_people.f ? g_half_people.f : stderr, "%s %llu %08x waits: a small piece (%s %08x, number %d) is %.1f degrees beside a way of %.1f, %.1f cm beside %.1f\n", g_half_people.f ? "p" : "shenmue1: half step: vblank", g_vblank, w.object,
                         w.finger ? "a finger's joint" : "node", w.node, w.finger ? 0 : static_cast<int>(static_cast<std::int16_t>(g_sys->memory.read16(w.node | 0x80000000u))), o.turn, o.turn_way, o.place * 100, o.way * 100);
    }
    g.us_now += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    return n;
}
// kind N: the game's own step has ended; H, W: the run on the side is about to be put back.
void half_small(char kind, dream::Memory& m) {
    HalfSmall& g = g_half_small;
    if (!g.asked) {
        g.asked = true;
        if (const char* e = std::getenv("DREAM_S1_HALF_SMALL"); e && *e) g.f = std::fopen(e, "wb");
    }
    static const int wait_way = [] { const char* e = std::getenv("DREAM_S1_HALF_SMALL_WAIT"); return !e ? -1 : *e == '0' ? 0 : 1; }();
    g.waits_on = wait_way < 0 ? g_half_blows : wait_way != 0;
    const auto t0 = std::chrono::steady_clock::now();
    const auto time = [&] { return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count(); };
    if (kind != 'N') { half_small_read(m, kind == 'H' ? g.half : g.whole); (kind == 'H' ? g.half_at : g.whole_at) = g_vblank; g.us_now += time(); return; }
    g.us += g.us_now;
    g.us_max = std::max(g.us_max, g.us_now);
    ++g.steps;
    half_small_read(m, g.now);
    g.us_now = time();
    g.nodes += g.now.size();
    if (g.f && g.last_at != ~0ull && g.half_at == g.last_at)
        for (std::size_t i = 0; i < g.now.size(); ++i) {
            const HalfNode& q = g.now[i];
            const HalfNode *h = half_small_same(g.half, i, q), *b = half_small_same(g.last, i, q);
            if (!h || !b) continue;
            const HalfSmallOff o = half_small_off(*b, *h, q);
            g.moved += o.moves;
            if (!(o.turn > 10.0 && o.turn > 0.25 * o.turn_way) && !(o.place > 0.01 && o.place > 0.25 * o.way)) continue;
            ++g.off10;
            if (o.turn > 45.0 || o.place > (q.finger ? 0.025 : 0.04)) { ++g.off45; g.shown45 += g.shown; }
            std::fprintf(g.f, "K %llu %08x %08x %d | %.1f %.1f | %.1f %.1f | %s\n", g.last_at, q.object, q.node, q.finger ? 0 : static_cast<int>(static_cast<std::int16_t>(m.read16(q.node | 0x80000000u))), o.turn, o.turn_way, o.place * 100, o.way * 100, g.shown ? "shown" : "not shown");
        }
    g.last.swap(g.now);
    g.last_at = g_vblank;
    g.shown = false;
    if (g.f && g_vblank >= g.next_sum) {
        g.next_sum = g_vblank + 2000;
        std::fprintf(g.f, "# %llu small things: %llu steps, %.0f pieces in each, %llu that moved, beside the way by more than 10 degrees or 1 cm %llu, by more than 45 degrees or 4 cm %llu (%llu of them shown); people who waited for one %llu; %.0f us a step (longest %.0f)\n", g_vblank, g.steps,
                     static_cast<double>(g.nodes) / static_cast<double>(g.steps), g.moved, g.off10, g.off45, g.shown45, g.waits, g.us / static_cast<double>(g.steps), g.us_max);
        std::fflush(g.f);
    }
}
void half_small_report() {
    const HalfSmall& g = g_half_small;
    if (g.steps) std::fprintf(stderr, "shenmue1: half steps, vblank %llu: small things: %.0f pieces looked at in each step, %.0f us (longest %.0f); people who waited for one: %llu\n", g_vblank, static_cast<double>(g.nodes) / static_cast<double>(g.steps), g.us / static_cast<double>(g.steps), g.us_max, g.waits);
}
// Testing, DREAM_S1_HALF_HANDS=FILE: the fine hands (parts HNDL and HNDR) as they are drawn. The skin's points as seen from the wrist (record + 62: how many, *(record + 68): 24 bytes each) are the
// hand's shape; the 71 joints in the places of the world (record + 1780) are shape and place together. One line a hand and step (own step at vblank V, the half step after it, the next own step), all in mm:
//   F V object record kind points | motion frame, the next step's | going over: flag and vblanks left, the next step's | what the half step did (0 half way, 1 the last step's pose, 2 not run, -1 nothing)
//     | shape: its largest way from step to step, the half step's largest distance from the middle, from the last step, from the next | the wrist (joint 0): way, part of the way, beside
//     | all 71 joints: the largest way, the largest distance from the middle, at which joint | the look-ahead against the real next: shape, joints | shown or not
struct HalfHandAt { std::uint32_t object = 0, at = 0, kind = 0, motion = 0, mix = 0, frame = 0; std::vector<std::array<float, 3>> skin; std::array<std::array<float, 3>, 71> joint{}; };
struct HalfHands {
    std::FILE* f = nullptr;
    bool asked = false, shown = false;
    std::vector<HalfHandAt> last, half, whole, now;
    unsigned long long last_at = ~0ull, half_at = ~0ull, whole_at = ~0ull;
    std::unordered_map<std::uint32_t, int> did;
};
HalfHands g_half_hands;
void half_hand_did(std::uint32_t at, int what) { if (g_half_hands.f) g_half_hands.did[at & 0x1FFFFFFFu] = what; }
void half_hands_read(dream::Memory& m, std::vector<HalfHandAt>& out) {
    out.clear();
    const auto w = [&](std::uint32_t a) { return m.read32(a | 0x80000000u); };
    const auto f = [&](std::uint32_t a) { return std::bit_cast<float>(w(a)); };
    std::uint32_t rec = 0x0C1F4000u;
    for (int n = 0; n < 300; ++n) {
        const std::uint32_t o = (w(rec) & 0x1FFFFFFFu) == 0x0c0aaa50u ? w(rec + 60u) & 0x1FFFFFFFu : 0u;
        if ((o >> 24) == 0x0Cu)
            for (std::uint32_t p = w(o + 152u) & 0x1FFFFFFFu, k = 0; (p >> 24) == 0x0Cu && k < 60; p = w(p + 12u) & 0x1FFFFFFFu, ++k) {
                if ((w(p + 20u) & 0x1FFFFFFFu) != kHandPart) continue;
                const std::uint32_t at = p + 32u, points = m.read16((at + 62u) | 0x80000000u), skin = w(at + 68u) & 0x1FFFFFFFu;
                if (!hand_in_use(m, at | 0x80000000u)) continue;
                HalfHandAt q;
                q.object = o; q.at = at; q.kind = m.read8((at + 72u) | 0x80000000u); q.motion = w(at + 48u); q.mix = w(at + 72u); q.frame = m.read16((at + 2666u) | 0x80000000u);
                if ((skin >> 24) == 0x0Cu && points < 4000u)
                    for (std::uint32_t i = 0; i < points; ++i) q.skin.push_back({f(skin + 24u * i), f(skin + 24u * i + 4u), f(skin + 24u * i + 8u)});
                for (std::uint32_t i = 0; i < 71; ++i) q.joint[i] = {f(at + 1780u + 12u * i), f(at + 1784u + 12u * i), f(at + 1788u + 12u * i)};
                out.push_back(std::move(q));
            }
        const std::uint32_t next = w(rec + 12u) & 0x1FFFFFFFu;
        if (next == 0x0C1F4000u || next == rec || (next >> 24) != 0x0Cu) break;
        rec = next;
    }
}
// The simple hands beside them (part MHND: two records of ten finger angles): what stands in the model's nodes is what is drawn. One line for each hand that moves, or whose half step does not stand still with it:
//   S V object side shape | steps left, the next step's | the largest way of an angle in this step and which, the half step's largest distance from the middle of its way and which, in degrees | all ten: way:distance | shown or not
//   X V record fingers    this step a hand arrives at its shape, and half of the 32-bit difference would have turned these fingers (one bit each) round
struct HalfSimpleHand { std::uint32_t object = 0, side = 0, shape = 0, left = 0; std::array<std::uint16_t, 10> a{}; };
struct HalfSimple { std::vector<HalfSimpleHand> last, half, now; unsigned long long last_at = ~0ull, half_at = ~0ull, hands = 0, moved = 0, middle = 0, off5 = 0, off45 = 0, shown45 = 0, next_sum = 2000; };
HalfSimple g_half_simple;
void half_hand_arrives(std::uint32_t record, unsigned fingers) { if (g_half_hands.f) std::fprintf(g_half_hands.f, "X %llu %08x %03x\n", g_vblank, record & 0x1FFFFFFFu, fingers); }
std::uint32_t half_simple_node(dream::Memory& m, std::uint32_t node, int id, int depth = 0) {  // as fn_0c0924a0 looks for it: +0 its number, +44 the first below it, +48 the next beside it
    for (int n = 0; (node & 0x1F000000u) == 0x0C000000u && n < 256 && depth < 64; ++n) {
        if (static_cast<std::int16_t>(m.read16(node | 0x80000000u)) == id) return node | 0x80000000u;
        if (const std::uint32_t below = half_simple_node(m, m.read32((node + 44u) | 0x80000000u), id, depth + 1)) return below;
        node = m.read32((node + 48u) | 0x80000000u);
    }
    return 0;
}
void half_simple_read(dream::Memory& m, std::vector<HalfSimpleHand>& out) {
    out.clear();
    const auto w = [&](std::uint32_t a) { return m.read32(a | 0x80000000u); };
    std::uint32_t rec = 0x0C1F4000u;
    for (int n = 0; n < 300; ++n) {
        const std::uint32_t o = (w(rec) & 0x1FFFFFFFu) == 0x0c0aaa50u ? w(rec + 60u) & 0x1FFFFFFFu : 0u;
        if ((o >> 24) == 0x0Cu)
            for (std::uint32_t p = w(o + 152u) & 0x1FFFFFFFu, k = 0; (p >> 24) == 0x0Cu && k < 60; p = w(p + 12u) & 0x1FFFFFFFu, ++k) {
                if ((w(p + 20u) & 0x1FFFFFFFu) != 0x0c0d9492u) continue;
                for (std::uint32_t side = 0; side < 2; ++side) {
                    static const int kRoot[2] = {-65, -66}, kNode[2][5] = {{25, 28, 29, 31, 32}, {40, 43, 44, 46, 47}};
                    const std::uint32_t root = half_simple_node(m, w(o + 64u), kRoot[side]), record = p + 32u + 136u * side;
                    if (!root) continue;
                    HalfSimpleHand q;
                    q.object = o; q.side = side; q.shape = w(record + 8u); q.left = w(record) ? w(record + 12u) : 0xFFFFu;
                    std::size_t to = 0;
                    const auto take = [&](std::uint32_t node, std::uint32_t at) { q.a[to++] = node ? m.read16(node + at) : std::uint16_t{0}; };
                    std::uint32_t at[5];
                    for (int i = 0; i < 5; ++i) at[i] = half_simple_node(m, m.read32(root + 44u), kNode[side][i]);
                    take(root, 8u); take(root, 12u); take(root, 16u); take(at[0], 16u); take(at[1], 12u); take(at[1], 16u); take(at[2], 12u); take(at[3], 12u); take(at[3], 16u); take(at[4], 12u);
                    out.push_back(q);
                }
            }
        const std::uint32_t next = w(rec + 12u) & 0x1FFFFFFFu;
        if (next == 0x0C1F4000u || next == rec || (next >> 24) != 0x0Cu) break;
        rec = next;
    }
}
void half_simple(char kind, dream::Memory& m, std::FILE* f, bool shown) {
    HalfSimple& g = g_half_simple;
    if (kind == 'W') return;
    if (kind == 'H') { half_simple_read(m, g.half); g.half_at = g_vblank; return; }
    half_simple_read(m, g.now);
    const auto find = [](const std::vector<HalfSimpleHand>& v, const HalfSimpleHand& q) -> const HalfSimpleHand* { for (const HalfSimpleHand& x : v) if (x.object == q.object && x.side == q.side) return &x; return nullptr; };
    if (g.last_at != ~0ull && g.half_at == g.last_at)
        for (const HalfSimpleHand& n : g.now) {
            const HalfSimpleHand *b = find(g.last, n), *h = find(g.half, n);
            if (!b || !h) continue;
            ++g.hands;
            double way = 0, off = 0, ways[10], offs[10];
            int way_at = 0, off_at = 0;
            for (int i = 0; i < 10; ++i) {
                const int d = static_cast<std::int16_t>(n.a[i] - b->a[i]), e = static_cast<std::int16_t>(h->a[i] - b->a[i]);
                ways[i] = d * 360.0 / 65536.0;
                offs[i] = static_cast<std::int16_t>(e - d / 2) * 360.0 / 65536.0;
                if (std::fabs(ways[i]) > way) way = std::fabs(ways[i]), way_at = i;
                if (std::fabs(offs[i]) > off) off = std::fabs(offs[i]), off_at = i;
            }
            if (way < 0.02 && off < 0.02) continue;
            ++g.moved;
            if (off < 0.1) ++g.middle;
            if (off > 5) ++g.off5;
            if (off > 45) { ++g.off45; if (shown) ++g.shown45; }
            std::fprintf(f, "S %llu %08x %c %u | %d %d | %.2f %d %.2f %d |", g.last_at, n.object, n.side ? 'R' : 'L', n.shape, static_cast<std::int16_t>(b->left), static_cast<std::int16_t>(n.left), way, way_at, off, off_at);
            for (int i = 0; i < 10; ++i) std::fprintf(f, " %.1f:%.1f", ways[i], offs[i]);
            std::fprintf(f, " | %s\n", shown ? "shown" : "not shown");
        }
    g.last.swap(g.now);
    g.last_at = g_vblank;
    if (g_vblank >= g.next_sum) {
        g.next_sum = g_vblank + 2000;
        std::fprintf(f, "# %llu simple hands: %llu looked at, %llu of them move, %llu half way, off by more than 5 degrees %llu, by more than 45 %llu (%llu of them shown) | arrivals in the half step %llu, with a finger turned round as it was up to h210 %llu\n",
                     g_vblank, g.hands, g.moved, g.middle, g.off5, g.off45, g.shown45, static_cast<unsigned long long>(g_finger_steps[0]), static_cast<unsigned long long>(g_finger_steps[1]));
        std::fflush(f);
    }
}
double half_hands_off(const std::array<float, 3>& a, const std::array<float, 3>& b) { return 1000.0 * std::sqrt(double(a[0] - b[0]) * (a[0] - b[0]) + double(a[1] - b[1]) * (a[1] - b[1]) + double(a[2] - b[2]) * (a[2] - b[2])); }
std::array<float, 3> half_hands_middle(const std::array<float, 3>& a, const std::array<float, 3>& b) { return {0.5f * (a[0] + b[0]), 0.5f * (a[1] + b[1]), 0.5f * (a[2] + b[2])}; }
void half_hands(char kind, dream::Memory& m) {
    HalfHands& g = g_half_hands;
    if (!g.asked) { g.asked = true; if (const char* e = std::getenv("DREAM_S1_HALF_HANDS"); e && *e) g.f = std::fopen(e, "wb"); }
    if (!g.f) return;
    half_simple(kind, m, g.f, g.shown);
    if (kind != 'N') { half_hands_read(m, kind == 'H' ? g.half : g.whole); (kind == 'H' ? g.half_at : g.whole_at) = g_vblank; return; }
    half_hands_read(m, g.now);
    const auto find = [](const std::vector<HalfHandAt>& v, const HalfHandAt& q) -> const HalfHandAt* { for (const HalfHandAt& x : v) if (x.object == q.object && x.at == q.at && x.skin.size() == q.skin.size()) return &x; return nullptr; };
    for (const HalfHandAt& n : g.now) {
        const HalfHandAt *b = g.last_at != ~0ull ? find(g.last, n) : nullptr, *h = g.last_at != ~0ull && g.half_at == g.last_at ? find(g.half, n) : nullptr, *w = g.last_at != ~0ull && g.whole_at == g.last_at ? find(g.whole, n) : nullptr;
        const auto d = g.did.find(n.at);
        const auto sign16 = [](std::uint32_t v) { return static_cast<int>(static_cast<std::int16_t>(v)); };
        std::fprintf(g.f, "F %llu %08x %08x %u %zu | %08x %d %08x %d | %u %d %u %d | %d", g.last_at, n.object, n.at, n.kind, n.skin.size(), b ? b->motion : 0u, b ? sign16(b->frame) : 0, n.motion, sign16(n.frame),
                     b ? (b->mix >> 8) & 255u : 0u, b ? sign16(b->mix >> 16) : 0, (n.mix >> 8) & 255u, sign16(n.mix >> 16), d == g.did.end() ? -1 : d->second);
        if (!b || !h) { std::fprintf(g.f, " | %s\n", !b ? "new" : "no half step"); continue; }
        double way = 0, mid = 0, last = 0, next = 0, ahead = 0, jway = 0, jmid = 0, jahead = 0;
        int at = 0;
        for (std::size_t i = 0; i < n.skin.size(); ++i) {
            way = std::max(way, half_hands_off(b->skin[i], n.skin[i])); mid = std::max(mid, half_hands_off(h->skin[i], half_hands_middle(b->skin[i], n.skin[i])));
            last = std::max(last, half_hands_off(h->skin[i], b->skin[i])); next = std::max(next, half_hands_off(h->skin[i], n.skin[i]));
            if (w) ahead = std::max(ahead, half_hands_off(w->skin[i], n.skin[i]));
        }
        for (int i = 0; i < 71; ++i) {
            const double off = half_hands_off(h->joint[i], half_hands_middle(b->joint[i], n.joint[i]));
            jway = std::max(jway, half_hands_off(b->joint[i], n.joint[i]));
            if (off > jmid) jmid = off, at = i;
            if (w) jahead = std::max(jahead, half_hands_off(w->joint[i], n.joint[i]));
        }
        const double W = half_hands_off(b->joint[0], n.joint[0]);
        double along = 0, beside = half_hands_off(h->joint[0], b->joint[0]);
        if (W > 0.01) {
            for (int x = 0; x < 3; ++x) along += double(h->joint[0][x] - b->joint[0][x]) * (n.joint[0][x] - b->joint[0][x]) * 1e6 / (W * W);
            beside = std::sqrt(std::max(0.0, beside * beside - along * along * W * W));
        }
        std::fprintf(g.f, " | %.2f %.2f %.2f %.2f | %.2f %.2f %.2f | %.2f %.2f %d | %.2f %.2f | %s\n", way, mid, last, next, W, along, beside, jway, jmid, at, ahead, jahead, g.shown ? "shown" : "not shown");
    }
    g.last.swap(g.now);
    g.last_at = g_vblank;
    g.shown = false;
    g.did.clear();
}
// kind N: the game's own step has ended; H, W: the run on the side is about to be put back.
void half_people(char kind, dream::Memory& m) {
    HalfPeople& g = g_half_people;
    if (!g.asked) { g.asked = true; if (const char* e = std::getenv("DREAM_S1_HALF_PEOPLE"); e && *e) g.f = std::fopen(e, "wb"); }
    if (kind != 'N') { half_people_read(m, kind == 'H' ? g.half : g.whole); (kind == 'H' ? g.half_at : g.whole_at) = g_vblank; return; }
    half_people_read(m, g.now);
    if (!g.f) { g.last.swap(g.now); g.last_at = g_vblank; return; }
    const auto find = [](const std::vector<HalfPerson>& v, const HalfPerson& q) { return half_person(v, q); };
    for (const HalfPerson& n : g.now) {
        if (const HalfPerson* q = g.last_at != ~0ull && g.whole_at == g.last_at ? find(g.whole, n) : nullptr) {
            ++g.w_people;
            int off = 0, at = -1, turned = -1;
            double worst = 0, most = 0;
            for (int i = 0; i < 37; ++i) {
                if (!n.good[i] || !q->good[i]) continue;
                ++g.w_joints;
                const double d = half_people_far(q->j[i], n.j[i]), t = half_people_turn(q->j[i], n.j[i]);
                if (d > 0.01 || t > 2.0) ++off;
                if (d > worst) worst = d, at = i;
                if (t > most) most = t, turned = i;
            }
            g.w_off += off;
            if (off) {
                ++g.w_bad;
                std::fprintf(g.f, "W %llu %08x %08x motion %08x %08x joints %d place %.1f cm at %d turn %.1f at %d\n", g_vblank, n.object, n.record, q->motion, n.motion, off, worst * 100, at, most, turned);
            }
        }
        const HalfPerson* h = g.last_at != ~0ull && g.half_at == g.last_at ? find(g.half, n) : nullptr;
        const HalfPerson* b = h ? find(g.last, n) : nullptr;
        if (!b) continue;
        ++g.h_people;
        int off = 0, at = -1, turned = -1;
        double worst = 0, way = 0, most = 0, whole = 0;
        for (int i = 0; i < 37; ++i) {
            if (!n.good[i] || !h->good[i] || !b->good[i]) continue;
            ++g.h_joints;
            const auto [d, l, more, turn, t] = half_beside(b->j[i], h->j[i], n.j[i]);
            const bool place = d > 0.01 && d > 0.25 * l, twist = more > 2.0 && more > 0.25 * turn;
            if (place || twist) ++off;
            if (place && d > worst) worst = d, way = l, at = i;
            if (twist && more > most) most = more, whole = turn, turned = i;
            if (l >= 0.005) {
                ++g.moved;
                if (t < 0.1) ++g.still; else if (t > 0.9) ++g.early; else if (t >= 0.25 && t <= 0.75) ++g.mid;
            }
        }
        g.h_off += off;
        if (off) {
            ++g.h_bad;
            std::fprintf(g.f, "H %llu %08x %08x motion %08x %08x joints %d place %.1f cm beside a way of %.1f at %d turn %.1f beside %.1f at %d %s\n", g.half_at, n.object, n.record, b->motion, n.motion, off,
                         worst * 100, way * 100, at, most, whole, turned, g.shown ? "shown" : "not shown");
        }
    }
    g.last.swap(g.now);
    g.last_at = g_vblank;
    g.shown = false;
    if (g_vblank >= g.next_sum) {
        g.next_sum = g_vblank + 2000;
        std::fprintf(g.f, "# %llu look ahead: people %llu, off %llu, joints %llu, off %llu | half: people %llu, off %llu, joints %llu, off %llu | moved %llu, half way %llu, still %llu, early %llu\n", g_vblank, g.w_people, g.w_bad,
                     g.w_joints, g.w_off, g.h_people, g.h_bad, g.h_joints, g.h_off, g.moved, g.mid, g.still, g.early);
        std::fflush(g.f);
    }
}

// Testing, DREAM_S1_HALF_MAP=FILE:V0:V1: what the half step does to every word of main memory, against what the next step makes of it.
// For each word the half step changed, over the steps of those vblanks: in how many of them the next step changed it, how far the half
// step went of the way (0 not at all, 0.5 half, 1 the whole step early), and how often it was past either end. One line per word:
// address, steps in which the next step changed it, in which the half step did, mean part of the way, whole step early, about half,
// past an end, changed in the half step only, and the last three values (before, half step, next step).
struct HalfMap {
    struct Word { std::uint32_t next = 0, half = 0, whole = 0, mid = 0, past = 0, only = 0, seen = 0; float sum = 0; std::uint32_t v[3] = {}; };
    std::FILE* f = nullptr;
    unsigned long long from = 1, to = 0;
    std::vector<std::uint32_t> before, after;
    std::vector<Word> words;
    bool have = false;
    HalfMap() {
        const char* e = std::getenv("DREAM_S1_HALF_MAP");
        if (!e) return;
        const std::string s = e;
        const std::size_t b = s.rfind(':'), a = b == std::string::npos ? b : s.rfind(':', b - 1);
        if (a == std::string::npos) return;
        f = std::fopen(s.substr(0, a).c_str(), "wb");
        from = std::strtoull(s.c_str() + a + 1, nullptr, 10);
        to = std::strtoull(s.c_str() + b + 1, nullptr, 10);
    }
    static bool real(std::uint32_t w) { const std::uint32_t e = (w >> 23) & 0xFFu; return w == 0 || w == 0x80000000u || (e > 90u && e < 160u); }
    static float value(std::uint32_t w) { float v; std::memcpy(&v, &w, 4); return v; }
    void step(dream::mem::DcMemory& mem) {  // the state between two steps, before the half step
        if (!f) return;
        const std::uint32_t* now = reinterpret_cast<const std::uint32_t*>(mem.ram());
        constexpr std::size_t n = 0x400000;
        if (have) {
            have = false;
            if (words.empty()) words.resize(n);
            for (std::size_t i = 0; i < n; ++i) {
                const std::uint32_t a = before[i], h = after[i], b = now[i];
                if (h == a) { if (b != a && words[i].half) { ++words[i].next; ++words[i].seen; } continue; }
                Word& w = words[i];
                ++w.half;
                w.v[0] = a; w.v[1] = h; w.v[2] = b;
                if (b == a) { ++w.only; continue; }
                ++w.next; ++w.seen;
                const double t = real(a) && real(h) && real(b) ? (static_cast<double>(value(h)) - value(a)) / (static_cast<double>(value(b)) - value(a))
                                                               : static_cast<double>(static_cast<std::int32_t>(h - a)) / static_cast<double>(static_cast<std::int32_t>(b - a));
                w.sum += static_cast<float>(std::min(std::max(t, -10.0), 10.0));
                if (t > 0.97 && t < 1.03) ++w.whole;
                else if (t > 0.35 && t < 0.65) ++w.mid;
                if (t < -0.01 || t > 1.03) ++w.past;
            }
        }
        if (g_vblank > to && !words.empty()) {
            for (std::size_t i = 0; i < n; ++i)
                if (const Word& w = words[i]; w.half)
                    std::fprintf(f, "%08zx %u %u %.3f %u %u %u %u %08x %08x %08x\n", 0x0C000000u + 4 * i, w.next, w.half, w.seen ? w.sum / static_cast<float>(w.seen) : 0.0f, w.whole, w.mid, w.past, w.only, w.v[0], w.v[1], w.v[2]);
            std::fclose(f);
            f = nullptr;
            words = {};
            return;
        }
        if (g_vblank < from || g_vblank > to) return;
        before.assign(now, now + n);
    }
    void half(dream::mem::DcMemory& mem) {  // the state at the end of the half step
        if (!f || g_vblank < from || g_vblank > to || before.empty()) return;
        const std::uint32_t* now = reinterpret_cast<const std::uint32_t*>(mem.ram());
        after.assign(now, now + 0x400000);
        have = true;
    }
};
HalfMap g_half_map;

// Testing, DREAM_S1_BETWEEN=FILE: is everything in the in-between picture half way between the pictures around it? Strips are
// matched by list, material, texture, length and their number among the same ones (only where all three pictures have as many), and
// their texture coordinates must agree. "part" is how far along the way from the picture before (0) to the one after (1) a strip is.
// One line a picture (B) and one for each texture that moves by more than half a pixel and is not about half way, or is outside (T).
struct BetweenPictures {
    std::FILE* f = nullptr;
    dr::Frame a, h;
    unsigned long long vh = 0;
    bool have_a = false, have_h = false;
    using Index = std::unordered_map<std::uint64_t, std::vector<const dr::Polygon*>>;
    BetweenPictures() { if (const char* e = std::getenv("DREAM_S1_BETWEEN")) f = std::fopen(e, "wb"); }
    static void index(const dr::Frame& p, Index& out) {
        out.clear();
        for (std::size_t li = 0; li < p.lists.size(); ++li)
            for (const auto& g : p.lists[li]) {
                std::uint64_t k = 0xcbf29ce484222325ull;
                for (const std::uint32_t w : {static_cast<std::uint32_t>(li), g.isp, g.tsp, g.tcw, g.count}) { k ^= w; k *= 0x9E3779B97F4A7C15ull; k ^= k >> 29; }
                out[k].push_back(&g);
            }
    }
    struct Sum { std::uint32_t tcw = 0, moved = 0, held = 0, mid = 0, whole = 0, other = 0, outside = 0; double px = 0, part = 0, out = 0; bool flat = true; };
    void compare(const dr::Frame& b) {
        static Index ia, ih, ib;
        index(a, ia); index(h, ih); index(b, ib);
        std::unordered_map<std::uint32_t, Sum> by;
        Sum all;
        std::uint32_t strips = 0, alone = 0, still = 0;
        for (const auto& [k, vb] : ib) {
            strips += static_cast<std::uint32_t>(vb.size());
            const auto fa = ia.find(k), fh = ih.find(k);
            if (fa == ia.end() || fh == ih.end() || fa->second.size() != vb.size() || fh->second.size() != vb.size()) { alone += static_cast<std::uint32_t>(vb.size()); continue; }
            for (std::size_t i = 0; i < vb.size(); ++i) {
                const dr::Polygon &pa = *fa->second[i], &ph = *fh->second[i], &pb = *vb[i];
                double dd = 0, hd = 0, out = 0;
                bool same = true, flat = true;
                float box[4] = {1e9f, 1e9f, -1e9f, -1e9f};  // of the picture before and the one after: what lies beside the screen is not counted
                std::uint32_t n = 0;
                for (std::uint32_t v = 0; v < pb.count; ++v) {
                    const auto &x = a.vertices[pa.first + v], &y = h.vertices[ph.first + v], &z = b.vertices[pb.first + v];
                    if (std::fabs(x.u - z.u) > 1e-4f || std::fabs(x.v - z.v) > 1e-4f || std::fabs(y.u - z.u) > 1e-4f || std::fabs(y.v - z.v) > 1e-4f) { same = false; break; }
                    if (z.z != b.vertices[pb.first].z) flat = false;
                    box[0] = std::min({box[0], x.x, z.x}); box[1] = std::min({box[1], x.y, z.y}); box[2] = std::max({box[2], x.x, z.x}); box[3] = std::max({box[3], x.y, z.y});
                    if (std::fabs(x.x) > 3000 || std::fabs(z.x) > 3000 || std::fabs(x.y) > 3000 || std::fabs(z.y) > 3000) continue;
                    ++n;
                    const double dx = z.x - x.x, dy = z.y - x.y, ex = y.x - x.x, ey = y.y - x.y;
                    dd += dx * dx + dy * dy;
                    hd += dx * ex + dy * ey;
                    const auto past = [](double p, double q, double r) { return std::max(std::min(p, r) - q, q - std::max(p, r)); };
                    out = std::max(out, std::max(past(x.x, y.x, z.x), past(x.y, y.y, z.y)));
                }
                if (!same) { ++alone; continue; }
                if (!n || box[0] >= 640.0f || box[1] >= 480.0f || box[2] <= 0.0f || box[3] <= 0.0f) continue;
                const double px = std::sqrt(dd / n);
                Sum& t = by[pb.tcw];
                t.tcw = pb.tcw;
                t.flat = t.flat && flat;
                for (Sum* q : {&t, &all}) if (out > 1.0) { ++q->outside; q->out = std::max(q->out, out); }
                if (px < 0.5) { ++still; continue; }
                const double part = hd / dd;
                // DREAM_S1_BETWEEN_STRIPS=word (testing): every strip with this texture that moves, its first corner in the three pictures (S lines).
                static const std::uint32_t strip = [] { const char* e = std::getenv("DREAM_S1_BETWEEN_STRIPS"); return e ? static_cast<std::uint32_t>(std::strtoul(e, nullptr, 16)) : 0u; }();
                if (strip && pb.tcw == strip) {
                    const auto &x = a.vertices[pa.first], &y = h.vertices[ph.first], &z = b.vertices[pb.first];
                    std::fprintf(f, "S %llu %08x n %u px %.2f part %.3f from %.2f %.2f %.6f half %.2f %.2f %.6f to %.2f %.2f %.6f\n", vh, strip, pb.count, px, part, x.x, x.y, x.z, y.x, y.y, y.z, z.x, z.y, z.z);
                }
                for (Sum* q : {&t, &all}) {
                    ++q->moved; q->px += px; q->part += part;
                    ++(part < 0.1 ? q->held : part > 0.9 ? q->whole : part > 0.3 && part < 0.7 ? q->mid : q->other);
                }
            }
        }
        const auto line = [&](const char* what, const Sum& s) {
            std::fprintf(f, "%s %llu %08x %s moved %u held %u mid %u whole %u other %u outside %u by %.1f px %.2f part %.3f", what, vh, s.tcw, s.flat ? "2d" : "3d", s.moved, s.held, s.mid,
                         s.whole, s.other, s.outside, s.out, s.moved ? s.px / s.moved : 0.0, s.moved ? s.part / s.moved : 0.0);
        };
        line("B", all);
        std::fprintf(f, " strips %u still %u alone %u\n", strips, still, alone);
        for (const auto& [tcw, s] : by) if (s.outside || s.mid != s.moved) { line("T", s); std::fputc('\n', f); }
    }
    // DREAM_S1_BETWEEN_TEX=word,...: where the middle of everything with these textures is, in each picture (G lines).
    void middles(const dr::Frame& p, bool extra) {
        static const std::vector<std::uint32_t> want = [] {
            std::vector<std::uint32_t> v;
            for (const char* e = std::getenv("DREAM_S1_BETWEEN_TEX"); e && *e;) {
                char* end = nullptr;
                v.push_back(static_cast<std::uint32_t>(std::strtoul(e, &end, 16)));
                e = *end ? end + 1 : end;
            }
            return v;
        }();
        for (const std::uint32_t w : want) {
            double x = 0, y = 0;
            std::uint32_t n = 0, s = 0;
            for (const auto& l : p.lists)
                for (const auto& g : l) if (g.tcw == w) {
                    ++s;
                    for (std::uint32_t v = 0; v < g.count; ++v, ++n) { x += p.vertices[g.first + v].x; y += p.vertices[g.first + v].y; }
                }
            if (n) std::fprintf(f, "G %llu %c %08x strips %u verts %u at %.2f %.2f\n", g_vblank, extra ? 'H' : 'N', w, s, n, x / n, y / n);
        }
    }
    void note(const dr::Frame& frame, bool extra) {
        if (!f) return;
        middles(frame, extra);
        if (extra) { h = frame; vh = g_vblank; have_h = true; return; }
        if (have_a && have_h) compare(frame);
        a = frame; have_a = true; have_h = false;
    }
};
// DREAM_S1_PICDUMP=FILE with DREAM_S1_PICDUMP_AT=V0:V1[,V0:V1...] (testing): every picture of those vblanks as it is drawn, the game's own (N)
// and the in-between ones (H): one line for each strip (list, headers, number of corners), then its corners, exactly as the game gave them.
void picture_dump(const dr::Frame& frame, bool extra) {
    static std::FILE* const f = [] { const char* e = std::getenv("DREAM_S1_PICDUMP"); return e && *e ? std::fopen(e, "w") : nullptr; }();
    if (!f) return;
    static const std::vector<std::pair<unsigned long long, unsigned long long>> at = [] {
        std::vector<std::pair<unsigned long long, unsigned long long>> v;
        for (const char* e = std::getenv("DREAM_S1_PICDUMP_AT"); e && *e;) {
            char* end = nullptr;
            const unsigned long long a = std::strtoull(e, &end, 10), b = *end == ':' ? std::strtoull(end + 1, &end, 10) : a;
            v.push_back({a, b});
            e = *end ? end + 1 : end;
        }
        return v;
    }();
    if (std::none_of(at.begin(), at.end(), [](const auto& r) { return g_vblank >= r.first && g_vblank <= r.second; })) return;
    std::fprintf(f, "P %llu %c\n", g_vblank, extra ? 'H' : 'N');
    for (std::size_t li = 0; li < frame.lists.size(); ++li)
        for (const auto& g : frame.lists[li]) {
            std::fprintf(f, "G %zu %08x %08x %08x %08x %u\n", li, g.pcw, g.isp, g.tsp, g.tcw, g.count);
            for (std::uint32_t v = 0; v < g.count; ++v) {
                const auto& x = frame.vertices[g.first + v];
                std::fprintf(f, "%.9g %.9g %.9g %.7g %.7g %08x %08x\n", x.x, x.y, x.z, x.u, x.v, x.base, x.offset);
            }
        }
    std::fflush(f);
}
void half_pictures(const dr::Frame& frame, bool extra) { static BetweenPictures p; p.note(frame, extra); picture_dump(frame, extra); }

// ---- What drives in the street ----
// One task of the street (0x0c114ce6) moves everything that drives there: mopeds and motorcycles with their riders, bicycles, cars. It also decides for the people of the street where they walk next, so it runs neither in the half step nor in the look
// ahead, and the task that draws the vehicles (0x0c114d54) moves nothing. So up to 2026-12-30 a vehicle and its rider stood in every in-between picture where the last step had left them, and because the look ahead had them there too, the
// comparison of the pictures could not notice it. What the task hands over are finished places: there is no speed or time in it that could be halved. So it is run once more by itself, on the side, as the next step will run it, and what it
// changes of each vehicle, of its rider and of the points his hands and feet are held at is kept. The look ahead gets that as it is, the half step half way between the last step and it, if it is a movement and no jump (a vehicle that is
// put at the beginning of its road). Between two places nothing can go too far, also where something stops or turns. What the task decides about the people is not taken over. Off with half_step_average = off.
constexpr std::uint32_t kStreetTask = 0x0C114CE6u, kStreetOn = 0x8C21D8A4u, kStreetPaused = 0x8C21D838u, kStreetList = 0x8C21D858u;  // the list: +4 the vehicle's record, +12 the next one
struct RideWord { std::uint32_t at = 0, last = 0, next = 0; int kind = 0; };  // kind: 0 only for the look ahead, 1 a number, 2 an angle, 3 two angles in one word, 4 a wheel's angle, which goes on counting round after round
struct RideBlock { std::uint32_t at = 0; std::vector<std::uint32_t> was; };
struct Ride {
    std::uint32_t record = 0;
    bool goes = false;            // a movement going on
    std::size_t blocks_n = 0;
    std::array<RideBlock, 4> blocks;  // the record, the rider (+104, an object of the people's task), what he holds on to (+108), the model (+152)
    std::vector<RideWord> words;  // what the task changes in them
    std::uint32_t turn_at[2] = {}, turn[2][3] = {};  // the rider's three angles, and the same three in the model: they are one turn, which the game writes now in one way and now in the other
};
struct Rides {
    std::vector<Ride> all;
    std::size_t n = 0;
    std::uint64_t runs = 0, failed = 0, put = 0, jumps = 0, waits_until = 0;
    double us = 0, us_max = 0;
    bool alone = false, ran = false, known = false;  // the task is being run by itself; it has run; its answer can be used in this step
};
Rides g_rides;
int half_rides_way() { static const int way = [] { const char* e = std::getenv("DREAM_S1_HALF_RIDES"); return !e || !*e ? 1 : *e == '0' ? 0 : *e == 'w' ? 2 : 1; }(); return way; }  // testing: 0: as before; wrong: a whole step too far, which the comparison has to find
int ride_kind(std::size_t block, std::uint32_t o) {
    if (block == 0) return (o >= 36u && o <= 44u) || o == 160u || (o >= 360u && o <= 368u) || (o >= 412u && o <= 420u) ? 1 : o == 80u || o == 372u || o == 424u ? 3 : 0;
    if (block == 1) return o >= 8u && o <= 16u ? 1 : 0;
    if (block == 3) return o >= 28u && o <= 36u ? 1 : o == 68u || o == 72u || o == 88u || o == 104u || o == 164u || o == 240u || o == 252u ? 2 : o == 96u || o == 100u ? 4 : 0;
    return 0;
}
constexpr std::uint32_t kRideTurn[2] = {20u, 76u};  // where the turn's three angles stand in the rider and in the model
std::uint32_t half_wheel(std::uint32_t last, std::uint32_t next) {  // half of the way it has turned, however fast; once round (65536) may be left out of the count
    int by = static_cast<std::int32_t>(next - last);
    if (by >= 32768 || by <= -32768) by = static_cast<std::int16_t>(by);
    return last + static_cast<std::uint32_t>(by / 2);
}
// Before the run on the side: what stands in the vehicles' records now, at the end of the last step. False: nothing drives here.
bool half_rides_seen(dream::Memory& m) {
    g_rides.n = 0;
    if (m.read32(kStreetOn) == 0 || m.read32(kStreetPaused) != 0) return false;
    const auto in_ram = [](std::uint32_t a) { return ((a >> 24) & 0x1Fu) == 0x0Cu && (a & 0x00FFFFFFu) < 0x00FFF000u && (a & 3u) == 0; };
    std::uint32_t node = m.read32(kStreetList);
    for (int k = 0; k < 64 && in_ram(node); ++k, node = m.read32((node | 0x80000000u) + 12u)) {
        const std::uint32_t r = m.read32((node | 0x80000000u) + 4u) | 0x80000000u;
        if (!in_ram(r)) break;
        if (g_rides.n == g_rides.all.size()) g_rides.all.emplace_back();
        Ride& d = g_rides.all[g_rides.n++];
        d.record = r; d.goes = false; d.words.clear(); d.blocks_n = 0;
        const std::uint32_t at[4] = {r, m.read32(r + 104u), m.read32(r + 108u), m.read32(r + 152u)}, words[4] = {124, 32, 256, 64};
        for (std::size_t b = 0; b < 4; ++b) {
            RideBlock& q = d.blocks[b];
            q.at = in_ram(at[b]) ? at[b] | 0x80000000u : 0u;
            q.was.resize(q.at ? words[b] : 0u);
            for (std::uint32_t i = 0; i < q.was.size(); ++i) q.was[i] = m.read32(q.at + 4u * i);
        }
        d.blocks_n = 4;
    }
    return g_rides.n != 0;
}
std::FILE* half_rides_log() { static std::FILE* const f = [] { const char* e = std::getenv("DREAM_S1_RIDE_LOG"); return e && *e ? std::fopen(e, "wb") : nullptr; }(); return f; }  // testing: every word that the task changes: vblank, record, kind of vehicle, block and place in it, last, next
void half_rides_read(dream::Memory& m) {  // the task has run, on the side: what has it changed?
    for (std::size_t k = 0; k < g_rides.n; ++k) {
        Ride& d = g_rides.all[k];
        for (std::size_t b = 0; b < d.blocks_n; ++b)
            for (std::uint32_t i = 0; i < d.blocks[b].was.size(); ++i)
                if (const std::uint32_t now = m.read32(d.blocks[b].at + 4u * i); now != d.blocks[b].was[i]) d.words.push_back({d.blocks[b].at + 4u * i, d.blocks[b].was[i], now, ride_kind(b, 4u * i)});
        for (std::uint32_t q = 0; q < 2; ++q) {
            const std::uint32_t at = d.blocks[1 + 2 * q].at;
            d.turn_at[q] = at ? at + kRideTurn[q] : 0u;
            for (std::uint32_t i = 0; i < 3 && at; ++i) d.turn[q][i] = m.read32(at + kRideTurn[q] + 4u * i);
        }
        // A movement going on: the way of this step like the way of the last one (+360: where it was a step before), to half of the larger of the two and 5 centimetres.
        const auto was = [&](std::uint32_t o) { return std::bit_cast<float>(d.blocks[0].was[o / 4u]); };
        const float before[3] = {was(360), was(364), was(368)}, last[3] = {was(36), was(40), was(44)}, next[3] = {half_f(m, d.record + 36u), half_f(m, d.record + 40u), half_f(m, d.record + 44u)};
        const float way = std::sqrt((next[0] - last[0]) * (next[0] - last[0]) + (next[1] - last[1]) * (next[1] - last[1]) + (next[2] - last[2]) * (next[2] - last[2]));
        d.goes = half_goes_on(before, last, next, 0.05f);
        g_rides.jumps += !d.goes;
        if (std::FILE* f = half_rides_log(); f && !d.words.empty()) {
            std::fprintf(f, "%llu %08x type %d %s way %.4f speed %.4f %.4f, %zu words:", g_vblank, d.record & 0x1FFFFFFFu, static_cast<int>(static_cast<std::int16_t>(m.read16(d.record + 4u))), d.goes ? "goes" : "JUMPS", static_cast<double>(way),
                         static_cast<double>(was(88)), static_cast<double>(half_f(m, d.record + 88u)), d.words.size());
            for (const RideWord& w : d.words)
                for (std::size_t b = 0; b < d.blocks_n; ++b)
                    if (d.blocks[b].at && w.at >= d.blocks[b].at && w.at < d.blocks[b].at + 4u * d.blocks[b].was.size()) { std::fprintf(f, " %c+%u:%d %08x>%08x", "RPHM"[b], w.at - d.blocks[b].at, w.kind, w.last, w.next); break; }
            std::fprintf(f, "\n");
        }
    }
}
// In both runs on the side, at the task's own place among the others.
void half_rides_put(dream::Memory& m) {
    if (!g_rides.known) return;
    const auto between = [](std::uint32_t a, std::uint32_t b) {  // two finished numbers
        const float x = std::bit_cast<float>(a), y = std::bit_cast<float>(b);
        return std::isfinite(x) && std::isfinite(y) && std::fabs(y - x) < 2.0f ? std::bit_cast<std::uint32_t>(0.5f * (x + y)) : a;
    };
    const auto low = [](std::uint32_t a, std::uint32_t b) { return half_angle(a & 0xFFFFu, b & 0xFFFFu) & 0xFFFFu; };
    for (std::size_t k = 0; k < g_rides.n; ++k) {
        const Ride& d = g_rides.all[k];
        if (!g_half_whole && !d.goes) continue;
        for (const RideWord& w : d.words) {
            if (g_half_whole) { m.write32(w.at, w.next); continue; }
            if (!w.kind) continue;
            std::uint32_t to = w.kind == 1 ? between(w.last, w.next) : w.kind == 2 ? half_angle(w.last, w.next) : w.kind == 4 ? half_wheel(w.last, w.next) : low(w.last, w.next) | low(w.last >> 16, w.next >> 16) << 16;
            if (half_rides_way() == 2 && w.kind == 1) to = std::bit_cast<std::uint32_t>(2.0f * std::bit_cast<float>(w.next) - std::bit_cast<float>(w.last));
            m.write32(w.at, to);
            ++g_rides.put;
        }
        if (g_half_whole) continue;
        for (std::uint32_t q = 0; q < 2; ++q) {
            if (!d.turn_at[q]) continue;
            const std::uint32_t* const was = d.blocks[1 + 2 * q].was.data() + kRideTurn[q] / 4u;
            std::uint32_t to[3];
            if (std::equal(was, was + 3, d.turn[q]) || !turn_middle(was, d.turn[q], to)) continue;  // more than an eighth of a circle at once: it waits for the next step
            for (std::uint32_t i = 0; i < 3; ++i) m.write32(d.turn_at[q] + 4u * i, to[i]);
        }
    }
}
bool ride_thing(std::uint32_t object, dream::Memory& m) {
    if (!g_rides.known) return false;
    for (std::size_t k = 0; k < g_rides.n; ++k) {
        const Ride& d = g_rides.all[k];
        if (d.blocks_n < 4 || !d.blocks[1].at || ((d.blocks[1].at ^ object) & 0x1FFFFFFFu)) continue;
        if (!d.goes || d.blocks[3].at) return false;
        int n = 0;
        for (std::uint32_t p = m.read32((object | 0x80000000u) + 152u); p && n < 64; p = m.read32(p + 12u), ++n)
            if (half_parts().has(m.read32(p + 20u) & 0x1FFFFFFFu)) return false;  // a person: his own parts know how
        return n > 0;
    }
    return false;
}

// Whether a half step can be made now. Null: yes.
const char* half_not_now(dream::Memory& m) {
    if (!g_sys || !dream::host::host_controls().extra_picture) return "there is no window";
    if (dream::host::fast_wait().on) return "the memory card is written at full speed";
    if (dream::host::quick_keys().quick) return "the speed key";
    if (dream::host::quick_keys().extra_pictures_off) return "switched off with F4";
    if (g_ask.on || g_quitting) return "our own question is on the screen";
    if (!g_slots_n || g_slots_pass != g_pass) return "no step before it";
    if (m.read32(kPace) != 2) return "the game's own pace is not 30";
    if (dream::host::host_controls().renders() == g_half_renders) return "the last step's picture was not drawn";
    for (std::uint32_t i = 1; i < 300; ++i) {
        const std::uint32_t fn = m.read32(kRing + 64u * i) & 0x1FFFFFFFu;
        if (fn && !std::binary_search(std::begin(kHookedTasks), std::end(kHookedTasks), fn)) return "a task without a hook";
    }
    return nullptr;
}

#include "shenmue1_half_hud.inc"

// The runner calls a task in the half step. True: it is not run (what it drew in the last step is drawn again).
bool half_enter(std::uint32_t fn, dream::sh4::Ctx& c, dream::Memory& m) {
    if ((c.pr & 0x1FFFFFFFu) != kRunnerReturn) return false;  // called inside a task that runs
    if (g_rides.alone) {  // the street's task by itself, and nobody behind it
        if (g_rides.ran) throw HalfDone{};
        if (fn != kStreetTask) return true;
        g_rides.ran = true;
        return false;
    }
    const std::uint32_t slot = m.read32(kRingNow) & 0x1FFFFFFFu;
    if (g_hud.open && g_hud.next[g_hud.n - 1].slot == slot) return false;  // one of the HUD's tasks jumped on into this function
    hud_close(m);
    half_part_end(m);
    if (g_half_whole) g_half_view = {};
    else half_view_check(m);
    std::size_t at = g_half_next;
    while (at < g_slots_n && g_slots[at].slot != slot) ++at;
    if (at < g_slots_n) {
        for (std::size_t i = g_half_next; i < at; ++i) slot_draw(g_slots[i], m);  // tasks that are gone since: still on this picture
        g_half_next = at + 1;
    }
    static_cast<dream::mem::DcMemory&>(m).side_tag = fn;
    if (!g_placed_done && (fn == 0x0c09ec10u || fn == 0x0c0aaa50u)) { g_placed_done = true; half_placed(m); half_turned(m); }  // the scripts have run (in the look ahead), the camera has not
    g_half_object = fn == 0x0c0aaa50u ? c.r[4] & 0x1FFFFFFFu : 0u;
    g_half_slot = at;
    bool runs = half_tasks().has(fn) && (!g_half_object || (half_object(c.r[4], m) && !half_is_held(g_half_object))) && !half_is_held(fn);
    // Testing, DREAM_S1_HALF_BAD=task:N: in every Nth half step that task neither runs nor draws again what it drew. The net has to find it.
    static const auto bad = [] {
        const char* e = std::getenv("DREAM_S1_HALF_BAD");
        char* end = nullptr;
        const std::uint32_t task = e ? static_cast<std::uint32_t>(std::strtoul(e, &end, 16)) : 0u;
        return std::pair<std::uint32_t, std::uint64_t>{task, end && *end == ':' ? std::strtoull(end + 1, nullptr, 10) : 1u};
    }();
    if (bad.first == fn && fn && bad.second && !g_half_whole && g_hs.steps % bad.second == 0) return true;
    if (g_half_whole && g_hud.on && at < g_slots_n && hud_runs(fn, g_slots[at])) { hud_open(slot, fn, m); return false; }
    if (runs && !g_half_whole && g_half_object) half_line_next(m, c.r[4]);
    if (runs && g_half_whole && fn == 0x0c09ec10u) {
        if (g_half_camera_last) {  // seen from the last picture's place too
            g_half_view_from = half_view(m);
            g_half_view = g_view_shown.pass == g_pass ? g_view_shown.view : g_half_view_from;
        }
        return false;
    }
    if (runs && fn == 0x0c09ec10u) {
        const std::uint32_t why = half_camera_waits(m);
        g_half_camera_whole = why > 1 || (why == 0 && half_camera_always());
        if (why) {
            auto w = std::find_if(g_half_camera_waited.begin(), g_half_camera_waited.end(), [&](const auto& x) { return x.first == why; });
            if (w == g_half_camera_waited.end()) g_half_camera_waited.push_back({why, 1});
            else ++w->second;
        }
        if (why == 1) throw HalfShot{0x8C203670u};
    }
    if (runs && fn == 0x0c153524u && g_half_whole && g_half_scene_whole) return false;  // the look ahead: all the scene does in its next step
    if (runs && fn == 0x0c153524u) {  // a scene: only its people move on
        half_scene(c, m);
        g_half_all_held = false;
        if (at < g_slots_n) slot_draw(g_slots[at], m);
        return true;
    }
    if (runs) {
        if (fn == 0x0c09ec10u) {
            g_half_view_from = half_view(m);
            g_half_view = g_view_shown.pass == g_pass ? g_view_shown.view : g_half_view_from;
            if (g_half_camera_whole) half_camera_numbers(m, true);
        }
        g_half_all_held = false;
        return false;
    }
    if (fn == 0x0c09ec10u && g_view_shown.pass == g_pass) { g_view_half = g_view_shown.view; g_view_half_at = g_vblank; }  // for the log: the camera waits
    if (fn == kStreetTask) half_rides_put(m);
    if (at < g_slots_n && (g_half_whole || !hud_draw(slot, fn, g_slots[at], c, m))) slot_draw(g_slots[at], m);
    return true;
}

// DREAM_S1_SIDE_DUMP=V[,V...] (testing): main memory as the run on the side leaves it, before it is put back, at the game's own picture of
// those vblanks: side-V-H.bin (the half step), side-V-W.bin (the look ahead), in the working folder.
void half_side_dump(dream::mem::DcMemory& mem) {
    static const char* const e = std::getenv("DREAM_S1_SIDE_DUMP");
    if (!e || ("," + std::string(e) + ",").find("," + std::to_string(g_vblank) + ",") == std::string::npos) return;
    if (std::FILE* f = std::fopen(("side-" + std::to_string(g_vblank) + (g_half_whole ? "-W.bin" : "-H.bin")).c_str(), "wb")) {
        std::fwrite(mem.ram(), 1, 0x1000000u, f);
        std::fclose(f);
    }
}
// The runner has come round: the picture's list is taken out of the side run's memory.
void half_harvest(dream::Memory& m) {
    auto& mem = static_cast<dream::mem::DcMemory&>(m);
    hud_close(m);
    half_part_end(m);
    half_side_dump(mem);
    for (std::size_t i = g_half_next; i < g_slots_n; ++i) slot_draw(g_slots[i], m);
    // As the root task hands it over: the opaque polygons, which went straight to the Tile Accelerator (with what is there
    // already: nothing was ever seen), then the lists built in memory, each with its end mark. For a list with nothing in it
    // the game sends a header and an end mark; they draw nothing and are left out here.
    const auto end_mark = [] { g_half_list.insert(g_half_list.end(), 8, 0u); };
    const std::vector<std::uint32_t>& open = dream::host::host_controls().open_list();
    g_hs.open += open.size();
    g_half_list.assign(open.begin(), open.end());
    g_half_list.insert(g_half_list.end(), mem.side_bursts.begin(), mem.side_bursts.end());
    if (!g_half_list.empty()) end_mark();
    for (std::uint32_t i = 1; i < 5; ++i) {
        const std::uint32_t s = g_half_start[i] & 0x00FFFFFFu, e = m.read32(kListEnds + 4u * i) & 0x00FFFFFFu;
        if (!s || e <= s || e - s > kRedrawMax) continue;
        const std::size_t at = g_half_list.size();
        g_half_list.resize(at + (e - s) / 4u);
        std::memcpy(g_half_list.data() + at, mem.ram() + s, e - s);
        end_mark();
    }
    half_people(g_half_whole ? 'W' : 'H', m);
    half_hands(g_half_whole ? 'W' : 'H', m);
    half_small(g_half_whole ? 'W' : 'H', m);
    if (g_half_whole) return;
    half_log('H', m);
    g_half_map.half(mem);
}

// Testing, DREAM_S1_HALF_CHECK=1 with DREAM_S1_HALF_TASKS=none: every task held, the list built here must be the one the game's
// last picture was drawn from, word for word.
void half_check() {
    static const bool on = std::getenv("DREAM_S1_HALF_CHECK") != nullptr;
    if (!on) return;
    static std::uint64_t same = 0, other = 0;
    // The game's own list in the same form: without the header and end mark of an empty list, and the end marks (first word 0,
    // the others are what was left in the store queue) as eight zeros where the list built here has its end mark.
    static std::vector<std::uint32_t> real;
    real.clear();
    {
        const std::vector<std::uint32_t>& g = dream::host::host_controls().last_list();
        static const std::uint32_t kEmpty[7] = {0u, 0x00800400u, 0u, ~0u, ~0u, ~0u, ~0u}, kZero[8] = {};
        for (std::size_t i = 0; i + 8 <= g.size(); i += 8) {
            if ((g[i] & 0xF8FFFFFFu) == 0x80000000u && std::memcmp(&g[i + 1], kEmpty, sizeof kEmpty) == 0 && i + 16 <= g.size()) {
                if (g[i + 8] == 0) { i += 8; continue; }     // a list with nothing in it
                if ((g[i + 8] >> 29) != 7u) continue;        // the list's own first header follows: nothing is drawn with this one
            }
            const std::size_t at = real.size();
            const bool end = g[i] == 0 && at + 8 <= g_half_list.size() && std::memcmp(&g_half_list[at], kZero, sizeof kZero) == 0;
            if (end) real.insert(real.end(), 8, 0u);
            else real.insert(real.end(), g.begin() + static_cast<std::ptrdiff_t>(i), g.begin() + static_cast<std::ptrdiff_t>(i) + 8);
        }
    }
    if (real == g_half_list) ++same;
    else {
        std::size_t at = 0;
        while (at < real.size() && at < g_half_list.size() && real[at] == g_half_list[at]) ++at;
        if (++other <= 40) {
            std::fprintf(stderr, "shenmue1: half check: vblank %llu: %zu words built, %zu in the game's list, first difference at word %zu:", g_vblank, g_half_list.size(), real.size(), at);
            const std::size_t from = at & ~std::size_t{7};
            for (int side = 0; side < 2; ++side) {
                const auto& l = side ? real : g_half_list;
                std::fprintf(stderr, side ? " | game" : " built");
                for (std::size_t i = from; i < from + 16 && i < l.size(); ++i) std::fprintf(stderr, " %08x", l[i]);
            }
            std::fprintf(stderr, "\n");
        }
    }
    if ((same + other) % 1000 == 0) std::fprintf(stderr, "shenmue1: half check: %llu lists the same word for word, %llu not\n", static_cast<unsigned long long>(same), static_cast<unsigned long long>(other));
}

// ---- Is the in-between picture on the way? ----
// a: the last picture's list, h: the in-between one's, b: the look ahead's. Strips are matched by list, material, texture and length and by their
// number among the same ones. Where all three have as many: every corner has to be between its two places (with room for the bend of the way: 2
// pixels, or a quarter of the way there), its colour between the two colours, its place on the texture between the two. Where they have not (a piece
// comes, goes or is cut at the edge), only how much of the screen the strips of that kind cover can be judged. What is wrong counts by its area.
struct HalfFault { const char* what = nullptr; std::uint32_t tcw = 0; double area = 0, by = 0; };
struct HalfSum { std::uint64_t key = 0; std::uint32_t n = 0, tcw = 0; double area = 0; std::uint32_t first = 0; };  // the strips of one material in a picture: how many, how much of the screen
struct HalfPiece { float x, y, area; };  // one strip: its middle and how much of the screen it covers
struct HalfSums { std::vector<HalfSum> of; std::vector<HalfPiece> pieces; };  // the pieces in the order of the materials, those outside the screen too
struct HalfAhead {
    HalfSums real, half, real_before, half_before;  // of the last picture and the in-between one after it, now and a step ago
    std::vector<std::pair<std::string, unsigned long long>> without_why;  // why it had to run without the scene's scripts
    std::uint64_t sums_pass = 0, odd_steps = 0, odd_waits = 0;
    std::uint32_t odd = 0;  // the last 32 steps, the youngest at bit 0: something was missing from the in-between picture or too much in it
    bool odd_now = false, passed = false;  // none are shown because of it; the last in-between picture was on the way, as far as the look ahead could tell
    std::uint64_t runs = 0, failed = 0, refused = 0, without = 0, again = 0, cleared = 0;  // cleared: shown because the closer look found right what the strips called wrong
    double run_us = 0, run_max = 0, look_us = 0, look_max = 0;
    dr::DisplayList a, h, b;
    bool have_b = false;
    unsigned long long vblank = 0;
};
HalfAhead& half_ahead() { static HalfAhead h; return h; }
constexpr double kHalfWrongMost = 0.002;  // of the screen (0.01 until 2026-12-25: a dart in flight, 0.4 % of the screen, stood elsewhere in every in-between picture)
int half_guard() {  // DREAM_S1_HALF_GUARD=0 (testing): no look ahead; =log: only written down
    static const int g = [] { const char* e = std::getenv("DREAM_S1_HALF_GUARD"); return !e ? 1 : std::strcmp(e, "0") == 0 ? 0 : std::strcmp(e, "log") == 0 ? 2 : 1; }();
    return g;
}
struct HalfStrip { std::uint64_t key; std::uint32_t n; const dr::Polygon* p; };
void half_strips(const dr::Frame& f, std::vector<HalfStrip>& out, bool by_length = false) {
    out.clear();
    std::uint32_t n = 0;
    for (std::size_t li = 0; li < f.lists.size(); ++li)
        for (const auto& g : f.lists[li]) {
            std::uint64_t k = 0xcbf29ce484222325ull;
            for (const std::uint32_t w : {static_cast<std::uint32_t>(li), g.isp, g.tsp, g.tcw}) { k ^= w; k *= 0x9E3779B97F4A7C15ull; k ^= k >> 29; }
            if (by_length) { k ^= g.count; k *= 0x9E3779B97F4A7C15ull; k ^= k >> 29; }
            out.push_back({k, n++, &g});
        }
    std::sort(out.begin(), out.end(), [](const HalfStrip& x, const HalfStrip& y) { return x.key != y.key ? x.key < y.key : x.n < y.n; });
}
// How much of the screen strips cover (each triangle for itself, one behind the other counted twice), and the middle of it.
struct StripSum { double area = 0, x = 0, y = 0; };
struct ScreenPoint { double x, y; };
void tri_add(const ScreenPoint& a, const ScreenPoint& b, const ScreenPoint& c, StripSum& s) {
    const double by = std::fabs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)) * 0.5 / (640.0 * 480.0);
    s.area += by; s.x += by * (a.x + b.x + c.x) / 3; s.y += by * (a.y + b.y + c.y) / 3;
}
void tri_add_cut(const ScreenPoint (&t)[3], StripSum& s) {  // only what lies inside the screen
    const double x0 = std::min({t[0].x, t[1].x, t[2].x}), x1 = std::max({t[0].x, t[1].x, t[2].x}), y0 = std::min({t[0].y, t[1].y, t[2].y}), y1 = std::max({t[0].y, t[1].y, t[2].y});
    if (!(x1 > 0 && x0 < 640 && y1 > 0 && y0 < 480)) return;
    if (x0 >= 0 && x1 <= 640 && y0 >= 0 && y1 <= 480) { tri_add(t[0], t[1], t[2], s); return; }
    ScreenPoint p[8] = {t[0], t[1], t[2]}, q[8];
    int n = 3;
    for (int side = 0; side < 4; ++side) {
        const auto in = [side](const ScreenPoint& a) { return side == 0 ? a.x : side == 1 ? 640.0 - a.x : side == 2 ? a.y : 480.0 - a.y; };
        int k = 0;
        for (int i = 0; i < n && k < 7; ++i) {
            const ScreenPoint &a = p[i], &b = p[(i + 1) % n];
            const double da = in(a), db = in(b);
            if (da >= 0) q[k++] = a;
            if ((da >= 0) != (db >= 0)) q[k++] = {a.x + da / (da - db) * (b.x - a.x), a.y + da / (da - db) * (b.y - a.y)};
        }
        if (k < 3) return;
        n = k;
        std::copy(q, q + n, p);
    }
    for (int i = 2; i < n; ++i) tri_add(p[0], p[i - 1], p[i], s);
}
void strip_add(const dr::Frame& f, const dr::Polygon& p, StripSum& s) {
    ScreenPoint t[3] = {};
    for (std::uint32_t i = 0; i < p.count; ++i) {
        const auto& v = f.vertices[p.first + i];
        t[0] = t[1]; t[1] = t[2]; t[2] = {v.x, v.y};
        if (i > 1) tri_add_cut(t, s);
    }
}
double strip_area(const dr::Frame& f, const dr::Polygon& p) { StripSum s; strip_add(f, p, s); return s.area; }
// Is the middle one of three such sums on the way? 0: yes; otherwise how much of the screen is not. `share`: how far outside the area may be.
double sums_between(const StripSum& a, const StripSum& h, const StripSum& b, double share, double& by) {
    const double out = std::max(std::min(a.area, b.area) - h.area, h.area - std::max(a.area, b.area));
    if (out > 0.0005 && out > share * std::max(a.area, b.area)) { by = out; return out; }
    if (std::min(std::min(a.area, h.area), b.area) > 0.0005) {
        const auto past = [](double p, double q, double r) { return std::max(std::min(p, r) - q, q - std::max(p, r)); };
        const double ax = a.x / a.area, ay = a.y / a.area, bx = b.x / b.area, by_ = b.y / b.area;
        const double off = std::max(past(ax, h.x / h.area, bx), past(ay, h.y / h.area, by_));
        if (off > 2.0 && off > 0.25 * std::hypot(bx - ax, by_ - ay)) { by = off; return h.area; }
    }
    return 0;
}
// The strips of one material in two pictures of the game's own (p before, q after) and in the one between them (r), one by one: how much of the screen stands in both and has
// nothing at the place between the two (missing), and how much of the one between has none near it in either (more). As many in p as in q: they are pairs in their order;
// otherwise the nearest of about the same size is taken for the same one.
struct StripList { const HalfPiece* at; std::uint32_t n; };
void half_one_by_one(StripList p, StripList r, StripList q, double& missing, double& more) {
    constexpr float kFar = 60.0f, kLeast = 0.00002f;  // pixels: a strip that goes farther in a step is not taken for the same one; of the screen
    static std::vector<char> taken;
    taken.assign(r.n, 0);
    missing = more = 0;
    const auto nearest = [&](const StripList& in, bool used, float x, float y, float within) {
        std::uint32_t at = ~0u;
        float best = within * within;
        for (std::uint32_t t = 0; t < in.n; ++t) {
            if ((used && taken[t]) || !(in.at[t].area > 0)) continue;
            const float dx = in.at[t].x - x, dy = in.at[t].y - y, d = dx * dx + dy * dy;
            if (d <= best) best = d, at = t;
        }
        return at;
    };
    for (std::uint32_t t = 0; t < p.n; ++t) {
        const HalfPiece& a = p.at[t];
        if (!(a.area > kLeast)) continue;
        std::uint32_t n = t;
        if (p.n != q.n) {
            n = nearest(q, false, a.x, a.y, kFar);
            if (n == ~0u || !(q.at[n].area > 0.4f * a.area && q.at[n].area < 2.5f * a.area)) continue;
        }
        const HalfPiece& b = q.at[n];
        if (!(b.area > kLeast)) continue;
        const float dx = b.x - a.x, dy = b.y - a.y, way = std::sqrt(dx * dx + dy * dy);
        if (way > kFar) continue;
        const std::uint32_t at = nearest(r, true, 0.5f * (a.x + b.x), 0.5f * (a.y + b.y), 6.0f + 0.6f * way);
        if (at == ~0u) missing += std::min(a.area, b.area);
        else taken[at] = 1;
    }
    for (std::uint32_t t = 0; t < r.n; ++t)
        if (!taken[t] && r.at[t].area > kLeast && nearest(p, false, r.at[t].x, r.at[t].y, 0.5f * kFar) == ~0u && nearest(q, false, r.at[t].x, r.at[t].y, 0.5f * kFar) == ~0u)
            more += r.at[t].area;
}
HalfPiece half_piece(const dr::Frame& f, const dr::Polygon& p) {
    StripSum a;
    strip_add(f, p, a);
    return a.area > 0 ? HalfPiece{static_cast<float>(a.x / a.area), static_cast<float>(a.y / a.area), static_cast<float>(a.area)} : HalfPiece{};
}
// ---- Pieces along the view's own way (dreamcomp, 2026-12-28) ----
// While the view turns, the pieces of a material come in at one side and leave at the other, and in one step they go farther than they stand apart. As many strips in all three pictures need not be the same ones then, and the nearest strip is often another one:
// half_between saw faults where there are none, and in normal turns every ninth in-between picture was refused for it. So before a material's strips are called wrong, the way of the whole picture is asked: dx, dy = c0 + c1 x + c2 y for every place of the
// screen, from the pairs that the game's two pictures have in the same order, weighed by area, without those that do not go along. Every strip of the last picture is moved along it, wholly and half way, corner by corner, and cut at the edge of the view as the
// picture is; what is found there in the game's next picture is its pair, and between the two the in-between picture has to have it.
// Only with half_step_follow_view = on (g_half_turns, shenmue1.cpp).
double g_half_turns_saved = 0;  // of the last half_between: how much of the screen the way of the picture has taken off its faults
struct HalfWay {
    double x[3] = {}, y[3] = {};
    bool asked = false, ok = false;
    ScreenPoint at(double px, double py) const {
        px = std::clamp(px, -160.0, 800.0) - 320, py = std::clamp(py, -120.0, 600.0) - 240;
        return {x[0] + x[1] * px + x[2] * py, y[0] + y[1] * px + y[2] * py};
    }
};
void half_way(const dr::Frame& a, const std::vector<HalfStrip>& sa, const dr::Frame& b, const std::vector<HalfStrip>& sb, HalfWay& w) {
    struct Pair { double x, y, dx, dy, area; };
    static std::vector<Pair> p;
    static std::vector<double> off;
    static std::vector<std::pair<double, double>> by;
    p.clear();
    w = {};
    w.asked = true;
    for (std::size_t i = 0, k = 0; i < sa.size() && k < sb.size();) {
        const std::uint64_t key = sa[i].key;
        if (key != sb[k].key) { if (key < sb[k].key) ++i; else ++k; continue; }
        std::size_t i1 = i, k1 = k;
        while (i1 < sa.size() && sa[i1].key == key) ++i1;
        while (k1 < sb.size() && sb[k1].key == key) ++k1;
        if (i1 - i == k1 - k)
            for (std::size_t q = 0; q < i1 - i; ++q) {
                if (sa[i + q].p->count != sb[k + q].p->count) continue;
                const HalfPiece u = half_piece(a, *sa[i + q].p), v = half_piece(b, *sb[k + q].p);
                if (!(u.area > 0.00005f && v.area > 0.5f * u.area && v.area < 2.0f * u.area) || std::fabs(v.x - u.x) > 240 || std::fabs(v.y - u.y) > 180) continue;
                p.push_back({u.x - 320.0, u.y - 240.0, static_cast<double>(v.x) - u.x, static_cast<double>(v.y) - u.y, std::min<double>(u.area, 0.02)});  // no single wall decides
            }
        i = i1; k = k1;
    }
    if (p.size() < 12) return;
    const auto middle = [&](double Pair::*m) {
        by.clear();
        double all = 0, half = 0;
        for (const Pair& q : p) by.push_back({q.*m, q.area}), all += q.area;
        std::sort(by.begin(), by.end());
        for (const auto& [v, area] : by) if ((half += area) * 2 >= all) return v;
        return 0.0;
    };
    w.x[0] = middle(&Pair::dx); w.y[0] = middle(&Pair::dy);
    double within = 40;
    for (int n = 0; n < 4; ++n) {
        double m[3][5] = {};
        off.clear();
        for (const Pair& q : p) {
            const double ex = q.dx - (w.x[0] + w.x[1] * q.x + w.x[2] * q.y), ey = q.dy - (w.y[0] + w.y[1] * q.x + w.y[2] * q.y), e = std::hypot(ex, ey);
            if (e > within) continue;
            off.push_back(e);
            const double c[3] = {1, q.x, q.y};
            for (int r = 0; r < 3; ++r) { for (int j = 0; j < 3; ++j) m[r][j] += q.area * c[r] * c[j]; m[r][3] += q.area * c[r] * q.dx; m[r][4] += q.area * c[r] * q.dy; }
        }
        if (off.size() < 12) return;
        for (int r = 0; r < 3; ++r) {
            int best = r;
            for (int j = r + 1; j < 3; ++j) if (std::fabs(m[j][r]) > std::fabs(m[best][r])) best = j;
            if (std::fabs(m[best][r]) < 1e-9) return;
            std::swap(m[r], m[best]);
            for (int j = 0; j < 3; ++j) {
                if (j == r) continue;
                const double g = m[j][r] / m[r][r];
                for (int c = r; c < 5; ++c) m[j][c] -= g * m[r][c];
            }
        }
        for (int r = 0; r < 3; ++r) w.x[r] = m[r][3] / m[r][r], w.y[r] = m[r][4] / m[r][r];
        std::nth_element(off.begin(), off.begin() + static_cast<std::ptrdiff_t>(off.size() / 2), off.end());
        within = std::clamp(3 * off[off.size() / 2], 3.0, 40.0);
    }
    w.ok = true;
}
// One material's strips before, between and after. missing: stands in both of the game's pictures with nothing of it between the two. more: something between them that neither of the two brings there. shifted: pairs that have another number in the one than in the other.
struct HalfGroup { const dr::Frame* f; const HalfStrip* s; std::size_t n; };
void half_along(const HalfWay& w, const HalfGroup& a, const HalfGroup& h, const HalfGroup& b, double& missing, double& more, std::uint32_t& shifted) {
    constexpr float kLeast = 0.00002f;
    static std::vector<HalfPiece> now, then, alone;
    static std::vector<char> used, taken;
    const auto moved = [&](const dr::Frame& f, const dr::Polygon& p, double share) {
        StripSum s;
        ScreenPoint t[3] = {};
        for (std::uint32_t i = 0; i < p.count; ++i) {
            const auto& v = f.vertices[p.first + i];
            const ScreenPoint d = w.at(v.x, v.y);
            t[0] = t[1]; t[1] = t[2]; t[2] = {v.x + share * d.x, v.y + share * d.y};
            if (i > 1) tri_add_cut(t, s);
        }
        return s.area > 0 ? HalfPiece{static_cast<float>(s.x / s.area), static_cast<float>(s.y / s.area), static_cast<float>(s.area)} : HalfPiece{};
    };
    const auto nearest = [](const std::vector<HalfPiece>& in, const std::vector<char>& gone, const HalfPiece& to, float within) {
        std::size_t at = ~std::size_t{0};
        float best = within * within;
        for (std::size_t t = 0; t < in.size(); ++t) {
            if (gone[t] || !(in[t].area > 0.4f * to.area && in[t].area < 2.5f * to.area)) continue;
            const float dx = in[t].x - to.x, dy = in[t].y - to.y, d = dx * dx + dy * dy;
            if (d <= best) best = d, at = t;
        }
        return at;
    };
    now.clear(); then.clear(); alone.clear();
    for (std::size_t t = 0; t < h.n; ++t) now.push_back(half_piece(*h.f, *h.s[t].p));
    for (std::size_t t = 0; t < b.n; ++t) then.push_back(half_piece(*b.f, *b.s[t].p));
    taken.assign(h.n, 0); used.assign(b.n, 0);
    missing = more = 0;
    shifted = 0;
    const auto far_ = [&](const HalfPiece& p) { const ScreenPoint d = w.at(p.x, p.y); return static_cast<float>(std::hypot(d.x, d.y)); };
    for (std::size_t t = 0; t < a.n; ++t) {
        const HalfPiece x = half_piece(*a.f, *a.s[t].p), e = moved(*a.f, *a.s[t].p, 1.0), m = moved(*a.f, *a.s[t].p, 0.5);
        const float way = far_(x);
        const std::size_t n = e.area > kLeast ? nearest(then, used, e, 4.0f + 0.15f * way) : ~std::size_t{0};
        if (n == ~std::size_t{0}) { if (m.area > 0) alone.push_back(m); continue; }  // it leaves the view, or cannot be told
        used[n] = 1;
        if (n != t) ++shifted;
        const std::size_t at = nearest(now, taken, m, 2.0f + 0.25f * way);
        if (at != ~std::size_t{0}) taken[at] = 1;
        else if (x.area > kLeast) missing += std::min(x.area, then[n].area);
    }
    for (std::size_t t = 0; t < b.n; ++t)
        if (!used[t]) if (const HalfPiece m = moved(*b.f, *b.s[t].p, -0.5); m.area > 0) alone.push_back(m);
    for (std::size_t t = 0; t < h.n; ++t) {
        if (taken[t] || !(now[t].area > kLeast)) continue;
        const float room = 4.0f + 0.25f * far_(now[t]);
        if (std::none_of(alone.begin(), alone.end(), [&](const HalfPiece& m) { return std::hypot(m.x - now[t].x, m.y - now[t].y) <= room; })) more += now[t].area;
    }
}
void half_sums(const dr::Frame& f, const std::vector<HalfStrip>& s, HalfSums& out) {
    out.of.clear();
    out.pieces.clear();
    for (std::size_t i = 0; i < s.size();) {
        HalfSum q{s[i].key, 0, s[i].p->tcw, 0, static_cast<std::uint32_t>(out.pieces.size())};
        for (; i < s.size() && s[i].key == q.key; ++i) {
            StripSum a;
            strip_add(f, *s[i].p, a);
            ++q.n;
            q.area += a.area;
            out.pieces.push_back(a.area > 0 ? HalfPiece{static_cast<float>(a.x / a.area), static_cast<float>(a.y / a.area), static_cast<float>(a.area)} : HalfPiece{});
        }
        out.of.push_back(q);
    }
}
// ---- Does the in-between picture lack something that stands? ----
// The look ahead is made in the same way as the half step: what the one leaves out, the other leaves out too, and then the picture between them looks right
// (found 2026-12-25 at the second QTE machine, whose lit letters blinked). Only the game's next picture tells. So each one is held against the one before it:
// where both have the same number of strips of a material and the in-between picture had another number, the strips are looked at one by one. One that stands
// in both, with nothing at the place between the two, was missing; one in the in-between picture with none near it in either was too much. (Until 2026-12-25,
// 09:15 the numbers alone decided: cuts, and leaves that turn their edge to the view, looked like faults.) Once is no more than one odd picture, for example
// at the edge of the view; twice within kHalfOddSpan steps is a fault that would blink, and no in-between picture is shown until it has been gone for that long.
constexpr double kHalfOdd = 0.001;  // of the screen
constexpr unsigned kHalfOddSpan = 16;
std::FILE* half_ahead_log();
double half_odd(const HalfSums& sa, const HalfSums& sh, const HalfSums& sb, HalfFault& worst) {
    const std::vector<HalfSum>&a = sa.of, &h = sh.of, &b = sb.of;
    double all = 0;
    std::size_t i = 0, j = 0, k = 0;
    const auto seen = [&](const HalfSum& x, const char* what, double area) {
        if (area <= 0.0001) return;
        all += area;
        if (area > worst.area) worst = {what, x.tcw, area, static_cast<double>(x.n)};
    };
    // As many strips in x as in z and another number in y (y may be null: none). Both have to say so, the single strips and how much of the screen the material
    // covers in all: strips that are cut in another way (at the edge, close to the eye) have their middle elsewhere, and cover as much as before.
    const auto one_by_one = [&](const HalfSum& x, const HalfSum* y, const HalfSum& z) {
        double missing = 0, more = 0;
        half_one_by_one({sa.pieces.data() + x.first, x.n}, {y ? sh.pieces.data() + y->first : nullptr, y ? y->n : 0u}, {sb.pieces.data() + z.first, z.n}, missing, more);
        const double mean = 0.5 * (x.area + z.area), there = y ? y->area : 0.0;
        seen(x, "missing", std::min(missing, mean - there));
        seen(x, "too much", std::min(more, there - mean));
    };
    while (i < a.size() || j < h.size()) {
        const std::uint64_t key = std::min(i < a.size() ? a[i].key : ~0ull, j < h.size() ? h[j].key : ~0ull);
        while (k < b.size() && b[k].key < key) ++k;
        const HalfSum *x = i < a.size() && a[i].key == key ? &a[i] : nullptr, *y = j < h.size() && h[j].key == key ? &h[j] : nullptr, *z = k < b.size() && b[k].key == key ? &b[k] : nullptr;
        if (x && z && x->n == z->n && (!y || y->n != x->n)) one_by_one(*x, y, *z);
        else if (!x && !z && y) seen(*y, "too much", y->area);
        i += x != nullptr; j += y != nullptr;
    }
    return all;
}
// Before half_between, with its sorted strips. True: the in-between picture of this step is not to be shown.
bool half_odd_step(HalfAhead& g, const dr::Frame& a, const std::vector<HalfStrip>& sa, const dr::Frame& h, const std::vector<HalfStrip>& sh) {
    std::swap(g.real, g.real_before); std::swap(g.half, g.half_before);
    half_sums(a, sa, g.real); half_sums(h, sh, g.half);
    const bool next = g.sums_pass + 1 == g_pass, passed = std::exchange(g.passed, false);
    g.sums_pass = g_pass;
    g.odd <<= 1;
    if (next) {
        HalfFault worst;
        const double area = half_odd(g.real_before, g.half_before, g.real, worst);
        if (area > 0 && half_ahead_log())
            std::fprintf(half_ahead_log(), "M %llu %.4f %s %08x %.4f of %.0f strips%s\n", g_vblank, area, worst.what, worst.tcw, worst.area, worst.by, passed ? "" : ", refused before");
        if (passed && area >= kHalfOdd) {  // (the others were refused for it: the look ahead did not lack it)
            g.odd |= 1u;
            ++g.odd_steps;
        }
        const bool now = std::popcount(g.odd & ((1u << kHalfOddSpan) - 1u)) >= 2;
        if (now && !g.odd_now)
            std::fprintf(stderr, "shenmue1: half step: vblank %llu: the in-between pictures have something %s that stands in the game's own, %.3f of the screen, texture %08x: none are shown until that is over\n",
                         g_vblank, worst.what ? worst.what : "wrong", area, worst.tcw);
        g.odd_now = now;
    }
    return g.odd_now;
}
// <triangles>
// ---- The same triangles, in whatever order and strips (dreamcomp, 2026-12-29) ----
// Strip against strip in their order says nothing where the game draws the same pieces in another order, splits a body's strips elsewhere because another side of it is turned to the view, or cuts a wall otherwise at the edge of the view. In quick turns
// one in-between picture in eight was refused for that and stood right. So before a material counts as wrong its triangles are looked at one by one, by two rules, each at least as strict as the one for strips:
// * What stands in the world has one place in it. The views of the three pictures are known (eye, target, roll, opening), so a point of the in-between picture can be carried into the game's picture before and into the one after. There the same texture place has to stand
//   on the same spot, to a third of a point, at the same depth and in the same colour. And what stands on one spot in both of the game's pictures has to be on it in the in-between one, wherever that shows the spot. How the pieces are cut and ordered does not matter.
// * What moves is known by its three places on the texture, which come from the model and are the same words in all three pictures: every corner has to be between its two places, by the rule for the strips.
// All else counts with its area.
struct HalfCam { double r[3] = {}, u[3] = {}, f[3] = {}, e[3] = {}, fx = 0, fy = 0; bool ok = false; };  // right, up, forward, the eye; the scales on the screen
HalfCam half_cam(const float (&eye)[3], const float (&target)[3], const std::uint32_t (&angle)[6], float wide) {
    HalfCam c;
    double l = 0;
    for (int i = 0; i < 3; ++i) c.e[i] = eye[i], c.f[i] = static_cast<double>(target[i]) - eye[i], l += c.f[i] * c.f[i];
    const double open = (angle[2] & 0xFFFFu) * 3.14159265358979323846 / 65536.0, side = std::hypot(c.f[0], c.f[2]);  // half of the opening, side to side in 4:3
    if (!(l > 1e-8) || !(side > 1e-6) || !(open > 0.01 && open < 1.5)) return c;
    for (double& x : c.f) x /= std::sqrt(l);
    const double r[3] = {-c.f[2], 0, c.f[0]}, n = std::hypot(r[0], r[2]);
    double p[3] = {r[0] / n, 0, r[2] / n}, q[3] = {p[1] * c.f[2] - p[2] * c.f[1], p[2] * c.f[0] - p[0] * c.f[2], p[0] * c.f[1] - p[1] * c.f[0]};
    const double roll = static_cast<std::int16_t>(angle[3]) * 3.14159265358979323846 / 32768.0, cs = std::cos(roll), sn = std::sin(roll);
    for (int i = 0; i < 3; ++i) c.r[i] = cs * p[i] + sn * q[i], c.u[i] = cs * q[i] - sn * p[i];
    c.fy = 320.0 / std::tan(open);
    c.fx = c.fy / wide;
    c.ok = true;
    return c;
}
HalfCam g_half_cams[3];  // of the last picture, the in-between one and the next, for half_between
struct HalfCarry {  // from one picture into another: where is a point that stands in the world?
    double m[3][3] = {}, t[3] = {}, fx0 = 1, fy0 = 1, fx1 = 1, fy1 = 1;
    bool ok = false;
    HalfCarry() = default;
    HalfCarry(const HalfCam& a, const HalfCam& b) : fx0(a.fx), fy0(a.fy), fx1(b.fx), fy1(b.fy), ok(a.ok && b.ok) {
        const double* const to[3] = {b.r, b.u, b.f};
        for (int i = 0; i < 3; ++i) {
            m[i][0] = m[i][1] = m[i][2] = t[i] = 0;
            for (int k = 0; k < 3; ++k) m[i][0] += to[i][k] * a.r[k], m[i][1] += to[i][k] * a.u[k], m[i][2] += to[i][k] * a.f[k], t[i] += to[i][k] * (a.e[k] - b.e[k]);
        }
    }
    bool operator()(double x, double y, double z, double& ox, double& oy, double& oz) const {  // z is one over the distance, as in the lists
        const double Z = 1 / z, X = (x - 320) * Z / fx0, Y = (240 - y) * Z / fy0, d = m[2][0] * X + m[2][1] * Y + m[2][2] * Z + t[2];
        if (!(d > 0.02)) return false;
        ox = 320 + fx1 * (m[0][0] * X + m[0][1] * Y + m[0][2] * Z + t[0]) / d;
        oy = 240 - fy1 * (m[1][0] * X + m[1][1] * Y + m[1][2] * Z + t[1]) / d;
        oz = 1 / d;
        return true;
    }
};
struct TriCorner { float x, y, z, u, v; std::uint32_t base; };
struct Tri {
    bool wheel = false;  // let go with the others of its wheel
    std::uint64_t name = 0;  // its three places on the texture and which way round they go: the same words in every picture, because they come from the model
    TriCorner c[3];
    float area = 0, lost = 0;  // of the screen (none where it is turned away and not drawn); how much of it stands on one spot in the game's pictures and is not there in the in-between one
    std::uint32_t n = 0, strip = 0;
    bool right = false, taken = false;  // nothing is wrong with it; it has its counterparts in both of the others
};
std::uint64_t corner_word(const TriCorner& c) { return static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(c.u)) << 32 | std::bit_cast<std::uint32_t>(c.v); }
void half_tris(const dr::Frame& f, const HalfStrip* s, std::size_t n, std::vector<Tri>& out) {
    out.clear();
    for (std::size_t q = 0; q < n; ++q) {
        const std::uint32_t mode = (s[q].p->isp >> 27) & 3u;  // 2 and 3: what goes round the one way or the other on the screen is not drawn (renderer.cpp, cull_flags)
        for (std::uint32_t i = 2; i < s[q].p->count; ++i) {
            Tri t;
            for (std::uint32_t k = 0; k < 3; ++k) {
                const auto& v = f.vertices[s[q].p->first + i - 2 + k];
                t.c[k] = {v.x, v.y, v.z, v.u, v.v, v.base};
            }
            if (i & 1) std::swap(t.c[0], t.c[1]);  // every second triangle of a strip goes the other way round
            const double round = (static_cast<double>(t.c[1].x) - t.c[0].x) * (static_cast<double>(t.c[2].y) - t.c[0].y) - (static_cast<double>(t.c[2].x) - t.c[0].x) * (static_cast<double>(t.c[1].y) - t.c[0].y);
            if (mode < 2 && round < 0) std::swap(t.c[0], t.c[1]);  // drawn either way: the game leaves out what is turned away by itself, so its strips begin now with this corner, now with the next, and only the screen says which way round
            if (mode < 2 || (mode == 2 ? round > 0 : round < 0)) {
                StripSum a;
                const ScreenPoint p[3] = {{t.c[0].x, t.c[0].y}, {t.c[1].x, t.c[1].y}, {t.c[2].x, t.c[2].y}};
                tri_add_cut(p, a);
                t.area = static_cast<float>(a.area);
            }
            // the same corner first, whichever the strip begins with
            const std::uint64_t w[3] = {corner_word(t.c[0]), corner_word(t.c[1]), corner_word(t.c[2])};
            int first = 0;
            for (int k = 1; k < 3; ++k)
                for (int d = 0; d < 3; ++d)
                    if (const std::uint64_t x = w[(k + d) % 3], y = w[(first + d) % 3]; x != y) { if (x < y) first = k; break; }
            std::rotate(t.c, t.c + first, t.c + 3);
            t.name = 0xcbf29ce484222325ull;
            for (const TriCorner& c : t.c) { t.name ^= corner_word(c); t.name *= 0x9E3779B97F4A7C15ull; t.name ^= t.name >> 29; }
            t.n = static_cast<std::uint32_t>(out.size());
            t.strip = static_cast<std::uint32_t>(q);
            out.push_back(t);
        }
    }
    std::sort(out.begin(), out.end(), [](const Tri& x, const Tri& y) { return x.name != y.name ? x.name < y.name : x.n < y.n; });
}
constexpr float kHalfColour = 12.0f;  // of 255
bool colours_near(std::uint32_t a, std::uint32_t b) {
    for (int s = 0; s < 32; s += 8) if (std::fabs(static_cast<float>((a >> s) & 0xFFu) - static_cast<float>((b >> s) & 0xFFu)) > kHalfColour) return false;
    return true;
}
// How far outside the span between its two places a corner stands; 0: right, by the rule for the strips.
float corner_out(float ax, float ay, float hx, float hy, float bx, float by) {
    if (std::fabs(ax) > 3000 || std::fabs(bx) > 3000 || std::fabs(ay) > 3000 || std::fabs(by) > 3000) return 0;
    const auto past = [](float p, float q, float r) { return std::max(std::min(p, r) - q, q - std::max(p, r)); };
    const float dx = bx - ax, dy = by - ay, out = std::max(past(ax, hx, bx), past(ay, hy, by));
    return out > 2.0f && out > 0.25f * std::sqrt(dx * dx + dy * dy) ? out : 0.0f;
}
float tri_out(const Tri& a, const Tri& h, const Tri& b) {
    float out = 0;
    for (int k = 0; k < 3; ++k) {
        out = std::max(out, corner_out(a.c[k].x, a.c[k].y, h.c[k].x, h.c[k].y, b.c[k].x, b.c[k].y));
        for (int s = 0; s < 32; s += 8) {
            const auto of = [s](std::uint32_t w) { return static_cast<float>((w >> s) & 0xFFu); };
            const float p = of(a.c[k].base), q = of(h.c[k].base), r = of(b.c[k].base);
            if (std::max(std::min(p, r) - q, q - std::max(p, r)) > kHalfColour) out = std::max(out, 1000.0f);
        }
    }
    return out;
}
// The same without the view's own way: a and b are the two places as they would be seen from where the in-between picture was taken. A body that goes along with the view describes a bow on the screen; in the world it has to be in the middle, to 2 points or a quarter of the way.
// One that was held where it was, while the view went on, is half of the way off. The way is the shorter one of the two, in the world or on the screen (from sa to sb): what goes along with the view at arm's length goes far in the world and hardly moves on the screen.
bool tri_middle(const Tri& a, const Tri& h, const Tri& b, const Tri& sa, const Tri& sb, float part = 0.25f) {
    for (int k = 0; k < 3; ++k) {
        const float ax = a.c[k].x, ay = a.c[k].y, bx = b.c[k].x, by = b.c[k].y;
        if (std::fabs(ax) > 3000 || std::fabs(bx) > 3000 || std::fabs(ay) > 3000 || std::fabs(by) > 3000) return false;
        const float way = std::min(std::hypot(bx - ax, by - ay), std::hypot(sb.c[k].x - sa.c[k].x, sb.c[k].y - sa.c[k].y));
        if (std::hypot(h.c[k].x - 0.5f * (ax + bx), h.c[k].y - 0.5f * (ay + by)) > std::max(2.0f, part * way)) return false;
        for (int s = 0; s < 32; s += 8) {
            const auto of = [s](std::uint32_t w) { return static_cast<float>((w >> s) & 0xFFu); };
            const float p = of(a.c[k].base), q = of(h.c[k].base), r = of(b.c[k].base);
            if (std::max(std::min(p, r) - q, q - std::max(p, r)) > kHalfColour) return false;
        }
    }
    return true;
}
// A piece of a wheel whose picture has no equal pieces (dreamcomp, 2026-12-30: the mopeds and motorcycles that pass outside Dobuita): it turns by a sixth to a third of a circle in a step, so its corners go round and not straight, and the
// in-between picture's stand beside the middle, by as much as one minus the cosine of half the turn of how far they are from the hub. All three are given as seen from the in-between picture's place. The piece is right when it is as large as
// in the game's two, turned by exactly half of what lies between them (to 2 points of the screen and a tenth), and no farther beside the middle than such a turn puts something of its size. One that was held, or went the whole step, is
// turned by nothing or by all of it. Beyond half a circle a step the turn looks like the shorter one the other way: then half of it points to the other side.
bool tri_turned(const Tri& a, const Tri& h, const Tri& b, double fx, double fy) {
    double p[3][3][3], e[3][2][3], f[3][3][3];
    const Tri* const t[3] = {&a, &h, &b};
    for (int q = 0; q < 3; ++q)
        for (int k = 0; k < 3; ++k) {
            const TriCorner& c = t[q]->c[k];
            if (!(c.z > 0) || std::fabs(c.x) > 3000 || std::fabs(c.y) > 3000) return false;
            p[q][k][0] = (c.x - 320.0) / c.z / fx; p[q][k][1] = (240.0 - c.y) / c.z / fy; p[q][k][2] = 1.0 / c.z;
        }
    for (int k = 0; k < 3; ++k)
        for (int s = 0; s < 32; s += 8) {
            const auto of = [s](std::uint32_t w) { return static_cast<float>((w >> s) & 0xFFu); };
            const float x = of(a.c[k].base), y = of(h.c[k].base), z = of(b.c[k].base);
            if (std::max(std::min(x, z) - y, y - std::max(x, z)) > kHalfColour) return false;
        }
    const double room = 2.0 * p[1][0][2] / fx;  // two points of the screen, there
    const auto length = [](const double* v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); };
    double size = 0, sides[3][3];
    for (int q = 0; q < 3; ++q) {
        double third[3];
        for (int i = 0; i < 3; ++i) { e[q][0][i] = p[q][1][i] - p[q][0][i]; e[q][1][i] = p[q][2][i] - p[q][0][i]; third[i] = e[q][1][i] - e[q][0][i]; }
        sides[q][0] = length(e[q][0]); sides[q][1] = length(e[q][1]); sides[q][2] = length(third);
        for (const double l : sides[q]) size = std::max(size, l);
    }
    if (!(size > 0) || size > 1.5) return false;
    for (int q = 1; q < 3; ++q) for (int i = 0; i < 3; ++i) if (std::fabs(sides[q][i] - sides[0][i]) > room + 0.05 * sides[0][i]) return false;
    for (int q = 0; q < 3; q += 2) {  // its own three axes in the game's two
        double* const x = f[q][0]; double* const y = f[q][1]; double* const n = f[q][2];
        const double* const u = e[q][0]; const double* const v = e[q][1];
        n[0] = u[1] * v[2] - u[2] * v[1]; n[1] = u[2] * v[0] - u[0] * v[2]; n[2] = u[0] * v[1] - u[1] * v[0];
        const double lu = length(u), ln = length(n);
        if (!(lu > 1e-6) || !(ln > 1e-3 * size * size)) return false;  // no width: its turn cannot be told
        for (int i = 0; i < 3; ++i) { x[i] = u[i] / lu; n[i] /= ln; }
        y[0] = n[1] * x[2] - n[2] * x[1]; y[1] = n[2] * x[0] - n[0] * x[2]; y[2] = n[0] * x[1] - n[1] * x[0];
    }
    double r[3][3] = {};
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) for (int k = 0; k < 3; ++k) r[i][j] += f[2][k][i] * f[0][k][j];
    const double turn = std::acos(std::clamp(0.5 * (r[0][0] + r[1][1] + r[2][2] - 1.0), -1.0, 1.0)), sine = std::sin(turn);
    if (turn < 0.2 || turn > 2.97) return false;  // less than 11 degrees: the other rules see it as a straight way
    const double w[3] = {(r[2][1] - r[1][2]) / (2 * sine), (r[0][2] - r[2][0]) / (2 * sine), (r[1][0] - r[0][1]) / (2 * sine)};
    constexpr double kPi = 3.14159265358979323846;
    for (int way = 0; way < (turn >= kPi / 2 ? 2 : 1); ++way) {
        const double by = way ? turn / 2 - kPi : turn / 2, c = std::cos(by), s = std::sin(by);
        bool ok = true;
        for (int q = 0; q < 2 && ok; ++q) {
            const double* const v = e[0][q];
            const double along = w[0] * v[0] + w[1] * v[1] + w[2] * v[2], cross[3] = {w[1] * v[2] - w[2] * v[1], w[2] * v[0] - w[0] * v[2], w[0] * v[1] - w[1] * v[0]};
            double off[3];
            for (int i = 0; i < 3; ++i) off[i] = v[i] * c + cross[i] * s + w[i] * along * (1 - c) - e[1][q][i];
            ok = length(off) <= room + 0.1 * sides[0][q];
        }
        for (int k = 0; k < 3 && ok; ++k) {
            double off[3];
            for (int i = 0; i < 3; ++i) off[i] = p[1][k][i] - 0.5 * (p[0][k][i] + p[2][k][i]);
            ok = length(off) <= (1 - c) * size + room;
        }
        if (ok) return true;
    }
    return false;
}
// This triangle, carried into the other picture, and one of the same name there: 2, it lies on it, corner on corner; 1, it has gone there, no farther than a body goes in a step (half a metre); 0, that is another one.
int tri_spot(const HalfCarry& to, const Tri& t, const Tri& there) {
    int how = 2;
    for (int k = 0; k < 3; ++k) {
        double x, y, z;
        if (!to(t.c[k].x, t.c[k].y, t.c[k].z, x, y, z) || !(there.c[k].z > 0)) return 0;
        const TriCorner& o = there.c[k];
        const double room = 0.3 + 0.0005 * (std::fabs(x - 320) + std::fabs(y - 240));
        if (std::fabs(x - o.x) <= room && std::fabs(y - o.y) <= room && std::fabs(z - o.z) <= 0.003 * z && colours_near(t.c[k].base, o.base)) continue;
        const double dx = ((x - 320) / z - (o.x - 320.0) / o.z) / to.fx1, dy = ((y - 240) / z - (o.y - 240.0) / o.z) / to.fy1, dz = 1 / z - 1.0 / o.z;
        if (dx * dx + dy * dy + dz * dz > 0.25) return 0;
        how = 1;
    }
    return how;
}
double tri_far(const HalfCarry& to, const Tri& t, const Tri& there) {  // how far apart the farthest corners of the two are in the world, squared
    double most = 0;
    for (int k = 0; k < 3; ++k) {
        double x, y, z;
        if (!to(t.c[k].x, t.c[k].y, t.c[k].z, x, y, z) || !(there.c[k].z > 0)) return 1e9;
        const TriCorner& o = there.c[k];
        const double dx = ((x - 320) / z - (o.x - 320.0) / o.z) / to.fx1, dy = ((y - 240) / z - (o.y - 240.0) / o.z) / to.fy1, dz = 1 / z - 1.0 / o.z;
        most = std::max(most, dx * dx + dy * dy + dz * dz);
    }
    return most;
}
Tri tri_carry(const HalfCarry& to, Tri t) {  // where the triangle would be seen if it stood still
    for (TriCorner& c : t.c) {
        double x, y, z;
        if (to(c.x, c.y, c.z, x, y, z)) c.x = static_cast<float>(x), c.y = static_cast<float>(y), c.z = static_cast<float>(z);
        else c.x = 1e6f;  // behind the eye: cannot be told
    }
    return t;
}
struct TriPoint { double x, y, z, u, v, c[4]; };
// a point of a triangle on the screen; u, v, colours times z, so that all of it is straight across the screen
TriPoint tri_point(const TriCorner& c) {
    TriPoint p{c.x, c.y, c.z, static_cast<double>(c.u) * c.z, static_cast<double>(c.v) * c.z, {}};
    for (int s = 0; s < 4; ++s) p.c[s] = static_cast<double>((c.base >> (8 * s)) & 0xFFu) * c.z;
    return p;
}
TriPoint tri_mix(const TriPoint& a, const TriPoint& b, double by) {
    TriPoint p{a.x + by * (b.x - a.x), a.y + by * (b.y - a.y), a.z + by * (b.z - a.z), a.u + by * (b.u - a.u), a.v + by * (b.v - a.v), {}};
    for (int s = 0; s < 4; ++s) p.c[s] = a.c[s] + by * (b.c[s] - a.c[s]);
    return p;
}
// Points of what a triangle shows inside the screen: the corners of that part, the middles of its sides and its own middle, each a little inside.
int tri_points(const Tri& t, TriPoint (&out)[24]) {
    TriPoint p[10] = {tri_point(t.c[0]), tri_point(t.c[1]), tri_point(t.c[2])}, q[10];
    int n = 3;
    for (int side = 0; side < 4 && n >= 3; ++side) {
        const auto in = [side](const TriPoint& a) { return side == 0 ? a.x : side == 1 ? 640.0 - a.x : side == 2 ? a.y : 480.0 - a.y; };
        int k = 0;
        for (int i = 0; i < n && k < 9; ++i) {
            const TriPoint &a = p[i], &b = p[(i + 1) % n];
            const double da = in(a), db = in(b);
            if (da >= 0) q[k++] = a;
            if ((da >= 0) != (db >= 0)) q[k++] = tri_mix(a, b, da / (da - db));
        }
        n = k;
        std::copy(q, q + n, p);
    }
    if (n < 3) return 0;
    TriPoint m = p[0];
    for (int i = 1; i < n; ++i) m = tri_mix(m, p[i], 1.0 / (i + 1));
    int k = 0;
    out[k++] = m;
    for (int i = 0; i < n; ++i) out[k++] = tri_mix(p[i], m, 0.02);
    for (int i = 0; i < n; ++i) out[k++] = tri_mix(tri_mix(p[i], p[(i + 1) % n], 0.5), m, 0.02);
    return k;
}
// The triangles of one picture by where they are on the screen (and as far beyond its edges as a quick turn goes in a step).
struct TriField {
    static constexpr int kAcross = 20, kDown = 16;
    static constexpr double kLeft = -320, kTop = -240, kWide = 64, kHigh = 60;
    std::vector<std::uint32_t> first, in;
    const std::vector<Tri>* of = nullptr;
    void set(const std::vector<Tri>& t) {
        of = &t;
        first.assign(kAcross * kDown + 1, 0);
        const auto each = [&](auto&& fn) {
            for (std::uint32_t i = 0; i < t.size(); ++i) {
                const TriCorner* c = t[i].c;
                const auto lo = [](float a, float b, float d) { return std::min({a, b, d}); };
                const auto hi = [](float a, float b, float d) { return std::max({a, b, d}); };
                const int x0 = cell(lo(c[0].x, c[1].x, c[2].x) - 1, kLeft, kWide, kAcross), x1 = cell(hi(c[0].x, c[1].x, c[2].x) + 1, kLeft, kWide, kAcross);
                const int y0 = cell(lo(c[0].y, c[1].y, c[2].y) - 1, kTop, kHigh, kDown), y1 = cell(hi(c[0].y, c[1].y, c[2].y) + 1, kTop, kHigh, kDown);
                for (int y = y0; y <= y1; ++y) for (int x = x0; x <= x1; ++x) fn(static_cast<std::uint32_t>(y * kAcross + x), i);
            }
        };
        each([&](std::uint32_t at, std::uint32_t) { ++first[at + 1]; });
        for (std::size_t i = 1; i < first.size(); ++i) first[i] += first[i - 1];
        in.resize(first.back());
        static std::vector<std::uint32_t> next;
        next.assign(first.begin(), first.end() - 1);
        each([&](std::uint32_t at, std::uint32_t i) { in[next[at]++] = i; });
    }
    static int cell(double v, double from, double size, int n) { return std::clamp(static_cast<int>(std::floor(std::clamp((v - from) / size, -1.0, 1000.0))), 0, n - 1); }
    // On how many of these triangles is the point p, seen here at x, y, z, at its own place of the texture and in its colour? No more than `most` are looked for.
    int on(const TriPoint& p, double x, double y, double z, int most) const {
        const std::uint32_t at = static_cast<std::uint32_t>(cell(y, kTop, kHigh, kDown) * kAcross + cell(x, kLeft, kWide, kAcross));
        const double pu = p.u / p.z, pv = p.v / p.z;
        int n = 0;
        for (std::uint32_t i = first[at]; i < first[at + 1]; ++i) {
            const Tri& t = (*of)[in[i]];
            if (!(t.area > 0)) continue;  // not drawn
            const TriCorner *a = &t.c[0], *b = &t.c[1], *c = &t.c[2];
            const double abx = static_cast<double>(b->x) - a->x, aby = static_cast<double>(b->y) - a->y, acx = static_cast<double>(c->x) - a->x, acy = static_cast<double>(c->y) - a->y, d = abx * acy - aby * acx;
            if (std::fabs(d) < 0.02) continue;  // seen from its edge
            const double px = x - a->x, py = y - a->y, lb = (px * acy - py * acx) / d, lc = (abx * py - aby * px) / d, la = 1 - lb - lc, room = 0.35 / std::fabs(d);
            if (lb < -room * std::hypot(acx, acy) || lc < -room * std::hypot(abx, aby) || la < -room * std::hypot(acx - abx, acy - aby)) continue;
            const double w = la * a->z + lb * b->z + lc * c->z;
            if (std::fabs(w - z) > 0.003 * z) continue;
            if (std::fabs((la * a->z * a->u + lb * b->z * b->u + lc * c->z * c->u) / w - pu) > 0.006 || std::fabs((la * a->z * a->v + lb * b->z * b->v + lc * c->z * c->v) / w - pv) > 0.006) continue;
            bool same = true;
            for (int s = 0; s < 4 && same; ++s) {
                const auto of_ = [s](const TriCorner* q) { return static_cast<double>((q->base >> (8 * s)) & 0xFFu) * q->z; };
                same = std::fabs((la * of_(a) + lb * of_(b) + lc * of_(c)) / w - p.c[s] / p.z) <= kHalfColour;
            }
            if (same && ++n >= most) break;
        }
        return n;
    }
};
// Only while the safety check holds nothing back (half_step_check = off, or Shift + F4). With it on the pictures are judged by their strips alone, as in every version from 29 December 2026, 17:17 on: each picture more that is
// shown is a change of light more that the check has to count, and the long rounds with it on were passed without this look.
bool half_by_triangles() {
    static const int way = [] { const char* e = std::getenv("DREAM_S1_HALF_TRIANGLES"); return !e || !*e ? -1 : *e != '0' ? 1 : 0; }();  // testing: 0 = never, 1 = with the safety check on too
    if (way >= 0) return way != 0;
    const auto& lets = dream::host::host_controls().extra_net_lets;
    return lets && lets();
}
struct TriTell { double missing = 0, wrong = 0; std::uint32_t stand = 0, move = 0, beside = 0, left = 0; };
double half_triangles(const HalfGroup& ga, const HalfGroup& gh, const HalfGroup& gb, TriTell& tell, bool closer = false) {  // closer: the strips' rule has found no fault
    constexpr float kLeast = 0.000002f;
    constexpr float kPiece = 0.05f;
    constexpr float kFlat = 20.0f;  // nearer than five centimetres nothing of the world is drawn: that is a sheet on the screen
    static std::vector<Tri> a, h, b;
    static TriField fa, fh, fb;
    tell = {};
    const double cannot_tell = closer ? 0.0 : 1.0;  // then the strips' rule stands
    const HalfGroup& any = gh.n ? gh : ga.n ? ga : gb;
    if (!any.n || !(any.s[0].p->pcw & 8u)) return cannot_tell;  // without a texture nothing tells the triangles apart
    const auto& clear = any.f->lists[2];
    const bool through = !clear.empty() && any.s[0].p >= clear.data() && any.s[0].p < clear.data() + clear.size();  // it lets through what is behind it: there it matters how many lie on one another
    half_tris(*ga.f, ga.s, ga.n, a); half_tris(*gh.f, gh.s, gh.n, h); half_tris(*gb.f, gb.s, gb.n, b);
    if (a.size() + h.size() + b.size() > 12000) return 1.0;
    // The sky is a sheet ten kilometres off that goes along with the eye: it has no spot in the world, and its parts come and go.
    const auto far_off = [](const std::vector<Tri>& l) { return std::all_of(l.begin(), l.end(), [](const Tri& t) { return t.c[0].z < 1.0f / 5000; }); };
    if (far_off(a) && far_off(h) && far_off(b)) return cannot_tell;
    const HalfCarry ha(g_half_cams[1], g_half_cams[0]), hb(g_half_cams[1], g_half_cams[2]), ab(g_half_cams[0], g_half_cams[2]), ah(g_half_cams[0], g_half_cams[1]), bh(g_half_cams[2], g_half_cams[1]), ba(g_half_cams[2], g_half_cams[0]);
    const bool known = ha.ok && hb.ok;
    const auto flat = [](const Tri& t) { return t.c[0].z > kFlat || t.c[1].z > kFlat || t.c[2].z > kFlat; };
    const auto from = [](std::vector<Tri>& in, std::uint64_t name) { return std::lower_bound(in.begin(), in.end(), name, [](const Tri& x, std::uint64_t n) { return x.name < n; }); };
    if (std::none_of(a.begin(), a.end(), [&](const Tri& t) { const auto o = from(b, t.name); return o != b.end() && o->name == t.name; })) return cannot_tell;  // its texture runs: no triangle has a name that stays
    // First, one for one, what is in all three pictures: at the same place of the screen (what is drawn flat, and everything while the view stands still), or on one spot in the world.
    const auto on_screen = [](const Tri& x, const Tri& y) {
        for (int k = 0; k < 3; ++k) if (std::fabs(x.c[k].x - y.c[k].x) > 0.02f || std::fabs(x.c[k].y - y.c[k].y) > 0.02f || !colours_near(x.c[k].base, y.c[k].base)) return false;
        return true;
    };
    for (int way = 0; way < (known ? 2 : 1); ++way) {
        const auto same = [&](const Tri& t, const Tri& o, const HalfCarry& to) { return way ? tri_spot(to, t, o) == 2 : on_screen(t, o); };
        for (Tri& t : h) {
            if (t.taken || (way && flat(t))) continue;
            for (auto x = from(a, t.name); x != a.end() && x->name == t.name && !t.taken; ++x)
                if (!x->taken && same(t, *x, ha))
                    for (auto y = from(b, t.name); y != b.end() && y->name == t.name && !t.taken; ++y)
                        if (!y->taken && same(t, *y, hb)) t.right = t.taken = x->right = x->taken = y->right = y->taken = true, ++tell.stand;
        }
    }
    // After-images (dreamcomp, 2026-12-30). A limb in a blow is drawn five or seven times, as thin as glass, where it has just been. The game works out two places a step, so from one picture to the next the row goes on by
    // two, and in the in-between picture by one: one for one, that leaves copies over in each of the three. The row is right when every copy left over in the in-between picture lies on one of the game's two, on another each
    // (3 cm in the world; the older a copy, the thinner), and when of what only one of the two has, a part is met and the other not: some of what goes is still there, some of what comes is there already (a row goes on by one or by three of its four places before the middle: over all of them between a fifth and four fifths). A row that was held,
    // or went the whole step, meets all of the one and nothing of the other, and one that lacks a copy leaves it over on one spot in both.
    bool row_right = false;
    if (known && through) {
        static std::vector<Tri*> la, lh, lb, gone;
        static std::vector<std::pair<Tri*, Tri*>> met;
        met.clear(); gone.clear();
        std::size_t on[2] = {}, off[2] = {}, rows[2] = {};
        const auto like = [](const Tri& x, const Tri& y) {
            for (int k = 0; k < 3; ++k)
                for (int s = 0; s < 32; s += 8)
                    if (std::abs(static_cast<int>((x.c[k].base >> s) & 0xFFu) - static_cast<int>((y.c[k].base >> s) & 0xFFu)) > 48) return false;
            return true;
        };
        for (std::size_t j = 0; j < h.size();) {
            const std::uint64_t name = h[j].name;
            std::size_t stand = 0, n[2] = {};
            la.clear(); lh.clear(); lb.clear();
            for (; j < h.size() && h[j].name == name; ++j) { if (h[j].taken) ++stand; else lh.push_back(&h[j]); }
            for (auto o = from(a, name); o != a.end() && o->name == name; ++o) if (!o->taken) la.push_back(&*o);
            for (auto o = from(b, name); o != b.end() && o->name == name; ++o) if (!o->taken) lb.push_back(&*o);
            if (lh.empty() || std::max({la.size(), lh.size(), lb.size()}) > 32) continue;
            const std::size_t first = met.size();
            bool all = true;
            for (Tri* t : lh) {
                Tri* best = nullptr;
                double d = 0.0009;
                int side = 0;
                if (!flat(*t))
                    for (int q = 0; q < 2; ++q)
                        for (Tri* o : q ? lb : la)
                            if (!o->taken && like(*t, *o)) if (const double x = tri_far(q ? hb : ha, *t, *o); x < d) d = x, best = o, side = q;
                if (!best) { all = false; break; }
                best->taken = true;
                met.push_back({t, best});
                ++n[side];
            }
            const std::size_t rest[2] = {la.size() - n[0], lb.size() - n[1]};
            for (int q = 0; q < 2; ++q) all = all && (n[q] + rest[q] <= 2 || std::min(n[q], rest[q]) > 0);
            for (const Tri* x : la) for (const Tri* y : lb) all = all && (x->taken || y->taken || tri_spot(ab, *x, *y) != 2);
            if (!all) {
                for (std::size_t k = first; k < met.size(); ++k) met[k].second->taken = false;
                met.resize(first);
                continue;
            }
            ++rows[stand ? 0 : 1];  // most of its triangles have a copy that stands in all three
            for (int q = 0; q < 2; ++q) { on[q] += n[q]; off[q] += rest[q]; }
            for (Tri* o : la) if (!o->taken) gone.push_back(o);
            for (Tri* o : lb) if (!o->taken) gone.push_back(o);
        }
        const auto even = [](std::size_t x, std::size_t y) { return x + y > 0 && 4 * std::min(x, y) >= std::max(x, y); };
        const bool row = !met.empty() && rows[0] >= 2 * rows[1] && even(on[0], off[0]) && even(on[1], off[1]);
        for (const auto& [t, o] : met) {
            o->taken = row;
            if (row) t->right = t->taken = o->right = true, ++tell.move;
        }
        if (row) for (Tri* o : gone) o->right = true;
        row_right = row && met.size() >= 12;
    }
    const auto outside = [](double x, double y) { return x < 0 || x > 640 || y < 0 || y > 480; };
    if (known) {
        fa.of = fh.of = fb.of = nullptr;  // sorted by place only when a triangle has to be looked for there
        const auto field = [](TriField& f, const std::vector<Tri>& t) -> const TriField& { if (!f.of) f.set(t); return f; };
        const auto named = [&](std::vector<Tri>& in, const Tri& t, const HalfCarry& to) {  // the best that those of the same name say
            int how = 0;
            for (auto o = from(in, t.name); o != in.end() && o->name == t.name && how < 2; ++o) if (!o->taken) how = std::max(how, tri_spot(to, t, *o));
            return how;
        };
        TriPoint p[24];
        // Each other triangle of the in-between picture: does it stand where one of the two has it, be it cut otherwise?
        for (Tri& t : h) {
            if (t.right || t.area <= kLeast || flat(t)) continue;
            const int in_a = named(a, t, ha), in_b = named(b, t, hb);
            if (in_a == 1 || in_b == 1) continue;  // it moves, be it only in one of the two halves of the step
            if (in_a == 2 || in_b == 2) { t.right = true; ++tell.stand; continue; }
            const int n = tri_points(t, p);
            int on = 0;
            for (int i = 0; i < n; ++i) {
                double x, y, z;
                const int most = through ? field(fh, h).on(p[i], p[i].x, p[i].y, p[i].z, 8) : 1;
                on += (ha(p[i].x, p[i].y, p[i].z, x, y, z) && field(fa, a).on(p[i], x, y, z, most) >= most) || (hb(p[i].x, p[i].y, p[i].z, x, y, z) && field(fb, b).on(p[i], x, y, z, most) >= most);
            }
            if (on * 5 < n * 4) continue;  // it does not stand there: perhaps it moves
            t.right = true;
            ++tell.stand;
            tell.wrong += t.area * static_cast<float>(n - on) / static_cast<float>(n);
        }
        // What stands on one spot in both of the game's pictures: is it there in the in-between one?
        const auto lacks = [&](std::vector<Tri>& in, std::vector<Tri>& other, TriField& other_field, const HalfCarry& to_other, const HalfCarry& to_h, bool second) {
            for (Tri& t : in) {
                if (t.right || t.area <= kLeast || flat(t)) continue;
                const int in_other = named(other, t, to_other), in_h = named(h, t, to_h);
                if (in_other == 1) continue;  // it moves
                if (in_h == 2) { t.right = true; continue; }
                if (in_h == 1) { if (in_other == 2) t.lost = second ? 0 : 1; continue; }  // it stands in the game's pictures and is beside its spot in the one between them; or it moves, out of the view
                const bool same = in_other == 2;
                const int n = tri_points(t, p);
                int both = 0, gone = 0, inside = 0;
                for (int i = 0; i < n; ++i) {
                    double x, y, z;
                    // Does the other picture show it on its spot? Or does it lie outside of that one, because the view turns: then nothing but the edge of the view can have taken it away, and it has to be there as long as its spot is inside.
                    const bool can = to_other(p[i].x, p[i].y, p[i].z, x, y, z), seen = same || (can && field(other_field, other).on(p[i], x, y, z, 1));
                    if (!seen && can && !outside(x, y)) continue;
                    ++both;
                    if (second && seen) continue;  // counted from the other side already
                    if (!to_h(p[i].x, p[i].y, p[i].z, x, y, z) || outside(x, y)) continue;
                    ++inside;
                    gone += !field(fh, h).on(p[i], x, y, z, 1);
                }
                if (both * 2 < n) continue;
                if (gone) t.lost = static_cast<float>(gone) / static_cast<float>(inside);
                else t.right = true;
            }
        };
        lacks(a, b, fb, ab, ah, false);
        lacks(b, a, fa, ba, bh, true);
    }
    // What moves, if only by a little: by its name, every corner between its two places, on the screen and without the view's own way there; or in the middle without it.
    // What is wrong counts with the whole strip it belongs to, as by the strips' rule; less than a twentieth of the strip (a sliver at the outline of a body that turns, a wall cut a little otherwise) counts by itself.
    static std::vector<float> bad[3], all;
    bad[0].assign(ga.n, 0); bad[1].assign(gh.n, 0); bad[2].assign(gb.n, 0);
    const auto shown = [&](const Tri& t, const HalfCarry& to) {  // how much of the in-between picture it would cover
        if (!known || !(t.area > 0) || flat(t)) return t.area;
        const Tri c = tri_carry(to, t);
        if (c.c[0].x > 9e5f || c.c[1].x > 9e5f || c.c[2].x > 9e5f) return t.area;
        StripSum s;
        const ScreenPoint q[3] = {{c.c[0].x, c.c[0].y}, {c.c[1].x, c.c[1].y}, {c.c[2].x, c.c[2].y}};
        tri_add_cut(q, s);
        return static_cast<float>(s.area);
    };
    const auto lacking = [&](int of, const Tri& t, const char* why) {
        bad[of][t.strip] += (t.lost > 0 && t.lost < 0.2f ? t.lost : 1.0f) * shown(t, of ? bh : ah);
        (void)why;
    };
    struct Moved { float x, y, z, ax, ay, bx, by; std::uint32_t h, a, b; };  // a corner of the in-between picture that has been found right, how far it stands from where its two would be if they stood still, and the three colours
    const auto same_change = [](std::uint32_t h, std::uint32_t o, std::uint32_t mh, std::uint32_t mo) {  // the light falls otherwise on a body that turns: on a piece as on its neighbour
        for (int s = 0; s < 32; s += 8) {
            const auto of = [s](std::uint32_t w) { return static_cast<float>((w >> s) & 0xFFu); };
            if (std::fabs((of(h) - of(o)) - (of(mh) - of(mo))) > kHalfColour) return false;
        }
        return true;
    };
    static std::vector<Moved> moved;
    static std::vector<Tri*> la, lh, lb;
    struct Near { double apart; Tri* t; };
    static std::vector<Near> nears;
    StripSum wheels[3];
    moved.clear();
    for (std::size_t i = 0, j = 0, k = 0; i < a.size() || j < h.size() || k < b.size();) {
        std::uint64_t name = ~0ull;
        if (i < a.size()) name = std::min(name, a[i].name);
        if (j < h.size()) name = std::min(name, h[j].name);
        if (k < b.size()) name = std::min(name, b[k].name);
        la.clear(); lh.clear(); lb.clear();
        for (; i < a.size() && a[i].name == name; ++i) if (!a[i].right) la.push_back(&a[i]);
        for (; j < h.size() && h[j].name == name; ++j) if (!h[j].taken) lh.push_back(&h[j]);  // also one that stands on its spot in one of the two: something that begins to move
        for (; k < b.size() && b[k].name == name; ++k) if (!b[k].right) lb.push_back(&b[k]);
        const bool as_many = la.size() == lb.size();
        const auto middle = [&](std::size_t p, Tri& x, Tri& to, bool near_, bool exact = false) {  // has the in-between picture one between these two (exact: right in the middle)? Then the three belong together
            const Tri xa = near_ ? tri_carry(ah, x) : x, yb = near_ ? tri_carry(bh, to) : to;
            Tri* at = nullptr;
            for (std::size_t r = 0; r < lh.size() && !at; ++r)
                if (Tri* q = lh[(r + p) % lh.size()]; !q->taken && (exact ? tri_middle(xa, *q, yb, x, to, 0.1f) : (tri_out(x, *q, to) == 0 && (!near_ || tri_out(xa, *q, yb) == 0)) || (near_ && tri_middle(xa, *q, yb, x, to)))) at = q;
            if (!at) return false;
            x.right = to.right = at->right = at->taken = true;
            ++tell.move;
            for (int c = 0; c < 3; ++c) moved.push_back({at->c[c].x, at->c[c].y, at->c[c].z, at->c[c].x - xa.c[c].x, at->c[c].y - xa.c[c].y, at->c[c].x - yb.c[c].x, at->c[c].y - yb.c[c].y, at->c[c].base, x.c[c].base, to.c[c].base});
            return true;
        };
        const auto rolls = [&](std::size_t p, Tri& x) {  // a piece of a wheel, with whichever of the same name fits: from one picture to the next its corners go farther than half a metre
            if (!known || flat(x) || std::max({la.size(), lh.size(), lb.size()}) > 16) return false;
            const Tri xa = tri_carry(ah, x);
            for (std::size_t s = 0; s < lb.size(); ++s) {
                Tri& to = *lb[(s + p) % lb.size()];
                if (to.right || flat(to)) continue;
                const Tri yb = tri_carry(bh, to);
                for (std::size_t r = 0; r < lh.size(); ++r) {
                    Tri& q = *lh[(r + p) % lh.size()];
                    if (q.taken || flat(q) || !tri_turned(xa, q, yb, ah.fx1, ah.fy1)) continue;
                    x.right = to.right = q.right = q.taken = true;
                    ++tell.move;
                    return true;
                }
            }
            return false;
        };
        // A wheel (dreamcomp, 2026-12-30): its pieces look all the same, and in a step it turns by nearly as much as one stands from the next, so the nearest is the wrong one. All that are near enough are asked, the nearest first, until the in-between
        // picture has one right in the middle (to a tenth of the way: to one that lies far off the way is long). When most of them are found like that, what is left over are those that turn to the view or away from it: they are small beside the largest,
        // and only one of the game's two pictures has them. They are judged together:
        // as much of the screen as between the two pictures, and in the middle. What both pictures still have near by is not let off, nor what is not small (the strands of a head of hair all look alike too, and each stays itself).
        if (known && std::min({la.size(), lh.size(), lb.size()}) >= 4 && std::max({la.size(), lh.size(), lb.size()}) <= 64) {
            StripSum sums[3];
            const std::vector<Tri*>* const lists[3] = {&la, &lh, &lb};
            for (int q = 0; q < 3; ++q)
                for (const Tri* t : *lists[q])
                    if (t->area > 0) { const ScreenPoint c[3] = {{t->c[0].x, t->c[0].y}, {t->c[1].x, t->c[1].y}, {t->c[2].x, t->c[2].y}}; tri_add_cut(c, sums[q]); }
            std::size_t found = 0;
            for (std::size_t p = 0; p < la.size(); ++p) {
                Tri& x = *la[p];
                if (flat(x)) continue;
                nears.clear();
                for (Tri* r : lb) if (!r->right) if (const double d = tri_far(ab, x, *r); d < 0.25) nears.push_back({d, r});
                std::sort(nears.begin(), nears.end(), [](const Near& u, const Near& w) { return u.apart < w.apart; });
                for (const Near& r : nears) if (middle(p, x, *r.t, true, true)) { ++found; break; }
            }
            if (found * 2 >= std::min(la.size(), lb.size()))
                for (int q = 0; q < 3; ++q) {
                    wheels[q].area += sums[q].area; wheels[q].x += sums[q].x; wheels[q].y += sums[q].y;
                }
            if (found * 2 >= std::min(la.size(), lb.size())) {
                static std::vector<Tri*> go[2];  // what only one of the two pictures has
                float most[3] = {};
                for (int q = 0; q < 3; ++q) for (const Tri* t : *lists[q]) most[q] = std::max(most[q], t->area);
                const auto left = [&](const Tri* t, int q) { return !t->right && !(t->lost > 0) && t->area <= 0.5f * most[q]; };
                for (int side = 0; side < 2; ++side) {
                    go[side].clear();
                    for (Tri* t : side ? lb : la)
                        if (left(t, side ? 2 : 0) && std::none_of((side ? la : lb).begin(), (side ? la : lb).end(), [&](const Tri* o) { return !o->right && tri_far(side ? ba : ab, *t, *o) < 0.25; })) go[side].push_back(t);
                }
                for (Tri* t : lh)
                    if (left(t, 1) && (std::any_of(go[0].begin(), go[0].end(), [&](const Tri* o) { return tri_far(ha, *t, *o) < 0.25; }) || std::any_of(go[1].begin(), go[1].end(), [&](const Tri* o) { return tri_far(hb, *t, *o) < 0.25; }))) t->right = true;
                for (auto& g : go) for (Tri* t : g) t->right = true;
            }
        }
        for (std::size_t p = 0; p < la.size(); ++p) {
            Tri &x = *la[p], *to = nullptr;
            if (x.right) continue;
            const bool in_world = known && !flat(x);
            if (in_world) {  // the nearest in the world, no farther than a body goes in a step
                double best = 0.25;
                for (Tri* r : lb) if (!r->right) if (const double d = tri_far(ab, x, *r); d < best) best = d, to = r;
            }
            const bool near_ = to != nullptr;
            if (!to && x.lost > 0) continue;  // it stands: told below
            if (!to && as_many && !lb[p]->right && !(lb[p]->lost > 0)) to = lb[p];  // it has no spot in the world, or goes farther than that: by their order, or the nearest on the screen
            if (!to && !as_many) {
                float best = 1e9f;
                for (Tri* r : lb) {
                    if (r->right || r->lost > 0) continue;
                    float d = 0;
                    for (int c = 0; c < 3; ++c) d = std::max(d, std::hypot(r->c[c].x - x.c[c].x, r->c[c].y - x.c[c].y));
                    if (d < best) best = d, to = r;
                }
            }
            if (!to || middle(p, x, *to, near_) || rolls(p, x)) continue;
            x.right = to->right = true;
            if (std::min(x.area, to->area) > kLeast) lacking(0, x, near_ ? "moves" : "pair");
        }
    }
    double wheels_by = 0;
    tell.wrong += sums_between(wheels[0], wheels[1], wheels[2], 0.05, wheels_by);
    for (const Tri& t : a) if (!t.right && t.lost > 0) lacking(0, t, "spot");
    for (const Tri& t : b) if (!t.right && t.lost > 0) lacking(2, t, "spot");
    // A wheel's pieces look alike, and which of them belongs to which cannot always be told: some are paired with the wrong one, and then others are left over (dreamcomp, 2026-12-30). When there are as many of a name in all three
    // pictures (one more or less in eight), at least three, and six of ten of the in-between picture's have been found right, a small one that is left over goes with them, if it lies within half a metre of one that was found.
    for (std::size_t j = 0; known && j < h.size();) {
        const std::uint64_t name = h[j].name;
        const std::size_t first = j;
        std::size_t found = 0, n[2] = {};
        float most = 0;
        for (; j < h.size() && h[j].name == name; ++j) if (h[j].right && !flat(h[j])) ++found, most = std::max(most, h[j].area);
        const std::size_t all_h = j - first;
        if (all_h < 3 || found == all_h || found * 10 < all_h * 6) continue;
        for (int q = 0; q < 2; ++q) { std::vector<Tri>& in = q ? b : a; for (auto o = from(in, name); o != in.end() && o->name == name; ++o) ++n[q]; }
        if (std::max({n[0], n[1], all_h}) - std::min({n[0], n[1], all_h}) > 1 + all_h / 8) continue;
        const auto place = [&](const Tri& t, int i) {
            double sum = 0;
            for (const TriCorner& c : t.c) sum += i == 0 ? (c.x - 320.0) / c.z / ah.fx1 : i == 1 ? (240.0 - c.y) / c.z / ah.fy1 : 1.0 / c.z;
            return sum / 3;
        };
        for (std::size_t p = first; p < j; ++p) {
            Tri& t = h[p];
            if (t.right || flat(t) || t.area > 1.5f * most || t.area > 0.0005f) continue;
            for (std::size_t r = first; r < j; ++r) {
                if (r == p || !h[r].right || h[r].wheel || flat(h[r])) continue;
                double d = 0;
                for (int i = 0; i < 3; ++i) { const double x = place(t, i) - place(h[r], i); d += x * x; }
                if (d < 0.25) { t.right = t.wheel = true; ++tell.beside; break; }
            }
        }
    }
    // What is left: a piece of a body that only one of the two pictures shows, because it turns to the view or away from it. It has to go along with its neighbours.
    for (Tri& t : h) {
        if (t.right || t.area <= kLeast) continue;
        bool ok = false;
        for (int side = 0; side < 2 && !ok && known && !flat(t); ++side) {
            std::vector<Tri>& in = side ? b : a;
            for (auto o = from(in, t.name); o != in.end() && o->name == t.name && !ok; ++o) {
                if (tri_far(side ? hb : ha, t, *o) > 0.25) continue;
                const Tri c = tri_carry(side ? bh : ah, *o);
                ok = true;
                for (int q = 0; q < 3 && ok; ++q) {
                    const float dx = t.c[q].x - c.c[q].x, dy = t.c[q].y - c.c[q].y;
                    float best = 60.0f * 60.0f;
                    const Moved* m = nullptr;
                    for (const Moved& r : moved)
                        if (const float d = (r.x - t.c[q].x) * (r.x - t.c[q].x) + (r.y - t.c[q].y) * (r.y - t.c[q].y); d < best && std::fabs(1 / r.z - 1 / t.c[q].z) < 0.4f) best = d, m = &r;
                    ok = m && same_change(t.c[q].base, c.c[q].base, m->h, side ? m->b : m->a) && std::hypot(dx - (side ? m->bx : m->ax), dy - (side ? m->by : m->ay)) <= 2.0f;
                }
            }
        }
        if (ok) { t.right = true; ++tell.beside; continue; }
        ++tell.left;
        bad[1][t.strip] += t.area;
    }
    for (int q = 0; q < 3; ++q) {
        all.assign(bad[q].size(), 0);
        for (const Tri& t : q == 0 ? a : q == 1 ? h : b) if (bad[q][t.strip] > 0) all[t.strip] += q == 1 ? t.area : shown(t, q ? bh : ah);
        for (std::size_t i = 0; i < all.size(); ++i) (q == 1 ? tell.wrong : tell.missing) += bad[q][i] > kPiece * all[i] ? std::max(all[i], bad[q][i]) : bad[q][i];
    }
    // The rows of after-images are right: what is left over of them, slivers that only one of the pictures shows, is let go when it is less than a tenth of them all. A copy that is missing or stands elsewhere is a fifth or a seventh.
    if (row_right) {
        double all_area = 0;
        for (const Tri& t : h) if (!flat(t)) all_area += t.area;
        if (tell.missing < 0.1 * all_area && tell.wrong < 0.1 * all_area) tell.missing = tell.wrong = 0;
    }
    return tell.missing + tell.wrong;
}
// </triangles>
// What is not on the way, by kind (place, colour, texture place, number), added up over the screen; the largest one first in `worst`.
double half_between(const dr::Frame& a, const dr::Frame& h, const dr::Frame& b, double by_kind[4], HalfFault& worst, bool* odd) {  // odd: null for a look that leaves no memory (the T lines)
    static std::vector<HalfStrip> sa, sh, sb;
    half_strips(a, sa); half_strips(h, sh); half_strips(b, sb);
    if (odd) *odd = half_odd_step(half_ahead(), a, sa, h, sh);
    double all = 0;
    HalfWay way;
    g_half_turns_saved = 0;
    struct HalfGroups { std::size_t i, i1, j, j1, k, k1; std::uint32_t tcw; double off, kinds[4]; };  // one material's strips in the three pictures, and how much of the screen the strips' rule finds wrong with it
    static std::vector<HalfGroups> doubts, loose;  // loose: of which only the sums could be compared, and were right
    doubts.clear(); loose.clear();
    static std::FILE* const list = [] { const char* e = std::getenv("DREAM_S1_FAULT_LOG"); return e && *e ? std::fopen(e, "wb") : nullptr; }();  // testing: every piece that is not on its way, with its corners in the three pictures
    const bool log = list && odd;
    const auto fault = [&](int kind, std::uint32_t tcw, double area, double by) {
        static const char* const names[4] = {"place", "colour", "part of the texture", "number"};
        by_kind[kind] += area;
        all += area;
        if (!worst.what || area > worst.area) worst = {names[kind], tcw, area, by};
    };
    std::size_t i = 0, j = 0, k = 0;
    while (i < sa.size() || j < sh.size() || k < sb.size()) {
        std::uint64_t key = ~0ull;
        if (i < sa.size()) key = std::min(key, sa[i].key);
        if (j < sh.size()) key = std::min(key, sh[j].key);
        if (k < sb.size()) key = std::min(key, sb[k].key);
        std::size_t i1 = i, j1 = j, k1 = k;
        while (i1 < sa.size() && sa[i1].key == key) ++i1;
        while (j1 < sh.size() && sh[j1].key == key) ++j1;
        while (k1 < sb.size() && sb[k1].key == key) ++k1;
        const std::size_t n = j1 - j;
        const double all_was = all, kinds_was[4] = {by_kind[0], by_kind[1], by_kind[2], by_kind[3]};
        bool whole = false;  // something of it was judged only as a whole
        const auto along = [&](std::uint32_t& shifted) {  // how much of the screen is wrong when the pieces are looked for along the way of the picture; a whole screen where that way cannot be told
            if (!way.asked) half_way(a, sa, b, sb, way);
            if (!way.ok) return 1.0;
            double missing = 0, more = 0;
            half_along(way, {&a, sa.data() + i, i1 - i}, {&h, sh.data() + j, n}, {&b, sb.data() + k, k1 - k}, missing, more, shifted);
            return missing + more;
        };
        if (i1 - i == n && k1 - k == n) {
            const double all_before = all, kinds_before[4] = {by_kind[0], by_kind[1], by_kind[2], by_kind[3]};
            const HalfFault worst_before = worst;
            for (std::size_t q = 0; q < n; ++q) {
                const dr::Polygon &pa = *sa[i + q].p, &ph = *sh[j + q].p, &pb = *sb[k + q].p;
                if (pa.count != ph.count || pb.count != ph.count) {  // cut off otherwise at the edge of the view, or drawn finer: only as a whole
                    whole = true;
                    StripSum x, y, z;
                    strip_add(a, pa, x); strip_add(h, ph, y); strip_add(b, pb, z);
                    double by = 0;
                    if (const double out = sums_between(x, y, z, 0.25, by); out > 0) {
                        fault(3, ph.tcw, out, by);
                        if (log) std::fprintf(list, "%llu corners %08x out %.4f by %.2f of %u/%u/%u corners, areas %.4f %.4f %.4f\n", g_vblank, ph.tcw, out, by, pa.count, ph.count, pb.count, x.area, y.area, z.area);
                    }
                    continue;
                }
                float place = 0, colour = 0, part = 0;
                for (std::uint32_t v = 0; v < ph.count; ++v) {
                    const auto &x = a.vertices[pa.first + v], &y = h.vertices[ph.first + v], &z = b.vertices[pb.first + v];
                    const auto past = [](float p, float q2, float r) { return std::max(std::min(p, r) - q2, q2 - std::max(p, r)); };
                    if (std::memcmp(&x, &y, sizeof x) == 0) continue;
                    if (!(std::fabs(x.x) > 3000 || std::fabs(z.x) > 3000 || std::fabs(x.y) > 3000 || std::fabs(z.y) > 3000)) {
                        const float dx = z.x - x.x, dy = z.y - x.y, out = std::max(past(x.x, y.x, z.x), past(x.y, y.y, z.y));
                        if (out > 2.0f && out > 0.25f * std::sqrt(dx * dx + dy * dy)) place = std::max(place, out);
                    }
                    if (y.base != x.base || y.base != z.base)
                        for (int s = 0; s < 32; s += 8) {
                            const float out = past(static_cast<float>((x.base >> s) & 0xFFu), static_cast<float>((y.base >> s) & 0xFFu), static_cast<float>((z.base >> s) & 0xFFu));
                            if (out > 12.0f) colour = std::max(colour, out);
                        }
                    if (std::fabs(z.u - x.u) < 0.4f && std::fabs(z.v - x.v) < 0.4f) {
                        const float out = std::max(past(x.u, y.u, z.u), past(x.v, y.v, z.v));
                        if (out > 0.02f && out > 0.25f * std::max(std::fabs(z.u - x.u), std::fabs(z.v - x.v))) part = std::max(part, out);
                    }
                }
                if (log && place > 0) {
                    std::fprintf(list, "%llu place %08x area %.4f by %.2f strip %zu of %zu, %u corners:", g_vblank, ph.tcw, strip_area(h, ph), static_cast<double>(place), q, n, ph.count);
                    for (std::uint32_t v = 0; v < ph.count && v < 10; ++v) {
                        const auto &x = a.vertices[pa.first + v], &y = h.vertices[ph.first + v], &z = b.vertices[pb.first + v];
                        std::fprintf(list, " (%.0f %.0f|%.0f %.0f|%.0f %.0f)", x.x, x.y, y.x, y.y, z.x, z.y);
                    }
                    std::fprintf(list, "\n");
                }
                if (place > 0) fault(0, ph.tcw, strip_area(h, ph), place);
                else if (colour > 0) fault(1, ph.tcw, strip_area(h, ph), colour);
                else if (part > 0) fault(2, ph.tcw, strip_area(h, ph), part);
            }
            if (g_half_turns && n > 1 && all - all_before > 0.0001) {
                std::uint32_t shifted = 0;
                if (const double off = along(shifted); shifted && off < all - all_before) {  // as many, and yet not the same ones in their order: corner by corner says nothing about them
                    g_half_turns_saved += all - all_before - off;
                    all = all_before;
                    std::copy(kinds_before, kinds_before + 4, by_kind);
                    worst = worst_before;
                    if (log) std::fprintf(list, "%llu along %08x %zu strips, %.4f before, %.4f now\n", g_vblank, sh[j].p->tcw, n, g_half_turns_saved + off, off);
                    if (off > 0) fault(3, sh[j].p->tcw, off, 0);
                }
            }
        } else {
            StripSum x, y, z;
            for (std::size_t q = i; q < i1; ++q) strip_add(a, *sa[q].p, x);
            for (std::size_t q = j; q < j1; ++q) strip_add(h, *sh[q].p, y);
            for (std::size_t q = k; q < k1; ++q) strip_add(b, *sb[q].p, z);
            const std::uint32_t tcw = i1 > i ? sa[i].p->tcw : j1 > j ? sh[j].p->tcw : sb[k].p->tcw;
            double by = 0;
            if (const double out = sums_between(x, y, z, 0.05, by); out > 0) {  // the whole says so; do the single strips?
                static std::vector<HalfPiece> pa, ph, pb;
                pa.clear(); ph.clear(); pb.clear();
                for (std::size_t q = i; q < i1; ++q) pa.push_back(half_piece(a, *sa[q].p));
                for (std::size_t q = j; q < j1; ++q) ph.push_back(half_piece(h, *sh[q].p));
                for (std::size_t q = k; q < k1; ++q) pb.push_back(half_piece(b, *sb[q].p));
                double missing = 0, more = 0;
                half_one_by_one({pa.data(), static_cast<std::uint32_t>(pa.size())}, {ph.data(), static_cast<std::uint32_t>(ph.size())}, {pb.data(), static_cast<std::uint32_t>(pb.size())}, missing, more);
                double off = std::min(out, missing + more);
                if (g_half_turns && off > 0.0001) {
                    std::uint32_t shifted = 0;
                    if (const double o = along(shifted); o < off) g_half_turns_saved += off - o, off = o;
                }
                if (off > 0) fault(3, tcw, off, by);
                if (log && off > 0) std::fprintf(list, "%llu number %08x off %.4f (sums %.4f, missing %.4f, more %.4f) strips %zu %zu %zu, areas %.4f %.4f %.4f, middles %.0f %.0f | %.0f %.0f | %.0f %.0f\n", g_vblank, tcw, off, out, missing, more, i1 - i, n, k1 - k, x.area, y.area, z.area,
                                                 x.area > 0 ? x.x / x.area : 0, x.area > 0 ? x.y / x.area : 0, y.area > 0 ? y.x / y.area : 0, y.area > 0 ? y.y / y.area : 0, z.area > 0 ? z.x / z.area : 0, z.area > 0 ? z.y / z.area : 0);
            }
        }
        if (const double off = all - all_was; off > 0.0001 || whole || i1 - i != n || k1 - k != n)
            (off > 0.0001 ? doubts : loose).push_back({i, i1, j, j1, k, k1, n ? sh[j].p->tcw : i1 > i ? sa[i].p->tcw : sb[k].p->tcw, off,
                                                       {by_kind[0] - kinds_was[0], by_kind[1] - kinds_was[1], by_kind[2] - kinds_was[2], by_kind[3] - kinds_was[3]}});
        i = i1; j = j1; k = k1;
    }
    // The strips say that this picture is wrong. Their triangles are looked at one by one now, material by material, and the lower answer counts. It is shown only when everything of which the strips could tell no more than the sums
    // has been looked at as closely.
    if (all >= kHalfWrongMost && g_half_turns && half_by_triangles()) {
        const auto look = [&](const HalfGroups& l, bool closer) {
            TriTell t;
            const double off = half_triangles({&a, sa.data() + l.i, l.i1 - l.i}, {&h, sh.data() + l.j, l.j1 - l.j}, {&b, sb.data() + l.k, l.k1 - l.k}, t, closer);
            if (log) std::fprintf(list, "%llu %s %08x %.4f before, %.4f now: missing %.4f wrong %.4f\n", g_vblank, closer ? "closer" : "triangles", l.tcw, l.off, off, t.missing, t.wrong);
            return off;
        };
        const double before = all;
        worst = {};
        for (const HalfGroups& d : doubts) all -= d.off;
        for (const HalfGroups& d : doubts) {
            const double off = look(d, false);
            if (off < d.off) {
                for (int q = 0; q < 4; ++q) by_kind[q] -= d.kinds[q];
                if (off > 0) fault(3, d.tcw, off, 0);
            } else {
                all += d.off;
                if (!worst.what || d.off > worst.area) worst = {"place", d.tcw, d.off, 0};
            }
        }
        if (all < kHalfWrongMost)
            for (const HalfGroups& l : loose)
                if (const double off = look(l, true); off > 0.0001) fault(3, l.tcw, off, 0);
        if (all < kHalfWrongMost) ++half_ahead().cleared;
        g_half_turns_saved += std::max(0.0, before - all);
    }
    if (log && all >= kHalfWrongMost) std::fprintf(list, "%llu REFUSED %.4f of the screen%s\n", g_vblank, all, way.asked ? way.ok ? ", the picture's way known" : ", the picture's way not known" : "");
    return all;
}
// DREAM_S1_LIST_DUMP=FILE (testing): the three lists of every refused step, and of every Nth one (DREAM_S1_LIST_DUMP_EVERY=N, 0 = none): "LST2", vblank, refused, how much of the screen, three lengths, the three views (14 words each), the words. For gate/perf/lab.
void half_list_dump(const std::vector<std::uint32_t>& last, const std::vector<std::uint32_t>& half_words, double wrong) {
    static std::FILE* const f = [] { const char* e = std::getenv("DREAM_S1_LIST_DUMP"); return e && *e ? std::fopen(e, "wb") : nullptr; }();
    static const unsigned every = [] { const char* e = std::getenv("DREAM_S1_LIST_DUMP_EVERY"); return e ? static_cast<unsigned>(std::atoi(e)) : 0u; }();
    static unsigned n = 0;
    const bool refused = wrong >= kHalfWrongMost;
    if (!f || (!refused && (!every || ++n % every != 0))) return;
    const std::uint32_t head[7] = {0x3254534Cu, static_cast<std::uint32_t>(g_vblank), refused, std::bit_cast<std::uint32_t>(static_cast<float>(wrong)), static_cast<std::uint32_t>(last.size()), static_cast<std::uint32_t>(g_half_list.size()),
                                   static_cast<std::uint32_t>(half_words.size())};
    std::fwrite(head, 4, 7, f);
    const HalfView* const views[3] = {g_view_shown.pass == g_pass ? &g_view_shown.view : nullptr, g_view_half_at == g_vblank ? &g_view_half : nullptr, g_view_next.pass == g_pass ? &g_view_next.view : nullptr};
    for (const HalfView* v : views) {  // the three views: is it known, eye, target, the six angles, how much wider than 4:3
        std::uint32_t w[14] = {v != nullptr};
        if (v) std::memcpy(w + 1, v->eye, 12), std::memcpy(w + 4, v->target, 12), std::memcpy(w + 7, v->angle, 24), w[13] = std::bit_cast<std::uint32_t>(g_wide_view);
        std::fwrite(w, 4, 14, f);
    }
    std::fwrite(last.data(), 4, last.size(), f);
    std::fwrite(g_half_list.data(), 4, g_half_list.size(), f);
    std::fwrite(half_words.data(), 4, half_words.size(), f);
}
std::FILE* half_ahead_log() {  // DREAM_S1_HALF_AHEAD=FILE (testing): one line a picture (A), and how well the look ahead foresaw the next one (E)
    static std::FILE* const f = [] { const char* e = std::getenv("DREAM_S1_HALF_AHEAD"); return e && *e ? std::fopen(e, "wb") : nullptr; }();
    return f;
}
// The game's next picture is there: how much of it did the look ahead have?
void half_ahead_seen(const dr::Frame& now) {
    HalfAhead& g = half_ahead();
    if (!std::exchange(g.have_b, false) || !half_ahead_log()) return;
    static std::vector<HalfStrip> sb, sn;
    half_strips(g.b.frame(), sb, true); half_strips(now, sn, true);
    std::uint32_t same = 0, near_ = 0, other = 0, alone = 0;
    double other_area = 0, alone_area = 0;
    std::uint32_t worst = 0;
    double worst_area = 0;
    for (std::size_t i = 0, k = 0; k < sn.size();) {
        while (i < sb.size() && sb[i].key < sn[k].key) ++i;
        std::size_t i1 = i, k1 = k;
        while (i1 < sb.size() && sb[i1].key == sn[k].key) ++i1;
        while (k1 < sn.size() && sn[k1].key == sn[k].key) ++k1;
        for (std::size_t q = 0; q < k1 - k; ++q) {
            const dr::Polygon& pn = *sn[k + q].p;
            if (i1 - i != k1 - k) { ++alone; alone_area += strip_area(now, pn); continue; }
            const dr::Polygon& pb = *sb[i + q].p;
            float most = 0;
            for (std::uint32_t v = 0; v < pn.count; ++v) {
                const auto &x = g.b.frame().vertices[pb.first + v], &y = now.vertices[pn.first + v];
                if (std::fabs(x.x) > 3000 || std::fabs(x.y) > 3000 || std::fabs(y.x) > 3000 || std::fabs(y.y) > 3000) continue;
                most = std::max(most, std::max(std::fabs(x.x - y.x), std::fabs(x.y - y.y)));
            }
            if (most == 0) ++same;
            else if (most < 0.5f) ++near_;
            else {
                ++other;
                const double area = strip_area(now, pn);
                other_area += area;
                if (area > worst_area) worst_area = area, worst = pn.tcw;
            }
        }
        i = i1; k = k1;
    }
    std::fprintf(half_ahead_log(), "E %llu %u the same, %u within half a pixel, %u elsewhere %.4f, %u of another number %.4f, largest %08x %.4f\n", g_vblank, same, near_, other, other_area, alone, alone_area, worst, worst_area);
    double kinds[4] = {};
    HalfFault w;
    const double wrong = half_between(g.a.frame(), g.h.frame(), now, kinds, w, nullptr);  // the in-between picture itself against the two of the game's own: what the look-ahead could only foretell
    std::fprintf(half_ahead_log(), "T %llu wrong %.4f place %.4f colour %.4f texture %.4f number %.4f largest %s %08x %.4f by %.2f\n", g_vblank, wrong, kinds[0], kinds[1], kinds[2], kinds[3], w.what ? w.what : "-", w.tcw, w.area, w.by);
}

void half_step(std::uint32_t fn, dream::sh4::Ctx& c, dream::Memory& m) {
    ++g_hs.steps;
    half_log('N', m);
    half_people('N', m);
    half_hands('N', m);
    half_small('N', m);
    half_placed_seen(m);
    half_turned_seen(m);
    g_half_map.step(static_cast<dream::mem::DcMemory&>(m));
    const char* no = half_not_now(m);
    if (dream::host::host_controls().renders) g_half_renders = dream::host::host_controls().renders();
    if (no) { half_no(no); return; }
    // On a PC that has no time for it the game's own speed comes first: no picture in between, the last one stays (boot/extra_brake.h).
    const auto& time = dream::host::host_controls().extra_time;
    if (time && !time(true)) { half_no("this PC has no time for it"); return; }
    struct Over {
        const std::function<bool(bool)>& time;
        ~Over() { if (time) time(false); }
    } const over{time};
    auto& mem = static_cast<dream::mem::DcMemory&>(m);
    for (std::uint32_t i = 1; i < 5; ++i) g_half_start[i] = m.read32(kListStarts + 4u * i);
    const auto t0 = std::chrono::steady_clock::now();
    const std::uint64_t stores = mem.side_stores;
    bool again = false;
    std::uint32_t shot = 0;
    const auto run = [&](dream::sh4::Ctx& t) {
        mem.side_tag = 0;
        m.write32(kPace, g_half_whole ? 2 : 1);  // the speed value: vblanks a step lasts
        if (!g_half_whole && !half_tasks().fns.empty()) half_numbers(m);
        try {
            std::uint32_t at = t.pr;
            try {
                dream::sh4::call_indirect(t, m, fn);
            } catch (const dream::sh4::NonLocalReturn& n) {
                at = n.pc;
            }
            dream::sh4::resume_guest(t, m, at, 1u);
        } catch (const HalfDone&) {
            if (g_rides.alone) { if (g_rides.ran) half_rides_read(m); }
            else half_harvest(m);
            return;
        } catch (const HalfHold&) {
            again = true;
            return;
        } catch (const HalfShot& s) {
            shot = s.why;
            return;
        }
        throw dream::sh4::SideStop{"the runner came to an end", 0};
    };
    const auto once = [&] {
        for (std::size_t i = 0; i < g_slots_n; ++i) g_slots[i].used = false;
        g_half_next = 0;
        g_half_list.clear();
        g_half_all_held = true;
        g_half_part = {};
        g_half_looks.put = false;
        g_half_layer = {};
        g_half_path = {};
        g_half_look = {};
        g_half_base = {};
        if (g_half_whole) g_hud.n = 0, g_hud.open = false, g_hud.task = 0, g_hud.pass = g_pass;
        if (g_half_whole) { g_look_next.clear(); g_line_next.clear(); g_change_begins.clear(); }
        else for (LookNext& n : g_look_next) n.used = false;
        g_half_view = {};
        g_half_view_from = {};
        g_half_view_to = {};
        if (!g_half_whole) g_view_half_at = ~0ull;  // the log: the view of a try that was thrown away was never drawn
        g_half_scene = {};
        g_placed_done = false;
        g_half_object = 0;
        g_half_camera_done = false;
        g_half_camera_whole = false;
        again = false;
        { HideAnswers& asked = g_half_whole ? half_hide().next : half_hide().half; asked.clear(); asked.pass = g_pass; }  // nothing asked yet in this try
        g_half = true;
        const auto q = g_sys->run_aside(c, kHalfCycles, run);
        g_half = false;
        return q;
    };
    // The look ahead comes first: what hangs on a person, what walls hide and a view that a script moves are put between the last step and it.
    HalfAhead& g = half_ahead();
    g.have_b = false;
    static std::vector<std::uint32_t> half_words;  // what the next picture will show, as far as the look ahead can tell; empty when there is none
    half_words.clear();
    g_half_waiting.clear();
    double ran = 0;
    g_rides.known = false;
    if (half_guard() && g_half_average && half_rides_way() && g_hs.steps >= g_rides.waits_until && half_rides_seen(m)) {
        g_half_whole = g_rides.alone = true;
        g_rides.ran = false;
        const auto q = once();
        g_half_whole = g_rides.alone = false;
        g_rides.known = q.done && !again && !shot && g_rides.ran;
        const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        ++g_rides.runs;
        g_rides.us += us;
        g_rides.us_max = std::max(g_rides.us_max, us);
        if (!g_rides.known) {  // it asked for something that a run on the side cannot do: the vehicles stay where the last step had them
            if (++g_rides.failed <= 20)
                std::fprintf(stderr, "shenmue1: half step: vblank %llu: the street's task did not come to its end by itself: %s (%08x)\n", g_vblank, shot ? "a new shot" : again ? "a task had to wait" : !q.done ? q.why : "it did not run", shot ? shot : q.where);
            g_rides.waits_until = g_hs.steps + 30;
        }
        again = false;
        shot = 0;
    }
    if (half_guard()) {
        g_half_whole = true;
        g_half_scene_whole = true;
        g_hud.on = g_half_hud && g_hs.steps >= g_hud.waits_until;
        auto w = once();
        if ((!w.done || again || shot) && g_hud.task) {  // one of the HUD's tasks asked for something that a run on the side cannot do: without them, as with half_step_hud = off
            if (++g_hud.failed <= 20)
                std::fprintf(stderr, "shenmue1: half step: vblank %llu: the HUD's task %08x did not come to its end in the look ahead: %s (%08x)\n", g_vblank, g_hud.task,
                             shot ? "a new shot" : again ? "a task had to wait" : w.why, shot ? shot : w.where);
            g_hud.waits_until = g_hs.steps + 30;
            g_hud.on = false;
            shot = 0;
            w = once();
        }
        if (!w.done || again || shot) {  // a script asked for something that a run on the side cannot do: without the scripts, then
            ++g.without;
            char text[120];
            std::snprintf(text, sizeof text, "%s (%08x)", shot ? "a new shot" : again ? "a task had to wait" : w.why, shot ? shot : w.where);
            const auto at = std::find_if(g.without_why.begin(), g.without_why.end(), [&](const auto& x) { return x.first == text; });
            if (at != g.without_why.end()) ++at->second;
            else if (g.without_why.size() < 32) g.without_why.push_back({text, 1});
            g_half_scene_whole = false;
            shot = 0;
            w = once();
        }
        g_half_scene_whole = false;
        g_half_whole = false;
        const bool seen = w.done && !again && !shot;
        if (seen) half_words.swap(g_half_list);
        ran = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        ++g.runs;
        g.run_us += ran;
        g.run_max = std::max(g.run_max, ran);
        again = false;
        shot = 0;
        if (!seen) {
            ++g.failed;
            half_no("the look ahead did not come to its end", w.where);
            if (half_guard() == 1) return;
        }
    }
    const auto& tick = dream::host::host_controls().show_tick;  // the game's own picture waits to be shown meanwhile
    const auto t1a = std::chrono::steady_clock::now();
    half_hide().agree = !half_words.empty();
    auto r = once();
    for (int n = 1; again && n < 8; ++n) r = once();
    const auto new_view = [&] { half_no(shot == kViewWithout ? "the view moves by something that has no half step" : "a new shot", shot); };
    if (shot) { new_view(); return; }
    if (again) { half_no("a task that has to wait, again and again"); return; }
    if (r.done && half_guard() == 1 && half_people_wait(m) + half_small_wait() > 0) {  // whoever has a joint or a piece beside the way stays as the last step showed them: once more
        ++g.again;
        r = once();
        for (int k = 1; again && k < 8; ++k) r = once();
        if (shot) { new_view(); return; }
        if (again) { half_no("a person has to wait, and the half step did not come to its end", r.where); return; }
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double us = std::chrono::duration<double, std::micro>(t1 - t1a).count();
    g_hs.run_us += us;
    g_hs.run_max = std::max(g_hs.run_max, us);
    g_hs.pages += r.pages;
    g_hs.pages_max = std::max(g_hs.pages_max, r.pages);
    g_hs.stores += mem.side_stores - stores;
    if (r.interpreted) ++g_hs.interpreted;
    if (!r.done) { half_no(r.why, r.where); return; }
    ++g_hs.ran;
    g_hs.cycles += r.cycles;
    g_hs.words += g_half_list.size();
    half_check();
    // Where every task drew what it drew before, the in-between picture is the last one: nothing to look at.
    if (!half_words.empty() && !g_half_all_held) {
        const auto t3 = std::chrono::steady_clock::now();
        {
            const std::vector<std::uint32_t>& last = dream::host::host_controls().last_list();
            if (tick) tick();
            g.a.reset(); g.a.feed_stream(last.data(), last.size());
            if (tick) tick();
            g.h.reset(); g.h.feed_stream(g_half_list.data(), g_half_list.size());
            if (tick) tick();
            g.b.reset(); g.b.feed_stream(half_words.data(), half_words.size());
            g.have_b = true;
            if (tick) tick();
            double kinds[4] = {};
            HalfFault worst;
            bool odd = false;
            // where the three pictures were taken from
            const HalfView* const views[3] = {g_view_shown.pass == g_pass ? &g_view_shown.view : nullptr, g_view_half_at == g_vblank ? &g_view_half : nullptr, g_view_next.pass == g_pass ? &g_view_next.view : nullptr};
            for (int q = 0; q < 3; ++q) g_half_cams[q] = views[q] ? half_cam(views[q]->eye, views[q]->target, views[q]->angle, g_wide_view) : HalfCam{};
            const double wrong = half_between(g.a.frame(), g.h.frame(), g.b.frame(), kinds, worst, &odd);
            const double look = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t3).count();
            g.look_us += look;
            g.look_max = std::max(g.look_max, look);
            if (half_ahead_log() && g_half_turns_saved > 0) std::fprintf(half_ahead_log(), "V %llu %.4f of the screen taken off by the way of the picture, %.4f left\n", g_vblank, g_half_turns_saved, wrong);
            if (half_ahead_log())
                std::fprintf(half_ahead_log(), "A %llu wrong %.4f place %.4f colour %.4f texture %.4f number %.4f largest %s %08x %.4f by %.2f | %.0f us, %.0f us to look\n", g_vblank, wrong, kinds[0], kinds[1],
                             kinds[2], kinds[3], worst.what ? worst.what : "-", worst.tcw, worst.area, worst.by, ran, look);
            half_list_dump(last, half_words, wrong);
            if (wrong >= kHalfWrongMost) {
                ++g.refused;
                if (g.refused <= 20000)
                    std::fprintf(stderr, "shenmue1: half step: vblank %llu: the in-between picture is not on the way to the next one%s: %.3f of the screen, most of it %s, texture %08x, by %.2f\n", g_vblank,
                                 half_guard() == 1 ? ", not shown" : "", wrong, worst.what, worst.tcw, worst.by);
                if (half_guard() == 1) { half_no("not on the way to the next one"); return; }
            }
            g.passed = wrong < kHalfWrongMost;
            if (odd && half_guard() == 1) { ++g.odd_waits; half_no("something that stands was missing or too much in the last ones"); return; }
        }
    }
    if (tick) tick();
    const auto t4 = std::chrono::steady_clock::now();
    if (g_half_all_held) half_words.clear();
    const auto& hc = dream::host::host_controls();
    if (g_half_net && hc.extra_picture_safe ? hc.extra_picture_safe(g_half_list, half_words) : hc.extra_picture(g_half_list)) { ++g_hs.drawn; g_half_hands.shown = g_half_people.shown = g_half_small.shown = true; }
    else ++g_hs.turned_down;
    const double draw = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t4).count();
    g_hs.draw_us += draw;
    g_hs.draw_max = std::max(g_hs.draw_max, draw);
}

// A task begins in the game's own step: what it draws is written down, for the next half step to draw again. The step's first
// task is where the half step after the last step is made.
void half_record(std::uint32_t fn, dream::sh4::Ctx& c, dream::Memory& m) {
    if ((c.pr & 0x1FFFFFFFu) != kRunnerReturn) return;
    const std::uint32_t slot = m.read32(kRingNow) & 0x1FFFFFFFu;
    if (g_half_root) {
        g_half_root = false;
        half_step(fn, c, m);
        ++g_pass;
    } else if (g_slot_open && g_slots_n && g_slots[g_slots_n - 1].slot == slot && g_slots_pass == g_pass) {
        return;  // it jumped on into this function
    }
    slot_end(m);
    slot_begin(slot, fn, m);
}

void half_report(unsigned long long frame) {
    if (!g_hs.steps) return;
    const double n = g_hs.ran ? static_cast<double>(g_hs.ran) : 1.0;
    std::fprintf(stderr, "shenmue1: half steps, vblank %llu: %llu steps, %llu half steps, %llu drawn, %llu turned down; each %.0f us to run (longest %.0f), "
                 "%.0f us to draw (longest %.0f), %.0f pages put back (most %u), %.0f stores, %.0f list words (%llu there before), %.2f vblanks of guest time\n",
                 frame, static_cast<unsigned long long>(g_hs.steps), static_cast<unsigned long long>(g_hs.ran), static_cast<unsigned long long>(g_hs.drawn),
                 static_cast<unsigned long long>(g_hs.turned_down), g_hs.run_us / n, g_hs.run_max, g_hs.draw_us / n, g_hs.draw_max,
                 static_cast<double>(g_hs.pages) / n, g_hs.pages_max, static_cast<double>(g_hs.stores) / n, static_cast<double>(g_hs.words) / n, static_cast<unsigned long long>(g_hs.open),
                 static_cast<double>(g_hs.cycles) / n / (200e6 / 60));
    if (const HalfAhead& g = half_ahead(); g.runs)
        std::fprintf(stderr, "shenmue1: half steps, vblank %llu: %llu look aheads, %llu did not come to their end, %llu pictures not on the way; each %.0f us to run (longest %.0f), %.0f us to compare (longest %.0f)\n",
                     frame, static_cast<unsigned long long>(g.runs), static_cast<unsigned long long>(g.failed), static_cast<unsigned long long>(g.refused), g.run_us / static_cast<double>(g.runs), g.run_max,
                     g.look_us / static_cast<double>(g.runs), g.look_max);
    if (const HalfAhead& g = half_ahead(); g.cleared)
        std::fprintf(stderr, "shenmue1: half steps, vblank %llu: %llu pictures shown that the strips alone would have called wrong and their triangles found right\n", frame, static_cast<unsigned long long>(g.cleared));
    if (g_rides.runs)
        std::fprintf(stderr, "shenmue1: half steps, vblank %llu: what drives in the street: %llu runs of its task by itself, %llu did not come to their end, %llu words put half way, %llu jumps; each %.0f us (longest %.0f)\n", frame, static_cast<unsigned long long>(g_rides.runs),
                     static_cast<unsigned long long>(g_rides.failed), static_cast<unsigned long long>(g_rides.put), static_cast<unsigned long long>(g_rides.jumps), g_rides.us / static_cast<double>(g_rides.runs), g_rides.us_max);
    if (const HalfAhead& g = half_ahead(); g.odd_steps)
        std::fprintf(stderr, "shenmue1: half steps, vblank %llu: in %llu steps the in-between picture had something missing or too much that stands in the game's own; %llu not shown for that\n",
                     frame, static_cast<unsigned long long>(g.odd_steps), static_cast<unsigned long long>(g.odd_waits));
    if (const HalfAhead& g = half_ahead(); g.without || g.again)
        std::fprintf(stderr, "shenmue1: half steps, vblank %llu: %llu look aheads without the scene's scripts; %llu half steps made again because %llu people had to wait\n", frame, static_cast<unsigned long long>(g.without),
                     static_cast<unsigned long long>(g.again), g_half_people.waits + g_half_small.waits);
    for (const auto& w : half_ahead().without_why) std::fprintf(stderr, "shenmue1: half steps, vblank %llu: look aheads without the scene's scripts, %llu times: %s\n", g_vblank, w.second, w.first.c_str());
    if (g_hands[0] || g_hands[1] || g_hands[2])
        std::fprintf(stderr, "shenmue1: half steps, vblank %llu: hands seen from near: %llu times half way, %llu with the last step's pose, %llu not run\n", g_vblank,
                     static_cast<unsigned long long>(g_hands[0]), static_cast<unsigned long long>(g_hands[1]), static_cast<unsigned long long>(g_hands[2]));
    if (g_view_ways[0] || g_view_ways[1])
        std::fprintf(stderr, "shenmue1: half steps, vblank %llu: the view: %llu times by the camera's own half step, %llu times half way to the next step's, %llu times of them because its own left the way\n", g_vblank,
                     g_view_ways[0], g_view_ways[1], g_view_ways[2]);
    if (g_view_scripts[0] || g_view_scripts[1])
        std::fprintf(stderr, "shenmue1: half steps, vblank %llu: a view that a script moves: %llu times put half way, %llu times kept (it began, ended or was a cut)\n", g_vblank, g_view_scripts[0], g_view_scripts[1]);
    if (g_view_follows[0] || g_view_follows[1])
        std::fprintf(stderr, "shenmue1: half steps, vblank %llu: a view that follows what a script puts somewhere: %llu times half way to the look ahead's, %llu times to its own\n", g_vblank, g_view_follows[0], g_view_follows[1]);
    if (g_trails) std::fprintf(stderr, "shenmue1: half steps, vblank %llu: trails of blows put half way %llu times\n", g_vblank, g_trails);
    if (g_placed_put[0] || g_placed_put[1])
        std::fprintf(stderr, "shenmue1: half steps, vblank %llu: what a script puts somewhere: %llu times half way, %llu times kept (it began, ended or jumped)\n", g_vblank,
                     static_cast<unsigned long long>(g_placed_put[0]), static_cast<unsigned long long>(g_placed_put[1]));
    if (g_turned_put[0] || g_turned_put[1])
        std::fprintf(stderr, "shenmue1: half steps, vblank %llu: what a script turns: %llu times half way, %llu times kept (it began, ended or jumped)\n", g_vblank,
                     static_cast<unsigned long long>(g_turned_put[0]), static_cast<unsigned long long>(g_turned_put[1]));
    if (g_pose_shift[0] || g_pose_shift[1] || g_pose_shift[2])
        std::fprintf(stderr, "shenmue1: half steps, vblank %llu: poses worked out from half a step before what others added: %llu times, from before all of it: %llu times, turned back by half: %llu times\n", g_vblank,
                     static_cast<unsigned long long>(g_pose_shift[0]), static_cast<unsigned long long>(g_pose_shift[1]), static_cast<unsigned long long>(g_pose_shift[2]));
    if (g_pose_pushed) std::fprintf(stderr, "shenmue1: half steps, vblank %llu: poses that somebody had pushed along with the place: %llu times\n", g_vblank, static_cast<unsigned long long>(g_pose_pushed));
    hud_report();
    if (g_half_people.unseen) std::fprintf(stderr, "shenmue1: half steps, vblank %llu: joints beside the way that nothing is drawn with: %llu\n", g_vblank, g_half_people.unseen);
    half_small_report();
    if (g_looks[0] || g_looks[1])
        std::fprintf(stderr, "shenmue1: half steps, vblank %llu: looking: half of the look ahead's turn %llu times, of its own %llu times\n", g_vblank, static_cast<unsigned long long>(g_looks[0]), static_cast<unsigned long long>(g_looks[1]));
    if (g_track_ways)
        std::fprintf(stderr, "shenmue1: half steps, vblank %llu: people on a scene's track whose own motion moves them too: %llu times (up to %.1f mm a step)\n", g_vblank, static_cast<unsigned long long>(g_track_ways),
                     static_cast<double>(g_track_most) * 1000.0);
    if (g_placed_led || g_line_steps[0] || g_line_steps[1])
        std::fprintf(stderr, "shenmue1: half steps, vblank %llu: half of the way a script adds to a step: %llu times; things led half a step along a line: %llu times, people for whom that waits: %llu times\n", g_vblank,
                     static_cast<unsigned long long>(g_placed_led), g_line_steps[0], g_line_steps[1]);
    if (g_faces) std::fprintf(stderr, "shenmue1: half steps, vblank %llu: faces led half a step on %llu times\n", g_vblank, static_cast<unsigned long long>(g_faces));
    if (const HalfHide& g = half_hide(); g.asked)
        std::fprintf(stderr, "shenmue1: half steps, vblank %llu: does a wall hide it: asked %llu times, %llu times given the answer of both neighbours\n", g_vblank, g.asked, g.given);
    if (g_hang.people)
        std::fprintf(stderr, "shenmue1: half steps, vblank %llu: hair and ribbons put half way for %llu people, %llu joints, %llu of them left as they hung\n", frame, g_hang.people,
                     g_hang.joints, g_hang.stayed);
    if (g_cloth.pieces) std::fprintf(stderr, "shenmue1: half steps, vblank %llu: loose clothing put half way %llu times, %llu times left as it hung\n", frame, g_cloth.pieces - g_cloth.stayed, g_cloth.stayed);
    if (g_hs.interpreted) std::fprintf(stderr, "shenmue1: half steps, vblank %llu: %llu went on through the interpreter\n", frame, static_cast<unsigned long long>(g_hs.interpreted));
    for (const HalfHeld& h : g_half_held)
        if (h.task) std::fprintf(stderr, "shenmue1: half steps, vblank %llu: task %08x waited %llu times for the rule %08x\n", frame, h.task, static_cast<unsigned long long>(h.times), h.why);
    if (const HalfJoints& j = g_half_joints; j.angles || j.places || g_held_points_put)
        std::fprintf(stderr, "shenmue1: half steps, vblank %llu: joints between two frames: %llu turns (%llu put in proportion, %llu the same turn written another way), "
                     "%llu points (%llu put in proportion), %llu waited; %llu held points given again, %llu of them half way to the next step's\n",
                     frame, j.angles, j.angles_put, j.turned_over, j.places, j.places_put, j.waits, g_held_points_put, g_held_points_half);
    for (const auto& p : g_half_pieces.drawn) std::fprintf(stderr, "shenmue1: half steps, vblank %llu: the part %08x waits and was drawn again %llu times\n", frame, p.first, p.second);
    if (g_half_pieces.unknown) std::fprintf(stderr, "shenmue1: half steps, vblank %llu: an object was held %llu times for a part of a kind without a hook\n", frame, g_half_pieces.unknown);
    for (const auto& w : g_half_camera_waited) std::fprintf(stderr, "shenmue1: half steps, vblank %llu: the camera %s %llu times (rule %u)\n", frame, w.first == 1 ? "waited" : "went half of its whole step", static_cast<unsigned long long>(w.second), w.first);
    for (const auto& w : g_hs.no) std::fprintf(stderr, "shenmue1: half steps, vblank %llu: none made %llu times: %s\n", frame, static_cast<unsigned long long>(w.second), w.first.c_str());
    if (!g_sys) return;
    auto& mem = g_sys->memory;
    for (const auto& k : mem.side_notes)
        std::fprintf(stderr, "shenmue1: half steps, vblank %llu: outside main memory: %s at %08x, %u bytes, by %08x, %llu times, last value %08x\n", frame,
                     dream::mem::DcMemory::SideNote::name(k.kind), k.addr, k.size, k.tag, static_cast<unsigned long long>(k.count), k.value);
    if (mem.side_notes_lost) std::fprintf(stderr, "shenmue1: half steps, vblank %llu: %llu more not written down\n", frame, static_cast<unsigned long long>(mem.side_notes_lost));
}
