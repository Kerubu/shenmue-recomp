// "Recomp Settings" (29 December 2026): a third button on the Options page of the start menu, right below "Settings". It opens this program's own settings page (PortInfo::settings_tabs), which lies over the
// darkened page. The game goes on behind it with nothing pressed.
//
// The game knows nothing of the button. Its two presses that concern it, down from "Settings" and back up, and A on it, are taken before the page's step (0x0C183AD4) sees them; the rest the page does as always: up
// from its first button and down from its last it wraps round by itself, and ours lies between the two. Nothing is written into the game's memory. The button is drawn into the finished picture out of what the page has
// brought there from the disc: the plates of its own two buttons, its word "Settings", and single letters of its other words for "Recomp" and for the sentence in the bar.
//
// The page has a third place of its own there, for a button that a mark in the save switches on (byte +0x144 of the record at *0x0C226E78). While it is used ours is not offered.
extern bool g_half;
enum class ButtonWay { off, drawn, opens };
ButtonWay button_way() {
    static const ButtonWay way = [] {
        // Testing: off | on (the button without its page, for a recording made with it) | menu. A recording from before this day knows nothing of the button, so without the variable a replay goes without it.
        const char* const e = std::getenv("DREAM_S1_RECOMP_BUTTON");
        if (e && *e) return !std::strcmp(e, "menu") ? ButtonWay::opens : !std::strcmp(e, "on") ? ButtonWay::drawn : ButtonWay::off;
        const char* const replay = std::getenv("DREAM_REPLAY_INPUT");
        return replay && *replay ? ButtonWay::off : ButtonWay::opens;
    }();
    return way;
}
constexpr std::uint32_t kPageNumber = 0x8C226E70u, kPageWaits = 0x8C226E68u, kPageRecord = 0x8C226E78u, kPageChosen = 0x8C2AB194u, kPageVoice = 0x8C2AB1B0u, kPagePressed = 0x8C21F580u;
constexpr std::uint32_t kPageSheets = 0x8C226E98u, kPicturesAt = 0x8C22F3ECu;
constexpr std::uint32_t kSoundChosen = 0x000900ABu;  // what the page plays for A on "Settings"
constexpr std::uint32_t kLastButton = 2u;            // the game's last one, "Settings"
bool in_ram(std::uint32_t a) { return (a & 0x1F000000u) == 0x0C000000u && !(a & 3u); }
// A sheet of the page's file as it lies in the video memory (the library's record, 64 bytes): its size, what a polygon has to say to show it, its name.
struct PageSheet {
    float width = 0, height = 0;
    std::uint32_t size = 0, tcw = 0;
    std::array<char, 9> name{};
};
PageSheet page_sheet(std::uint32_t n, dream::Memory& m) {
    PageSheet s;
    const std::uint32_t numbers = m.read32(kPageSheets), table = m.read32(kPicturesAt);
    if (!in_ram(numbers) || !in_ram(table)) return s;
    const std::uint32_t k = m.read32(numbers + 4u * n);
    if (k >= 4096u) return s;
    const std::uint32_t at = table + 64u * k;
    for (std::uint32_t i = 0; i < 8; ++i) s.name[i] = static_cast<char>(m.read8(at + 52u + i));
    s.width = static_cast<float>(m.read32(at + 12u)), s.height = static_cast<float>(m.read32(at + 16u));
    s.size = m.read32(at + 44u) & 63u, s.tcw = m.read32(at + 48u);
    if (!(s.width >= 8.0f && s.width <= 1024.0f && s.height >= 8.0f && s.height <= 1024.0f)) s.tcw = 0;
    return s;
}
bool button_offered(dream::Memory& m) {
    if (button_way() == ButtonWay::off || dream::host::host_controls().native_graphics || m.read32(kPageNumber) != 1u) return false;
    const std::uint32_t record = m.read32(kPageRecord);
    if (!in_ram(record) || m.read32(record + 0x144u) != 0u) return false;
    return !std::strncmp(page_sheet(0x13u, m).name.data(), "set_e", 5);  // the English page, whose letters are known (below)
}
struct ButtonState {
    bool ours = false;                   // our button is the chosen one; the game's own choice then rests on its last
    bool skip = false;                   // what was decided for the press below
    std::uint16_t pressed = 0;
    unsigned long long step = 0, acted = 0;  // vblanks
} g_button;
bool g_button_loaded = false;            // a saved moment was loaded: the notes below belong to the place before
// The page's step is about to run. True: our button has taken what is pressed, the page does not get to see it.
bool options_step(dream::Memory& m) {
    auto& b = g_button;
    if (g_vblank > b.step + 30) b.ours = false, b.pressed = 0;  // the page has come up anew
    b.step = g_vblank;
    const std::uint16_t pressed = m.read16(kPagePressed);
    if (pressed && pressed == b.pressed && g_vblank <= b.acted + 1) return b.skip;  // the same call begun a second time (an interrupt on the function's first instruction)
    const std::uint32_t chosen = m.read32(kPageChosen);
    const bool offered = button_offered(m);
    if (!offered || chosen != kLastButton) b.ours = false;
    if (!pressed || !offered || static_cast<std::int32_t>(m.read32(kPageWaits)) > 1 || (m.read32(kPageVoice) & 0x00020000u)) return false;  // the page does not look at the buttons now
    b.pressed = pressed, b.acted = g_vblank, b.skip = false;
    const bool down = pressed & 0x2000u, up = !down && (pressed & 0x1000u);
    if (!b.ours) {
        if (down && chosen == kLastButton) b.ours = b.skip = true, g_menu_sound = kSoundCursor;
        else if (up && chosen == 1u) b.ours = true;  // over the top: the page itself goes to its last button, with its sound, and ours lies below that
        return b.skip;
    }
    if (down) b.ours = false;  // the page itself goes from its last button to its first, with its sound
    else if (up) b.ours = false, b.skip = true, g_menu_sound = kSoundCursor;
    else if (pressed & 0x0400u) {
        b.skip = true;
        if (button_way() != ButtonWay::opens || dreamcomp::open_settings_page()) g_menu_sound = kSoundChosen;
    } else if (pressed & 0xC000u) b.skip = true;  // left and right change nothing here
    return b.skip;  // B is the page's own: back to the start menu
}
// What the finished picture has to show is written down when the page is drawn, as for the scenes above (kSceneLag). A half step draws the page's last drawing once more.
struct ButtonNote { bool page = false, ours = false; std::uint32_t chosen = 0; };
std::array<ButtonNote, 16> g_button_own{};
ButtonNote g_button_drawn, g_button_aside;
void options_note(dream::Memory& m) {  // the task that draws the start menu's pages (0x0C184C76) is about to run
    if (g_half) { g_button_aside = g_button_drawn; return; }
    const std::uint32_t chosen = m.read32(kPageChosen);
    const bool page = button_offered(m) && (chosen == 1u || chosen == kLastButton);
    g_button_drawn = g_button_own[g_flat_count % g_button_own.size()] = {page, page && g_button.ours && chosen == kLastButton, chosen};
}
// The letters. Their places are worked out by a script of mine.
struct PageLetter { std::uint8_t sheet; float u0, v0, u1, v1, x, y, w, h; };  // its cell on the sheet; its place from the middle of the button; its size there
struct WordPiece { std::uint8_t sheet; std::uint8_t x0, x1, y0, y1; float size, x, y; };  // the letter's box on the sheet, counted from above; how much it is enlarged; where the box's upper left corner goes in the word's picture
struct BarPiece { std::uint8_t sheet; std::uint16_t from, to; std::uint8_t foot; std::uint16_t x; std::uint8_t line, below; };
#include "shenmue1_page_letters.inc"
// The bar's sentence for our button: one picture of the size of the page's own ones, made once out of the light points of the page's letters as they lie in the video memory, with the dark edge of the page's sentences laid around all of it.
// The renderer shows it in place of the page's own sentence; nothing of the game's memory is written. False: these are not the sheets known here.
constexpr std::uint32_t kBarPicture = 0;
bool sentence_picture(dream::Memory& m, std::span<const BarPiece> pieces, unsigned lights, int W, int H, std::uint32_t number, int& made) {  // made: 1: made, below 0: so many tries have failed
    if (made > 0 || made < -30) return made > 0;
    --made;
    std::vector<std::uint8_t> light(W * H), dark(W * H);
    dr::TextureInfo sheet;
    std::vector<std::uint32_t> px;
    int last = -1;
    for (const BarPiece& p : pieces) {
        if (p.sheet != last) {
            const PageSheet s = page_sheet(p.sheet, m);
            if (!s.tcw || !dr::describe_texture(s.tcw, s.size, 0, sheet) || sheet.indexed() || !dr::decode_texture(sheet, g_sys->memory.vram(), std::size_t{8} << 20, nullptr, px)) return false;
            last = p.sheet;
        }
        const int w = static_cast<int>(sheet.width), h = static_cast<int>(sheet.height);
        for (int y = -20; y <= p.below; ++y)
            for (int x = p.from - 1; x <= p.to; ++x) {
                const int row = h - 1 - (p.foot + y), X = p.x + x - p.from, Y = p.line + y;  // the sheets are stored upside down
                if (row < 0 || row >= h || x < 0 || x >= w || X < 0 || X >= W || Y < 0 || Y >= H) continue;
                const std::uint32_t c = px[static_cast<std::size_t>(row) * w + x];
                if ((c >> 24) == 255u) light[Y * W + X] = std::max(light[Y * W + X], static_cast<std::uint8_t>(std::min((c & 255u) / 17u, 14u)));
            }
    }
    if (static_cast<unsigned>(W * H - std::count(light.begin(), light.end(), 0)) != lights) return false;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            if (const unsigned l = light[y * W + x])
                for (int j = 0; j < 8; ++j)
                    for (int i = 0; i < 8; ++i)
                        if (const int X = x + i - 3, Y = y + j - 3; X >= 0 && X < W && Y >= 0 && Y < H) dark[Y * W + X] = std::max(dark[Y * W + X], static_cast<std::uint8_t>(kBarEdge[l - 1][j] >> (4 * i) & 15u));
    dr::HostTexture out{static_cast<unsigned>(W), static_cast<unsigned>(H), std::vector<std::uint32_t>(W * H)};
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const unsigned l = light[y * W + x], d = dark[y * W + x], grey = 17u * (l ? l : 15u - d);  // where the edge runs out it goes from black to white, as on the page's sheets
            out.pixels[(H - 1 - y) * W + x] = grey * 0x010101u | (l ? 255u : 17u * d) << 24;
        }
    dr::set_host_texture(number, std::move(out));
    made = 1;
    return true;
}
bool bar_picture(dream::Memory& m) {
    static int made = 0;
    return sentence_picture(m, kBarPieces, kBarLight, 256, 64, kBarPicture, made);
}
// The start menu's sentence for "Load" (30 December 2026, the player's wish): "Select to load and start a saved game file.", made out of the game's own words in the same way. Only
// the English page has that sheet, the 27th of the start menu's file; what the finished picture shows of it is exchanged, whatever else the page draws stays as it is.
constexpr std::uint32_t kLoadPicture = 2, kLoadSheet = 26;
bool load_sentence(dr::Frame& frame, bool aside) {
    if (!g_sys || !((g_menu_flat && g_vblank - g_menu_flat <= 8) || (aside && g_menu_own)) || dream::host::host_controls().native_graphics) return false;
    dream::Memory& m = g_sys->memory;
    const PageSheet s = page_sheet(kLoadSheet, m);
    if (!s.tcw || s.width != 512.0f || s.height != 64.0f || std::strncmp(s.name.data(), "read_t_e", 8)) return false;
    static int made = 0;
    bool any = false;
    for (auto& list : frame.lists)
        for (dr::Polygon& p : list)
            if (p.count == 4 && (p.pcw & 8u) && p.tcw == s.tcw && (p.tsp & 63u) == s.size && sentence_picture(m, kLoadPieces, kLoadLight, 512, 64, kLoadPicture, made)) p.tcw = dr::host_texture_word(kLoadPicture), any = true;
    return any;
}
// The word "Recomp" on the button is one picture as well, so that it reads like the page's own words. The letters that stand on the sheets in the size of "Settings" are taken point for point; the others belong to words
// a little smaller and are drawn anew from their outline: a point gets as much light as of its 8 x 8 places lie where the smoothly enlarged letter is lighter than kWordHalf of 15. Then the dark edge is laid around the
// whole word: a stroke of 2.65 points, one point to the right and one down, as on the page's sheets (worked out by a script of mine). False: these are not the sheets known here.
constexpr std::uint32_t kWordPicture = 1;
constexpr int kWordWide = 128, kWordHigh = 64;  // the page's own words have half this height; the edge below the "p" needs a little more
bool word_picture(dream::Memory& m) {
    static int made = 0;  // as above
    if (made > 0 || made < -30) return made > 0;
    --made;
    const auto no = [] {
        if (made == -31) std::fprintf(stderr, "shenmue1: \"Recomp\" on the button is put together from single letters: the page's sheets are not the ones known here\n");
        return false;
    };
    constexpr int kParts = 8;
    std::vector<float> light(kWordWide * kWordHigh), dark(kWordWide * kWordHigh);
    const auto at_least = [](std::vector<float>& to, int x, int y, float v) {
        if (x >= 0 && x < kWordWide && y >= 0 && y < kWordHigh) to[y * kWordWide + x] = std::max(to[y * kWordWide + x], v);
    };
    const auto weight = [](float t) {  // a smooth curve through four neighbours
        t = std::fabs(t);
        return t < 1.0f ? (1.5f * t - 2.5f) * t * t + 1.0f : t < 2.0f ? ((-0.5f * t + 2.5f) * t - 4.0f) * t + 2.0f : 0.0f;
    };
    dr::TextureInfo sheet;
    std::vector<std::uint32_t> px;
    std::vector<float> column;
    int last = -1;
    unsigned sum = 0;
    for (const WordPiece& l : kWordPieces) {
        if (l.sheet != last) {
            const PageSheet s = page_sheet(l.sheet, m);
            if (!s.tcw || !dr::describe_texture(s.tcw, s.size, 0, sheet) || sheet.indexed() || !dr::decode_texture(sheet, g_sys->memory.vram(), std::size_t{8} << 20, nullptr, px)) return no();
            if (sheet.width < l.x1 || sheet.height < l.y1) return no();
            last = l.sheet;
        }
        const auto at = [&](int x, int y) {  // the letter's light, 0 to 15: a point of the edge is as dark as it covers, so what it shows above that is the letter's
            if (x < l.x0 || x >= l.x1 || y < l.y0 || y >= l.y1) return 0;
            const std::uint32_t c = px[static_cast<std::size_t>(sheet.height - 1 - y) * sheet.width + x];  // the sheets are stored upside down
            return std::max(0, static_cast<int>(std::min(c & 255u, c >> 8 & 255u) / 17u + (c >> 24) / 17u) - 15);  // red and green: the edges of two of the words are a little yellow
        };
        for (int y = l.y0; y < l.y1; ++y)
            for (int x = l.x0; x < l.x1; ++x) sum += static_cast<unsigned>(at(x, y));
        const int left = static_cast<int>(std::floor(l.x)), top = static_cast<int>(std::floor(l.y));
        if (l.size == 1.0f && l.x == static_cast<float>(left) && l.y == static_cast<float>(top)) {
            for (int y = l.y0; y < l.y1; ++y)
                for (int x = l.x0; x < l.x1; ++x) at_least(light, left + x - l.x0, top + y - l.y0, static_cast<float>(at(x, y)) / 15.0f);
            continue;
        }
        const int wide = static_cast<int>(static_cast<float>(l.x1 - l.x0) * l.size) + 3, high = static_cast<int>(static_cast<float>(l.y1 - l.y0) * l.size) + 2;
        std::vector<int> inside(static_cast<std::size_t>(wide));
        for (int Y = top; Y < top + high; ++Y) {
            std::fill(inside.begin(), inside.end(), 0);
            for (int b = 0; b < kParts; ++b) {
                const float v = (static_cast<float>(Y) + (static_cast<float>(b) + 0.5f) / kParts - l.y) / l.size + static_cast<float>(l.y0) - 0.5f;
                const int j = static_cast<int>(std::floor(v));
                column.assign(static_cast<std::size_t>(l.x1 - l.x0 + 8), 0.0f);  // the letter's line at this height, from four columns before its box on
                for (int k = -1; k < 3; ++k)
                    for (int x = l.x0; x < l.x1; ++x) column[static_cast<std::size_t>(x - l.x0 + 4)] += static_cast<float>(at(x, j + k)) * weight(v - static_cast<float>(j + k));
                for (int X = 0; X < wide; ++X)
                    for (int a = 0; a < kParts; ++a) {
                        const float u = (static_cast<float>(left + X) + (static_cast<float>(a) + 0.5f) / kParts - l.x) / l.size - 0.5f;
                        const int i = static_cast<int>(std::floor(u));
                        if (i < -2 || i > l.x1 - l.x0) continue;
                        float g = 0;
                        for (int k = -1; k < 3; ++k) g += column[static_cast<std::size_t>(i + k + 4)] * weight(u - static_cast<float>(i + k));
                        inside[static_cast<std::size_t>(X)] += g >= kWordHalf;
                    }
            }
            for (int X = 0; X < wide; ++X) at_least(light, left + X, Y, static_cast<float>(inside[static_cast<std::size_t>(X)]) / (kParts * kParts));
        }
    }
    if (sum != kWordLight) return no();
    for (int y = 0; y < kWordHigh; ++y)
        for (int x = 0; x < kWordWide; ++x)
            if (const float l = light[y * kWordWide + x]; l > 0.0f)
                for (int j = -3; j <= 3; ++j)
                    for (int i = -3; i <= 3; ++i)
                        at_least(dark, x + i + 1, y + j + 1, l * 14.0f / 15.0f * std::clamp((2.65f - std::sqrt(static_cast<float>(i * i + j * j))) / 0.95f + 0.5f, 0.0f, 1.0f));
    dr::HostTexture out{kWordWide, kWordHigh, std::vector<std::uint32_t>(kWordWide * kWordHigh)};
    for (std::size_t i = 0; i < out.pixels.size(); ++i) {
        const float edge = dark[i] * (1.0f - light[i]);
        out.pixels[i] = static_cast<std::uint32_t>(255.0f * (1.0f - edge) + 0.5f) * 0x010101u | static_cast<std::uint32_t>(255.0f * (light[i] + edge) + 0.5f) << 24;
    }
    dr::set_host_texture(kWordPicture, std::move(out));
    made = 1;
    return true;
}
bool options_button(dr::Frame& frame, bool aside) {
    if (!g_sys) return false;
    dream::Memory& m = g_sys->memory;
    if (std::exchange(g_button_loaded, false)) {  // the first picture behind a load was drawn before the moment was saved: the loaded memory says what it shows
        const std::uint32_t chosen = m.read32(kPageChosen);
        g_button_own.fill(g_button_drawn = g_button_aside = {button_offered(m) && (chosen == 1u || chosen == kLastButton), false, chosen});
    }
    const ButtonNote note = aside ? g_button_aside : g_button_own[(g_flat_count - kSceneLag) % g_button_own.size()];
    if (!note.page) return false;
    for (auto& list : frame.lists)
        for (const float s : {std::max(1.0f, g_wide_view), 1.0f}) {  // on a wide picture the page's pieces stand squeezed around the middle
            const auto at_x = [s](float x) { return 320.0f + (x - 320.0f) / s; };
            const auto find = [&](float mx, float my, float w, float h) {  // the page's pieces with this box, in the order they are drawn
                std::vector<std::size_t> got;
                for (std::size_t i = 0; i < list.size(); ++i) {
                    const dr::Polygon& p = list[i];
                    if (p.count != 4 || !(p.pcw & 8u) || p.first + 4 > frame.vertices.size()) continue;
                    const dr::Vertex* const v = frame.vertices.data() + p.first;
                    const auto [x0, x1] = std::minmax({v[0].x, v[1].x, v[2].x, v[3].x});
                    const auto [y0, y1] = std::minmax({v[0].y, v[1].y, v[2].y, v[3].y});
                    if (std::fabs(x0 - at_x(mx - w / 2)) < 1.0f && std::fabs(x1 - at_x(mx + w / 2)) < 1.0f && std::fabs(y0 - (my - h / 2)) < 1.0f && std::fabs(y1 - (my + h / 2)) < 1.0f) got.push_back(i);
                }
                return got;
            };
            const auto one = find(222, 118, 256, 128), two = find(222, 218, 256, 128), word = find(222, 217, 128, 32);  // the plates of the two buttons (the chosen one's a second time: its glow), "Settings"
            if (one.empty() || two.empty() || word.empty()) continue;
            const auto lower = [&](const dr::Polygon& p, float dy) {
                dr::Polygon q = p;
                q.first = static_cast<std::uint32_t>(frame.vertices.size());
                for (std::uint32_t i = 0; i < p.count; ++i) {
                    dr::Vertex v = frame.vertices[p.first + i];
                    v.y += dy;
                    frame.vertices.push_back(v);
                }
                return q;
            };
            // A piece of a sheet, drawn as `like` is (its colours, its depth, the way it goes round), from (x, y) on, w x h points of the 4:3 picture.
            const auto piece = [&](const dr::Polygon& like, const PageSheet& sheet, float u0, float v0, float u1, float v1, float x, float y, float w, float h) {
                std::array<dr::Vertex, 4> a;
                std::copy_n(frame.vertices.begin() + like.first, 4, a.begin());
                const auto [x0, x1] = std::minmax({a[0].x, a[1].x, a[2].x, a[3].x});
                const auto [y0, y1] = std::minmax({a[0].y, a[1].y, a[2].y, a[3].y});
                dr::Polygon q = like;
                q.first = static_cast<std::uint32_t>(frame.vertices.size());
                q.tcw = sheet.tcw, q.tsp = (like.tsp & ~63u) | sheet.size;
                for (dr::Vertex v : a) {
                    const bool right = v.x > (x0 + x1) / 2, below = v.y > (y0 + y1) / 2;
                    v.x = at_x(right ? x + w : x), v.y = below ? y + h : y;
                    v.u = (right ? u1 : u0) / sheet.width, v.v = (below ? v1 : v0) / sheet.height;
                    frame.vertices.push_back(v);
                }
                return q;
            };
            std::vector<dr::Polygon> add;
            unsigned missing = 0;
            const auto write = [&](const dr::Polygon& like, std::span<const PageLetter> letters, float x, float y) {
                for (const PageLetter& l : letters)
                    if (const PageSheet sheet = page_sheet(l.sheet, m); sheet.tcw) add.push_back(piece(like, sheet, l.u0, l.v0, l.u1, l.v1, x + l.x, y + l.y, l.w, l.h));
                    else ++missing;
            };
            const dr::Polygon word_piece = list[word.front()];
            const std::size_t behind = std::max({one.back(), two.back(), word.back()}) + 1;
            dr::Polygon plate;
            if (note.ours) {  // the page shows its last button as chosen: that look goes down to ours, and its own plate gets the look of the one that is not chosen
                plate = lower(list[one.front()], 100.0f);
                for (const std::size_t i : two) add.push_back(lower(list[i], 100.0f));
            } else {
                add.push_back(note.chosen == 1u ? lower(list[two.front()], 100.0f) : lower(list[one.front()], 200.0f));
            }
            if (word_picture(m)) {
                PageSheet whole;
                whole.width = kWordWide, whole.height = kWordHigh, whole.size = 4u << 3 | 3u, whole.tcw = dr::host_texture_word(kWordPicture);  // 128 x 64, as a polygon says it
                add.push_back(piece(word_piece, whole, 0.0f, 0.0f, kWordWide, kWordHigh, 222.0f - kWordWide / 2, 317.0f + kWordTop, kWordWide, kWordHigh));
            } else {
                write(word_piece, kWordLetters, 222.0f, 317.0f);
            }
            add.push_back(lower(word_piece, 100.0f + kRowApart));
            const auto bar = find(332, 410, 256, 64);  // the sentence that goes with "Settings"
            const bool ours = note.ours && !bar.empty() && bar_picture(m);
            if (ours) list[bar.front()].tcw = dr::host_texture_word(kBarPicture);
            list.insert(list.begin() + static_cast<std::ptrdiff_t>(behind), add.begin(), add.end());
            if (note.ours) {
                list[two.front()] = plate;
                std::vector<std::size_t> gone(two.begin() + 1, two.end());
                if (!bar.empty() && !ours) gone.push_back(bar.front() >= behind ? bar.front() + add.size() : bar.front());
                std::sort(gone.rbegin(), gone.rend());
                for (const std::size_t i : gone) list.erase(list.begin() + static_cast<std::ptrdiff_t>(i));
            }
            if (std::FILE* const f = flat_file()) std::fprintf(f, "%llu = our button%s%s, %zu pieces, %u letters missing\n", g_vblank, note.ours ? " chosen" : "", aside ? " (in between)" : "", add.size(), missing);
            return true;
        }
    if (std::FILE* const f = flat_file()) std::fprintf(f, "%llu = our button: the page's pieces are not in this picture%s\n", g_vblank, aside ? " (in between)" : "");
    return false;
}
