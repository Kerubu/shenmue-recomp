#include <cmath>
// Shenmue (disc 1): what this port tells dreamcomp. Game facts with sources: docs/GAME-INTERNALS.md.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <cctype>

#include "card_merge.h"
#include "dream/render/display_list.h"
#include "dream/render/host_texture.h"
#include "dream/render/interpolate.h"
#include "dream/render/texture.h"
#include "dream/runtime/aica/aica.h"
#include "dream/runtime/gdrom/disc.h"
#include "dream/runtime/sha1.h"
#include "dream/runtime/fast_wait.h"
#include "dream/runtime/host_ext.h"
#include "dream/runtime/quick_key.h"
#include "dream/runtime/sh4/abi.h"
#include "dream/runtime/system.h"
#ifdef DREAM_DEV_INTERPRETER
#include "dream/runtime/devinterp/interpreter.h"
#endif
#include "dreamcomp/hook.h"
#include "dreamcomp/port.h"
#include "dreamcomp/settings.h"
#include "window_icon.h"

// music_pack.cpp
namespace s1music { void set_options(bool sequenced, bool follow_fades, double volume, double opening); }

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

// Sound (2026-12-22): Shenmue's driver sends every note both dry, panned hard left or right, and at
// full level into the AICA DSP, whose outputs it centres. At Flycast's DSP input level (the engine
// default) that centred path is ~16 dB over the dry notes and the music is near mono; at MAME's
// level (12 dB lower) it is stereo, and the player preferred it by ear on FRE0100. Default it here for
// this game only; DREAM_AICA_DSP_IN=flycast (or any other value) gives the engine default back.
// Runs before main, ahead of the mixer reading the variable at its first sample.
const bool S1_DSP_IN_DEFAULT = [] {
    // (2026-12-22: replaced by the music_reverb setting, applied in on_vblank.)
    return true;
}();

}  // namespace

namespace {

// Two words of the boot file's save code, found by RAM diffs and watched through a resume save
// and a bed save (docs/PLAN.md "Quit after a resume save"):
//  - kSaveState: 0x02 while a save question is up, 0x0a while saving, then a countdown that ends
//    at 0x78 when the closing message is on screen. The same in both saves.
//  - kMessage: the text pointer of the save dialog. The bed save moves it to its own two texts
//    (while it saves, and when it is done); the resume save (saving and leaving the game,
//    Y menu > memory card) leaves it on the YES/NO question while it saves.
constexpr std::uint32_t kSaveState = 0x8c235cf4;
constexpr std::uint32_t kMessage = 0x8c227794;

struct SaveWatch {
    bool armed = false;         // a save started (kSaveState went to 0x0a)
    bool dialog_moved = false;  // kMessage changed since: a bed save
    std::uint32_t message = 0;  // kMessage when the save started
    unsigned settled = 0;       // vblanks kSaveState has held its closing value
    bool asks = false;          // our question will follow this save
} g_save;

// ---- The quit question, drawn with the game's own YES/NO (2026-12-21) ------------------
// The game's YES/NO is eleven translucent primitives sharing one small texture: a strip with the
// words, then for each button a fill and four outline bars, the highlighted button in red. They
// are copied (geometry, colours, the strip's texels) whenever a YES/NO question of the game's is
// on screen, and drawn again after a resume save, with the player's left/right/A/B.
namespace dr = dream::render;

struct YesNo {
    bool have = false;
    float wide = 1.0f;                        // the picture's shape when it was copied
    std::vector<dr::Polygon> polys;           // strip, YES fill + 4 bars, NO fill + 4 bars
    std::vector<std::vector<dr::Vertex>> verts;
    std::uint32_t tex_addr = 0;               // the strip texture, 64-bit view
    std::vector<std::uint8_t> texels;
    // The look of a highlighted and a plain button, per primitive of a button (fill, 4 bars):
    // their vertices, of which only texture coordinates and colours are used (the red and blue
    // come from texels of the strip texture as much as from the colours).
    std::vector<std::vector<dr::Vertex>> hot, cold;
} g_yesno;

struct Asking {
    bool on = false;
    bool yes = true;         // the highlighted answer
    unsigned frames = 0;     // vblanks since it opened
    std::uint16_t down = 0;  // buttons held last vblank
    unsigned answered = 0;   // answered: vblanks until it is carried out
} g_ask;
// Sounds of the game's menus, by the number its own menus give to fn_0c17b3cc. Asked for at a vblank, started when the game calls its next
// task (see menu_sound).
constexpr std::uint32_t kSoundCursor = 0x000200ABu, kSoundConfirm = 0x000500ABu, kSoundBack = 0x000100ABu;
constexpr unsigned kAnswerWait = 24;  // 0.4 s
std::uint32_t g_menu_sound = 0;

dream::System* g_sys = nullptr;
extern float g_wide_view;  // how much wider than 4:3 the picture is (below)
// A flat piece kept from one picture and drawn into another: in between the picture may have changed its shape.
float flat_x(float x, float was_wide) { return 320.0f + (x - 320.0f) * was_wide / g_wide_view; }
bool g_game_question_up = false;  // a YES/NO question of the game's is open (from RAM, per vblank)
bool g_capture_armed = false;     // it opened and its first render has not been copied yet

unsigned tex_side(std::uint32_t bits) { return 8u << (bits & 7u); }

// One render with a YES/NO of the game's: copy it.
void capture_yesno(const dr::Frame& frame) {
    const auto& list = frame.lists[static_cast<unsigned>(dr::ListType::Translucent)];
    const dr::Polygon* strip = nullptr;
    for (const auto& p : list) {
        if (p.count != 4)
            continue;
        float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
        for (std::uint32_t i = 0; i < p.count; ++i) {
            const auto& v = frame.vertices[p.first + i];
            x0 = std::min(x0, v.x), x1 = std::max(x1, v.x), y0 = std::min(y0, v.y), y1 = std::max(y1, v.y);
        }
        if ((x1 - x0) * g_wide_view > 254 && (x1 - x0) * g_wide_view < 258 && y1 - y0 > 30 && y1 - y0 < 34 && y0 > 140 && y1 < 230) {
            strip = &p;
            break;
        }
    }
    if (!strip)
        return;
    std::vector<const dr::Polygon*> set;
    for (const auto& p : list)
        if (p.tcw == strip->tcw && p.count == 4)
            set.push_back(&p);
    if (set.size() != 11 || set.front() != strip)
        return;
    // 16-bit, not VQ, not paletted: the strip's texels can be copied as they are.
    const std::uint32_t fmt = (strip->tcw >> 27) & 7u;
    if (fmt > 2 || (strip->tcw & 0x40000000u))
        return;
    YesNo y;
    for (const auto* p : set) {
        y.polys.push_back(*p);
        y.verts.emplace_back(frame.vertices.begin() + p->first, frame.vertices.begin() + p->first + p->count);
    }
    y.wide = g_wide_view;
    y.tex_addr = (strip->tcw & 0x1FFFFFu) << 3;
    const std::uint32_t bytes = tex_side(strip->tsp >> 3) * tex_side(strip->tsp) * 2;
    if (!g_sys || y.tex_addr + bytes > dream::mem::DcMemory::kVramSize)
        return;
    const std::uint8_t* vram = g_sys->memory.vram();
    y.texels.assign(vram + y.tex_addr, vram + y.tex_addr + bytes);
    // The game's questions open with NO highlighted (the Interrupt and the overwrite question both
    // do), and only a question's first render is copied (g_capture_armed).
    const bool yes_hot = false;
    for (int k = 0; k < 5; ++k) {
        y.hot.push_back(yes_hot ? y.verts[1 + k] : y.verts[6 + k]);
        y.cold.push_back(yes_hot ? y.verts[6 + k] : y.verts[1 + k]);
    }
    y.have = true;
    g_capture_armed = false;
    if (!g_yesno.have)
        std::fprintf(stderr, "shenmue1: captured the game's YES/NO (texture 0x%06x, %u bytes)\n",
                     y.tex_addr, bytes);
    g_yesno = std::move(y);
}

void draw_yesno(dr::Frame& frame) {
    if (!g_sys)
        return;
    // The strip's texels may have been reused since: put them back.
    std::uint8_t* vram = g_sys->memory.vram();
    if (std::memcmp(vram + g_yesno.tex_addr, g_yesno.texels.data(), g_yesno.texels.size()) != 0) {
        std::memcpy(vram + g_yesno.tex_addr, g_yesno.texels.data(), g_yesno.texels.size());
        g_sys->memory.mark_vram_written(g_yesno.tex_addr, static_cast<std::uint32_t>(g_yesno.texels.size()));
    }
    auto& list = frame.lists[static_cast<unsigned>(dr::ListType::Translucent)];
    for (std::size_t i = 0; i < g_yesno.polys.size(); ++i) {
        dr::Polygon p = g_yesno.polys[i];
        p.first = static_cast<std::uint32_t>(frame.vertices.size());
        for (std::size_t k = 0; k < g_yesno.verts[i].size(); ++k) {
            dr::Vertex v = g_yesno.verts[i][k];
            if (g_yesno.wide != g_wide_view) v.x = flat_x(v.x, g_yesno.wide);
            if (i >= 1) {
                const bool is_yes = i <= 5;
                const int role = static_cast<int>(is_yes ? i - 1 : i - 6);
                const bool hot = is_yes == g_ask.yes;
                const auto& look = hot ? g_yesno.hot[role] : g_yesno.cold[role];
                const dr::Vertex& l = look[std::min(k, look.size() - 1)];
                v.u = l.u, v.v = l.v, v.base = l.base, v.offset = l.offset;
            }
            frame.vertices.push_back(v);
        }
        list.push_back(p);
    }
}

// ---- The question's wording, from the save box's own picture (2026-12-21) -------------
// The box's text is one 256x256 picture of every memory-card message (VQ, texture word low bits
// 0x0b8d90); each line on screen is two quads cut from it. the player chose genuine letters only, so the
// second line is rebuilt from whole words of that picture: "Now" (from "Now saving."), the line's
// own "exit the game", and the "?" of "file?". Texel columns and the row offsets that put each piece
// on the line's baseline were measured on the picture (docs/GAME-INTERNALS.md). Nothing is written
// to video memory: only which part of the picture each quad shows changes.
constexpr std::uint32_t kBoxTextTex = 0x0b8d90;
struct Cut {
    std::uint16_t base;    // the source line's baseline row
    std::uint16_t u0, u1;  // texel columns, inclusive
    std::uint8_t gap;      // texels of space before it
    std::uint8_t beside;   // another letter's ink is in the column right beside it: 1 = on the left, 2 = on the right
    std::uint8_t top = 0;  // it ends this many rows above the baseline (0: with the row of text)
};
constexpr Cut kLine2[] = {
    {162, 150, 190, 0, 2},  // Now
    {37, 127, 245, 5, 3},   // exit the game
    {62, 226, 237, 2, 3},   // ?
};
// A quad of a line of text the game drew: its texture's rows and columns, and where on the screen they are.
struct TextQuad {
    dr::Polygon poly;
    std::vector<dr::Vertex> v;
    float x0 = 1e9f, x1 = -1e9f, u0 = 0, u1 = 0, v0 = 1e9f, v1 = -1e9f, y0 = 0, y1 = 0;  // left and right; lowest and highest row and their y
    TextQuad(const dr::Frame& frame, const dr::Polygon& p) : poly(p), v(frame.vertices.begin() + p.first, frame.vertices.begin() + p.first + p.count) {
        for (const auto& c : v) {
            if (c.x < x0) x0 = c.x, u0 = c.u * 256;
            if (c.x > x1) x1 = c.x, u1 = c.u * 256;
            if (c.v * 256 < v0) v0 = c.v * 256, y0 = c.y;
            if (c.v * 256 > v1) v1 = c.v * 256, y1 = c.y;
        }
    }
    bool ok() const { return v.size() == 4 && u1 > u0 && v1 > v0; }
    float per_texel() const { return (x1 - x0) / (u1 - u0); }
    float per_row() const { return (y1 - y0) / (v1 - v0); }
};
// Draws one cut in the place and size of that line, its left edge at x (`base`: the baseline row of the line's own picture row). Returns
// where it ends. The filter mixes neighbouring texels, so beside another letter's ink the outer half texel is drawn from the cut's own
// edge column alone.
float draw_cut(dr::Frame& frame, const TextQuad& q, float base, const Cut& cut, float x) {
    auto& list = frame.lists[static_cast<unsigned>(dr::ListType::Translucent)];
    const float per_texel = q.per_texel(), mid = (q.x0 + q.x1) / 2, end = x + (cut.u1 + 1 - cut.u0) * per_texel;
    const float limit = cut.top ? static_cast<float>(cut.base + cut.top + 1) : 1e9f;
    const auto quad = [&](float xa, float xb, float ua, float ub) {
        dr::Polygon p = q.poly;
        p.first = static_cast<std::uint32_t>(frame.vertices.size());
        for (auto c : q.v) {
            const bool right = c.x > mid;
            c.x = right ? xb : xa;
            c.u = (right ? ub : ua) / 256;
            float row = c.v * 256 + static_cast<float>(cut.base) - base;
            if (row > limit) c.y -= (row - limit) * q.per_row(), row = limit;
            c.v = row / 256;
            frame.vertices.push_back(c);
        }
        list.push_back(p);
    };
    const float l = cut.beside & 1 ? 0.5f : 0.0f, r = cut.beside & 2 ? 0.5f : 0.0f;
    const float a = static_cast<float>(cut.u0), b = static_cast<float>(cut.u1 + 1);
    if (l > 0) quad(x, x + l * per_texel, a + l, a + l);
    quad(x + l * per_texel, end - r * per_texel, a + l, b - r);
    if (r > 0) quad(end - r * per_texel, end, b - r, b - r);
    return end;
}

// The English closing message's box picture (FNV-1a of its VQ data). The new line 2 is cut from
// English glyphs, so other languages keep the game's own line (2026-12-22: in German the cuts
// read as nonsense). The YES/NO is the game's own and shows in every language.
constexpr std::uint32_t kClosingPictureEn = 0x9075B3F7u;  // the same picture as the saving box

// Where the box's letter picture is this time (2026-12-22): the game does not always load it at
// 0x0b8d90. After a normal save earlier in the session the player's resume save drew it from another
// address, and the whole check found a different picture there, so the line stayed as the game's.
// Each 256x256 VQ texture the frame's translucent quads use is hashed (FNV-1a of its 18,432 bytes),
// and the one that is the English picture is used. 0 when none is.
std::uint32_t find_box_text(const dr::Frame& frame, std::uint32_t want) {
    if (!g_sys)
        return 0;
    static std::uint32_t last_addr = 0, last_hash = 0;
    const auto& list = frame.lists[static_cast<unsigned>(dr::ListType::Translucent)];
    std::vector<std::uint32_t> seen;
    for (const auto& p : list) {
        if (p.count != 4 || !(p.tcw & 0x40000000u))
            continue;  // VQ only
        if (tex_side(p.tsp >> 3) != 256 || tex_side(p.tsp) != 256)
            continue;
        const std::uint32_t a = p.tcw & 0x1FFFFFu;
        if (std::find(seen.begin(), seen.end(), a) != seen.end())
            continue;
        seen.push_back(a);
        if (static_cast<std::uint64_t>(a) * 8 + 2048 + 256 * 256 / 4 > dream::mem::DcMemory::kVramSize)
            continue;
        const std::uint8_t* pic = g_sys->memory.vram() + (static_cast<std::uint64_t>(a) << 3);
        std::uint32_t h = 0x811C9DC5u;
        for (std::uint32_t i = 0; i < 2048 + 256 * 256 / 4; ++i)
            h = (h ^ pic[i]) * 0x01000193u;
        if (h == want) {
            if (a != last_addr || h != last_hash) {
                std::fprintf(stderr, "shenmue1: box letters found at texture 0x%06x\n", a);
                last_addr = a, last_hash = h;
            }
            return a;
        }
    }
    return 0;
}

enum class Words { Shown, OwnLanguage, Missing };
// What the closing message looked like when it was last whole (its letters' quads as we changed them, and the letters themselves).
struct ClosingText {
    std::vector<dr::Polygon> polys;
    std::vector<std::vector<dr::Vertex>> verts;
    std::vector<std::uint8_t> letters;
    std::uint32_t tex = 0;
    unsigned missing = 0;  // pictures in a row without it
    float wide = 1.0f;     // the picture's shape then
} g_closing;
// Shown: the frame shows the question's words. OwnLanguage: another language, which keeps the game's own line. Missing: the message is not in
// this frame (or not its letters), although it has been there before.
Words reword_line2(dr::Frame& frame) {
    std::uint32_t box_tex = kBoxTextTex;
    if (g_sys) {
        if (const std::uint32_t found = find_box_text(frame, kClosingPictureEn))
            box_tex = found;
        const std::uint8_t* pic = g_sys->memory.vram() + (box_tex << 3);
        std::uint32_t h = 0x811C9DC5u;
        for (std::uint32_t i = 0; i < 2048 + 256 * 256 / 4; ++i)
            h = (h ^ pic[i]) * 0x01000193u;
        static std::uint32_t logged = 0;
        if (h != logged) {
            logged = h;
            std::fprintf(stderr, "shenmue1: closing message picture %08x (%s)\n", h,
                         h == kClosingPictureEn ? "English: line 2 reworded" : "left as it is");
            // DREAM_S1_DUMP_BOXPIC=FILE (testing): the picture's bytes as the closing message found them.
            if (const char* dump = std::getenv("DREAM_S1_DUMP_BOXPIC"))
                if (FILE* f = std::fopen(dump, "wb")) {
                    std::fwrite(pic, 1, 2048 + 256 * 256 / 4, f);
                    std::fclose(f);
                }
        }
        if (h != kClosingPictureEn)
            return g_closing.letters.empty() ? Words::OwnLanguage : Words::Missing;
    }
    auto& list = frame.lists[static_cast<unsigned>(dr::ListType::Translucent)];
    // The closing line: quads of the box text showing texel rows 34..53.
    std::vector<std::size_t> line;
    for (std::size_t i = 0; i < list.size(); ++i) {
        const auto& p = list[i];
        if ((p.tcw & 0x1FFFFFu) != box_tex || p.count != 4)
            continue;
        float v = 0;
        for (std::uint32_t k = 0; k < 4; ++k)
            v += frame.vertices[p.first + k].v;
        v = v / 4 * 256;
        if (v > 30 && v < 57)
            line.push_back(i);
    }
    if (line.empty())
        return g_closing.letters.empty() ? Words::OwnLanguage : Words::Missing;
    // Screen pixels per texel and where texel column 0 of the line sits, from its first quad.
    const TextQuad q(frame, list[line.front()]);
    if (!q.ok())
        return Words::Missing;
    const float per_texel = q.per_texel();
    // The line's left edge: the leftmost point of any of its quads.
    float left = 1e9f;
    for (std::size_t i : line)
        for (std::uint32_t k = 0; k < 4; ++k) {
            const auto& v = frame.vertices[list[i].first + k];
            left = std::min(left, v.x - (v.u * 256) * per_texel);
        }
    static bool logged = false;
    if (!logged) {
        logged = true;
        std::fprintf(stderr, "shenmue1: closing line has %zu quads, %.3f px per texel, from x %.1f\n",
                     line.size(), per_texel, left);
    }
    for (auto it = line.rbegin(); it != line.rend(); ++it)
        list.erase(list.begin() + static_cast<std::ptrdiff_t>(*it));
    float x = left;
    for (const Cut& cut : kLine2) x = draw_cut(frame, q, 37, cut, x + cut.gap * per_texel);
    if (g_sys) {
        g_closing.polys.clear();
        g_closing.verts.clear();
        for (const auto& p : list)
            if ((p.tcw & 0x1FFFFFu) == box_tex && p.count == 4) {
                g_closing.polys.push_back(p);
                g_closing.verts.emplace_back(frame.vertices.begin() + p.first, frame.vertices.begin() + p.first + p.count);
            }
        const std::uint8_t* pic = g_sys->memory.vram() + (box_tex << 3);
        g_closing.letters.assign(pic, pic + 2048 + 256 * 256 / 4);
        g_closing.tex = box_tex;
        g_closing.missing = 0;
        g_closing.wide = g_wide_view;
    }
    return Words::Shown;
}
// The message is gone from the game's picture although the question is still open: the same words again, from the last whole one.
void draw_closing_again(dr::Frame& frame) {
    if (!g_sys || g_closing.letters.empty())
        return;
    const std::uint32_t at = g_closing.tex << 3;
    std::uint8_t* vram = g_sys->memory.vram();
    if (std::memcmp(vram + at, g_closing.letters.data(), g_closing.letters.size()) != 0) {
        std::memcpy(vram + at, g_closing.letters.data(), g_closing.letters.size());
        g_sys->memory.mark_vram_written(at, static_cast<std::uint32_t>(g_closing.letters.size()));
    }
    auto& list = frame.lists[static_cast<unsigned>(dr::ListType::Translucent)];
    for (std::size_t i = 0; i < g_closing.polys.size(); ++i) {
        dr::Polygon p = g_closing.polys[i];
        p.first = static_cast<std::uint32_t>(frame.vertices.size());
        for (dr::Vertex v : g_closing.verts[i]) {
            if (g_closing.wide != g_wide_view) v.x = flat_x(v.x, g_closing.wide);
            frame.vertices.push_back(v);
        }
        list.push_back(p);
    }
}

// ---- The saving box, reworded from the same picture's own letters (2026-12-22) ---------
// The three lines about the console's power and the memory card become "Do not
// close the / game or turn your computer / power OFF." Whole words where the picture has them, single
// letters cut at the picture's own letter gaps where it does not (close, your, computer). Only when
// the picture in video memory is the English one, byte for byte (FNV-1a of its 18,432 bytes); the
// other languages keep the game's lines until their own tables are measured. Nothing is written to
// video memory or disc: only which part of the picture each quad shows changes.
constexpr Cut kDoNotClose[] = {{137, 0, 57, 6, 0}, {62, 117, 125, 6, 3}, {62, 164, 168, 0, 3}, {137, 40, 50, 0, 3},  // Do not, c, l, o,
                               {62, 55, 62, 0, 3}, {137, 125, 133, 0, 3}, {137, 106, 133, 6, 2}};                    // s, e, the
constexpr Cut kGameOrTurn[] = {{37, 199, 245, 6, 3}, {112, 104, 122, 6, 2}, {137, 62, 100, 6, 2}};                   // game, or, turn
// "ou" ends 13 rows up: above it are three dots of the letter that stands before it in the picture (2026-12-23: a white dot over the y).
constexpr Cut kYourComputer[] = {{87, 164, 175, 6, 3}, {37, 14, 34, 0, 3, 13}, {137, 81, 87, 0, 3},                  // y, ou, r,
                                 {62, 117, 163, 6, 3}, {137, 70, 80, 0, 3}, {62, 179, 193, 0, 3}, {137, 81, 87, 0, 3}};  // comp, u, te, r
constexpr Cut kPowerOff[] = {{112, 0, 98, 6, 2}, {87, 219, 223, 1, 3, 3}};                                            // power OFF, .
// What each line of the box says, in up to two pieces. The first line keeps what the game wrote there first: its short note, or in the window
// for saving and leaving one sentence, which is as wide as the box: there everything else starts on the second line.
constexpr std::size_t kBoxLines = 3;
struct TextLine { std::span<const Cut> piece[2]; };
constexpr TextLine kSavingLines[kBoxLines] = {{{kDoNotClose}}, {{kGameOrTurn, kYourComputer}}, {{kPowerOff}}};
constexpr TextLine kExitLines[kBoxLines] = {{}, {{kDoNotClose, kGameOrTurn}}, {{kYourComputer, kPowerOff}}};
constexpr std::uint32_t kResumePictureEn = 0x9075B3F7u;  // RESUME0E.SPR's VQ data, FNV-1a
constexpr std::uint32_t kVqBytes = 2048 + 256 * 256 / 4;

bool reword_saving_box(dr::Frame& frame) {
    if (!g_sys)
        return false;
    std::uint32_t box_tex = kBoxTextTex;
    if (const std::uint32_t found = find_box_text(frame, kResumePictureEn))
        box_tex = found;
    // The box's text quads, by screen line. The game draws the picture as one text stream wrapped
    // across texture rows, so a screen line can be two quads from two rows (2026-12-22, dumped:
    // line 1 = "Now saving." from one row + the rest from the next; lines 2-3 likewise).
    std::vector<std::vector<std::size_t>> lines;
    {
        const auto& tl = frame.lists[static_cast<unsigned>(dr::ListType::Translucent)];
        std::vector<std::pair<float, std::size_t>> quads;
        for (std::size_t i = 0; i < tl.size(); ++i) {
            const auto& p = tl[i];
            if ((p.tcw & 0x1FFFFFu) != box_tex || p.count != 4)
                continue;
            float top = 1e9f, right = -1e9f;
            for (std::uint32_t k = 0; k < 4; ++k) {
                top = std::min(top, frame.vertices[p.first + k].y);
                right = std::max(right, frame.vertices[p.first + k].x);
            }
            if (right <= 0 || top <= 0)
                continue;  // the full-screen quad
            quads.push_back({top, i});
        }
        std::sort(quads.begin(), quads.end());
        float last = -1e9f;
        for (const auto& [top, i] : quads) {
            if (top - last > 8)
                lines.emplace_back();
            lines.back().push_back(i);
            last = top;
        }
    }
    if (lines.size() != kBoxLines)
        return false;  // not the saving box
    const std::uint8_t* pic = g_sys->memory.vram() + (box_tex << 3);
    std::uint32_t h = 0x811C9DC5u;
    for (std::uint32_t i = 0; i < kVqBytes; ++i)
        h = (h ^ pic[i]) * 0x01000193u;
    static std::uint32_t logged = 0;
    if (h != logged) {
        logged = h;
        std::fprintf(stderr, "shenmue1: saving box picture %08x (%s)\n", h,
                     h == kResumePictureEn ? "English: reworded" : "not English: left as it is");
    }
    if (h != kResumePictureEn)
        return false;
    auto& list = frame.lists[static_cast<unsigned>(dr::ListType::Translucent)];
    // Sort each line's quads left to right.
    for (auto& line : lines)
        std::sort(line.begin(), line.end(), [&](std::size_t x, std::size_t y) {
            return frame.vertices[list[x].first].x < frame.vertices[list[y].first].x;
        });
    const TextQuad first(frame, list[lines[0].front()]);
    if (!first.ok())
        return false;
    const TextLine* text = first.u1 - first.u0 > 180 ? kExitLines : kSavingLines;  // 250 texels wide against 105
    // Where each line is drawn: in the place of the first quad that goes.
    std::vector<TextQuad> at;
    std::vector<std::size_t> gone;
    for (std::size_t n = 0; n < kBoxLines; ++n) {
        const std::size_t keep = n == 0 ? 1 : 0;
        if (lines[n].size() > keep)
            at.emplace_back(frame, list[lines[n][keep]]);
        else if (text[n].piece[0].empty())
            at.push_back(first);
        else
            return false;
        if (!at.back().ok())
            return false;
        gone.insert(gone.end(), lines[n].begin() + static_cast<std::ptrdiff_t>(std::min(keep, lines[n].size())), lines[n].end());
    }
    for (std::size_t n = 0; n < kBoxLines; ++n) {
        const TextQuad& q = at[n];
        bool begins = n > 0;  // no space at the beginning of a line
        float x = q.x0;
        for (const auto& piece : text[n].piece)
            for (const Cut& cut : piece) {
                x = draw_cut(frame, q, q.v0 + 6, cut, begins ? x : x + cut.gap * q.per_texel());  // a row of text is 25 rows, its baseline 6 above the lowest
                begins = false;
            }
    }
    std::sort(gone.begin(), gone.end());
    for (auto it = gone.rbegin(); it != gone.rend(); ++it)
        list.erase(list.begin() + static_cast<std::ptrdiff_t>(*it));
    return true;
}

// DREAM_S1_FRAMEPROBE (testing, 2026-12-23): why frames drop to 30 at 60. Writes frameprobe.txt in
// the working folder: "v VBLANK CYCLES FRAMESTART" at each vblank (the guest clock, and the vblank
// count the game's current frame started at, 0x8c219028, and the device bursts so far: the
// display list going to the graphics chip as it is built) and "r CYCLES POLYS" when the game hands
// the graphics chip a display list. Needs a window (DREAM_WINDOW_OFFSCREEN=1 --window), as frames
// reach the port only through the presenter. Off unless set.
std::FILE* frameprobe_file() {
    static std::FILE* f = std::getenv("DREAM_S1_FRAMEPROBE") ? std::fopen("frameprobe.txt", "w") : nullptr;
    return f;
}
// DREAM_S1_HUDPROBE (testing, 2026-12-23): which 2D/HUD pieces are on each frame. Writes
// hudprobe.txt in the working folder, one line per frame handed to the graphics chip: "f CYCLES
// O/T/P" (polygons per list), then for every polygon in the translucent and punch-through lists
// "tcw:x0,y0:x1,y1:argb:u0,v0,u1,v1" (its texture word, the bounding box of its vertices rounded to pixels,
// the first vertex's colour, the part of the texture in 1/256). Comparing frames shows a piece that comes and goes. Needs a window
// (DREAM_WINDOW_OFFSCREEN=1 --window), as DREAM_S1_FRAMEPROBE.
void hud_probe(const dr::Frame& frame) {
    static std::FILE* f = std::getenv("DREAM_S1_HUDPROBE") ? std::fopen("hudprobe.txt", "w") : nullptr;
    if (!f || !g_sys)
        return;
    std::fprintf(f, "f %llu %zu/%zu/%zu", static_cast<unsigned long long>(g_sys->sched.now()),
                 frame.lists[0].size(), frame.lists[2].size(), frame.lists[4].size());
    for (unsigned li : {2u, 4u})
        for (const auto& poly : frame.lists[li]) {
            float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f, u0 = 1e9f, v0 = 1e9f, u1 = -1e9f, v1 = -1e9f;
            for (std::uint32_t i = 0; i < poly.count && poly.first + i < frame.vertices.size(); ++i) {
                const auto& v = frame.vertices[poly.first + i];
                x0 = std::min(x0, v.x); y0 = std::min(y0, v.y); x1 = std::max(x1, v.x); y1 = std::max(y1, v.y);
                u0 = std::min(u0, v.u); v0 = std::min(v0, v.v); u1 = std::max(u1, v.u); v1 = std::max(v1, v.v);
            }
            const std::uint32_t c = poly.first < frame.vertices.size() ? frame.vertices[poly.first].base : 0;
            std::fprintf(f, " %c%08x:%d,%d:%d,%d:%08x:%.1f,%.1f,%.1f,%.1f", li == 2 ? 't' : 'p', poly.tcw, static_cast<int>(x0),
                         static_cast<int>(y0), static_cast<int>(x1), static_cast<int>(y1), c, 256.0f * u0, 256.0f * v0, 256.0f * u1, 256.0f * v1);
        }
    std::fputc('\n', f);
}
void half_rate_hint_for_frame();
void list_check(const dr::Frame& frame);
bool net_check(const dr::Frame& frame, bool extra = false);
extern bool g_net_keep;
void card_again(dream::Memory& m);
void fast_card(dream::Memory& m, dreamcomp::Settings& settings);
unsigned g_fast_busy = 0;  // vblanks for which the card has been written under one of the game's messages (fast_card)
void input_log(const dr::Frame& frame);
bool between_is_repeat();
void half_pictures(const dr::Frame& frame, bool extra);
void half_ahead_seen(const dr::Frame& frame);
// ---- The first pictures of Hang On and Space Harrier (2026-12-24) -----------------------------
// Both arcade programs draw three pictures of their own before their start screen is set up: Hang On an empty road, twice, and plain sky; Space
// Harrier its empty ground under a bright sky. They lie like that in the game's memory and in its lists, so the game itself makes them (a console
// most likely shows them too). They follow seconds of black, and the start screen after them is darker (Hang On's is nearly black): a flash of the
// whole screen, 0.05 s at full speed and up to a quarter of a second when the game runs slowly.
// They are a bright flash of the whole screen, so they stay black unless hide_arcade_start_flash = off is in settings.ini.
// From the program's start on, its picture is left out of the list three times, in Hang On until the program has drawn a black picture itself;
// whatever the game draws over it (the clock) stays. After that nothing is touched until the next start, so no dark picture can come into a running
// game. Should Hang On's black picture never come, its picture is let in slowly after kMost pictures, so that the guard makes no flash of its own.
struct ArcadeStart {
    static constexpr unsigned kFirst = 3, kMost = 120, kFade = 64;
    int game = 0;                     // 1 Hang On, 2 Space Harrier: started, and its start screen has not been drawn yet
    unsigned taken = 0, faded = 0;
    double most = 0;                  // the brightest picture left out (Hang On), of 255
};
ArcadeStart g_arcade_start;
unsigned g_arcade_without = 60;  // vblanks without an arcade program (arcade_sticks)
bool g_arcade_runs = false;      // an arcade game runs: the console's own stick layout
extern unsigned long long g_vblank;
int arcade_program(dream::Memory& m) {
    const std::uint32_t record = m.read32(0x8C1F3FF8u);
    if ((record & 0x1F000000u) != 0x0C000000u) return 0;
    const std::uint32_t fn = m.read32(record | 0x80000000u) & 0x1FFFFFFFu;
    return fn == 0x0c0df4ccu ? 1 : fn == 0x0c0df9a8u ? 2 : 0;
}
// The mean brightness (of 255) of Hang On's picture: 320x224 in a 512x256 texture in scan order (ARGB1555), at column 96 and row 16.
double hang_on_brightness(const dr::Polygon& p) {
    const std::uint32_t tex = (p.tcw & 0x1FFFFFu) << 3;
    if (static_cast<std::uint64_t>(tex) + 512u * 256u * 2u > dream::mem::DcMemory::kVramSize) return 0;
    const std::uint8_t* vram = g_sys->memory.vram() + tex;
    std::uint64_t sum = 0;
    for (std::uint32_t y = 16; y < 240; ++y)
        for (std::uint32_t x = 96; x < 416; ++x) {
            const std::uint8_t* t = vram + (y * 512u + x) * 2u;
            const std::uint32_t w = t[0] | static_cast<std::uint32_t>(t[1]) << 8;
            sum += 2u * (w >> 10 & 31u) + 5u * (w >> 5 & 31u) + (w & 31u);
        }
    return static_cast<double>(sum) / (320.0 * 224.0) * 255.0 / (8.0 * 31.0);
}
void arcade_start(dr::Frame& frame) {
    ArcadeStart& s = g_arcade_start;
    if (!s.game || !g_sys) return;
    // The program's picture is one texture in scan order over the whole screen: Hang On's 512x256 ARGB1555, Space Harrier's 1024x1024 RGB565.
    const std::uint32_t tcw = s.game == 1 ? 0x04000000u : 0x0C000000u, size = s.game == 1 ? 0x35u : 0x3Fu;
    auto& list = frame.lists[static_cast<unsigned>(dr::ListType::Opaque)];
    std::size_t at = 0;
    for (; at < list.size(); ++at) {
        const dr::Polygon& p = list[at];
        if ((p.tcw & 0xFE000000u) != tcw || (p.tsp & 0x3Fu) != size) continue;
        float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
        for (std::uint32_t i = 0; i < p.count && p.first + i < frame.vertices.size(); ++i) {
            const auto& v = frame.vertices[p.first + i];
            x0 = std::min(x0, v.x); x1 = std::max(x1, v.x); y0 = std::min(y0, v.y); y1 = std::max(y1, v.y);
        }
        if (x1 - x0 >= 600 && y1 - y0 >= 400) break;
    }
    if (at == list.size()) return;
    const char* const name = s.game == 1 ? "Hang On" : "Space Harrier";
    dr::Polygon& p = list[at];
    const double bright = s.game == 1 ? hang_on_brightness(p) : 0;
    static const bool never_black = std::getenv("DREAM_S1_START_FLASH") && !std::strcmp(std::getenv("DREAM_S1_START_FLASH"), "never");  // testing
    // Hang On's start screen itself begins at under 2 of 255, the three pictures before it have 65 to 112.
    if (s.taken >= ArcadeStart::kFirst && bright < 8.0 && !(never_black && s.game == 1)) {
        std::fprintf(stderr, "shenmue1: vblank %llu: %s: its picture is shown from here on, the %u before the start screen were left out", g_vblank, name, s.taken);
        if (s.game == 1) std::fprintf(stderr, " (up to %.1f of 255)", s.most);
        std::fputc('\n', stderr);
        s.game = 0;
        return;
    }
    s.most = std::max(s.most, bright);
    if (s.taken < ArcadeStart::kMost) {
        ++s.taken;
        list.erase(list.begin() + static_cast<std::ptrdiff_t>(at));
        return;
    }
    if (!s.faded) std::fprintf(stderr, "shenmue1: vblank %llu: %s: no black picture of its own in %u pictures: let in slowly\n", g_vblank, name, s.taken);
    const std::uint32_t k = 255u * ++s.faded / ArcadeStart::kFade;
    p.tsp = (p.tsp & ~0xC0u) | 0x40u;  // texture times colour
    for (std::uint32_t i = 0; i < p.count && p.first + i < frame.vertices.size(); ++i) {
        frame.vertices[p.first + i].base = 0xFF000000u | k * 0x010101u;
        frame.vertices[p.first + i].offset = 0;
    }
    if (s.faded >= ArcadeStart::kFade) s.game = 0;
}
// ---- A wide picture without the game's world (28 December 2026) ------------------------------
// The start menu, the title and the game's other full pages are drawn for 4:3, and so is the one texture Hang On and Space Harrier show. They keep that shape, in the middle, between black
// sides. Which it is, the picture says itself: the world has pieces that reach into the depth, a page is flat and has a picture over all of the 4:3 part. One that says neither (black, a
// fade, letters alone) is taken for what the one before it was, so the sides never change on their own.
bool g_wide_page = false;
unsigned long long g_wide_filled = 0;  // the vblank a page was drawn whose own sheet fills the wide picture (flat_in)
unsigned long long g_wide_clouds = 0;  // the vblank the title page's clouds were drawn (flat_in): clouds_fold() makes them reach both edges, so that page needs no black sides
unsigned long long g_menu_flat = 0;    // the vblank the start menu or one of its file pages last drew a flat piece: load_sentence()
unsigned long long g_wide_sheet = 0;   // the same for the blue sheet behind the start menu and its file pages: a mark of its own, because the title page is told from them by the one above (HudKind::title)
bool clouds_now() { return (g_wide_clouds && g_vblank - g_wide_clouds <= 8) || (g_wide_sheet && g_vblank - g_wide_sheet <= 8); }
// The same two marks as the game's last own picture found them. An extra picture belongs to that one, however long the game stood still in between: on the way out of Options it stands for 44 vblanks,
// and the extra picture behind it got black sides for one vblank, because the marks had run out by then (30 December 2026).
bool g_clouds_own = false, g_menu_own = false;
unsigned long long g_wide_sky = 0;     // the vblank the sky was drawn for a picture not shown yet: a picture of the sky alone is the world too
// hud_layout = fit: what stands at a side of the 4:3 picture stands at that side of the wide one, as large as before and as far from the edge. Every flat piece is first put where the 4:3 picture has
// it (flat_in) and written down here with the side it belongs to; it moves only when the picture is whole and is the world. Between black sides (a page, an arcade machine's game, the opening film)
// nothing moves: the clock stands there exactly where the 4:3 picture has it.
struct FlatPiece {
    float x0 = 0, x1 = 0, y0 = 0, y1 = 0;  // its box as it is drawn
    int side = 0;                          // -1 the left edge, 1 the right one, 2 it lies around the picture and reaches both, 0 it stays
    bool joins = false;                    // a number or a line of words that any box may ask for: it goes with the box it lies on
    unsigned at = 0;                       // the count of the game's own pictures when it was drawn
};
std::vector<FlatPiece> g_flat_pieces;
unsigned g_flat_count = 0;
std::FILE* flat_file() {  // DREAM_S1_FLAT_LOG=FILE (testing): every flat piece as the game asks for it, and what became of them in each picture
    static std::FILE* const f = [] { const char* p = std::getenv("DREAM_S1_FLAT_LOG"); return p && *p ? std::fopen(p, "wb") : nullptr; }();
    return f;
}
void flat_sides(dr::Frame& frame, bool world) {
    auto& L = g_flat_pieces;
    if (L.empty()) return;
    std::erase_if(L, [](const FlatPiece& p) { return p.at + 6 < g_flat_count; });  // the game is a picture or two ahead of the one that is shown
    if (!world || L.empty()) {
        if (std::FILE* const f = flat_file(); f && !L.empty()) std::fprintf(f, "%llu = page, %zu pieces of the HUD known, all stay\n", g_vblank, L.size());
        return;
    }
    unsigned moved = 0, lag = 99;
    for (bool more = true; more;) {
        more = false;
        for (FlatPiece& p : L)
            if (p.joins && !p.side)
                for (const FlatPiece& q : L)
                    if (q.side < 0 && p.x0 <= q.x1 + 8.0f && q.x0 <= p.x1 + 8.0f && p.y0 <= q.y1 + 10.0f && q.y0 <= p.y1 + 10.0f) {
                        p.side = q.side, more = true;
                        break;
                    }
    }
    const float by = 320.0f - 320.0f / g_wide_view;
    for (auto& list : frame.lists)
        for (const dr::Polygon& p : list) {
            if (p.count != 4 || p.first + 4 > frame.vertices.size()) continue;
            dr::Vertex* const v = frame.vertices.data() + p.first;
            if (v[1].z != v[0].z || v[2].z != v[0].z || v[3].z != v[0].z) continue;
            const auto [x0, x1] = std::minmax({v[0].x, v[1].x, v[2].x, v[3].x});
            const auto [y0, y1] = std::minmax({v[0].y, v[1].y, v[2].y, v[3].y});
            for (std::size_t i = L.size(); i-- > 0;) {  // the newest first
                if (L[i].x0 != x0 || L[i].x1 != x1 || L[i].y0 != y0 || L[i].y1 != y1) continue;
                if (L[i].side) {
                    for (unsigned k = 0; k < 4; ++k) v[k].x = L[i].side == 2 ? 320.0f + (v[k].x - 320.0f) * g_wide_view : v[k].x + static_cast<float>(L[i].side) * by;
                    ++moved;
                    if (flat_file() && std::count_if(L.begin(), L.end(), [&](const FlatPiece& q) { return q.x0 == x0 && q.x1 == x1 && q.y0 == y0 && q.y1 == y1; }) == 1) lag = g_flat_count - L[i].at;
                }
                break;
            }
        }
    if (std::FILE* const f = flat_file()) std::fprintf(f, "%llu = world, %zu pieces of the HUD known, %u moved, drawn %u ago\n", g_vblank, L.size(), moved, lag);
}
// cutscenes = wide | 4:3 (29 December 2026): how a wide picture shows the game's story scenes. wide: the wider view, as everywhere. 4:3: between black sides, as the original has them. Both are made of
// the finished picture: the game works out and draws the same. Any other word counts as wide.
// A story scene is where the game takes the view itself and puts its clock away:
//   - what its scene player shows (0x8C2246F0: the scene's record or 0; its byte at +4 is what the game's own question 0x0C1558D2 gives back: the camera and the clock ask it too), until the camera's
//     mode (0x8C203674) is no longer that player's, 8: the picture may still fade out;
//   - what a script plays by itself, such as the first QTE: the camera is in one of the modes that the game keeps for scripts (its own list, 0x0C09EB28) and a script has put the clock away (0x8C203C60,
//     set by 0x0C0AD870). Not the pages with the moves in practice, which put it away too: their word 0x8C227820 is not 0 then.
// A talk in the street, a question at a machine, a look at something: there the clock stays, and so does the wide view.
// It is written down when the view of a picture is set, for the game is ahead of the picture that is shown: by the count of its own pictures, and apart from that for a picture worked out on the side.
enum class Scenes { wide, narrow };
Scenes g_scenes = Scenes::wide;
struct SceneNote {
    bool scene = false, signs = false;
};
std::array<SceneNote, 16> g_scene_own{};
SceneNote g_scene_aside;
// The white pages around the title page's film (SEGA, AM2, Dreamcast, at its end the signature) are no part of it: white to both edges whatever the line says, signs and writing in their own size. They
// are on from the first sign the game draws (flat_in, 0x0C1847D6) until a part of the film runs, the title page is drawn or the start menu.
bool g_signs = false;
bool g_scene_loaded = false;  // a saved moment has been loaded: the notes belong to the place before
SceneNote& scene_now(bool aside);
constexpr unsigned kSceneLag = 1;  // how many of the game's own pictures lie between the view and the picture
SceneNote& scene_now(bool aside) { return aside ? g_scene_aside : g_scene_own[g_flat_count % g_scene_own.size()]; }  // of the picture that the game draws now
std::FILE* scene_file() {  // DREAM_S1_SCENE_LOG=FILE (testing): each change of what the game says about its scenes, and which picture got which shape
    static std::FILE* const f = [] { const char* p = std::getenv("DREAM_S1_SCENE_LOG"); return p && *p ? std::fopen(p, "wb") : nullptr; }();
    return f;
}
bool story_scene(dream::Memory& m) {  // the rule above; also for half_step_scenes
    const std::uint32_t at = m.read32(0x8C2246F0u), rec = at ? (at & 0x1FFFFFFFu) | 0x80000000u : 0u, mode = m.read32(0x8C203674u);
    if (rec >= 0x8C000000u && rec < 0x8D000000u - 8u && m.read8(rec + 4) != 0) return true;
    const bool held = (mode >= 2u && mode <= 12u) || mode == 14u || mode == 15u || mode == 19u, away = m.read8(0x8C203C60u) != 0, moves = (m.read32(0x8C227820u) & 0xFFFFu) != 0;
    return !g_signs && (mode == 8u || (held && away && !moves));
}
void scene_note(dream::Memory& m, bool aside) {
    const std::uint32_t at = m.read32(0x8C2246F0u), rec = at ? (at & 0x1FFFFFFFu) | 0x80000000u : 0u;
    const bool runs = rec && m.read8(rec + 4) != 0;
    const std::uint32_t mode = m.read32(0x8C203674u);
    const bool away = m.read8(0x8C203C60u) != 0;
    if (runs) g_signs = false;
    const bool scene = story_scene(m);
    const auto in = [&](std::uint32_t p, std::uint32_t off) { p = p ? (p & 0x1FFFFFFFu) | 0x80000000u : 0u; return p >= 0x8C000000u && p < 0x8D000000u - 256u ? m.read32(p + off) : 0u; };
    scene_now(aside) = {scene, g_signs};
    std::FILE* const f = scene_file();
    if (!f || aside) return;
    const std::uint32_t ryo = in(in(in(m.read32(0x8C219030u), 60), 32), 60);  // as 0x0C0AD8F2 finds it
    static std::array<std::uint32_t, 9> last{1u, 1u, 1u, 1u, 1u};
    const std::array<std::uint32_t, 9> now{m.read32(0x8C20DF5Cu), at, rec ? m.read32(rec + 4) & 0xFFu : 0u, mode, m.read32(0x8C227820u) & 0xFFFFu, rec && runs ? m.read32(rec + 48) : 0u,
                                           in(ryo, 4) != 0 ? 1u : 0u, (in(ryo, 52) != 0 ? 1u : 0u) + (away ? 2u : 0u), rec && runs ? in(m.read32(rec + 12), 4) : 0u};  // the last: the size of the scene's file
    if (now == last) return;
    last = now;
    char name[5] = {};
    for (unsigned i = 0; i < 4; ++i) name[i] = static_cast<char>((now[0] >> (8 * i)) & 0x7Fu), name[i] = name[i] < 32 ? '.' : name[i];
    std::fprintf(f, "%llu %u S %s scene %u length %u camera %u script %u free %u byte %u word %04x size %u counts %u\n", g_vblank, g_flat_count, name, runs ? 1u : 0u, now[5], now[3], now[6], now[7] & 1u, now[7] >> 1, now[4], now[8], scene ? 1u : 0u);
    std::fflush(f);
}
// The picture of the memory card behind "File 1" to "File 3" on the page for choosing a file is left out (29 December 2026). It is a piece of its own, 80 x 80 points of that page's sheet 2 (0x0C151206 asks for
// it through 0x0C1502AC; the word "File" and the number are others). The game draws it as always, so all it works out and stores stays the same: the piece is taken out of the finished picture, in 4:3 and
// in wide. Not under F3, which shows the game's own picture. The small card at the bottom right while the game saves is one of the row of signs there (0x0C12EFDC) and stays.
struct CardPiece {
    float x0 = 0, x1 = 0, y0 = 0, y1 = 0;  // its box as it is drawn
    unsigned at = 0;                       // the count of the game's own pictures when it was drawn
};
std::vector<CardPiece> g_card_pieces;
void card_note(const dream::sh4::Ctx& c, dream::Memory& m) {  // from flat_in, for a piece that 0x0C1502AC draws: its frame lies on the stack, the sheet's number at +8
    static const bool shown = [] { const char* e = std::getenv("DREAM_S1_CARD_PICTURE"); return e && !std::strcmp(e, "show"); }();  // testing
    if (shown || m.read32(c.r[15] + 8) != 2u || g_card_pieces.size() >= 64) return;
    std::array<float, 4> x{}, y{};
    for (std::uint32_t i = 0; i < 4; ++i) x[i] = std::bit_cast<float>(m.read32(c.r[4] + 4 + 8 * i)), y[i] = std::bit_cast<float>(m.read32(c.r[4] + 8 + 8 * i));
    const CardPiece p{*std::min_element(x.begin(), x.end()), *std::max_element(x.begin(), x.end()), *std::min_element(y.begin(), y.end()), *std::max_element(y.begin(), y.end()), g_flat_count};
    if (std::fabs((p.x1 - p.x0) * std::max(g_wide_view, 1.0f) - 80.0f) < 0.5f && std::fabs(p.y1 - p.y0 - 80.0f) < 0.5f) g_card_pieces.push_back(p);
}
void cards_away(dr::Frame& frame) {
    auto& L = g_card_pieces;
    std::erase_if(L, [](const CardPiece& p) { return p.at + 6 < g_flat_count; });  // the game is a picture or two ahead of the one that is shown
    if (L.empty() || dream::host::host_controls().native_graphics) return;
    std::size_t gone = 0;
    for (auto& list : frame.lists)
        gone += std::erase_if(list, [&](const dr::Polygon& p) {
            if (p.count != 4 || !(p.pcw & 8u) || p.first + 4 > frame.vertices.size()) return false;
            const dr::Vertex* const v = frame.vertices.data() + p.first;
            const auto [x0, x1] = std::minmax({v[0].x, v[1].x, v[2].x, v[3].x});
            const auto [y0, y1] = std::minmax({v[0].y, v[1].y, v[2].y, v[3].y});
            return std::any_of(L.begin(), L.end(), [&](const CardPiece& q) { return q.x0 == x0 && q.x1 == x1 && q.y0 == y0 && q.y1 == y1; });
        });
    if (std::FILE* const f = flat_file()) std::fprintf(f, "%llu = %zu pictures of the card taken out, %zu known\n", g_vblank, gone, L.size());
}
#include "shenmue1_recomp_settings.inc"
// The title page's clouds on a wide picture (29 December 2026): their picture keeps its shape and its size in the middle, and each side shows its outer part once more, mirrored, so that the pattern runs on
// over the edge of the 4:3 picture without a break. It is one sheet of 1024 x 512 points with 640 x 480 of picture in its middle and black around: in place of its four corners it gets eight, a strip
// that is folded near both edges of that picture. The folds lie a little inside it: its outermost four columns are darker than the rest, and folded there they stood as a thin line on the page.
constexpr float kFold = 5.0f;
bool clouds_fold(dr::Frame& frame) {
    bool any = false;
    const float w = g_wide_view, m = 320.0f * w - 320.0f;  // m: how much of the picture each side shows again
    for (auto& list : frame.lists)
        for (dr::Polygon& p : list) {
            if (p.count != 4 || !(p.pcw & 8u) || p.first + 4 > frame.vertices.size()) continue;
            std::array<dr::Vertex, 4> a;  // above left, above right, below left, below right
            std::copy_n(frame.vertices.begin() + p.first, 4, a.begin());
            std::sort(a.begin(), a.end(), [](const dr::Vertex& q, const dr::Vertex& r) { return q.y != r.y ? q.y < r.y : q.x < r.x; });
            if (std::fabs(a[0].x + 192.0f) > 1.0f || std::fabs(a[3].x - 832.0f) > 1.0f || std::fabs(a[0].y + 16.0f) > 1.0f || std::fabs(a[3].y - 496.0f) > 1.0f) continue;
            if (a[0].x != a[2].x || a[1].x != a[3].x || a[0].y != a[1].y || a[2].y != a[3].y) continue;
            const auto corner = [&](unsigned row, float x, float from) {  // the one at x of the 4:3 picture shows what the sheet has at `from`
                dr::Vertex v = a[row];
                const float k = (from - a[row].x) / (a[row + 1].x - a[row].x);
                v.x = 320.0f + (x - 320.0f) / w;
                v.u += (a[row + 1].u - a[row].u) * k, v.v += (a[row + 1].v - a[row].v) * k;
                return v;
            };
            const std::array<std::array<float, 2>, 4> folds{{{-m, 2.0f * kFold + m}, {kFold, kFold}, {640.0f - kFold, 640.0f - kFold}, {640.0f + m, 640.0f - 2.0f * kFold - m}}};
            const dr::Vertex* const o = frame.vertices.data() + p.first;
            const bool round = (o[1].x - o[0].x) * (o[2].y - o[0].y) > (o[1].y - o[0].y) * (o[2].x - o[0].x);  // which way round its triangles go: the new ones go the same way
            const std::array<unsigned, 2> rows{round ? 2u : 0u, round ? 0u : 2u};
            const auto first = static_cast<std::uint32_t>(frame.vertices.size());
            for (const auto& f : folds)
                for (const unsigned row : rows) frame.vertices.push_back(corner(row, f[0], f[1]));
            p.first = first, p.count = 8;
            any = true;  // and on: while one page goes over into the other, both sheets are drawn
        }
    return any;
}
void wide_page(dr::Frame& frame, bool aside) {
    const float w = g_wide_view;
    if (!(w > 1.0f)) {
        g_wide_page = false;
        g_flat_pieces.clear();
        return;
    }
    const float left = 320.0f - 320.0f / w, right = 320.0f + 320.0f / w;
    bool world = false, page = false, arcade = false, clouds = false;
    for (const auto type : {dr::ListType::Opaque, dr::ListType::PunchThrough, dr::ListType::Translucent})
        for (const dr::Polygon& p : frame.lists[static_cast<unsigned>(type)]) {
            if (world) break;
            if (p.count < 3 || p.first + p.count > frame.vertices.size()) continue;
            dr::Vertex* const v = frame.vertices.data() + p.first;
            float x0 = v->x, x1 = x0, y0 = v->y, y1 = y0;
            for (std::uint32_t i = 1; i < p.count; ++i) {
                world = world || v[i].z != v->z;
                x0 = std::min(x0, v[i].x), x1 = std::max(x1, v[i].x), y0 = std::min(y0, v[i].y), y1 = std::max(y1, v[i].y);
            }
            if (world || !(p.pcw & 8u)) continue;
            // The arcade program's picture (arcade_start): Hang On's 512x256 ARGB1555, Space Harrier's 1024x1024 RGB565, both in scan order. The program draws it itself, over the whole width.
            const std::uint32_t kind = p.tcw & 0xFE000000u, size = p.tsp & 0x3Fu;
            if (type == dr::ListType::Opaque && x1 - x0 >= 600.0f && y1 - y0 >= 400.0f && ((kind == 0x04000000u && size == 0x35u) || (kind == 0x0C000000u && size == 0x3Fu))) {
                arcade = true;
            } else if (x0 <= left + 1.0f && x1 >= right - 1.0f && y0 <= 1.0f && y1 >= 479.0f) {
                page = true;
                clouds = clouds || (clouds_now() && x0 <= 0.0f && x1 >= 640.0f)  // the title page: needs no black sides
                                || (aside && g_clouds_own && std::fabs(x0 + 192.0f) <= 1.0f && std::fabs(x1 - 832.0f) <= 1.0f && std::fabs(y0 + 16.0f) <= 1.0f && std::fabs(y1 - 496.0f) <= 1.0f);
            }
        }
    if (arcade)  // all of it is that program's: its picture and what it draws over it (Hang On's clock). What the game itself has drawn is brought together already (flat_in).
        for (auto& list : frame.lists)
            for (const dr::Polygon& p : list) {
                if (!(p.pcw & 8u) || p.count < 3 || p.first + p.count > frame.vertices.size()) continue;
                dr::Vertex* const v = frame.vertices.data() + p.first;
                const auto [a, b] = std::minmax_element(v, v + p.count, [](const dr::Vertex& q, const dr::Vertex& r) { return q.x < r.x; });
                const float x0 = a->x, x1 = b->x;
                if (std::any_of(g_flat_pieces.begin(), g_flat_pieces.end(), [&](const FlatPiece& q) { return std::fabs(q.x0 - x0) < 0.01f && std::fabs(q.x1 - x1) < 0.01f; })) continue;
                for (std::uint32_t i = 0; i < p.count; ++i) v[i].x = flat_x(v[i].x, 1.0f);
            }
    if (g_wide_filled && g_vblank - g_wide_filled <= 4) world = true;
    if (const auto sky = std::exchange(g_wide_sky, 0ull); sky && g_vblank - sky <= 4) world = true;
    // The opening of a new game (OP00) and the film of the title page (OP02) follow the line like any other scene, though in a wider view parts of them flash more than the game's own 4:3 picture: more
    // of their fast pictures is in view. That is the player's own choice (29 December 2026); cutscenes = 4:3 takes it back. The title page itself is no scene.
    if (std::exchange(g_scene_loaded, false) && g_sys) {  // the first picture behind a load was drawn before the moment was saved: the loaded memory says whether it belongs to a scene
        scene_note(g_sys->memory, false);
        g_scene_own.fill(g_scene_aside = scene_now(false));
    }
    const SceneNote note = aside ? g_scene_aside : g_scene_own[(g_flat_count - kSceneLag) % g_scene_own.size()];
    const bool scene = !clouds && note.scene, signs = !clouds && !page && !arcade && !scene && note.signs;
    const bool now = arcade || (scene && g_scenes == Scenes::narrow) || (!world && !clouds && (page || (g_wide_page && !signs)));
    // Behind a film between black sides (cutscenes = 4:3) the white does not jump into the sides: they come up to it from black within two thirds of a second.
    static float light = 1.0f;
    if (!signs) light = 1.0f;
    else if (g_wide_page) light = 0.0f;
    else if (!aside) light = std::min(1.0f, light + 0.05f);
    const bool rises = signs && !now && light < 1.0f;
    if (std::FILE* const f = scene_file()) {
        static int before = -1;
        const int is = (now ? 1 : 0) + (scene ? 4 : 0) + (signs ? 8 : 0) + (rises ? 16 : 0);
        if (is != before) std::fprintf(f, "%llu %u P%s %s%s\n", g_vblank, g_flat_count, aside ? " aside" : "", now ? "4:3 between black sides" : "wide", scene ? ", a scene" : rises ? ", a white page, its sides come up" : signs ? ", a white page" : "");
        before = is;
    }
    static const bool tell = std::getenv("DREAM_S1_FLAT_LOG") != nullptr;  // testing
    if (tell && now != g_wide_page) std::fprintf(stderr, "shenmue1: vblank %llu: wide: %s\n", g_vblank, now ? "a page, 4:3 between black sides" : "the world, the whole width");
    g_wide_page = now;
    flat_sides(frame, !now);
    if (clouds_now() || (aside && g_clouds_own)) clouds_fold(frame);  // looks for that very sheet
    if (!now && !rises) return;
    const std::uint32_t grey = rises ? static_cast<std::uint32_t>(std::lround(255.0f * std::min(1.0f, light + (aside ? 0.025f : 0.0f)))) : 0u;
    const float z = std::max(frame.max_z, 1.0f) * 2.0f;
    auto& list = frame.lists[static_cast<unsigned>(dr::ListType::Opaque)];
    for (const bool r : {false, true}) {
        dr::Polygon p;
        p.first = static_cast<std::uint32_t>(frame.vertices.size()), p.count = 4;
        p.pcw = 0x80000000u, p.isp = 6u << 29, p.tsp = 1u << 29 | 2u << 22;  // one colour, nearer than all else, no haze
        for (unsigned k = 0; k < 4; ++k) {
            dr::Vertex v;
            v.x = k & 1u ? (r ? 1280.0f : left) : (r ? right : -640.0f), v.y = k < 2 ? 0.0f : 480.0f, v.z = z, v.base = 0xFF000000u | grey * 0x010101u;
            frame.vertices.push_back(v);
        }
        list.push_back(p);
    }
    frame.max_z = z;
}

// DREAM_S1_POP_LOG=FILE (testing): what comes into the picture, or goes, without touching one of its edges.
void pop_log(const dr::Frame& frame) {
    static std::FILE* const f = [] { const char* e = std::getenv("DREAM_S1_POP_LOG"); return e && *e ? std::fopen(e, "wb") : nullptr; }();
    if (!f) return;
    struct Box { float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f; unsigned n = 0; };
    static std::unordered_map<std::uint64_t, Box> last, now;
    now.clear();
    for (const auto type : {dr::ListType::Opaque, dr::ListType::PunchThrough, dr::ListType::Translucent})
        for (const dr::Polygon& p : frame.lists[static_cast<unsigned>(type)]) {
            if (!(p.pcw & 8u) || p.first + p.count > frame.vertices.size()) continue;
            Box& b = now[static_cast<std::uint64_t>(p.tcw) << 32 | p.tsp];
            for (std::uint32_t i = 0; i < p.count; ++i) {
                const auto& v = frame.vertices[p.first + i];
                b.x0 = std::min(b.x0, v.x), b.x1 = std::max(b.x1, v.x), b.y0 = std::min(b.y0, v.y), b.y1 = std::max(b.y1, v.y);
            }
            ++b.n;
        }
    std::vector<float> moved;
    std::size_t both = 0;
    for (const auto& [k, b] : now)
        if (const auto it = last.find(k); it != last.end()) {
            ++both;
            if (b.x0 > 1 && b.x1 < 639 && it->second.x0 > 1 && it->second.x1 < 639) moved.push_back((b.x0 + b.x1 - it->second.x0 - it->second.x1) / 2);
        }
    float dx = 0;
    if (!moved.empty()) std::nth_element(moved.begin(), moved.begin() + static_cast<std::ptrdiff_t>(moved.size() / 2), moved.end()), dx = moved[moved.size() / 2];
    if (!last.empty() && both * 10 >= now.size() * 7 && both * 10 >= last.size() * 7) {  // else another place or another camera
        const auto line = [&](char c, std::uint64_t k, const Box& b) {
            if (b.x0 <= 1 || b.x1 >= 639 || b.y0 <= 1 || b.y1 >= 479) return;
            std::fprintf(f, "%llu %c %.1f %08x %.1f %.1f %.1f %.1f %u\n", g_vblank, c, static_cast<double>(dx), static_cast<unsigned>(k >> 32), static_cast<double>(b.x0), static_cast<double>(b.x1),
                         static_cast<double>(b.y0), static_cast<double>(b.y1), b.n);
        };
        for (const auto& [k, b] : now) if (!last.count(k)) line('+', k, b);
        for (const auto& [k, b] : last) if (!now.count(k)) line('-', k, b);
    }
    std::swap(last, now);
}

// DREAM_S1_HOLE_LOG=FILE (testing): points of a grid of 80 x 45 over which a picture of the world has nothing but its ground colour, in the wide picture's left side, the 4:3 part and the right side.
void hole_log(const dr::Frame& frame) {
    static std::FILE* const f = [] { const char* e = std::getenv("DREAM_S1_HOLE_LOG"); return e && *e ? std::fopen(e, "wb") : nullptr; }();
    static const bool bad = std::getenv("DREAM_S1_HOLE_BAD") != nullptr;
    static unsigned n = 0;
    if (!f || ++n % 6) return;
    constexpr int W = 80, H = 45;
    static std::array<std::uint8_t, W * H> got;
    got.fill(0);
    bool world = false;
    unsigned count = 0;
    for (const auto type : {dr::ListType::Opaque, dr::ListType::PunchThrough, dr::ListType::Translucent})
        for (const dr::Polygon& p : frame.lists[static_cast<unsigned>(type)]) {
            if (p.count < 3 || p.first + p.count > frame.vertices.size()) continue;
            const dr::Vertex* const v = frame.vertices.data() + p.first;
            if (p.count == 4 && v[0].x == -256.0f && v[1].x == 896.0f) continue;  // the ground plane (add_background)
            for (std::uint32_t i = 1; i < p.count; ++i) world = world || v[i].z != v->z;
            ++count;
            if (bad && std::all_of(v, v + p.count, [](const dr::Vertex& q) { return q.x >= 320.0f + 320.0f / std::max(1.0f, g_wide_view); })) continue;
            for (std::uint32_t i = 0; i + 2 < p.count; ++i) {
                const dr::Vertex &a = v[i], &b = v[i + 1], &c = v[i + 2];
                const float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
                if (!(std::fabs(area) > 1e-3f)) continue;
                const int x0 = std::max(0, static_cast<int>(std::ceil(std::min({a.x, b.x, c.x}) / 8.0f - 0.5f))), x1 = std::min(W - 1, static_cast<int>(std::floor(std::max({a.x, b.x, c.x}) / 8.0f - 0.5f)));
                const float sy = 480.0f / H;
                const int y0 = std::max(0, static_cast<int>(std::ceil(std::min({a.y, b.y, c.y}) / sy - 0.5f))), y1 = std::min(H - 1, static_cast<int>(std::floor(std::max({a.y, b.y, c.y}) / sy - 0.5f)));
                for (int y = y0; y <= y1; ++y)
                    for (int x = x0; x <= x1; ++x) {
                        std::uint8_t& g = got[static_cast<std::size_t>(y * W + x)];
                        if (g) continue;
                        const float px = (static_cast<float>(x) + 0.5f) * 8.0f, py = (static_cast<float>(y) + 0.5f) * sy;
                        const float u = ((b.x - a.x) * (py - a.y) - (b.y - a.y) * (px - a.x)) / area, w = ((c.x - b.x) * (py - b.y) - (c.y - b.y) * (px - b.x)) / area, t = ((a.x - c.x) * (py - c.y) - (a.y - c.y) * (px - c.x)) / area;
                        g = u >= -1e-4f && w >= -1e-4f && t >= -1e-4f;
                    }
            }
        }
    if (!world) return;
    const float w = std::max(1.0f, g_wide_view), left = 320.0f - 320.0f / w, right = 320.0f + 320.0f / w;
    unsigned in[3] = {}, fx = 0, fy = 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            if (!got[static_cast<std::size_t>(y * W + x)]) {
                const float px = (static_cast<float>(x) + 0.5f) * 8.0f;
                const int k = px < left ? 0 : px < right ? 1 : 2;
                if (!in[0] && !in[2] && (k != 1 || !in[1])) fx = static_cast<unsigned>(x), fy = static_cast<unsigned>(y);
                ++in[k];
            }
    std::fprintf(f, "%llu %u %u %u %u %u %u\n", g_vblank, in[0], in[1], in[2], fx * 8 + 4, fy * 480 / H + 5, count);
}

void frame_made(dr::Frame& frame);
bool s1disc_hides();
void s1card_look_again();
void s1disc_page(std::uint32_t page, std::uint32_t slot);
void on_frame(dr::Frame& frame) {
    pop_log(frame);
    hole_log(frame);
    frame_made(frame);
    ++g_flat_count;
    g_scene_own[g_flat_count % g_scene_own.size()] = g_scene_own[(g_flat_count - 1) % g_scene_own.size()];  // until the next view is set
    g_button_own[g_flat_count % g_button_own.size()] = {};  // until the page is drawn again
    if (!g_net_keep) {
        options_button(frame, false);
        g_clouds_own = clouds_now(), g_menu_own = g_menu_flat && g_vblank - g_menu_flat <= 8;
        load_sentence(frame, false);
        cards_away(frame);
        wide_page(frame, false);
    }
}
void frame_made(dr::Frame& frame) {
    if (s1disc_hides()) {
        g_net_keep = true;  // the picture from before stays: shenmue1_other_disc.inc
        return;
    }
    arcade_start(frame);
    half_rate_hint_for_frame();
    half_pictures(frame, false);
    half_ahead_seen(frame);
    list_check(frame);
    input_log(frame);
    if (between_is_repeat()) {
        g_net_keep = true;
        return;
    }
    if (net_check(frame)) {
        g_net_keep = true;  // the last picture stays (keep_last_picture)
        return;
    }
    if (std::FILE* f = frameprobe_file(); f && g_sys)
        std::fprintf(f, "r %llu %zu\n", static_cast<unsigned long long>(g_sys->sched.now()), frame.polygon_count());
    // DREAM_S1_HUDPROBE=after: the picture as it is drawn, with our own words in it; anything else: as the game made it.
    static const bool probe_after = std::getenv("DREAM_S1_HUDPROBE") && std::strcmp(std::getenv("DREAM_S1_HUDPROBE"), "after") == 0;
    struct After {
        const dr::Frame& frame;
        bool on;
        ~After() { if (on) hud_probe(frame); }
    } after{frame, probe_after};
    if (!probe_after) hud_probe(frame);
    // On (checked on screen 2026-12-22, English resume box); DREAM_S1_SAVEBOX=0 turns it off.
    static const bool savebox = !std::getenv("DREAM_S1_SAVEBOX") || std::strcmp(std::getenv("DREAM_S1_SAVEBOX"), "0") != 0;
    // A frame that still shows the saving box is left to it: the question's line search would
    // take the box's own quads (seen 2026-12-22 on the question's first vblank).
    const bool saving_box = savebox && reword_saving_box(frame);
    if (g_ask.on) {
        if (saving_box)
            return;
        // The question never shows other words than its own (2026-12-23: others were seen in its place): a picture
        // without the message is not shown for a tenth of a second, and after that the same words are drawn into it.
        if (reword_line2(frame) == Words::Missing) {
            if (++g_closing.missing <= 6) {
                g_net_keep = true;
                return;
            }
            draw_closing_again(frame);
        }
        if (g_yesno.have)
            draw_yesno(frame);
        return;
    }
    // The closing message in a picture from before the question went up.
    if (g_save.asks && !saving_box && savebox)
        reword_line2(frame);
    if (g_game_question_up && g_capture_armed)
        capture_yesno(frame);
}
// The picture of a half step (shenmue1_half_step.inc), before it is drawn: the net, and the saving box's words as in on_frame.
bool on_extra_frame(dr::Frame& frame) {
    if (s1disc_hides()) return false;
    if (!dream::host::host_controls().extra_is_next) {  // that one is what the engine's net expects to come next: never shown, not an in-between picture
        half_pictures(frame, true);
        if (net_check(frame, true)) return false;
    }
    static const bool savebox = !std::getenv("DREAM_S1_SAVEBOX") || std::strcmp(std::getenv("DREAM_S1_SAVEBOX"), "0") != 0;
    if (savebox) reword_saving_box(frame);
    options_button(frame, true);
    load_sentence(frame, true);
    cards_away(frame);
    wide_page(frame, true);
    return true;
}

bool g_quitting = false;  // YES was answered: keep the question drawn until the window closes
unsigned long long g_vblank = 0;  // the current vblank (60 fps testing)
std::uint64_t g_vblank_at = 0;    // the clock when it began
static std::uint32_t f2u_bits(float f) { std::uint32_t u; std::memcpy(&u, &f, 4); return u; }
bool g_fps60_on = false;  // real 60 fps (testing): the game runs one logic frame per vblank
bool g_frame_tick = true;     // the current game frame is the first of its two-vblank period (smooth characters)
bool g_hold_unconverted = false;  // hold_unconverted in settings.ini, read at start-up
bool hold_unconverted_now();  // the new way (below) is wanted now
bool any_converted60();
bool g_rate60 = false;        // frame_rate = 60 in settings.ini: at 30 nothing below is ever used
bool g_new_way = false;       // every part held until converted (see kConverted60); changes only between two frames
bool g_shown_tick = true;     // new way: that flag for the frame whose picture is being drawn (one frame back)
bool g_pace_ours = false;     // new way: the pace word 8c20df3c reads 1 for the root task's wait, the game's own value is 2
bool g_pace_forced = false;   // old way: the pace word was turned from 2 into 1 for good
bool g_smooth_chars = false;  // smooth_characters in settings.ini, read at start-up
bool g_half_on = false;       // half_step in settings.ini, at 30: in-between pictures worked out by the game (shenmue1_half_step.inc)
bool g_half_net = true;           // half_step_net: the safety net against flashing (the engine's flash_net.h) looks at every in-between picture first
bool g_half_camera_last = false;  // half_step_camera = last: they are seen from where the last normal picture was
bool g_half_average = true;       // half_step_average = off: nothing in them stands half way between two results of the game's own (shenmue1_half_step.inc says what)
bool g_half_hud = true;           // half_step_hud = off: the HUD stands in them as the last step drew it (shenmue1_half_hud.inc)
std::uint64_t g_scene_vblanks = 0;  // half_step_scenes = steering: for how many vblanks a story scene ran
bool g_half_turns = false;        // half_step_follow_view = on: a piece is looked for along the way of the whole picture before an in-between picture is called wrong for it (shenmue1_half_step.inc: half_way, half_along)
bool g_half_blows = false;        // half_step_blows = on: two mistakes in fast blows are put right (shenmue1_half_step.inc: half_joint, half_base, half_people_wait, half_small)
bool g_half = false;          // the game runs a half step on the side now: nothing kept in this file may change
bool g_half_whole = false;    // ... no, a whole one: only to see whether the half step's picture lies on the way to it (half_ahead)
bool half_now() { return g_half && !g_half_whole; }
bool g_half_all_held = true;  // no task ran in the last half step: its picture is the one before it

// DREAM_S1_LISTCHECK=FILE (testing, 2026-12-24): what each picture is made of, compared with the
// pictures before and after it, to see drop-outs of the 60 method without reading pixels back, and to
// measure what a safety net in the presenter would do before it is built. Polygons are grouped by
// list and header words (texture, blending, depth mode). A group that is there in pictures N-2 and N
// but not in N-1 is a drop-out, one only in N-1 a glimpse; for flat (2D) groups also a changed number
// of strips or a colour that goes there and back. "H" lines: the in-between pictures whose groups
// differ from the tick picture before (the ones a net would hold) and whether the next tick picture
// went back (a fault) or stayed (a real change, which a net would show 1/60 s later).
struct ListGroup {
    std::uint64_t key = 0;
    std::uint32_t tcw = 0, strips = 0, verts = 0, list = 0, isp = 0, tsp = 0;
    bool flat = true;
    double area = 0;            // of its triangles, clamped to the screen, in parts of the screen
    double col[4] = {};         // mean colour bytes over its vertices
    std::uint64_t hpos = 0, hcol = 0, huv = 0;  // of its vertices' places, colours and texture places
    double mx = 0, my = 0;      // mean place of its vertices
};
struct ListPicture { std::vector<ListGroup> g; unsigned long long vblank = 0; bool tick = false; };
void list_groups(const dr::Frame& frame, std::vector<ListGroup>& out) {
    out.clear();
    static std::vector<std::pair<std::uint64_t, std::uint32_t>> slot;  // key, index: a small open hash
    slot.assign(4096, {0, 0});
    for (std::size_t li = 0; li < frame.lists.size(); ++li)
        for (const auto& p : frame.lists[li]) {
            std::uint64_t k = 0xcbf29ce484222325ull;
            for (const std::uint32_t w : {static_cast<std::uint32_t>(li), p.isp, p.tsp, p.tcw}) {
                k ^= w;
                k *= 0x9E3779B97F4A7C15ull;
                k ^= k >> 29;
            }
            if (!k) k = 1;
            std::size_t at = k & 4095u;
            while (slot[at].first && slot[at].first != k) at = (at + 1) & 4095u;
            if (!slot[at].first) {
                if (out.size() >= 3500) continue;
                slot[at] = {k, static_cast<std::uint32_t>(out.size())};
                ListGroup g;
                g.key = k;
                g.tcw = p.tcw;
                g.list = static_cast<std::uint32_t>(li);
                g.isp = p.isp;
                g.tsp = p.tsp;
                out.push_back(g);
            }
            ListGroup& g = out[slot[at].second];
            ++g.strips;
            g.verts += p.count;
            float px[2] = {}, py[2] = {};
            for (std::uint32_t i = 0; i < p.count && p.first + i < frame.vertices.size(); ++i) {
                const auto& v = frame.vertices[p.first + i];
                if (v.z != frame.vertices[p.first].z) g.flat = false;
                const float x = std::min(std::max(v.x, 0.0f), 640.0f), y = std::min(std::max(v.y, 0.0f), 480.0f);
                if (i > 1) g.area += std::fabs((px[1] - px[0]) * (y - py[0]) - (py[1] - py[0]) * (x - px[0])) * 0.5 / (640.0 * 480.0);
                px[0] = i ? px[1] : x; py[0] = i ? py[1] : y;
                px[1] = x; py[1] = y;
                for (int b = 0; b < 4; ++b) g.col[b] += (v.base >> (8 * b)) & 0xFFu;
                const auto mix = [](std::uint64_t& h, std::uint32_t w) { h = (h ^ w) * 0x9E3779B97F4A7C15ull; h ^= h >> 31; };
                const auto bits = [](float q) { std::uint32_t w; std::memcpy(&w, &q, 4); return w; };
                mix(g.hpos, bits(v.x)); mix(g.hpos, bits(v.y)); mix(g.hpos, bits(v.z));
                mix(g.hcol, v.base); mix(g.hcol, v.offset);
                mix(g.huv, bits(v.u)); mix(g.huv, bits(v.v));
                g.mx += x; g.my += y;
            }
        }
    for (auto& g : out) {
        for (double& b : g.col) b /= g.verts ? g.verts : 1;
        g.mx /= g.verts ? g.verts : 1;
        g.my /= g.verts ? g.verts : 1;
    }
}
// DREAM_S1_LISTCHECK_MOVES=V0:V1 (with DREAM_S1_LISTCHECK): "M" lines for those vblanks, one for each
// group whose vertices changed since the picture before: what of it changed (p place, c colour, t
// texture place, n number of vertices), how far its middle went and how much its mean colour changed.
bool list_moves_wanted(unsigned long long vblank) {
    static const auto span = [] {
        std::pair<unsigned long long, unsigned long long> r{1, 0};
        if (const char* e = std::getenv("DREAM_S1_LISTCHECK_MOVES")) {
            char* end = nullptr;
            r.first = std::strtoull(e, &end, 10);
            r.second = *end == ':' ? std::strtoull(end + 1, nullptr, 10) : ~0ull;
        }
        return r;
    }();
    return vblank >= span.first && vblank <= span.second;
}
const ListGroup* list_find(const std::vector<ListGroup>& v, std::uint64_t k) {
    for (const auto& g : v) if (g.key == k) return &g;
    return nullptr;
}
bool g_frame_tick_drawn();
void list_check(const dr::Frame& frame) {
    static std::FILE* f = std::getenv("DREAM_S1_LISTCHECK") ? std::fopen(std::getenv("DREAM_S1_LISTCHECK"), "w") : nullptr;
    if (!f) return;
    static ListPicture pic[3];  // [2] this one, [1] the one before, [0] the one before that
    static double spent = 0;
    static unsigned long long n = 0;
    std::swap(pic[0], pic[1]);
    std::swap(pic[1], pic[2]);
    const auto t0 = std::chrono::steady_clock::now();
    list_groups(frame, pic[2].g);
    spent += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    pic[2].vblank = g_vblank;
    pic[2].tick = g_frame_tick_drawn();
    if (++n % 3000 == 0)
        std::fprintf(stderr, "shenmue1: list check: %llu pictures, %.1f us each\n", n, spent * 1e6 / static_cast<double>(n));
    std::fprintf(f, "P %llu %d %zu\n", pic[2].vblank, pic[2].tick ? 1 : 0, pic[2].g.size());
    if (n < 3) return;
    const auto &a = pic[0].g, &b = pic[1].g, &c = pic[2].g;
    if (list_moves_wanted(pic[2].vblank))
        for (std::size_t i = 0; i < c.size(); ++i) {
            const ListGroup& g = c[i];
            const ListGroup* o = list_find(b, g.key);
            if (!o || (o->hpos == g.hpos && o->hcol == g.hcol && o->huv == g.huv)) continue;
            double dc = 0;
            for (int k = 0; k < 4; ++k) dc = std::max(dc, std::fabs(g.col[k] - o->col[k]));
            std::fprintf(f, "M %llu %d %zu %08x %s %s%s%s%s verts %u area %.4f at %.0f,%.0f by %.2f,%.2f colour %.1f\n", pic[2].vblank,
                         pic[2].tick ? 1 : 0, i, g.tcw, g.flat ? "2d" : "3d", o->hpos != g.hpos ? "p" : "", o->hcol != g.hcol ? "c" : "",
                         o->huv != g.huv ? "t" : "", o->verts != g.verts ? "n" : "", g.verts, g.area, g.mx, g.my, g.mx - o->mx, g.my - o->my, dc);
        }
    // the picture in the middle against its two neighbours
    const auto line = [&](const char* what, const ListGroup& g, double x) {
        std::fprintf(f, "%s %llu %d %08x %s strips %u area %.4f %.1f\n", what, pic[1].vblank, pic[1].tick ? 1 : 0, g.tcw,
                     g.flat ? "2d" : "3d", g.strips, g.area, x);
    };
    for (const auto& g : a) {
        const ListGroup* y = list_find(c, g.key);
        if (!y) continue;
        const ListGroup* m = list_find(b, g.key);
        if (!m) { line("drop", g, 0); continue; }
        if (!g.flat || !y->flat || g.strips != y->strips) continue;
        if (m->strips != g.strips) { line("part", g, m->strips); continue; }
        double big = 0;
        for (int k = 0; k < 4; ++k)
            if (std::fabs(g.col[k] - y->col[k]) <= 1.0)
                big = std::max(big, std::fabs(m->col[k] - g.col[k]));
        if (big >= 4.0) line("colr", g, big);
    }
    for (const auto& g : b)
        if (!list_find(a, g.key) && !list_find(c, g.key)) line("glim", g, 0);
    // what a net would hold: the middle picture is an in-between one, the outer two are ticks
    if (pic[1].tick || !pic[0].tick || !pic[2].tick) return;
    unsigned flat = 0, flat_back = 0, solid = 0, solid_back = 0;
    double solid_area = 0, solid_back_area = 0;
    const auto judge = [&](const ListGroup& g, unsigned before, unsigned mid) {
        const ListGroup* y = list_find(c, g.key);
        const unsigned after = y ? y->strips : 0;
        const bool back = after == before;
        if (g.flat) { ++flat; flat_back += back; }
        else { ++solid; solid_area = std::max(solid_area, g.area); if (back) { ++solid_back; solid_back_area = std::max(solid_back_area, g.area); } }
        (void)mid;
    };
    for (const auto& g : a) {
        const ListGroup* m = list_find(b, g.key);
        if (!m) judge(g, g.strips, 0);
        else if (g.flat && m->strips != g.strips) judge(g, g.strips, m->strips);
    }
    for (const auto& g : b)
        if (!list_find(a, g.key)) judge(g, 0, g.strips);
    if (flat || solid)
        std::fprintf(f, "H %llu flat %u back %u solid %u back %u area %.4f %.4f\n", pic[1].vblank, flat, flat_back, solid, solid_back, solid_area, solid_back_area);
}

// ---- The safety net at 60 (2026-12-24) ---------------------------------------------------------------
// At 60 a picture made on an in-between frame shows what the held tasks drew on the frame before it again.
// If something of it is missing, extra or different, it would come and go sixty times a second: flicker.
// The game itself cannot do that, its fastest change is one a frame of 1/30 s. So each picture's display
// list is compared, before it is drawn, with the one of the first frame just before it, and a wrong
// in-between picture is not shown: the last picture stays for that 1/60 s, as it would at 30. Every hold is
// written to the log with its vblank and reason, so that its cause can be fixed.
//   Nothing converted ran on that frame: the two lists must be the same, to the last vertex.
//   Something converted did (or parts are held by list): a flat (2D) piece must be the same (place, number,
//   colour within 4); a 3D piece of 2 % of the screen or more may not be missing or extra; a smaller one, or
//   one that jumps there and back (2 pixels, 6 colour steps), is held from its second time on.
// Pictures of first frames are the game's own and are always shown. At 30 the net does nothing.
//   The pictures of half steps (half_step = on) went through it as well until 26 December 2026. They have a better
// judge: the look-ahead compares them with the game's own next picture (half_between), piece by piece. The net
// knows only the picture before, takes normal movement of the scenery for a jump there and back, and in an ordinary
// walk it held 306 of 1,691 good pictures and no bad one. What it still caught in scenes was loose clothing that the
// look-ahead did not work out either; since the clothing moves in half steps nothing is left of that.
// DREAM_S1_NET=0 (testing): off; =log: only written down, not held; =1 or log: the pictures of half steps too (a flat
// piece that is somewhere else is judged as 3D there: a picture hung up in the world moves with the camera).
bool g_net_keep = false;
bool g_shown_converted = false;  // a converted task ran on the frame whose picture is being drawn
struct NetStats { unsigned long long looked = 0, held = 0, same = 0; double us = 0; };
NetStats g_net;
bool net_check(const dr::Frame& frame, bool extra) {
    static const int mode = [] {
        const char* e = std::getenv("DREAM_S1_NET");
        return !e ? 1 : std::strcmp(e, "0") == 0 ? 0 : std::strcmp(e, "log") == 0 ? 2 : 1;
    }();
    static const bool half_steps_too = std::getenv("DREAM_S1_NET") != nullptr;
    static ListPicture tick, mid, now;
    static std::vector<std::pair<std::uint64_t, unsigned long long>> suspect;  // group, until which vblank
    if (!mode) return false;
    if (!g_fps60_on && !(g_half_on && half_steps_too)) { tick.vblank = mid.vblank = 0; return false; }
    const auto t0 = std::chrono::steady_clock::now();
    const bool first = !extra && g_frame_tick_drawn();
    list_groups(frame, now.g);
    now.vblank = g_vblank;
    now.tick = first;
    const auto done = [&] {
        g_net.us += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    };
    const auto suspected = [&](std::uint64_t k) {
        for (const auto& s : suspect) if (s.first == k && s.second >= g_vblank) return true;
        return false;
    };
    const auto suspicious = [&](std::uint64_t k) {
        for (auto& s : suspect) if (s.first == k) { s.second = g_vblank + 120; return; }
        if (suspect.size() > 256) suspect.erase(suspect.begin());
        suspect.push_back({k, g_vblank + 120});
    };
    const auto colour = [](const ListGroup& a, const ListGroup& b) {
        double d = 0;
        for (int k = 0; k < 4; ++k) d = std::max(d, std::fabs(a.col[k] - b.col[k]));
        return d;
    };
    constexpr double kSeen = 1e-4;  // of the screen, 30 pixels: less than that of a 3D piece is cut off at the screen's edge or far away
    const auto gone = [](const ListGroup& b, const ListGroup& a) { return b.area < a.area * 0.6; };  // most of it is not there
    if (first) {
        // 3D pieces that were there, away and there again, or went and came back: held next time
        if (mid.vblank && tick.vblank && now.vblank - tick.vblank <= 4)
            for (const ListGroup& a : tick.g) {
                if (a.flat && !g_half_on) continue;
                const ListGroup* c = list_find(now.g, a.key);
                if (!c) continue;
                const ListGroup* b = list_find(mid.g, a.key);
                if (!b) { if (!g_half_on || std::max(a.area, c->area) >= kSeen) suspicious(a.key); continue; }
                if (g_half_on && (a.verts != b->verts || a.verts != c->verts)) {  // cut at the edge of the screen: where its middle is says nothing
                    if (gone(*b, a) && gone(*b, *c) && std::max(a.area, c->area) >= kSeen) suspicious(a.key);
                    continue;
                }
                const double there = std::max(std::fabs(b->mx - a.mx), std::fabs(b->my - a.my));
                const double back = std::max(std::fabs(c->mx - a.mx), std::fabs(c->my - a.my));
                if ((there > 2 && back < there * 0.25) || (colour(a, *b) >= 6 && colour(a, *c) <= 1.5)) suspicious(a.key);
            }
        std::swap(tick, now);
        mid.vblank = 0;
        done();
        return false;
    }
    if (!tick.vblank || now.vblank - tick.vblank > 3) { done(); return false; }  // nothing to compare with
    ++g_net.looked;
    const bool strict = extra ? g_half_all_held : g_new_way && !g_shown_converted;
    const char* why = nullptr;
    ListGroup what;
    std::uint32_t was = 0;
    unsigned pieces = 0;
    // DREAM_S1_NET_PIECES=V0:V1 (testing): every piece found wrong in those vblanks, not only the largest.
    static const auto say = [] {
        const char* e = std::getenv("DREAM_S1_NET_PIECES");
        char* end = nullptr;
        const unsigned long long a = e ? std::strtoull(e, &end, 10) : 1ull;
        return std::pair<unsigned long long, unsigned long long>{a, e && *end == ':' ? std::strtoull(end + 1, nullptr, 10) : 0ull};
    }();
    const auto fault = [&](const char* reason, const ListGroup& g, std::uint32_t before) {
        ++pieces;
        if (g_vblank >= say.first && g_vblank <= say.second)
            std::fprintf(stderr, "shenmue1: net piece: vblank %llu: %s: %s list %u texture %08x isp %08x tsp %08x, %u strips, %u before, area %.5f, middle %.1f %.1f\n",
                         g_vblank, reason, g.flat ? "2D" : "3D", g.list, g.tcw, g.isp, g.tsp, g.strips, before, g.area, g.mx, g.my);
        if (!why || g.area > what.area) { why = reason; what = g; was = before; }
    };
    for (const ListGroup& a : tick.g) {
        const ListGroup* b = list_find(now.g, a.key);
        if (extra && !strict && a.area < kSeen && (!b || b->area < kSeen)) continue;
        if (!b) {
            if (strict || (a.flat && !extra) || a.area >= 0.02 || suspected(a.key)) fault("missing", a, a.strips);
            continue;
        }
        if (strict) {
            if (a.strips != b->strips || a.verts != b->verts) fault("another number of polygons", *b, a.strips);
            else if (a.hpos != b->hpos) fault("another place", *b, a.strips);
            else if (a.hcol != b->hcol) fault("another colour", *b, a.strips);
            else if (a.huv != b->huv) fault("another part of the texture", *b, a.strips);
        } else if ((a.flat || b->flat) && !extra) {
            if (a.strips != b->strips || a.verts != b->verts) fault("another number of polygons", *b, a.strips);
            else if (a.hpos != b->hpos) fault("another place", *b, a.strips);
            else if (colour(a, *b) >= 4) fault("another colour", *b, a.strips);
        } else if (extra && a.verts != b->verts) {
            if (gone(*b, a) && (a.area >= 0.02 || suspected(a.key))) fault("most of it missing", *b, a.strips);
        } else if (suspected(a.key) && (std::max(std::fabs(b->mx - a.mx), std::fabs(b->my - a.my)) > 2 || colour(a, *b) >= 6)) {
            fault("jumped there and back before", *b, a.strips);
        }
    }
    for (const ListGroup& b : now.g)
        if (!list_find(tick.g, b.key)) {
            if (extra && !strict && b.area < kSeen) continue;
            if (strict || (b.flat && !extra) || b.area >= 0.02 || suspected(b.key)) fault("extra", b, 0);
            else suspicious(b.key);
        }
    if (!why) ++g_net.same;
    else {
        ++g_net.held;
        if (g_net.held <= 20000)  // every hold, so that its cause can be found
            std::fprintf(stderr, "shenmue1: net: vblank %llu: in-between picture %s, %u pieces: %s (%s, texture %08x, %u strips, %u before, %.4f of the screen)\n",
                         g_vblank, mode == 2 ? "would be held" : "held", pieces, why, what.flat ? "2D" : "3D", what.tcw, what.strips, was, what.area);
    }
    std::swap(mid, now);
    done();
    return why && mode == 1;
}
// DREAM_S1_INPUTLOG=FILE (testing, 2026-12-24): a picture is made from its lists, the graphics chip's registers (fog, palette)
// and the textures in video memory. For each in-between picture, one line for each of these that differs from the picture before.
void input_log(const dr::Frame& frame) {
    static std::FILE* f = [] { const char* e = std::getenv("DREAM_S1_INPUTLOG"); return e ? std::fopen(e, "wb") : nullptr; }();
    if (!f || !g_sys) return;
    static dr::Frame last;
    static std::vector<std::uint32_t> regs(0x2000 / 4), regs_now(0x2000 / 4);
    static std::vector<std::uint8_t> vram(0x800000);
    static bool have = false;
    auto& mem = g_sys->memory;
    for (std::uint32_t o = 0; o < 0x2000u; o += 4)
        regs_now[o / 4] = o == 0x10Cu || (o >= 0x400u && o < 0x1000u) ? 0u : mem.read32(0xA05F8000u + o);
    const bool between = have && !g_frame_tick_drawn();
    const auto v = g_vblank;
    if (between) {
        std::fprintf(f, "P %llu\n", v);
        for (std::size_t l = 0; l < frame.lists.size(); ++l) {
            const auto &a = last.lists[l], &b = frame.lists[l];
            if (a.size() != b.size()) { std::fprintf(f, "L %llu list %zu: %zu polygons, %zu before\n", v, l, b.size(), a.size()); continue; }
            std::size_t head = 0, vert = 0, at = 0;
            for (std::size_t i = 0; i < a.size(); ++i) {
                const auto &p = a[i], &q = b[i];
                const bool h = p.count != q.count || p.pcw != q.pcw || p.isp != q.isp || p.tsp != q.tsp || p.tcw != q.tcw || p.tsp1 != q.tsp1 ||
                               p.tcw1 != q.tcw1 || p.tile_clip != q.tile_clip || p.clip_x0 != q.clip_x0 || p.clip_y0 != q.clip_y0 || p.clip_x1 != q.clip_x1 || p.clip_y1 != q.clip_y1;
                const bool w = !h && std::memcmp(&last.vertices[p.first], &frame.vertices[q.first], p.count * sizeof(dr::Vertex)) != 0;
                if ((h || w) && !head && !vert) at = i;
                head += h; vert += w;
            }
            if (head || vert) std::fprintf(f, "L %llu list %zu: %zu polygons with other words, %zu with other vertices, first %zu of %zu (texture %08x)\n", v, l, head, vert, at, a.size(), b[at].tcw);
        }
        if (last.modifiers.size() != frame.modifiers.size()) std::fprintf(f, "M %llu %zu shadow triangles, %zu before\n", v, frame.modifiers.size(), last.modifiers.size());
        else {
            std::size_t n = 0;
            for (std::size_t i = 0; i < last.modifiers.size(); ++i) {
                const auto &p = last.modifiers[i], &q = frame.modifiers[i];
                n += std::memcmp(p.x, q.x, sizeof p.x) || std::memcmp(p.y, q.y, sizeof p.y) || std::memcmp(p.z, q.z, sizeof p.z) || p.isp != q.isp || p.volume_last != q.volume_last;
            }
            if (n) std::fprintf(f, "M %llu %zu shadow triangles differ\n", v, n);
        }
        std::size_t fog = 0, pal = 0;
        for (std::uint32_t o = 0; o < 0x2000u; o += 4)
            if (regs[o / 4] != regs_now[o / 4]) {
                if (o >= 0x1000u) ++pal;
                else if (o >= 0x200u) ++fog;
                else std::fprintf(f, "R %llu register %03x: %08x, %08x before\n", v, o, regs_now[o / 4], regs[o / 4]);
            }
        if (fog || pal) std::fprintf(f, "R %llu %zu fog table words, %zu palette words\n", v, fog, pal);
        const std::uint8_t* now = mem.vram();
        std::size_t pages = 0;
        std::vector<bool> hit(0x800000 / 256);
        for (std::size_t p = 0; p < hit.size(); ++p)
            if (std::memcmp(now + p * 256, vram.data() + p * 256, 256) != 0) { hit[p] = true; ++pages; }
        if (pages) {
            std::fprintf(f, "V %llu %zu pages of 256 bytes of video memory:", v, pages);
            int n = 0;
            for (std::size_t p = 0; p < hit.size() && n < 12; ++p)
                if (hit[p]) { std::size_t e = p; while (e < hit.size() && hit[e]) ++e; std::fprintf(f, " %06zx-%06zx", p * 256, e * 256); p = e; ++n; }
            std::fprintf(f, "\n");
        }
    }
    last = frame;
    regs = regs_now;
    std::memcpy(vram.data(), mem.vram(), vram.size());
    have = true;
}
// An in-between picture that no converted part was drawn for is the picture before it, as at 30. Drawing the same lists again
// is not the same: the game changes the fog (time of day) and the textures for the next picture once this one is drawn, so 38
// of 42,000 pictures of a 24-minute session were seen for one vblank only, by 1 of 255, one of them by 9 (2026-12-24).
bool between_always() {  // DREAM_S1_BETWEEN_ALWAYS=1 (testing): in-between passes and pictures even when nothing is converted
    static const bool on = [] { const char* e = std::getenv("DREAM_S1_BETWEEN_ALWAYS"); return e && *e == '1'; }();
    return on;
}
unsigned long long g_repeats = 0;
bool between_is_repeat() {
    if (!g_new_way || g_frame_tick_drawn() || g_shown_converted || between_always()) return false;
    ++g_repeats;
    return true;
}
bool keep_last_picture() { return std::exchange(g_net_keep, false); }
void net_report(unsigned long long frame) {
    if (g_net.looked)
        std::fprintf(stderr, "shenmue1: net, vblank %llu: %llu in-between pictures looked at, %llu whole, %llu held, %.1f us each\n", frame,
                     g_net.looked, g_net.same, g_net.held, g_net.us / static_cast<double>(g_net.looked * 2));
}

// The game's soft reset (A+B+X+Y+Start) goes back to the title, but in this port the title's
// attract demo then stays black for good (2026-12-22, seen in a test window: the game ends up
// polling the GD-ROM forever after the reset). Until that is fixed in the engine, going "back to
// the title" starts the game afresh: a new copy of this program with the same command line,
// output and settings, then this one quits normally.
bool restart_game(const char* why) {
#ifdef _WIN32
    if (g_quitting)
        return true;
    // DREAM_S1_NO_RESTART=1 (testing): let the game's own soft reset run, to study the black demo.
    if (std::getenv("DREAM_S1_NO_RESTART")) {
        std::fprintf(stderr, "shenmue1: %s: no restart (DREAM_S1_NO_RESTART), the game's own reset runs\n", why);
        return false;
    }
    // In the same window (2026-12-23): the engine reboots the console in place, so the title comes
    // back in a few seconds with no new window. DREAM_S1_NEW_PROCESS=1 (testing) keeps the old way.
    if (dream::host::host_controls().reboot && !std::getenv("DREAM_S1_NEW_PROCESS")) {
        g_save = {};
        g_ask = {};
        std::fprintf(stderr, "shenmue1: %s: rebooting the console in this window\n", why);
        dream::host::host_controls().reboot();
        return true;
    }
    wchar_t exe[MAX_PATH];
    if (!GetModuleFileNameW(nullptr, exe, MAX_PATH))
        return false;
    std::wstring cmd = GetCommandLineW();
    // A test replay drives one run only; recording (if on) starts a new file in the new run.
    SetEnvironmentVariableW(L"DREAM_REPLAY_INPUT", nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi{};
    std::fflush(stdout);
    std::fflush(stderr);
    if (!CreateProcessW(exe, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr,
                        &si, &pi)) {
        std::fprintf(stderr, "shenmue1: could not restart the game (%lu)\n", GetLastError());
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    std::fprintf(stderr, "shenmue1: %s: restarting the game (new process %lu)\n", why,
                 static_cast<unsigned long>(pi.dwProcessId));
    g_quitting = true;
    dreamcomp::quit_game();
    return true;
#else
    (void)why;
    return false;
#endif
}

void answer(bool yes) {
    g_save.armed = false;  // answered while the closing message was still settling
    if (yes) {
        // g_ask stays as it is, so the frames drawn while the run winds down still show the
        // question rather than the game's own closing message (2026-12-22).
        g_quitting = true;
        std::fprintf(stderr, "shenmue1: quitting to the desktop after the resume save\n");
        dreamcomp::quit_game();
        return;
    }
    g_closing = {};
    g_ask = {};
    // No: the game's own soft reset (A+B+X+Y+Start) goes back to the title, past the VGA notice.
    // The resume file is kept; Continue on the title loads it.
    std::fprintf(stderr, "shenmue1: back to the title after the resume save\n");
    if (!restart_game("NO after the resume save"))
        dreamcomp::hold_buttons(0x04 | 0x02 | 0x400 | 0x200 | 0x08, 10);  // the game's own reset
}

// The player's answer: left/right move the highlight, A answers, B answers no.
void run_question() {
    if (g_quitting)
        return;
    const std::uint16_t down = static_cast<std::uint16_t>(~dream::host::held_buttons().pad);
    const std::uint16_t pressed = static_cast<std::uint16_t>(down & ~g_ask.down);
    g_ask.down = down;
    if (g_ask.answered) {  // the button's sound is heard first
        if (--g_ask.answered == 0)
            answer(g_ask.yes);
        return;
    }
    if (++g_ask.frames < 20)  // a button still held from the save menu is not an answer
        return;
    // The sounds of the game's own menus (2026-12-23: moving between YES and NO was silent).
    if (pressed & (0x40 | 0x80)) {
        g_ask.yes = !g_ask.yes;
        g_menu_sound = kSoundCursor;
    }
    if (pressed & 0x04) {
        g_menu_sound = kSoundConfirm;
        g_ask.answered = kAnswerWait;
    } else if (pressed & 0x02) {
        g_menu_sound = kSoundBack;
        g_ask.yes = false;
        g_ask.answered = kAnswerWait;
    }
}

// the player's wish (2026-12-20): after a resume save the game only says that one may leave now;
// offer to quit to the desktop, or go back to the title. Setting `quit_prompt` (default on).
void quit_after_resume_save(dream::System& sys, dreamcomp::Settings& settings) {
    const std::uint32_t state = sys.memory.read32(kSaveState);
    const std::uint32_t message = sys.memory.read32(kMessage);
    const bool up = state == 0x02 && message != 0;
    if (up && !g_game_question_up)
        g_capture_armed = true;
    if (!up)
        g_capture_armed = false;
    g_game_question_up = up;
    if (g_ask.on && !g_save.armed) {
        run_question();
        return;
    }
    if (state == 0x0a && !g_save.armed) {
        g_save = {};
        g_save.armed = true;
        g_save.message = message;
        return;
    }
    if (!g_save.armed)
        return;
    if (message != g_save.message)
        g_save.dialog_moved = true;
    g_save.asks = !g_save.dialog_moved && g_yesno.have && settings.get("quit_prompt", "on") != "off";
    if (state != 0x78) {
        g_save.settled = 0;
        if (g_ask.on)  // the closing message went away again: not the end of the save after all
            g_ask = {};
        return;
    }
    const bool resume = !g_save.dialog_moved;
    const bool ask = resume && settings.get("quit_prompt", "on") != "off";
    // the player (2026-12-22): the game's last sentence showed for about a second before
    // the question replaced it. The question now goes up with the closing message's first vblank;
    // answers still wait for run_question's 20 frames.
    if (ask && g_yesno.have && !g_ask.on) {
        g_ask = {};
        g_ask.on = true;
        g_ask.down = 0xFFFF;
        std::fprintf(stderr, "shenmue1: asking whether to quit to the desktop (closing message vblank %u)\n",
                     g_save.settled);
    }
    if (g_ask.on)
        run_question();
    // About a second with the closing message up: the save is done.
    if (++g_save.settled < 60 || !g_save.armed)
        return;
    g_save.armed = false;
    std::fprintf(stderr, "shenmue1: %s save complete\n", resume ? "resume" : "normal");
    if (ask && !g_yesno.have)
        std::fprintf(stderr, "shenmue1: no YES/NO of the game's was captured; no question\n");
}

void diagnostics(dream::System& sys, std::uint64_t frame);

// Memory card warnings reworded (PAL 1ST_READ v1.001), in memory only: the "checking", "saving",
// "loading", "creating file" and "loading the Resume File" boxes in English, Spanish, German and
// French say computer / close the game instead of Dreamcast / memory card (VM). Player's request
// and English wording 2026-12-21; the other languages keep each original's form of address and
// style, without accented letters. Each message is one string ('%' = new line); a message is
// recognised by its length and FNV-1a hash, then the one part is replaced in place (never longer
// than the original; the rest of the string, accents included, is kept). What a new text has in
// common with the message it replaces is written as <from,count>: no sentence of the game is in this file.
struct WarnEdit {
    std::uint32_t at;     // the message string
    std::uint32_t len;    // its length without the terminator
    std::uint32_t hash;   // FNV-1a of those bytes
    std::uint32_t off;    // where the replaced part starts
    std::uint32_t old_len;
    const char* text;     // what goes there
};
const WarnEdit kWarnEdits[] = {
    {0x8C287AB8, 69, 0xE7B5ACB2U, 36, 30, "<36,7>clos<48,6>game."},  // EN checking
    {0x8C287CCC, 126, 0xFF5C530BU, 50, 73, "<50,12>your computer<75,25>clos<105,6>game."},  // EN saving
    {0x8C287E08, 127, 0x01476875U, 51, 73, "<51,12>your computer<76,25>clos<106,6>game."},  // EN loading
    {0x8C288150, 129, 0xB2169102U, 53, 73, "<53,12>your computer<78,25>clos<108,6>game."},  // EN creating file
    {0x8C2884E8, 141, 0xDB4E71DDU, 65, 73, "<65,12>your computer<90,25>clos<120,6>game."},  // EN loading resume file
    {0x8C288850, 59, 0x913A4FD1U, 32, 24, "No cierres el juego."},  // ES checking
    {0x8C288A64, 98, 0x3F8AA293U, 52, 43, "<52,8>el ordenador ni cierres el%juego."},  // ES saving
    {0x8C288B88, 97, 0xB305B34DU, 51, 43, "<51,8>el ordenador ni cierres el%juego."},  // ES loading
    {0x8C288EE0, 102, 0x50728138U, 56, 43, "<56,8>el ordenador ni cierres el%juego."},  // ES creating file
    {0x8C289270, 112, 0xD43E68B3U, 66, 43, "<66,8>el ordenador ni cierres el%juego."},  // ES loading resume file
    {0x8C289644, 63, 0xD1115994U, 31, 29, "Spiel bitte<43,7>beenden."},  // DE checking
    {0x8C2898D8, 129, 0xA008713BU, 76, 50, "<76,6>den PC<91,22>Spiel beenden."},  // DE saving
    {0x8C289A10, 125, 0xD124ADFCU, 72, 50, "<72,6>den PC<87,22>Spiel beenden."},  // DE loading
    {0x8C289D54, 130, 0xB6B7B6AFU, 77, 50, "<77,6>den PC<92,22>Spiel beenden."},  // DE creating file
    {0x8C28A0F0, 137, 0xBD8D8AD0U, 88, 46, "<88,6>PC<103,18>Spiel beenden."},  // DE loading resume file
    {0x8C28A50C, 51, 0x2B95DCEEU, 27, 21, "<27,7>ferm<39,6>jeu."},  // FR checking
    {0x8C28A6F0, 99, 0xD01A7F81U, 31, 65, "<31,15>e PC<57,25>quitt<87,6>jeu."},  // FR saving
    {0x8C28A7FC, 87, 0xC88BD28EU, 19, 65, "<19,15>e PC<45,25>quitt<75,6>jeu."},  // FR loading
    {0x8C28AB18, 97, 0xA69234F1U, 29, 65, "<29,15>e PC<55,25>quitt<85,6>jeu."},  // FR creating file
    {0x8C28AED8, 110, 0x8887C958U, 42, 65, "<42,15>e PC<68,25>quitt<98,6>jeu."},  // FR loading resume file
    // "Memory card" -> "save file" (approved by the player 2026-12-21): no card / not enough
    // blocks, start without, not formatted (short and long), different card. The part from "@1"
    // on is replaced; blank lines and the YES/NO row before it are the game's own. Accented
    // letters use the game's own two-byte codes (0xA5 xx), read from its other messages.
    {0x8C287B00, 163, 0x9B406B35U, 1, 162, "@1N<143,7>file could be opened.%%Make sure th<148,7>can write%to its folder.@2%"},  // EN no save file (long)
    {0x8C287BA4, 123, 0x8A846A24U, 2, 121, "@1N<103,7>file could be opened.%%Make sure th<108,7>can write%to its folder.@2%"},  // EN not enough free blocks
    {0x8C287DA0, 100, 0xD8024389U, 3, 97, "@1No save file could be opened.%%Make sure the game can write%to its folder.@2%"},  // EN no save file (short)
    {0x8C287C20, 169, 0x888B307AU, 38, 131, "<38,25>save file<74,70>save file<155,14>"},  // EN start without
    {0x8C287F50, 92, 0x2054F675U, 4, 88, "<4,7>save file<22,36>save file<69,23>"},  // EN not formatted (A)
    {0x8C287FD8, 243, 0x5DF2B4ECU, 0, 243, "<0,7>save file<18,36>save file<65,22><175,68>"},  // EN not formatted (B)
    {0x8C2881D4, 240, 0x6594E390U, 34, 206, "<34,7>save file<52,43><135,62>save%file<208,32>"},  // EN different file (C)
    {0x8C28888C, 188, 0x25288265U, 1, 187, "@1No se pudo abrir el archivo%de<167,7>do. Comprueba que<175,9>%puede escribir en su carpeta.@2%"},  // ES no save file (long)
    {0x8C28894C, 117, 0xD82C462CU, 3, 114, "@1No se pudo abrir el archivo%de<96,7>do. Comprueba que<104,9>%puede escribir en su carpeta.@2%"},  // ES not enough free blocks
    {0x8C288B1C, 106, 0x1CF7FD32U, 3, 103, "@1No se pudo abrir el archivo%de guardado. Comprueba que el juego%puede escribir en su carpeta.@2%"},  // ES no save file (short)
    {0x8C2889C4, 157, 0x8FE15CD6U, 35, 122, "<35,18>archivo de<105,7>do?%%Sin \245\313l no <98,15>%<114,43>"},  // ES start without
    {0x8C288CD0, 85, 0x3617BD78U, 4, 81, "@1El a<75,6> de guardado<18,9>%<28,9>o. <40,6>\245\313alo<61,24>"},  // ES not formatted (A)
    {0x8C288D4C, 255, 0xDFB38A7EU, 0, 255, "@1El a<67,6> de<86,7>do<14,9>%<24,9>o. <36,6>\245\313alo en el%<60,16><186,26> <213,10>%<224,27><94,9>.@2%"},  // ES not formatted (B)
    {0x8C288F48, 218, 0x2FF20C10U, 37, 181, "@1Este archivo de<131,7>do<53,7>el%mismo de <72,6><128,61>e archivo<200,18>"},  // ES different file (C)
    {0x8C289684, 147, 0xCBB97436U, 1, 146, "@1D<115,11>datei konnte nicht%ge\245\245ffnet<95,7>. <30,6>pr\245\247fen, ob%das<77,6> in den Ordner%schreiben darf.@2%"},  // DE no save file (long)
    {0x8C289718, 119, 0x1054A793U, 2, 117, "@1D<87,11>datei konnte<10,6>%ge\245\245ffnet<67,7>. Bitte pr\245\247fen, ob%das Spiel in den Ordner%schreiben darf.@2%"},  // DE not enough free blocks
    {0x8C289844, 145, 0xB7FD93B4U, 1, 144, "@1D<113,11>datei konnte nicht%ge\245\245ffnet<93,7>. <30,6>pr\245\247fen, ob%das Spiel in den Ordner%schreiben darf.@2%"},  // DE no save file (variant)
    {0x8C2899BC, 81, 0x9A18E1A6U, 3, 78, "@1Die Speicherdatei konnte%nicht ge\245\245ffnet werd<75,6>"},  // DE no save file (short) [short form]
    {0x8C289790, 176, 0xE0F9F626U, 38, 138, "@1<49,11><110,8>datei beginnen?%%<110,10><121,17>ist ohne%<110,8>datei<145,11><160,16>"},  // DE start without
    {0x8C289B80, 79, 0xBED1B83AU, 4, 75, "@1Speicherdatei<19,26><48,31>"},  // DE not formatted (A)
    {0x8C289BF4, 221, 0x47DFCC66U, 0, 221, "@1<79,8>datei<15,26><44,21><67,7><152,69>"},  // DE not formatted (B)
    {0x8C289DD8, 232, 0xD6A1CB6DU, 34, 198, "<34,7> S<148,7>datei<45,17>%der <67,16><130,39><196,6>in<172,6>r Datei%<202,30>"},  // DE different file (C)
    {0x8C28A540, 165, 0x4B05B7BCU, 1, 164, "@1Impossible d'ouvrir le fichier%de sauvegarde. V\245\313rifiez que<154,7>%peut \245\313crire<36,6>son dossier.@2%"},  // FR no save file (long; also not enough blocks)
    {0x8C28A7A0, 91, 0xC4E67BE6U, 3, 88, "@1Impossible d'ouvrir le fichier%de sauvegarde.@2%"},  // FR no save file (short) [short form]
    {0x8C28A658, 150, 0x03FDF268U, 37, 113, "@1Jouer<55,6>fichier<90,14> ?%%S<95,9> et<111,7>ment%im<82,8>s<55,6>ce fichier<134,16>"},  // FR start without
    {0x8C28A91C, 81, 0x0155A71CU, 4, 77, "@1<69,7> de sauvegarde non<21,19>-le via<59,8> <68,13>"},  // FR not formatted (A)
    {0x8C28A99C, 244, 0x829178B9U, 0, 244, "@1<65,7> de<79,11> non<17,19>-le via<55,8> <64,10>%%Il faut <180,29>%<210,6> <217,27>"},  // FR not formatted (B)
    {0x8C28AB7C, 230, 0x365DB8F5U, 36, 194, "@1Ce fichier de<183,11><43,10>%<54,17><115,33>de ce fichier<157,7>%<165,10> <176,26>%<203,27>"},  // FR different file (C)
};

std::uint32_t fnv1a(dream::System& sys, std::uint32_t at, std::uint32_t len) {
    std::uint32_t h = 0x811C9DC5u;
    for (std::uint32_t i = 0; i < len; ++i)
        h = (h ^ sys.memory.read8(at + i)) * 0x01000193u;
    return h;
}

// Applies every edit whose message still holds its original text; returns how many it applied.
int reword_card_warnings(dream::System& sys) {
    int n = 0;
    for (const WarnEdit& e : kWarnEdits) {
        if (sys.memory.read8(e.at + e.len) != 0 || fnv1a(sys, e.at, e.len) != e.hash)
            continue;  // not this build, or already done
        std::vector<std::uint8_t> s(e.len);
        for (std::uint32_t i = 0; i < e.len; ++i) s[i] = sys.memory.read8(e.at + i);
        std::string made;  // "<from,count>" stands for that part of the game's own message, as it lies in memory
        for (const char* p = e.text; *p;) {
            unsigned from = 0, count = 0;
            int used = 0;
            if (*p == '<' && std::sscanf(p, "<%u,%u>%n", &from, &count, &used) == 2 && from + count <= e.len)
                made.append(s.begin() + from, s.begin() + from + count), p += used;
            else
                made += *p++;
        }
        const std::uint32_t tl = static_cast<std::uint32_t>(made.size());
        if (e.len - e.old_len + tl > e.len)
            continue;
        std::vector<std::uint8_t> r(s.begin(), s.begin() + e.off);
        r.insert(r.end(), made.begin(), made.end());
        r.insert(r.end(), s.begin() + e.off + e.old_len, s.end());
        for (std::uint32_t i = 0; i < e.len; ++i)
            sys.memory.write8(e.at + i, i < r.size() ? r[i] : 0);
        ++n;
    }
    return n;
}

void aica_watch(dream::System& sys, std::uint64_t frame);

void task_probe_vblank();
void redraw_report(unsigned long long frame);
// frame_rate in settings.ini (the data folder): 30 or 60, read once at start-up (2026-12-23).
// No line means 60; any other value is taken as 60 and the line is rewritten to 60. Test runs
// choose with DREAM_S1_FRAME_RATE=30|60 (or the older DREAM_S1_FPS60) and never touch the file.
int frame_rate(dreamcomp::Settings& settings) {
    static const int rate = [&] {
        if (const char* e = std::getenv("DREAM_S1_FRAME_RATE"))
            return std::strcmp(e, "30") == 0 ? 30 : 60;
        if (std::getenv("DREAM_S1_FPS60"))
            return 60;
        std::string v = settings.get("frame_rate", "");
        while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r')) v.pop_back();
        while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(v.begin());
        if (v == "60")
            return 60;
        if (v.empty() || v == "30")
            return 30;
        std::fprintf(stderr, "shenmue1: frame_rate = %s is not 30 or 60: using 30 and writing frame_rate = 30\n", v.c_str());
        settings.set("frame_rate", "30");
        if (!settings.save())
            std::fprintf(stderr, "shenmue1: could not write the settings file\n");
        return 30;
    }();
    return rate;
}
// How far, in percent of its travel, a stick that stands for the d-pad must move before a direction counts: half of it, or the general stick_deadzone of the file of the buttons if that is larger. Until 30 December 2026
// dpad_stick_deadzone in settings.ini could say another number; that line is not read any more. Tests: DREAM_S1_DPAD_DEADZONE, 0 to 90. The look stick, the triggers and the original layout keep the general number.
constexpr int kDpadStickDeadzone = 50;
void dpad_stick_deadzone() {
    const auto& hc = dream::host::host_controls();
    if (!hc.set_dpad_stick_deadzone) return;
    const char* const e = std::getenv("DREAM_S1_DPAD_DEADZONE");
    if (const int v = e && *e ? std::atoi(e) : -1; v >= 0 && v <= 90) hc.set_dpad_stick_deadzone(v, false);
    else hc.set_dpad_stick_deadzone(kDpadStickDeadzone, true);
}
// The arcade games keep the console's own stick layout (2026-12-24): the left stick is the analogue stick while one runs.
// Hang On (0x0c0df4cc) and Space Harrier (0x0c0df9a8) are programs of their own, called by a task of that function. Darts and the two QTE
// machines belong to the maps they stand in; while one is played its voices are loaded, E1025 (darts, in the harbour's lounge too), E1026 and
// E1027: a name in the list of loaded voice files, *0x0c203d68 (20 records of 32 bytes, the name at +8). The same on discs 1 to 3.
bool arcade_game_runs(dream::Memory& m) {
    const std::uint32_t record = m.read32(0x8C1F3FF8u);
    if ((record & 0x1F000000u) == 0x0C000000u) {
        const std::uint32_t fn = m.read32(record | 0x80000000u) & 0x1FFFFFFFu;
        if (fn == 0x0c0df4ccu || fn == 0x0c0df9a8u) return true;
    }
    const std::uint32_t list = m.read32(0x8C203D68u);
    if ((list & 0x1F000000u) != 0x0C000000u) return false;
    for (std::uint32_t i = 0; i < 20; ++i) {
        const std::uint32_t name = (list | 0x80000000u) + 32u * i + 8u;
        if (m.read32(name) != 0x32303145u) continue;  // "E102"
        const std::uint8_t n = m.read8(name + 4u);
        if (n >= '5' && n <= '7' && m.read8(name + 5u) == 0) return true;
    }
    return false;
}
// debug_keys = on in settings.ini (testing: DREAM_S1_DEBUG_KEYS=on|off): F6 holds the game and lets it go on, F7 shows one picture more while it is held,
// F8 saves the whole moment into data/states (boot/save_state.h; `load_state = NNN` goes on from one at the next start, src/core.cpp),
// F9 puts everything about three pictures into data/captures (boot/capture.h). Shift + 1 to 9 saves the whole moment under that number, 1 to 9 goes on from the newest
// under it, 0 goes back to where the game was before that. F10 shows the frame rate, F5 the controller as the game reads it (boot/displays.h), F3 is native graphics
// (host_controls().set_pause_keys). Not while the game's card library is at work (its busy word): a hold would leave a file on the card half written for as
// long as it lasts. Asked for during a save, it comes when the file is whole.
void debug_keys(dream::Memory& m, dreamcomp::Settings& settings) {
    const auto& hc = dream::host::host_controls();
    if (!hc.set_pause_keys) return;
    const char* e = std::getenv("DREAM_S1_DEBUG_KEYS");
    if (e ? std::strcmp(e, "on") != 0 : settings.get("debug_keys", "off") != "on") return;
    hc.set_pause_keys(true, [&m] { return m.read32(0x8C2355BCu) == 0; });
    const char* data = std::getenv("DREAM_DATA_DIR");
    if (hc.set_display_keys) hc.set_display_keys(true);
    // states_own_card = on | off (default off, also for any other word): on: once the game has saved after a load by number, that save goes onto the player's own card (boot/save_state.h). off: it stays beside the state.
    dream::host::host_controls().states_own_card = settings.get("states_own_card", "off") == "on";
    if (hc.states_own_card) std::fprintf(stderr, "shenmue1: a save made after going to a saved number goes onto the card of this version\n");
    const char* kept = std::getenv("DREAM_STATE_DIR");  // testing: the folder in which a run finds its states
    if (hc.set_state_key) hc.set_state_key(kept && *kept ? std::string(kept) : std::string(data && *data ? data : "data") + "/states");
    if (hc.set_capture_key) hc.set_capture_key(std::string(data && *data ? data : "data") + "/captures");
    std::fprintf(stderr, "shenmue1: debug_keys: F6 holds the game, F7 shows one picture more, F8 saves the whole moment into the folder states, F9 puts all about three pictures into the folder captures; "
                 "Shift + 1 to 9 saves the moment under that number, 1 to 9 goes on from it, 0 goes back; F10 the frame rate, F5 the controller, F3 native graphics\n");
}
// How the analogue stick reaches the arcade machines: as a Dreamcast stick, at rest only as far as arcade_stick_deadzone (8 %) hides a PC stick that is let go, and in Hang On its whole way goes over 0 to 100 % of the
// turn, full from 95 % on (wide). The machine's own answer to a Dreamcast stick is a narrow one there (GAME.BIN 0c608bcc, which has the handle bar as 255 - stick at 0cbb0369): 108 to 148 counts as straight on, 68 and
// 188 are the full turn, so steering begins with 35 % of the full turn at a sixth of the stick's way and is full before its half (original). Always wide since 30 December 2026; before that arcade_stick in settings.ini
// chose, and without a line it was the engine's own way (plain: rest up to 20 % on each axis, full at the end). That line is not read any more. Testing: DREAM_S1_ARCADE_STICK = original | wide | plain; what was
// recorded in another way has to be played back with it.
enum class ArcadeStick { Before, Original, Wide };
const ArcadeStick g_arcade_stick = [] {
    const char* const e = std::getenv("DREAM_S1_ARCADE_STICK");
    return !e || !*e || !std::strcmp(e, "wide") ? ArcadeStick::Wide : !std::strcmp(e, "original") ? ArcadeStick::Original : ArcadeStick::Before;
}();
unsigned long long g_hang_rest_gone = 0;  // the last vblank in which hang_on_compare took Hang On's own rest zone away
constexpr std::uint32_t kHangPadKind = 0x8CBC164Bu;  // which of the two steers: 1 the last one used, 2 the stick alone
constexpr std::uint32_t kHangPadLast = 0x8CBC164Cu;  // not 0: that was the d-pad; by the program's own rule the stick takes over from half of a Dreamcast stick's way on
constexpr std::uint32_t kHangPadHeld = 0x8C600118u;  // the buttons it was handed: the d-pad's left and right are the two highest bits
constexpr std::uint32_t kHangPadStick = 0x8C60011Du; // and the stick's place from left to right, 128 the middle
unsigned long long g_hang_steer = 0;                 // the last vblank in which the program decided who steers (hang_on_steer)
constexpr std::uint32_t kHangMoved = 0x8CBA890Au;    // 16 bits, high byte first: how far the handle bar has moved since the bike's lean was worked out last; only more than 2 make it work it out again
constexpr std::uint32_t kHangSpeed = 0x8CBAE070u;    // 16 bits, high byte first: its measure of the speed; under 32 the lean asked for is shifted right by (32 - measure)/4 in every step: whole from 29 on, about 135 km/h
// Testing, DREAM_S1_HANG_STICK=old: the stick takes over by the program's own rule, as up to 27 December 2026. What was recorded in the wide way before then has to be played back like that.
bool hang_on_old_rule() {
    static const bool old = [] { const char* e = std::getenv("DREAM_S1_HANG_STICK"); return e && !std::strcmp(e, "old"); }();
    return old;
}
void arcade_stick_way(dream::Memory& m, dreamcomp::Settings& settings, bool runs, int program) {
    const auto& hc = dream::host::host_controls();
    if (!hc.set_stick_shape) return;
    static std::string rest_line = "?";  // as it was at the last look: "Recomp Settings" changes it while the game runs
    static int rest = 8;
    if (const std::string d = settings.get("arcade_stick_deadzone", ""); d != rest_line) {
        rest_line = d;
        rest = !d.empty() && d.size() <= 2 && d.find_first_not_of("0123456789") == std::string::npos && std::stoi(d) <= 50 ? std::stoi(d) : 8;
    }
    // 0 the engine's way, 1 a Dreamcast stick, 2 Hang On's part of it with its own rest zone, 3 without that
    int way = 0;
    if (runs && g_arcade_stick != ArcadeStick::Before) {
        way = 1;
        const auto kind = m.read8(kHangPadKind);
        if (g_arcade_stick == ArcadeStick::Wide && program == 1 && g_hang_steer && g_vblank - g_hang_steer < 60)
            way = 3;  // hang_on_steer has the say, from the program's first step to its last
        else if (g_arcade_stick == ArcadeStick::Wide && program == 1 && (kind == 2 || (kind == 1 && m.read8(kHangPadLast) == 0)))
            way = g_hang_rest_gone && g_vblank - g_hang_rest_gone < 8 ? 3 : 2;
    }
    static int last = 0, last_rest = 0;
    if (way == last && (way == 0 || rest == last_rest)) return;
    last = way, last_rest = rest;
    // of 255 for a Dreamcast stick's 127.5: its 60 is the full turn, just over 20 the edge of the rest zone
    way == 0 ? hc.set_stick_shape(-1, 0, 0, 0) : way == 1 ? hc.set_stick_shape(rest, 100, 0, 255) : hc.set_stick_shape(rest, 95, way == 2 ? 43 : 0, 120);
}
// pad_layout = remastered | original in settings.ini (2026-12-29, for "Recomp Settings"). original: the console's own stick layout all the time (the d-pad walks, the left stick is the analogue stick), as the arcade games have it anyway. No line, or
// any other word: what the file of the buttons says (--bindings).
bool g_pad_original = false, g_arcade_own_sticks = true;
void sticks_now() {
    if (const auto& hc = dream::host::host_controls(); hc.set_console_sticks) hc.set_console_sticks(g_pad_original || (g_arcade_runs && g_arcade_own_sticks));
}
// The lines about the sticks that "Recomp Settings" changes while the game runs: only looked at, and taken over when one says something else than before. `first`: the first vblank.
void pad_lines(dreamcomp::Settings& settings, bool first) {
    static std::string layout_line;
    if (first) {
        dpad_stick_deadzone();
        settings.forget("arcade_stick"), settings.forget("dpad_stick_deadzone");  // not read any more: gone from the file with the next change of a setting
    }
    if (const std::string v = settings.get("pad_layout", ""); v != layout_line) {
        layout_line = v;
        g_pad_original = v == "original";
        std::fprintf(stderr, "shenmue1: pad_layout = %s%s\n", v.c_str(), g_pad_original || v == "remastered" ? "" : ": not known (remastered, original), as without the line");
        sticks_now();
    }
}
// arcade_original_controls = off in settings.ini: the player's layout stays in the arcade games too.
// hang_on_riders = original | repaired (2026-12-27): two of the 400 ready pictures Hang On keeps of the other riders are broken in the game's own data (HANGON.BIN, the same on the
// European discs 1 to 3 and on American disc 1), both the fifth largest of a rider leaning all the way over in a gentle bend: of both only 12 of the 15 lines are there, the next
// picture begins too early, and one's entry names three words a line where the points lie four a line. repaired shows the next smaller ready picture of the same pose instead, 14 of
// the screen's 224 lines high in place of 15 (hang_on_rider below). No line, or any other word: as the game made them.
bool g_hang_on_riders = false;
void arcade_sticks(dream::Memory& m, dreamcomp::Settings& settings) {
    static const bool riders = [&] {
        const char* e = std::getenv("DREAM_S1_HANG_RIDERS");  // testing: wins over the settings line
        return (e ? std::string(e) : settings.get("hang_on_riders", "original")) == "repaired";
    }();
    g_hang_on_riders = riders;
    // space_harrier_picture = off | on (2026-12-24): off (default), Space Harrier stays black as in every earlier version. on: its picture is drawn (it
    // finishes a list, begins the next and only then has the first one drawn, and draws into a texture first). It is a game of quick changes:
    // the ground rushing past near the horizon flickers strongly, so the player has to ask for it.
    static const bool harrier = [&] {
        const char* e = std::getenv("DREAM_S1_HARRIER_PICTURE");  // testing: wins over the settings line
        const bool on = (e ? std::string(e) : settings.get("space_harrier_picture", "off")) == "on";
        if (const auto& hc = dream::host::host_controls(); hc.set_kept_lists) hc.set_kept_lists(on);
        return on;
    }();
    // arcade_full_speed = off | on (2026-12-25): off (default), the arcade machines' own programs run in the interpreter as in every version so far, and
    // Hang On is as slow as there. on: their translated code runs, and Hang On has its true speed: the same pictures about three times as fast, so its
    // flashes come faster too (docs/settings.md).
    [[maybe_unused]] static const bool full_speed = [&] {
        const char* e = std::getenv("DREAM_S1_ARCADE_FULL_SPEED");  // testing: wins over the settings line
        const bool on = (e ? std::string(e) : settings.get("arcade_full_speed", "off")) == "on";
#ifdef DREAM_DEV_INTERPRETER
        if (!on && !std::getenv("DREAM_INTERP_RANGE")) dream::sh4::set_interpret_range(0x8C400000u, 0x8C620000u);  // where the three programs are loaded (game config, relocations)
#endif
        return on;
    }();
    // The programs' tasks begin later than their cabinets' voices, which already count below, so their start is looked for on its own. The task does
    // not return while the game runs; the second without it is only there so that no gap could ever make a running game look newly started.
    unsigned& without = g_arcade_without;
    const int program = arcade_program(m);
#ifdef DREAM_DEV_INTERPRETER
    {   // Hang On keeps the pace it has had in every version up to 24 December 2026 as long as arcade_full_speed is off. Its program is interpreted there too, but
        // the interpreter has lost its waste since (a search at every jump), and with it Hang On would run at nearly its true speed. So its vblanks are held as long as
        // they lasted: by the number of instructions, because its start screen and its round are not equally busy. Measured with that version at normal speed on 25 December
        // (memory images at fixed vblanks as the clock): 20.5 ms a vblank on the start screen, 33.6 to 41.8 in the round; this line is off by 2.8 ms at most.
        constexpr double kHangOnMs = 5.2, kHangOnNs = 30.9;  // 1 ms less than the line, because the wait itself takes that long: 39.3 against 38.4 ms in the round before
        static std::uint64_t before = 0;
        const std::uint64_t now = dream::devinterp::interpreted_now(), count = now - before;
        before = now;
        dream::host::host_controls().vblank_least_ms = program == 1 && !full_speed && count ? kHangOnMs + static_cast<double>(count) * kHangOnNs * 1e-6 : 0;
        // Testing, DREAM_S1_ARCADE_COUNT=FILE: vblank, which program, instructions interpreted in it
        static std::FILE* const log = std::getenv("DREAM_S1_ARCADE_COUNT") ? std::fopen(std::getenv("DREAM_S1_ARCADE_COUNT"), "w") : nullptr;
        if (log && program) std::fprintf(log, "%llu %d %llu\n", static_cast<unsigned long long>(g_vblank), program, static_cast<unsigned long long>(count));
    }
#endif
    if (!program) {
        ++without;
    } else {
        if (without >= 60) {
            static const bool hide = [&] {
                const char* e = std::getenv("DREAM_S1_START_FLASH");  // testing: show, hide, or never (its black picture is not noticed)
                return e ? std::strcmp(e, "show") != 0 : settings.get("hide_arcade_start_flash", "on") != "off";
            }();
            g_arcade_start = {};
            g_arcade_start.game = hide && (program == 1 || harrier) ? program : 0;
        }
        without = 0;
    }
    bool& on = g_arcade_runs;
    const bool now = arcade_game_runs(m);
    arcade_stick_way(m, settings, now, program);
    if (now == on) return;
    on = now;
    static const bool original = settings.get("arcade_original_controls", "on") != "off";
    g_arcade_own_sticks = original;
    if (original)
        std::fprintf(stderr, "shenmue1: vblank %llu: %s\n", static_cast<unsigned long long>(g_vblank), on ? "an arcade game runs: the console's own stick layout" : "the arcade game is over: the player's stick layout");
    else
        std::fprintf(stderr, "shenmue1: vblank %llu: %s\n", static_cast<unsigned long long>(g_vblank), on ? "an arcade game runs, the player's stick layout stays (arcade_original_controls = off)" : "the arcade game is over");
    if (original) sticks_now();
}
// Testing, DREAM_S1_ROBOT=FILE: a player that is not there, for a spot no recording goes to. One command a line, one after the other; '#' begins a comment:
//   at V               until vblank V                  wait N              N vblanks
//   press a+x [N]      hold those buttons N vblanks (6), then nothing for 8
//   go X Z [R] [MOST]  walk until Ryo is within R (0.2) of that place, for MOST vblanks (1800) at most
//   turn H [MOST]      turn on the spot to that heading (degrees)
//   arcade 0|1 [MOST]  until an arcade game runs, or is over
//   kind K [MOST]      until a save window of that kind is open (0: none)
//   until ADDR,VALUE [MOST]     until that word of the game's memory has this value (hexadecimal; !VALUE: any other), for MOST vblanks (20000) at most
//   mash KEY,ADDR,VALUE [MOST]  the same, pressing KEY for 6 of every 40 vblanks
//   ram NAME           the main memory to ram-NAME.bin in the working folder
//   open K             the save window of kind K, opened by the game's own function 0c14fe86
//   poke ADDR,VALUE    one word of the game's memory (both hexadecimal), e.g. the clock 8c20d7c4 as a float
//   darts [MOST]       play Darts 7, for MOST vblanks (40000) at most: A alone, when the held dart's coming place lands in a good field
//   dartslook [MOST]   the same without pressing: only says when it would throw
//   end                close the game
int g_robot_window = 0;  // "open K", done in the save module's own task
// Darts 7 as the robot plays it. The hand with the dart sways, A throws, and the dart lands where the hand's place two steps after the press points to:
// 5.004 and 4.992 times its way from (-0.1190, 1.5891), off by less than 0.001 on the 14 throws of a recorded session. The map's own script keeps its
// words at *(0x8C41D6A8 + 12): +0x234 the held dart's name, +0x238 and +0x23c points and total (times 10000), +0x258 the time bonus, which falls while the
// player aims (166 a step from 100000) and is added to the points. Rings (metres from the centre, the height times 1.00721): 0.012 fifty, 0.024 twenty-five,
// 0.088 single, 0.104 triple, 0.1492 single, 0.166 double.
class DartsPlayer {
public:
    // One vblank. True while A is to be held down.
    bool vblank(dream::Memory& m) {
        constexpr std::uint32_t kScript = 0x8C41D6A8u;
        if (m.read32(kScript + 40) != 0x0C0BB30Cu) return false;
        const std::uint32_t v = m.read32(kScript + 12) | 0x80000000u;
        const std::uint32_t total = m.read32(v + 0x23C), left = m.read32(v + 0x258), name = m.read32(v + 0x234);
        if (total != total_) {
            if (total < total_) { say("over, the score was", total_); over_ = true; }
            total_ = total;
            changed_ = g_vblank;
        } else if (changed_ && g_vblank - changed_ == 20 && total) {
            say("score", total);
        }
        if (left != left_) { counting_ = left < left_ ? g_vblank : 0; left_ = left; }
        if (g_vblank < down_) return true;
        if (name != name_) { name_ = name; dart_ = 0; n_ = 0; }
        if (!dart_ && g_vblank % 8 == 0) dart_ = find(m, name);
        if (!dart_) return false;
        const auto f = [&](std::uint32_t a) { const std::uint32_t w = m.read32(a); float x; std::memcpy(&x, &w, 4); return static_cast<double>(x); };
        const double x = f(dart_ + 8), y = f(dart_ + 12), z = f(dart_ + 16);
        if (std::fabs(z - 1.3261) > 0.0002) { n_ = 0; return false; }
        if (n_ && x == x_[0] && y == y_[0]) return false;  // no new step
        for (int i = 4; i > 0; --i) { x_[i] = x_[i - 1]; y_[i] = y_[i - 1]; }
        x_[0] = x; y_[0] = y;
        // DREAM_S1_DARTS_LOG=FILE (testing): the hand's place at every step.
        if (static std::FILE* f = [] { const char* e = std::getenv("DREAM_S1_DARTS_LOG"); return e ? std::fopen(e, "wb") : nullptr; }(); f)
            std::fprintf(f, "%llu %08x %.6f %.6f %u %u %u\n", g_vblank, dart_, x, y, left, total, m.read32(v + 0x244));
        if (n_ < 5) ++n_;
        if (n_ < 5 || !counting_ || g_vblank - counting_ > 3 || g_vblank < down_ + 60) return false;
        const auto ahead = [](const double* h) { return 10 * h[0] - 20 * h[1] + 15 * h[2] - 4 * h[3]; };
        const double lx = 5.0041 * (ahead(x_) + 0.11900), ly = 4.9917 * (ahead(y_) - 1.58908);
        int worst = 1000;
        for (int i = -1; i <= 1; ++i)
            for (int j = -1; j <= 1; ++j) worst = std::min(worst, points(lx + 0.0015 * i, ly + 0.0015 * j));
        const double waited = (100000.0 - left) / 83.0;  // vblanks
        const int need = waited < 700 ? 50 : waited < 900 ? 48 : waited < 980 ? 45 : waited < 1060 ? 40 : waited < 1120 ? 33 : waited < 1160 ? 15 : 1;
        if (worst < need) return false;
        std::fprintf(stderr, "robot: vblank %llu: throw %d after %.1f s, aimed at %.4f %.4f (%d points)\n", g_vblank, ++throws_, waited / 59.94, lx, ly, points(lx, ly));
        down_ = g_vblank + 6;
        return true;
    }
    bool over() const { return over_; }

private:
    static int points(double x, double y) {
        static constexpr int kNumbers[20] = {20, 1, 18, 4, 13, 6, 10, 15, 2, 17, 3, 19, 7, 16, 8, 11, 14, 9, 12, 5};
        y *= 1.00721;
        const double r = std::hypot(x, y);
        if (r <= 0.012) return 50;
        if (r <= 0.024) return 25;
        const int n = kNumbers[static_cast<int>(std::fmod(std::atan2(x, y) * 57.29577951 + 9.0 + 360.0, 360.0) / 18.0) % 20];
        return r <= 0.088 ? n : r <= 0.104 ? 3 * n : r <= 0.1492 ? n : r <= 0.166 ? 2 * n : 0;
    }
    // The object of that name in the hand: "CEWP" at its beginning, the name at +0x148 (one of an earlier stage may still be in memory).
    static std::uint32_t find(dream::Memory& m, std::uint32_t name) {
        for (std::uint32_t a = 0x8C420000u; a < 0x8CFFFE00u; a += 4)
            if (m.read32(a) == 0x50574543u && m.read32(a + 0x148u) == name && std::fabs(std::bit_cast<float>(m.read32(a + 16u)) - 1.3261f) < 0.0002f) return a;
        return 0;
    }
    static void say(const char* what, std::uint32_t n) { std::fprintf(stderr, "robot: vblank %llu: darts: %s %u.%04u\n", g_vblank, what, n / 10000, n % 10000); }
    double x_[5] = {}, y_[5] = {};
    int n_ = 0, throws_ = 0;
    std::uint32_t name_ = 0, dart_ = 0, total_ = 0, left_ = 0;
    unsigned long long counting_ = 0, down_ = 0, changed_ = 0;
    bool over_ = false;
};
class Robot {
public:
    Robot() {
        const char* path = std::getenv("DREAM_S1_ROBOT");
        std::FILE* f = path ? std::fopen(path, "r") : nullptr;
        char line[256];
        while (f && std::fgets(line, sizeof line, f)) {
            Step s;
            char what[32] = {}, a[64] = {}, b[32] = {}, c[32] = {}, d[32] = {};
            const int n = std::sscanf(line, "%31s %63s %31s %31s %31s", what, a, b, c, d);
            if (n < 1 || what[0] == '#') continue;
            s.what = what; s.n = n - 1; s.text = a;
            s.v[0] = std::atof(a); s.v[1] = std::atof(b); s.v[2] = std::atof(c); s.v[3] = std::atof(d);
            steps_.push_back(s);
        }
        if (f) std::fclose(f);
        if (path) std::fprintf(stderr, "robot: %zu commands from %s\n", steps_.size(), path);
    }
    void vblank(dream::Memory& m) {
        while (at_ < steps_.size()) {
            const Step& s = steps_[at_];
            if (!since_) since_ = g_vblank;
            const unsigned long long n = g_vblank - since_;
            const auto most = [&](int i, unsigned long long d) { return n >= (s.n > i ? static_cast<unsigned long long>(s.v[i]) : d); };
            bool done = false, late = false;
            if (s.what == "at") done = g_vblank >= static_cast<unsigned long long>(s.v[0]);
            else if (s.what == "wait") done = n >= static_cast<unsigned long long>(s.v[0]);
            else if (s.what == "press") {
                const unsigned long long hold = s.n > 1 ? static_cast<unsigned long long>(s.v[1]) : 6;
                if (n < hold) press(bits(s.text));
                done = n >= hold + 8;
            } else if (s.what == "arcade") { done = arcade_game_runs(m) == (s.v[0] != 0); late = !done && most(1, 20000); }
            else if (s.what == "kind") { done = m.read32(0x8C2223D0u) == static_cast<std::uint32_t>(s.v[0]); late = !done && most(1, 1200); }
            else if (s.what == "go" || s.what == "turn") {
                float x = 0, z = 0, h = 0;
                if (!ryo(m, x, z, h)) return;
                const bool go = s.what == "go";
                const float dx = static_cast<float>(s.v[0]) - x, dz = static_cast<float>(s.v[1]) - z, far_off = std::sqrt(dx * dx + dz * dz);
                const float want = go ? std::atan2(dx, dz) * 57.29578f + 180.0f : static_cast<float>(s.v[0]);  // heading h walks towards (-sin h, -cos h)
                const float e = std::remainder(want - h, 360.0f);
                done = go ? far_off <= (s.n > 2 ? s.v[2] : 0.2) : std::fabs(e) <= 20.0f;
                late = !done && most(go ? 3 : 1, 1800);
                if (!done && !late) {
                    // On the spot a turn shows in the heading only at its end: a short press, then a look.
                    if (!go || std::fabs(e) > 40.0f) { if (n % 40 < 8) press(e > 0 ? kLeft : kRight); }
                    else press(kUp | (e > 5.0f ? kLeft : e < -5.0f ? kRight : 0));
                }
            } else if (s.what == "until" || s.what == "mash") {
                // until ADDR,VALUE; mash KEY,ADDR,VALUE: KEY for 6 of every 40 vblanks. VALUE with a '!' before it: anything but that.
                const std::size_t k = s.what == "mash" ? s.text.find(',') + 1 : 0;
                const std::size_t v = s.text.find(',', k) + 1;
                const bool not_that = s.text[v] == '!';
                const auto hex = [&](std::size_t p) { return static_cast<std::uint32_t>(std::strtoul(s.text.c_str() + p, nullptr, 16)); };
                done = (m.read32(hex(k)) == hex(v + not_that)) != not_that;
                late = !done && most(1, 20000);
                if (!done && !late && k && n % 40 < 6) press(bits(s.text.substr(0, k - 1)));
            } else if (s.what == "darts" || s.what == "dartslook") {
                if (darts_.vblank(m) && s.what == "darts") press(4);
                done = darts_.over();
                late = !done && most(0, 40000);
            } else if (s.what == "open") {
                g_robot_window = static_cast<int>(s.v[0]);
                done = true;
            } else if (s.what == "poke") {
                unsigned addr = 0, value = 0;
                if (std::sscanf(s.text.c_str(), "%x,%x", &addr, &value) == 2) m.write32(addr, value);
                done = true;
            } else if (s.what == "ram") {
                if (std::FILE* f = std::fopen(("ram-" + s.text + ".bin").c_str(), "wb")) {
                    for (std::uint32_t a = 0x8C000000u; a < 0x8D000000u; a += 4) { const std::uint32_t w = m.read32(a); std::fwrite(&w, 4, 1, f); }
                    std::fclose(f);
                }
                done = true;
            } else if (s.what == "end") {
                std::fprintf(stderr, "robot: vblank %llu: the end\n", g_vblank);
                if (const auto& hc = dream::host::host_controls(); hc.quit) hc.quit();
                done = true;
            } else { std::fprintf(stderr, "robot: what is '%s'?\n", s.what.c_str()); done = true; }
            if (!done && !late) return;
            float x = 0, z = 0, h = 0;
            ryo(m, x, z, h);
            std::fprintf(stderr, "robot: vblank %llu: %s %s%s; Ryo at %.3f %.3f, heading %.1f\n", g_vblank, s.what.c_str(), s.text.c_str(), late ? ": GIVEN UP" : "", x, z, h);
            ++at_;
            since_ = 0;
        }
    }

private:
    struct Step { std::string what, text; int n = 0; double v[4] = {}; };
    static constexpr unsigned kUp = 0x10, kLeft = 0x40, kRight = 0x80;
    static unsigned bits(const std::string& t) {
        static const std::pair<const char*, unsigned> names[] = {{"c", 1}, {"b", 2}, {"a", 4}, {"start", 8}, {"up", 0x10}, {"down", 0x20}, {"left", 0x40}, {"right", 0x80}, {"z", 0x100}, {"y", 0x200}, {"x", 0x400}};
        unsigned b = 0;
        for (std::size_t i = 0; i <= t.size();) {
            const std::size_t j = std::min(t.find('+', i), t.size());
            for (const auto& [name, bit] : names) if (t.compare(i, j - i, name) == 0) b |= bit;
            i = j + 1;
        }
        return b;
    }
    static void press(unsigned b) { auto& hb = dream::host::held_buttons(); hb.bits = static_cast<std::uint16_t>(b); hb.frames = 1; }
    static bool ryo(dream::Memory& m, float& x, float& z, float& h) {
        const std::uint32_t o = m.read32(0x8C2038B0u);
        if ((o & 0x1F000000u) != 0x0C000000u) return false;
        const auto f = [&](std::uint32_t a) { const std::uint32_t w = m.read32(a); float v; std::memcpy(&v, &w, 4); return v; };
        x = f((o | 0x80000000u) + 8); z = f((o | 0x80000000u) + 16);
        h = static_cast<float>(m.read32((o | 0x80000000u) + 24) & 0xFFFFu) * (360.0f / 65536.0f);
        return std::isfinite(x) && std::isfinite(z) && std::fabs(x) < 10000.0f && std::fabs(z) < 10000.0f && (x != 0 || z != 0);
    }
    std::vector<Step> steps_;
    DartsPlayer darts_;
    std::size_t at_ = 0;
    unsigned long long since_ = 0;
};
void robot(dream::Memory& m) { static Robot r; r.vblank(m); }
// The custom songs' level, fixed: 85 percent for the opening's track, 80 for every other song. A line ost_volume in settings.ini, which older
// versions read, counts for nothing and is left as it is. Only test runs set another level, one for all of them, with DREAM_S1_OST_VOLUME (0 to 100).
double ost_volume(bool opening) {
    static const long test = [] {
        if (const char* e = std::getenv("DREAM_S1_OST_VOLUME")) {
            char* end = nullptr;
            const long v = std::strtol(e, &end, 10);
            if (end != e && !*end && v >= 0 && v <= 100) return v;
        }
        return -1L;
    }();
    return static_cast<double>(test >= 0 ? test : opening ? 85L : 80L) / 100.0;
}
// ---- Disc change (2026-12-23) -------------------------------------------------------------------
// Shenmue I spans discs 1-3 (disc 4 is Passport, its own program). When the game needs another disc
// it puts up its own message box and polls the drive, waiting for the lid to open and close on the
// right disc. The port answers by itself: it takes the disc number the game asks for from the
// game's own message state, picks that disc from the images the player registered (discs.ini, in a
// folder above the game or the current disc) or that sit beside the current one (its folder and
// the folders next to it), checks the image is the same release (header product, version, region
// and boot file) and the right disc (header "GD-ROMn/4" and DISCNUM.BIN), and swaps it in through
// the drive's lid sequence (host_controls().change_disc). Disc 4 is never offered. With no
// matching image the message stays up and the log says what was looked for and where.
// Message ids (8C227784, the game's message routine 0c1b4e88): 17 says which disc the
// chosen file belongs to (its number = 8C227788, the disc number in the save file, written by 0c0eec86), 21 names disc 1,
// 22 names disc 3. 8C22778C is the box's state: 2 while it is shown.
// DREAM_S1_DISCS=a.gdi;b.gdi (testing): look only at these images ("-": none).
// DREAM_S1_DISCS_INI=path (testing): look only at the discs that discs.ini lists.
// DREAM_S1_DISC_WANT=N:V (testing): at vblank V, act once as if the game asked for disc N, to try
// a change in a direction no save at hand leads to (disc 1 to 2 or 3). Not the game's own request.
namespace s1disc {
namespace fs = std::filesystem;

struct Header {
    std::string area, product, version, boot_sha1;
    int disc = 0;
};

static bool header_of(dream::gdrom::Disc& d, Header& h, bool with_boot) {
    const dream::gdrom::Track* hd = d.hd_track();
    std::uint8_t ip[2048];
    if (!hd || !d.read_user(hd->lba, ip) || std::memcmp(ip, "SEGA SEGAKATANA ", 16) != 0)
        return false;
    auto field = [&](int a, int b) {
        std::string f(reinterpret_cast<const char*>(ip) + a, static_cast<std::size_t>(b - a));
        while (!f.empty() && (f.back() == ' ' || f.back() == 0)) f.pop_back();
        return f;
    };
    const std::string device = field(0x20, 0x30);
    h.area = field(0x30, 0x38);
    h.area.erase(0, h.area.find_first_not_of(' ') == std::string::npos ? h.area.size() : h.area.find_first_not_of(' '));
    h.product = field(0x40, 0x4A);
    h.version = field(0x4A, 0x50);
    const auto g = device.find("GD-ROM");
    h.disc = g != std::string::npos && g + 6 < device.size() ? device[g + 6] - '0' : 0;
    if (with_boot) {
        std::vector<std::uint8_t> boot;
        if (!dream::gdrom::read_root_file(d, "", boot, nullptr))
            return false;
        h.boot_sha1 = dream::sha1_hex(boot.data(), boot.size());
    }
    return true;
}

static int discnum_of(dream::gdrom::Disc& d) {
    std::vector<std::uint8_t> f;
    if (!dream::gdrom::read_root_file(d, "DISCNUM.BIN", f, nullptr) || f.size() < 4)
        return -1;
    return static_cast<int>(f[0] | f[1] << 8 | f[2] << 16 | static_cast<std::uint32_t>(f[3]) << 24);
}

static bool is_image(const fs::path& f) {
    std::string e = f.extension().string();
    for (char& ch : e) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return e == ".gdi" || e == ".chd" || e == ".cdi";
}

static std::string trim(std::string v) {
    while (!v.empty() && (v.back() == '\n' || v.back() == '\r' || v.back() == ' ' || v.back() == '\t')) v.pop_back();
    std::size_t a = 0;
    while (a < v.size() && (v[a] == ' ' || v[a] == '\t')) ++a;
    return v.substr(a);
}

// discs.ini entries for disc `want`: [section] with Disc=n and GDI=path (relative to the ini).
static void from_ini(const fs::path& ini, int want, std::vector<fs::path>& out) {
    std::FILE* f = std::fopen(ini.string().c_str(), "rb");
    if (!f)
        return;
    char line[1024];
    int disc = 0;
    std::string gdi;
    auto flush = [&] {
        if (disc == want && !gdi.empty()) {
            fs::path g = fs::path(gdi);
            out.push_back(g.is_absolute() ? g : ini.parent_path() / g);
        }
        disc = 0;
        gdi.clear();
    };
    while (std::fgets(line, sizeof line, f)) {
        const std::string l = trim(line);
        if (!l.empty() && l[0] == '[') { flush(); continue; }
        const auto eq = l.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = trim(l.substr(0, eq)), v = trim(l.substr(eq + 1));
        if (k == "Disc") disc = std::atoi(v.c_str());
        else if (k == "GDI") gdi = v;
    }
    flush();
    std::fclose(f);
}

static fs::path exe_dir() {
#ifdef _WIN32
    wchar_t buf[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, buf, MAX_PATH))
        return fs::path(buf).parent_path();
#endif
    return {};
}

static std::vector<fs::path> candidates(const fs::path& current, int want, std::string& where) {
    std::vector<fs::path> out;
    if (const char* list = std::getenv("DREAM_S1_DISCS")) {
        std::string l = list;
        where = "DREAM_S1_DISCS";
        if (l == "-") return out;
        for (std::size_t a = 0; a <= l.size();) {
            const std::size_t b = std::min(l.find(';', a), l.size());
            if (b > a) out.push_back(fs::path(l.substr(a, b - a)));
            a = b + 1;
        }
        return out;
    }
    std::error_code ec;
    if (const char* ini = std::getenv("DREAM_S1_DISCS_INI")) {  // testing: this discs.ini only
        from_ini(fs::path(ini), want, out);
        where = ini;
        return out;
    }
    for (fs::path start : {exe_dir(), current.parent_path()}) {
        for (int up = 0; up < 7 && !start.empty(); ++up, start = start.parent_path()) {
            const fs::path ini = start / "discs.ini";
            if (fs::exists(ini, ec)) {
                from_ini(ini, want, out);
                where += ini.string() + "; ";
                break;
            }
            if (start == start.parent_path()) break;
        }
    }
    const fs::path here = current.parent_path(), above = here.parent_path();
    auto scan = [&](const fs::path& dir) {
        for (const auto& e : fs::directory_iterator(dir, ec))
            if (e.is_regular_file(ec) && is_image(e.path())) out.push_back(e.path());
    };
    scan(here);
    for (const auto& e : fs::directory_iterator(above, ec))
        if (e.is_directory(ec) && e.path() != here) scan(e.path());
    where += here.string() + " and the folders beside it";
    return out;
}

static std::FILE* dlog() { return stderr; }

// The image of disc `want`, of the same release as the one in the drive; empty: none found. `where`: what was looked through.
fs::path image_of(int want, std::string& where, std::string& cur_is) {
    auto& hc = dream::host::host_controls();
    const fs::path current = fs::path(hc.disc_image());
    std::string err;
    auto cur_disc = dream::gdrom::open_disc(current, err);
    Header cur;
    if (!cur_disc || !header_of(*cur_disc, cur, true)) {
        std::fprintf(dlog(), "disc change: cannot read the current disc's header (%s)\n", current.string().c_str());
        return {};
    }
    cur_is = cur.product + " " + cur.version + ", region " + cur.area;
    for (const fs::path& c : candidates(current, want, where)) {
        std::error_code ec;
        if (fs::equivalent(c, current, ec)) continue;
        auto d = dream::gdrom::open_disc(c, err);
        Header h;
        if (!d || !header_of(*d, h, false)) continue;
        if (h.disc != want || h.product != cur.product || h.version != cur.version || h.area != cur.area) continue;
        if (!header_of(*d, h, true) || h.boot_sha1 != cur.boot_sha1) continue;
        if (const int num = discnum_of(*d); num != want) {
            std::fprintf(dlog(), "disc change: %s says GD-ROM%d but DISCNUM.BIN holds %d; skipped\n", c.string().c_str(), h.disc, num);
            continue;
        }
        return c;
    }
    return {};
}
#include "shenmue1_other_disc.inc"

// One save onto the player's card (HostControls::card_merge).
int merge_card(const std::vector<std::uint8_t>& own, const std::vector<std::uint8_t>& before, const std::vector<std::uint8_t>& now, std::vector<std::uint8_t>& out, std::string& why) {
    card_merge::Result r = card_merge::merge(own, before, now, g_window_kind == 3u);
    why = r.why;
    if (r.what == card_merge::What::nothing) return 0;
    if (r.what == card_merge::What::refused) return -1;
    out = std::move(r.card);
    std::fprintf(dlog(), "card: %s (places %x)\n", r.what == card_merge::What::whole ? "the player's card held no file: this one goes over whole" : "one save goes over", r.places);
    return 1;
}

void tick(dream::System& sys) {
    auto& hc = dream::host::host_controls();
    if (!hc.change_disc || !hc.disc_image)
        return;
    sound_returns();
    if (g_reload.step) return reload_on(sys);
    if (end_on(sys)) return;
    if (reload_begins(sys)) return;
    static int tried = 0;            // the disc offered for the box now up (0: none yet)
    static unsigned shown_for = 0;   // vblanks the box has been up
    static bool reported = false;
    const std::uint32_t id = sys.memory.read32(0x8C227784u), state = sys.memory.read32(0x8C22778Cu);
    int want = 0;
    if (state == 2) {
        if (id == 17) want = static_cast<int>(sys.memory.read32(0x8C227788u));
        else if (id == 21) want = 1;
        else if (id == 22) want = 3;
    }
    static unsigned long long calls = 0;
    ++calls;
    static const std::pair<int, unsigned long long> forced = [] {
        const char* e = std::getenv("DREAM_S1_DISC_WANT");
        if (!e) return std::pair<int, unsigned long long>{0, 0};
        return std::pair<int, unsigned long long>{std::atoi(e), std::strchr(e, ':') ? std::strtoull(std::strchr(e, ':') + 1, nullptr, 10) : 1};
    }();
    static bool forced_done = false;
    if (!want && forced.first && !forced_done && calls >= forced.second) {
        forced_done = true;
        want = forced.first;
        shown_for = 60;
        std::fprintf(dlog(), "disc change: DREAM_S1_DISC_WANT asks for disc %d (testing)\n", want);
    }
    if (!want) { tried = 0; shown_for = 0; reported = false; return; }
    // Leave the box up for a second, as a player reads it before opening the lid.
    if (++shown_for < 60 || tried == want)
        return;
    tried = want;
    const int in_drive = static_cast<int>(sys.memory.read32(0x8C0200E4u));
    if (want < 1 || want > 3) {
        std::fprintf(dlog(), "disc change: the game asks for disc %d (message %u); only discs 1-3 are "
                     "Shenmue I's, nothing offered\n", want, id);
        return;
    }
    std::string where, cur_is, err;
    const fs::path c = image_of(want, where, cur_is);
    if (!c.empty()) {
        if (!hc.change_disc(c.string(), 1500, 1500, err)) {
            std::fprintf(dlog(), "disc change: could not open %s: %s\n", c.string().c_str(), err.c_str());
            return;
        }
        std::fprintf(dlog(), "disc change: the game asks for disc %d (message %u, disc %d in the drive); "
                     "inserting %s\n", want, id, in_drive, c.string().c_str());
        return;
    }
    if (!reported)
        std::fprintf(dlog(), "disc change: the game asks for disc %d (message %u) but no image of disc %d "
                     "of this release (%s) was found; looked in %s. The game's message "
                     "stays up.\n", want, id, want, cur_is.c_str(), where.c_str());
    reported = true;
}
}  // namespace s1disc
bool s1disc_hides() { return s1disc::g_reload.step != 0 || s1disc::end_hides() || (s1disc::g_page_hides && s1disc::open_page() && g_sys && g_sys->memory.read32(0x8C227784u) == 0); }
void s1disc_page(std::uint32_t page, std::uint32_t slot) { if (page == 24u && !s1disc::g_end.step && !s1disc::g_end_no) s1disc::g_end_soon = true; s1disc::g_page = page, s1disc::g_page_slot = slot, s1disc::g_page_at = g_vblank; }

// DREAM_S1_PEEK (see on_vblank): the words asked for, now.
std::vector<std::uint32_t> peek_words(dream::Memory& mem) {
    struct Peek { std::uint32_t addr, off; bool ptr; };
    static const std::vector<Peek> list = [] {
        std::vector<Peek> v;
        const char* e = std::getenv("DREAM_S1_PEEK");
        for (const char* q = e ? e : ""; *q;) {
            char* end = nullptr;
            const bool ptr = *q == '*';
            if (ptr) ++q;
            const unsigned long x = std::strtoul(q, &end, 16);
            if (end == q) break;
            unsigned long off = 0;
            if (ptr && *end == '+') off = std::strtoul(end + 1, &end, 16);
            v.push_back({static_cast<std::uint32_t>(x) & 0x1FFFFFFFu, static_cast<std::uint32_t>(off), ptr});
            q = *end ? end + 1 : end;
        }
        return v;
    }();
    std::vector<std::uint32_t> out;
    for (const Peek& p : list) {
        const std::uint32_t base = p.ptr ? mem.read32(p.addr | 0x80000000u) & 0x1FFFFFFFu : 0u;
        const std::uint32_t a = !p.ptr ? p.addr : (base >> 24) == 0x0Cu ? base + p.off : 0x0C1F3FFCu;
        out.push_back(mem.read32((a & 0x1FE00000u) == 0x00800000u ? (a | 0xA0000000u) : (a | 0x80000000u)));
    }
    return out;
}
// The same words at the start of every game frame (peekpass.txt: vblank, the game's vblank count, 1 first / 0 in-between / 2 at 30,
// words), which is what the frame before left: at 60 a first frame's line stands for the same moment as at 30.
void pass_peek(int kind, dream::Memory& mem) {
    static std::FILE* f = std::getenv("DREAM_S1_PEEK") ? std::fopen("peekpass.txt", "w") : nullptr;
    if (!f) return;
    std::fprintf(f, "%llu %u %d", g_vblank, mem.read32(0x8C20DF4Cu), kind);
    for (const std::uint32_t w : peek_words(mem)) std::fprintf(f, " %08x", w);
    std::fputc('\n', f);
}
// effect_filter = flycast | ht (2026-12-24): the note filter (note_filter below) for the game's sound effects, by itself. ht, chosen
// for the music, takes nearly everything off a sound with a low filter level: a step on the road (level 1508-16dc) is cut
// from 7-30 Hz on and could hardly be heard; with the other form it is cut from 210-460 Hz on. A bank of effects is one whose header has
// a table of effects (word 12): SYSTEM1, the places' and the scenes' own ones. The banks of music and ambience have none (all 236 banks
// of disc 1 looked through). The sound driver's list of the banks in sound memory: see music_pack.cpp.
void effect_filter(dream::System& sys, bool other) {
    std::array<dream::aica::SampleRange, 8> banks;
    std::size_t n = 0;
    const auto rd = [&](std::uint32_t o) { return sys.memory.read32(0xa0800000u + o); };
    for (std::uint32_t slot = 0xDB00; other && slot < 0xDB00 + 8 * 0x40; slot += 0x40)
        if (const std::uint32_t b = rd(slot); b >= 0x10000 && b < 0x200000 && !(b & 3) && rd(b) == 0x4B505444u && rd(b + 0x30))
            banks[n++] = {b, b + rd(b + 8)};
    dream::aica::set_channel_filter_exceptions(banks.data(), n);
    // DREAM_S1_BANK_LOG=1 (testing): these banks, when they change.
    static const bool log = std::getenv("DREAM_S1_BANK_LOG") != nullptr;
    static std::string last;
    if (!log) return;
    std::string line;
    char t[40];
    for (std::size_t i = 0; i < n; ++i) std::snprintf(t, sizeof t, " %05x..%05x", banks[i].lo, banks[i].hi), line += t;
    if (line != last) std::fprintf(stderr, "shenmue1: vblank %llu: banks of sound effects:%s\n", g_vblank, line.c_str());
    last = line;
}

void on_vblank(dream::System& sys, dreamcomp::Settings& settings) {
    static std::uint64_t frame = 0;
    ++frame;
    // DREAM_S1_TIMELOG=FILE (testing): the PC's clock at every vblank in microseconds, to see how evenly the game runs and, without
    // the throttle, what a vblank costs.
    if (static std::FILE* f = [] { const char* e = std::getenv("DREAM_S1_TIMELOG"); return e ? std::fopen(e, "wb") : nullptr; }(); f) {
        static const auto t0 = std::chrono::steady_clock::now();
        std::fprintf(f, "%llu %lld\n", static_cast<unsigned long long>(frame),
                     static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count()));
    }
    // smooth_samples = off | light | strong (2026-12-22): soften the grain of the music's
    // 8-bit instrument samples, which the game plays octaves below their recorded pitch. The
    // console does not do this; off is the original sound.
    {
        const std::string smooth = settings.get("smooth_samples", "off");
        dream::aica::set_sample_smoothing(smooth == "light" ? 1.0f : smooth == "strong" ? 0.5f : 0.0f);
    }
    // music_reverb = song | system (2026-12-22). Every Shenmue song bank carries its own
    // reverb set-up with the two reverb outputs panned hard left and right, but the sound driver
    // always picks the system bank's (centred) one because the system bank is first in memory;
    // music rips that load only the song's bank get the stereo one. "song" (default): reverb
    // outputs 0/1 hard left/right at full DSP input level. "system": the previous sound (centred,
    // reverb input at MAME's level).
    // note_filter = ht | flycast (2026-12-22): per-note low-pass as Highly Theoretical
    // computes it (default; it takes the extra loudness off FRE0100's instruments joining at 0:13)
    // or as Flycast does (the previous sound).
    {
        const bool system_reverb = settings.get("music_reverb", "song") == "system";
        dream::aica::set_dsp_input_shift(system_reverb ? 17 : 15);
        dream::aica::set_effect_output_pan(0, system_reverb ? -1 : 0x1F);
        dream::aica::set_effect_output_pan(1, system_reverb ? -1 : 0x0F);
        const bool ht = settings.get("note_filter", "ht") != "flycast";
        dream::aica::set_channel_filter(ht);
        effect_filter(sys, ht != (settings.get("effect_filter", "flycast") == "ht"));
    }
    // ost_songs = on | off (2026-12-22): the songs saved in music-map.ini that the game plays
    // as sequenced .SND songs use the soundtrack track instead. ost_follow_fades = on | off: the
    // track follows the game's own song volume (fade-outs, fade-ins, dips) rather than full level.
    {
        static const bool smooth = [&] {
            if (const char* e = std::getenv("DREAM_S1_SMOOTH_CHARS"))
                return std::strcmp(e, "0") != 0;
            return settings.get("smooth_characters", "off") == "on";  // off: the player rejected it (2026-12-23)
        }();
        g_smooth_chars = smooth;
    }
    // hold_unconverted = on (default) or off: at 60 every part of the game not yet converted runs at its own
    // 30 steps (see kConverted60); off = the way of 2026-12-23: every part at 60 but the ones in kHeld30 and
    // kHeldDec24. Read at start-up; tests: DREAM_S1_HOLD_UNCONVERTED=0|1.
    {
        static const bool hold = [&] {
            if (const char* e = std::getenv("DREAM_S1_HOLD_UNCONVERTED"))
                return std::strcmp(e, "0") != 0;
            return settings.get("hold_unconverted", "on") != "off";
        }();
        g_hold_unconverted = hold;
    }
    // half_step = on | off (default off; the player's choice of 2026-12-24): at frame_rate = 30 the game's own code works out one more
    // picture between two of its steps (shenmue1_half_step.inc). Read at start-up; tests: DREAM_S1_HALF_STEP=0|1.
    {
        static const bool half = [&] {
            if (frame_rate(settings) == 60) return false;
            if (const char* e = std::getenv("DREAM_S1_HALF_STEP"))
                return std::strcmp(e, "0") != 0;
            return settings.get("half_step", "off") == "on";
        }();
        static const bool last = [&] {
            const char* e = std::getenv("DREAM_S1_HALF_CAMERA");
            return (e ? std::string(e) : settings.get("half_step_camera", "between")) == "last";
        }();
        if (half && !g_half_on) std::fprintf(stderr, "shenmue1: half steps on: an in-between picture after every step%s\n", last ? ", seen from the last step's camera" : "");
        g_half_on = half;
        dream::host::host_controls().even_pictures = half;
        // Scripts of a scene measure time with the CPU's timer 0 (0x0c0bb0a2, 0x0c0bb0ba). The look ahead stands at the beginning of the next step, so what it reads there is
        // right to within a thousandth of a second. Without it no look ahead ran the scripts of the arcade and the bars, and views they move stood still in between.
        if (half) sys.memory.side_read_ok = [](std::uint32_t phys) { return (phys & 0x1FFFFFFFu) == 0x1FD8000Cu; };
        g_half_camera_last = last;
        // half_step_average = on | off (default on): what the game has no half step for is put half way between two results of its own, or stays as the last step left it.
        static const bool average = [&] {
            const char* e = std::getenv("DREAM_S1_HALF_AVERAGE");
            return (e ? std::string(e) : settings.get("half_step_average", "on")) != "off";
        }();
        if (half && !average && g_half_average) std::fprintf(stderr, "shenmue1: half steps: nothing is put half way between two results of the game's own\n");
        g_half_average = average;
        // half_step_hud = on | off (default on): what moves in the HUD moves in the in-between pictures too: the disc around the clock, the boxes that slide in, the title page's sign.
        static const bool hud = [&] {
            const char* e = std::getenv("DREAM_S1_HALF_HUD");
            return (e && *e ? std::string(e) : settings.get("half_step_hud", "on")) != "off";
        }();
        if (half && !hud && g_half_hud) std::fprintf(stderr, "shenmue1: half steps: the HUD moves 30 times a second\n");
        g_half_hud = hud;
        // half_step_net = on | off (default on): an in-between picture stays away when something would flash with it that does not flash without it.
        static const bool net = [&] {
            const char* e = std::getenv("DREAM_S1_HALF_NET");
            return e ? std::strcmp(e, "0") != 0 : settings.get("half_step_net", "on") != "off";
        }();
        static bool said_off = false, said_far = false, said_sweep = false;  // each once
        if (half && !net && !said_off) said_off = true, std::fprintf(stderr, "shenmue1: half steps: the safety net against flashing is off\n");
        g_half_net = net;
        // viewing_distance = close | far (default close, also for any other word): the rule by which that net decides. far lets more in-between pictures through where the view turns, and is only right
        // for somebody who sits at least 1.7 times the picture's width away; closer it adds flashing that the game at 30 does not have.
        static const bool far_away = [&] {
            const char* e = std::getenv("DREAM_S1_VIEWING_DISTANCE");
            const std::string s = e ? std::string(e) : settings.get("viewing_distance", "close");
            if (half && s != "close" && s != "far") std::fprintf(stderr, "shenmue1: viewing_distance is neither close nor far: close is used\n");
            return s == "far";
        }();
        if (half && net && far_away && !said_far) said_far = true, std::fprintf(stderr, "shenmue1: half steps: viewing distance far: only for somebody who sits at least 1.7 times the picture's width away\n");
        dream::host::host_controls().extra_net_far = far_away;
        // half_step_turns = off | careful | more (default off, also for any other word): what the net's first rule holds back is shown all the same where it adds none of what the measure counts, turns of large areas, to what that rule alone would
        // have shown (boot/flash_sweep.h): more in-between pictures while people walk and the view turns. off: its first rule alone, as in every version up to 28 December 2026. more: less strict while the player steers, also what adds some (FlashSweepRule::more). Testing: DREAM_S1_HALF_RULE=careful, or any other word for off.
        static const int sweep = [&] {
            const char* e = std::getenv("DREAM_S1_HALF_RULE");
            const std::string s = e && *e ? e : settings.get("half_step_turns", "off");
            if (!(e && *e) && half && s != "careful" && s != "more" && s != "off") std::fprintf(stderr, "shenmue1: half_step_turns: a word it does not know: off is used\n");
            return s == "careful" ? 1 : s == "more" ? 3 : 0;
        }();
        // half_step_mixed = on | off (default off, also for any other word; at the game's own drawing size only): an in-between picture that is held back as it was drawn is shown with a quarter of the mean of the game's
        // pictures before and after it mixed in, where that passes the check and while the player steers. Testing: DREAM_S1_HALF_MIXED=on, or any other word for off.
        static const bool mixed = [&] {
            const char* e = std::getenv("DREAM_S1_HALF_MIXED");
            return (e && *e ? std::string(e) : settings.get("half_step_mixed", "off")) == "on";
        }();
        // half_step_follow_view = on | off (default off, also for any other word): on: before an in-between picture is left out because a piece of the scene seems to be missing or wrong in it, that piece is looked for where the view's own turn
        // has taken it (2026-12-28): more in-between pictures while the view turns. It can only let more of them through to the safety check. off: as before. Testing: DREAM_S1_HALF_FOLLOW=on, or any other word for off.
        static const bool follow = [&] {
            const char* e = std::getenv("DREAM_S1_HALF_FOLLOW");
            return (e && *e ? std::string(e) : settings.get("half_step_follow_view", "off")) == "on";
        }();
        if (half && follow && !g_half_turns) std::fprintf(stderr, "shenmue1: half steps: pieces are looked for along the turn of the view\n");
        g_half_turns = follow;
        // half_step_blows = on | off (default off, also for any other word): on: in fast blows the figure no longer stands still for a picture now and then, and whoever is hit is not pushed back by half too little
        // in between (2026-12-27). off: as before.
        static const bool blows = settings.get("half_step_blows", "off") == "on";
        if (half && blows && !g_half_blows) std::fprintf(stderr, "shenmue1: half steps: fast blows with the repairs of 27 December\n");
        g_half_blows = blows;
        if (half && net && (sweep || mixed) && !said_sweep)
            said_sweep = true, std::fprintf(stderr, "shenmue1: half steps: %s%s\n", sweep == 3 ? "the net holds back less while the view turns (more)" : sweep ? "the net asks only for what its measure counts (careful)" : "the net as before", mixed ? ", and what it holds back is shown lightly mixed where that passes" : "");
        // half_step_scenes = steering | strict (default steering, also for any other word but strict; only with half_step_turns = more): steering: in a story scene, and for a second and a half behind it, the net asks what it asks while
        // the player steers (2026-12-29). strict: there it is the first rule alone, as in every version up to 29 December 2026. Testing: DREAM_S1_HALF_SCENES=strict | steering.
        static const bool scenes = [&] {
            const char* e = std::getenv("DREAM_S1_HALF_SCENES");
            const std::string s = e && *e ? e : settings.get("half_step_scenes", "steering");
            if (!(e && *e) && half && s != "steering" && s != "strict") std::fprintf(stderr, "shenmue1: half_step_scenes is neither steering nor strict: steering is used\n");
            if (half && net && sweep == 3) std::fprintf(stderr, "shenmue1: half steps: %s\n", s == "strict" ? "in story scenes the net's first rule alone (strict)" : "the same in story scenes (steering)");
            return s != "strict";
        }();
        // half_step_check = off | strict | limit (default off since 30 December 2026, also for any other word): off: the net holds no in-between picture back (HostControls::extra_net_let); one that came out wrong and
        // a cut stay away all the same. strict: its rules as in every version up to 30 December 2026. limit (only with half_step_turns = more, not in the settings menu): it holds a picture back only where the public limit itself
        // would be passed by it, in play and in scenes alike. off and on count at once, so the settings menu needs no new start; limit is read at the start. Testing: DREAM_S1_NET_CHECK=off | strict | limit.
        const std::string check = [&] {
            static const char* const e = std::getenv("DREAM_S1_NET_CHECK");
            return e && *e ? std::string(e) : settings.get("half_step_check", "off");
        }();
        const bool checks = check == "strict" || check == "limit";
        static const bool limit = [&] {
            if (half && net && !checks && check != "off") std::fprintf(stderr, "shenmue1: half_step_check: a word it does not know: off is used\n");
            if (half && net && sweep == 3 && check == "limit") std::fprintf(stderr, "shenmue1: half steps: the net goes by the public limit itself (limit)\n");
            return check == "limit";
        }();
        dream::host::host_controls().extra_net_let = half && net && !checks;
        const bool in_scene = scenes && sweep == 3 && g_sys && story_scene(g_sys->memory);
        g_scene_vblanks += in_scene;
        dream::host::host_controls().extra_net_sweep = sweep ? sweep + (in_scene ? 4 : 0) + (sweep == 3 && limit ? 8 : 0) : mixed ? 2 : 0;
        dream::host::host_controls().extra_net_mix = mixed;
    }
    // ost_volume(): the custom songs' level only, fixed.
    s1music::set_options(settings.get("ost_songs", "on") != "off",
                         settings.get("ost_follow_fades", "on") != "off", ost_volume(false), ost_volume(true));
    g_sys = &sys;
    pad_lines(settings, frame == 1);
    if (frame == 1) debug_keys(sys.memory, settings);
    arcade_sticks(sys.memory, settings);
    card_again(sys.memory);
    fast_card(sys.memory, settings);
    robot(sys.memory);
    s1disc::tick(sys);
    // The game's step count for replays across frame rates (DREAM_REPLAY_BY_GAME_STEP, testing):
    // one per game frame at 30, one per game frame that starts a two-vblank period at 60, the same
    // steps the held tasks take. The clock is steps * 4096 + vblanks since the last step (at most
    // 4095), so presses while the game takes no steps (loading, logos) keep their spacing.
    // Tools: scratchpad rec2step.py turns a recording into one.
    {
        static std::uint64_t steps = 0, since = 0;
        static std::uint32_t gf_last = 0xFFFFFFFFu;
        static unsigned long long period_last = ~0ull;
        const std::uint32_t gf = sys.memory.read32(0x8C20DF48u);
        if (gf != gf_last) {
            gf_last = gf;
            const unsigned long long period = static_cast<unsigned long long>(frame) / 2;
            if (!g_fps60_on || period != period_last) { ++steps; since = 0; }
            period_last = period;
        }
        ++since;
        static const bool set = [] {
            dream::host::host_controls().replay_clock = [] { return steps * 4096 + (since < 4095 ? since : 4095); };
            return true;
        }();
        (void)set;
    }
    // The program image is in memory from the start; checked again every second in case the game
    // ever reloads it.
    if (frame == 1 || frame % 60 == 0) {
        static bool logged = false;
        const int n = reword_card_warnings(sys);
        if (n && !logged) {
            std::fprintf(stderr, "shenmue1: %d memory card messages reworded\n", n);
            logged = true;
        }
    }
    quit_after_resume_save(sys, settings);
    // The player's own soft reset (A+B+X+Y+Start held): the same fresh start as NO above.
    {
        static unsigned held = 0;
        constexpr std::uint16_t kReset = 0x04 | 0x02 | 0x400 | 0x200 | 0x08;
        const std::uint16_t down = static_cast<std::uint16_t>(~dream::host::held_buttons().pad);
        held = (down & kReset) == kReset && !dream::host::held_buttons().frames ? held + 1 : 0;
        if (held == 3)
            restart_game("soft reset (A+B+X+Y+Start)");
    }
    // Frame pacing study (testing only, 2026-12-22): the main loop waits at 0x0c0efec8 until the
    // vblank count at 0x0c20df4c reaches the last frame's count (0x0c219028) + the interval at
    // 0x0c20df3c - 1. DREAM_S1_FPS60=1 logs the interval when it changes and forces 2 down to 1.
    static const bool fps60 = frame_rate(settings) == 60;
    g_rate60 = fps60;
    static const bool fps60_env = std::getenv("DREAM_S1_FPS60") != nullptr;
    static const bool fpslog = std::getenv("DREAM_S1_FPS_LOG") != nullptr;
    if (fps60 || fpslog) {
        static std::uint32_t last = 0xFFFFFFFFu;
        const std::uint32_t interval = g_pace_ours ? 2u : sys.memory.read32(0x8C20DF3Cu);
        if (fpslog && interval != last) {
            std::fprintf(stderr, "shenmue1: frame %llu: wait interval %u\n",
                         static_cast<unsigned long long>(frame), interval);
            last = interval;
        }
        // DREAM_S1_FPS60=N: from vblank N on (1 = from the start), so a recorded route can reach
        // free roam at the normal rate first.
        static const unsigned long long fps60_from =
            fps60_env ? std::strtoull(std::getenv("DREAM_S1_FPS60"), nullptr, 10) : 1;
        static const bool said = [] {
            std::fprintf(stderr, "shenmue1: %s\n", fps60 ? "60 fps" : "30 fps (frame_rate = 30)");
            return true;
        }();
        (void)said;
        // While the game writes the memory card (kSaveState 0x0a) it runs at its own 30 fps
        // (2026-12-22): at 60 the card's little screen is redrawn twice as often and its writes
        // take every turn the card gets, so the save never gets a block in and the "Do not
        // close the game" box stays up for good (0 block writes, found on a resume load).
        // The save is not over when 0x0a goes: two more steps (0x0c1e2c1a, 0x0c2379d0) still use
        // the card, and at 60 they stalled the same way (2026-12-22, a window on the road resume
        // point: 321 of 328 block writes, the box stayed up), and so did the countdown after them
        // (0xc7 down to 0x78, the closing message; it stopped at 0xc6). So 30 holds from 0x0a
        // until the countdown reaches 0x78 (or the state goes back to 0 or 2).
        static bool saving = false;
        bool& forced = g_pace_forced;
        // DREAM_S1_FPS30_FROM=V (testing, 2026-12-23): from vblank V on, back to the game's own
        // 30 fps, so one replay reaches a moment at 60 and the same game state can then be
        // compared at 30 and at 60 with the same injected input.
        static const unsigned long long fps30_from = [] {
            const char* e = std::getenv("DREAM_S1_FPS30_FROM");
            return e ? std::strtoull(e, nullptr, 10) : 0ull;
        }();
        const bool back30 = fps30_from && frame >= fps30_from;
        if (back30 && forced && interval == 1) {
            sys.memory.write32(0x8C20DF3Cu, 2);
            forced = false;
            std::fprintf(stderr, "shenmue1: frame %llu: back to 30 fps (DREAM_S1_FPS30_FROM)\n",
                         static_cast<unsigned long long>(frame));
        }
        {
            const std::uint32_t st = sys.memory.read32(kSaveState);
            if (st == 0x0au)
                saving = true;
            else if (st == 0x78u || st == 0 || st == 2)
                saving = false;
        }
        if (fps60 && frame >= fps60_from && !saving && !back30 && interval == 2 && !g_new_way && !hold_unconverted_now()) {
            sys.memory.write32(0x8C20DF3Cu, 1);
            forced = true;
        } else if (saving && forced && interval == 1) {
            sys.memory.write32(0x8C20DF3Cu, 2);
            forced = false;
            std::fprintf(stderr, "shenmue1: frame %llu: saving to the memory card, 30 fps until it is done\n",
                         static_cast<unsigned long long>(frame));
        }
        g_fps60_on = fps60 && frame >= fps60_from && !saving && !back30;
        // DREAM_S1_CPU_SPEED=X (testing, 2026-12-23): while 60 fps is on, the emulated CPU gets X
        // times as many cycles per vblank (engine System::cpu_speed_x16); timers, video, audio, the
        // drive and the card keep their real timing. Busy cutscene frames (2,800 polygons in the
        // kitten scene) took two vblanks of CPU at 60: the game was built for 30. Back to 1 at 30
        // and while saving. Default 1.25 (kitten route: 325 two-vblank frames at 1, 4 at 1.25 and at
        // 1.5; at 2 this PC fell behind real time in busy stretches, at 1.25 it paces as at 1).
        // DREAM_S1_CPU_SPEED=1 turns it off.
        static const unsigned cpu_x16 = [] {
            const char* e = std::getenv("DREAM_S1_CPU_SPEED");
            const double x = e ? std::strtod(e, nullptr) : 1.25;
            return x >= 1.0 && x <= 4.0 ? static_cast<unsigned>(x * 16.0 + 0.5) : 16u;
        }();
        // DREAM_S1_CPU_SPEED_FROM=V (testing): the faster CPU only from vblank V, so a replay
        // recorded on an older copy stays in step up to V.
        static const unsigned long long cpu_from = [] {
            const char* e = std::getenv("DREAM_S1_CPU_SPEED_FROM");
            return e ? std::strtoull(e, nullptr, 10) : 0ull;
        }();
        // With every part held and none converted the frames are those of the 30 game: its own speed is enough.
        // (Also before the first held frame, or the game would start a few vblanks early.)
        // DREAM_S1_CPU_SPEED_30=1 (testing): the 30 run at that speed too, to compare a converted part at equal times.
        static const bool cpu_30 = std::getenv("DREAM_S1_CPU_SPEED_30") != nullptr;
        sys.cpu_speed_x16 = frame >= cpu_from && (cpu_30 || (g_fps60_on && (!(g_new_way || hold_unconverted_now()) || any_converted60()))) ? cpu_x16 : 16u;
        // Constants the game adds once per logic frame, halved while 60 fps is on (2026-12-23).
        // Each is a literal in the program image, read at run time, so the port swaps the value;
        // a value other than the two expected ones is left alone.
        //   0x8c11ff7c: street pedestrians' walk step (1/24 a frame, fn_0c11fe58 stores it in the
        //   walker's record at +0x54). Unhalved, every pedestrian walked its route twice as fast
        //   at 60 (same path, half the time; replay of the player's street branched to 30 and 60).
        // (Bits as stored: the game's 1/24 is 0x3d2aaaaa, one below what 1.0f / 24 rounds to.)
        struct HalfConst { std::uint32_t addr, full_bits; };
        static const HalfConst kHalfConst[] = { {0x8C11FF7Cu, 0x3D2AAAAAu} };
        // DREAM_S1_HALF_FROM=V (testing): swap only from vblank V, so a replay branched there
        // compares against the same game state.
        // Off by default since street people are held at 30 (kHeld30 0c11737c): halving their
        // speed as well would make them walk at half the speed of 30.
        static const unsigned long long half_from = [] {
            const char* e = std::getenv("DREAM_S1_HALF_FROM");
            return e ? std::strtoull(e, nullptr, 10) : ~0ull;
        }();
        if (frame >= half_from) for (const HalfConst& h : kHalfConst) {
            float hf;
            std::memcpy(&hf, &h.full_bits, 4);
            const std::uint32_t full = h.full_bits, half = f2u_bits(hf * 0.5f);
            const std::uint32_t now = sys.memory.read32(h.addr);
            const std::uint32_t want = g_fps60_on ? half : full;
            if ((now == full || now == half) && now != want) sys.memory.write32(h.addr, want);
        }
    }
    g_vblank = frame;
    if (frame == 1) dream::host::host_controls().disc_for_state = s1disc::for_state, dream::host::host_controls().card_merge = s1disc::merge_card;
    if (static bool icon = false; !icon) icon = true, window_icon_start(dream::host::host_controls().disc_image(), kShenmueIcon);
    g_vblank_at = sys.sched.now();
    // DREAM_S1_TRACE=FILE (testing, 2026-12-22): the 30 vs 60 fps checker. Each vblank: the game's
    // own frame counter, its clock (hours), Ryo's position and facing, the save state, the dialog
    // text pointer and the sound driver's song ids, so two runs of one recording can be compared
    // at the same moments (tools: scratchpad fpscheck.py).
    if (const char* trace = std::getenv("DREAM_S1_TRACE")) {
        static std::FILE* tf = std::fopen(trace, "w");
        if (tf) {
            auto f32 = [&](std::uint32_t a) {
                const std::uint32_t w = sys.memory.read32(a);
                float v;
                std::memcpy(&v, &w, 4);
                return v;
            };
            std::fprintf(tf, "%llu %u %.4f %.3f %.3f %.3f %.3f %.3f %08x %08x",
                         static_cast<unsigned long long>(frame), sys.memory.read32(0x8C20DF48u),
                         f32(0x8C20D7C4u), f32(0x8C095710u), f32(0x8C095714u), f32(0x8C095718u),
                         f32(0x8C095700u), f32(0x8C095708u), sys.memory.read32(kSaveState),
                         sys.memory.read32(kMessage));
            std::vector<unsigned> ids;
            for (std::uint32_t a = 0xC000; a < 0x10000; a += 4)
                if (sys.memory.read8(0xA0800000u + a) == 0x80 && sys.memory.read8(0xA0800000u + a + 0x0B) == 8)
                    ids.push_back(sys.memory.read8(0xA0800000u + a + 0x0A));
            std::sort(ids.begin(), ids.end());
            std::fprintf(tf, " s");
            for (unsigned id : ids) std::fprintf(tf, ":%02x", id);
            // the game step clock (replay_clock), last, so the checker's columns stay as they were
            const auto& clock = dream::host::host_controls().replay_clock;
            std::fprintf(tf, " c%llx\n", clock ? static_cast<unsigned long long>(clock()) : 0ull);
        }
    }
    // DREAM_S1_PEEK=addr,addr,... (testing, 2026-12-23): each vblank, one line in peek.txt in the
    // working folder with the 32-bit words at those addresses (Ryo's heading, the camera), so 30
    // and 60 runs of one recording can be compared word by word. Off unless set. *P+OFF (hex) follows the pointer at P.
    if (std::getenv("DREAM_S1_PEEK")) {
        static std::FILE* pf = std::fopen("peek.txt", "w");
        if (pf) {
            std::fprintf(pf, "%llu", static_cast<unsigned long long>(frame));
            for (const std::uint32_t w : peek_words(sys.memory)) std::fprintf(pf, " %08x", w);
            std::fputc('\n', pf);
        }
    }
    if (std::FILE* f = frameprobe_file())
        std::fprintf(f, "v %llu %llu %u %llu %08x %08x %u\n", static_cast<unsigned long long>(frame),
                     static_cast<unsigned long long>(sys.sched.now()), sys.memory.read32(0x8C219028u),
                     static_cast<unsigned long long>(sys.memory.device_bursts), sys.ctx.pc, sys.ctx.pr,
                     sys.memory.read32(0x8C20DF48u));  // + where the guest is, and the game counter
    task_probe_vblank();
    if (fpslog && frame % 600 == 0) redraw_report(frame);
    diagnostics(sys, frame);
    aica_watch(sys, frame);
    // DREAM_S1_RAM_DUMP=F1,F2,... (testing, 60 fps study): write the 16 MiB of main RAM to
    // ram-<frame>.bin in the working folder at those vblanks. Off unless set.
    if (static const char* rd = std::getenv("DREAM_S1_RAM_DUMP"); rd) {
        const std::string list = std::string(",") + rd + ",";
        if (list.find("," + std::to_string(frame) + ",") != std::string::npos) {
            const std::string name = "ram-" + std::to_string(frame) + ".bin";
            if (std::FILE* f = std::fopen(name.c_str(), "wb")) {
                for (std::uint32_t a = 0x8C000000u; a < 0x8D000000u; a += 4) {
                    const std::uint32_t w = sys.memory.read32(a);
                    std::fwrite(&w, 4, 1, f);
                }
                std::fclose(f);
            }
        }
    }
}

// Sound diagnostics (testing; finding how the game starts its sequenced music):
// DREAM_S1_AICA_WATCH=LO,HI (hex offsets into sound RAM): each vblank, log the 32-bit words in
// [LO,HI) that changed since the previous vblank. DREAM_S1_AICA_DUMP=F1,F2,...: write the 2 MiB
// of sound RAM to aica-ram-<frame>.bin in the working folder. Off unless set.
void aica_watch(dream::System& sys, std::uint64_t frame) {
    static const char* range = std::getenv("DREAM_S1_AICA_WATCH");
    static const char* dumps = std::getenv("DREAM_S1_AICA_DUMP");
    if (dumps) {
        const std::string list = std::string(",") + dumps + ",";
        if (list.find("," + std::to_string(frame) + ",") != std::string::npos) {
            const std::string name = "aica-ram-" + std::to_string(frame) + ".bin";
            if (std::FILE* f = std::fopen(name.c_str(), "wb")) {
                for (std::uint32_t a = 0xa0800000u; a < 0xa0a00000u; a += 4) {
                    const std::uint32_t w = sys.memory.read32(a);
                    std::fwrite(&w, 4, 1, f);
                }
                std::fclose(f);
                std::fprintf(stderr, "aica-watch: wrote %s\n", name.c_str());
            }
            // The registers too (channels, common, DSP program/coefficients/addresses at +0x3000).
            const std::string rname = "aica-regs-" + std::to_string(frame) + ".bin";
            if (std::FILE* f = std::fopen(rname.c_str(), "wb")) {
                for (std::uint32_t a = 0xa0700000u; a < 0xa0708000u; a += 4) {
                    const std::uint32_t w = sys.memory.read32(a);
                    std::fwrite(&w, 4, 1, f);
                }
                std::fclose(f);
                std::fprintf(stderr, "aica-watch: wrote %s\n", rname.c_str());
            }
        }
    }
    // DREAM_S1_AICA_POKE="F:OFF=VAL,F:OFF+=VAL,F:OFF<FILE,..." (testing): at vblank F write the
    // 32-bit VAL to sound RAM offset OFF (hex), add VAL to the word there (+=), or copy a host file
    // there (<). Lets a hidden run send the sound driver a command or load a sound bank by hand.
    static const char* pokes = std::getenv("DREAM_S1_AICA_POKE");
    if (pokes) {
        std::string list = pokes;
        std::size_t pos = 0;
        while (pos < list.size()) {
            std::size_t end = list.find(',', pos);
            if (end == std::string::npos) end = list.size();
            const std::string item = list.substr(pos, end - pos);
            pos = end + 1;
            unsigned long long f = 0;
            unsigned off = 0;
            char op[3] = {};
            char rest[512] = {};
            if (item.find(":ring=") != std::string::npos) {
                if (std::sscanf(item.c_str(), "%llu:ring=%511s", &f, rest) != 2 || f != frame)
                    continue;
            } else if (std::sscanf(item.c_str(), "%llu:%x%2[=+<]%511s", &f, &off, op, rest) != 4 ||
                       f != frame) {
                continue;
            }
            // OFF "ring": the sound driver's command ring (256 bytes at +0x400; the driver reads
            // from the byte index at +0x44 and clears each word it takes). VAL is given as the
            // driver sees it (e.g. a83f0000) and stored byte-swapped, as the game stores it.
            static unsigned long long ring_frame = ~0ull;
            static std::uint32_t ring_used = 0;
            std::uint32_t a = 0xa0800000u + (off & 0x1ffffcu);
            const bool ring = item.find(":ring=") != std::string::npos;
            if (ring) {
                if (ring_frame != f) { ring_frame = f; ring_used = 0; }
                a = 0xa0800400u + ((sys.memory.read32(0xa0800044u) + 4 * ring_used++) & 0xfcu);
                std::uint32_t v = static_cast<std::uint32_t>(std::strtoul(rest, nullptr, 16));
                v = (v >> 24) | ((v >> 8) & 0xff00u) | ((v << 8) & 0xff0000u) | (v << 24);
                const std::uint32_t was = sys.memory.read32(a);
                sys.memory.write32(a, v);
                std::fprintf(stderr, "aica-poke: frame %llu ring +%06x: %08x -> %08x%s\n", f,
                             a - 0xa0800000u, was, v, was ? " (slot was busy)" : "");
                continue;
            }
            if (op[0] == '<') {
                if (std::FILE* in = std::fopen(rest, "rb")) {
                    std::uint32_t at = a, w = 0, n = 0;
                    while (std::fread(&w, 1, 4, in) > 0 && at < 0xa0a00000u) {
                        sys.memory.write32(at, w);
                        at += 4;
                        w = 0;
                        ++n;
                    }
                    std::fclose(in);
                    std::fprintf(stderr, "aica-poke: frame %llu loaded %s at +%06x (%u bytes)\n",
                                 f, rest, off, n * 4);
                }
            } else {
                const std::uint32_t v = static_cast<std::uint32_t>(std::strtoul(rest + (op[1] == '=' && op[0] == '+' ? 0 : 0), nullptr, 16));
                const std::uint32_t old_v = sys.memory.read32(a);
                const std::uint32_t nv = op[0] == '+' ? old_v + v : v;
                sys.memory.write32(a, nv);
                std::fprintf(stderr, "aica-poke: frame %llu +%06x: %08x -> %08x\n", f, off, old_v, nv);
            }
        }
    }
    if (!range)
        return;
    static std::uint32_t lo = 0, hi = 0;
    static std::vector<std::uint32_t> prev;
    static long long budget = 400000;
    if (prev.empty()) {
        std::sscanf(range, "%x,%x", &lo, &hi);
        lo &= ~3u;
        hi = (hi + 3) & ~3u;
        if (hi <= lo || hi > 0x200000u) { lo = hi = 0; }
        prev.assign((hi - lo) / 4, 0);
    }
    for (std::uint32_t i = 0; i < prev.size() && budget > 0; ++i) {
        const std::uint32_t v = sys.memory.read32(0xa0800000u + lo + i * 4);
        if (v != prev[i]) {
            std::fprintf(stderr, "aica-watch: frame %llu +%06x: %08x -> %08x\n",
                         static_cast<unsigned long long>(frame), lo + i * 4, prev[i], v);
            prev[i] = v;
            --budget;
        }
    }
}

// Diagnostics (DREAM_SM_WATCH=1): log changes of the two save words with the frame;
// DREAM_SM_DUMP=F1,F2,...: write main RAM (16 MiB) to sm-ram-<frame>.bin in the working folder.
void diagnostics(dream::System& sys, std::uint64_t frame) {
    static const bool on = std::getenv("DREAM_SM_WATCH") != nullptr;
    if (!on)
        return;
    static const char* dumps = std::getenv("DREAM_SM_DUMP");
    if (dumps) {
        const std::string list = std::string(",") + dumps + ",";
        if (list.find("," + std::to_string(frame) + ",") != std::string::npos) {
            const std::string name = "sm-ram-" + std::to_string(frame) + ".bin";
            if (std::FILE* f = std::fopen(name.c_str(), "wb")) {
                for (std::uint32_t a = 0x8c000000; a < 0x8d000000; a += 4) {
                    const std::uint32_t w = sys.memory.read32(a);
                    std::fwrite(&w, 4, 1, f);
                }
                std::fclose(f);
                std::fprintf(stderr, "sm-watch: wrote %s\n", name.c_str());
            }
        }
    }
    static const std::uint32_t addrs[] = {kMessage, kSaveState};
    static std::uint32_t prev[2] = {};
    for (int i = 0; i < 2; ++i) {
        const std::uint32_t v = sys.memory.read32(addrs[i]);
        if (v != prev[i]) {
            std::fprintf(stderr, "sm-watch: frame %llu %08x: %08x -> %08x\n",
                         static_cast<unsigned long long>(frame), addrs[i], prev[i], v);
            prev[i] = v;
        }
    }
}

void port_state(dream::StateIo& s);  // at the end of this file
void port_owners(const std::function<void(const std::uint32_t*, std::size_t, const dream::host::DrawOwner&)>& each);  // likewise
float g_wide_view = 1.0f;  // how much wider than 4:3 the picture is (1 = the game's own view)
// hud_layout = fit | 4:3 (28 December 2026; the framework's words edges and center mean the same): on a wide picture the clock and the buttons beside it stand in its corner, or where the 4:3
// picture has them. No line: fit.
bool g_hud_fit = false;
void wide_view(dream::System&, float aspect) {
    g_wide_view = std::max(1.0f, aspect / (4.0f / 3.0f));
    static const char* const test = std::getenv("DREAM_S1_HUD_LAYOUT");  // testing: wins over the settings line
    const std::string h = test ? test : dreamcomp::settings().get("hud_layout", "fit");
    g_hud_fit = g_wide_view > 1.0f && h != "4:3" && h != "center";
    static const char* const scenes = std::getenv("DREAM_S1_CUTSCENES");  // testing: wins over the settings line
    const std::string s = scenes ? scenes : dreamcomp::settings().get("cutscenes", "wide");
    g_scenes = g_wide_view > 1.0f && s == "4:3" ? Scenes::narrow : Scenes::wide;
}
#include "shenmue1_settings_rows.inc"
const dreamcomp::PortInfo kInfo = [] {
    dreamcomp::PortInfo p;
    // The title/menu wait loops run as translated code, not interpreted (dreamcomp interpreter
    // hand-over; engine-changes 2026-12-20). Built in (2026-12-21) so no launcher can forget it:
    // without it the menus ran at ~73 % speed and the sound fell behind. An explicit
    // DREAM_DEVINTERP_HANDOVER (or DREAM_DEVINTERP_NO_HANDOVER=1) still wins.
    if (!std::getenv("DREAM_DEVINTERP_HANDOVER")) {
#ifdef _WIN32
        _putenv_s("DREAM_DEVINTERP_HANDOVER", "0c03a080,0c0efe40");
#else
        setenv("DREAM_DEVINTERP_HANDOVER", "0c03a080,0c0efe40", 0);
#endif
    }
    p.id = "shenmue1";
    p.title = "Shenmue";
    p.product = "Shenmue Recompiled";
    // The VGA-mode notice waits for A from about frame 300 (GD-ROM loading is emulated, so it is
    // the same frame every boot); A at 320..700 was checked to reach the title with its music.
    // the player's wish (2026-12-20): skip it by default (setting `skip_notice = off` shows it).
    p.boot_presses = "a@420";
    p.start_window = false;  // no menu before the game (2026-12-25)
    p.widescreen = wide_view;
    p.max_aspect = 16.0f / 9.0f;
    p.wide_by_default = false;  // only with a line of its own in the settings (aspect = 16:9)
    p.menu_over_game = std::getenv("DREAM_S1_DEBUG_KEYS") != nullptr;   // only with --debug-keys: everything a player needs is in "Recomp Settings" on the game's Options page
    p.menu_on_tab = true;       // Escape is left free: it is to be the B button in the game's own menus
    p.on_vblank = on_vblank;
    p.on_state = port_state;
    p.on_owners = port_owners;
    p.on_frame = on_frame;
    p.keep_last_picture = keep_last_picture;
    p.on_extra_frame = on_extra_frame;
    p.settings_title = "Recomp Settings";  // opened by the button below "Settings" on the Options page (shenmue1_recomp_settings.inc)
    p.settings_tabs = settings_tabs;
    p.settings_pressed = [] { g_menu_sound = kSoundChosen; };  // Save and Apply sound as "Settings" does when it is chosen
    return p;
}();
dreamcomp::RegisterPort g_register(kInfo);

}  // namespace

// ---- VGA notice never shown (2026-12-22) --------------------------------------------------
// With a VGA cable and no save, the start-up display check 0x8c186ddc calls 0x8c1873e8 (loads and
// shows its text about saves made in VGA mode) from 0x8c186e5e, then sets
// bit 0x1000 of the flag word 0x8c2ab1b0; the notice task 0x8c186f08 waits in that state for A,
// which turns 0x1000 into 0x100 (dismiss), then 0x10000, then 0 and the title fades in. Skipping
// the setup call from that one caller and starting the task in the dismiss state (as if A were
// pressed at once) means the text is never loaded or drawn: every presented frame from boot to the
// title checked (docs/PLAN.md). Clearing 0x1000 instead hangs on black; going straight to 0x10000
// still draws the text for ~40 frames. DREAM_S1_VGA_NOTICE=1 shows the original notice (A/B).
namespace {
bool g_vga_notice_skipped = false;
}

// Hang On's own program compares two words here (r0 with r2, flags in r14), at 268 places. Two of them are the edges of the handle bar's rest zone (arcade_stick
// above): more than 148, less than 108, else it is straight on. In the wide way, and only while the stick steers, they are 128 and 127: straight on is the
// handle bar's middle alone. What the d-pad does goes over the same two places and keeps the game's own edges.
DC_HOOK_ENTRY(hang_on_compare) {
    const std::uint32_t back = c.pr & 0x1FFFFFFFu;
    if ((back != 0x0c608c56u && back != 0x0c608c6cu) || g_arcade_stick != ArcadeStick::Wide) return false;
    const auto kind = m.read8(kHangPadKind);
    if (kind != 2 && (kind != 1 || m.read8(kHangPadLast) != 0)) return false;
    c.r[2] = back == 0x0c608c56u ? 128u : 127u;
    g_hang_rest_gone = g_vblank;
    return false;
}
// Once a step the program decides here who steers. Its own rule for a pad with both (0cbc164b = 1): the d-pad's left and right mark the byte at 0cbc164c, and the stick counts again only when it has
// been pushed past half of its way; until then the bar stays where the d-pad left it. (At the program's start the byte is 0, its memory is cleared: the stick steers until the first such press.)
// In the wide way the stick has the handle bar from the first step on, whatever it is doing. The d-pad takes it as ever, and the stick is back as soon as it leaves its rest zone. The original way
// keeps the program's rule. (With arcade_full_speed = off the program is interpreted and this is not called: there the program's rule stays.)
// The second thing here: until the bike is fast enough the program takes the lean away again in every step (0c60c498), and it works it out anew only when the bar moves. So whoever had the stick or
// the d-pad where they wanted it at the start and held it there got no turn at all, however fast the bike was by then, until the stick moved again (29 December 2026; the same on the program
// interpreted). In the wide way the bar counts as moved as long as the bike is that slow, and a little beyond: what is held then takes hold as soon as the bike is fast enough. From when on it leans
// stays the program's own rule. Testing, DREAM_S1_HANG_LEAN=old: without this, for what was recorded in the wide way before.
DC_HOOK_ENTRY(hang_on_steer) {
    if (g_arcade_stick != ArcadeStick::Wide || hang_on_old_rule()) return false;
    g_hang_steer = g_vblank;
    const bool dpad = (m.read16(kHangPadHeld) & 0xC000u) != 0;
    if (m.read8(kHangPadKind) == 1 && !dpad && m.read8(kHangPadStick) != 128) m.write8(kHangPadLast, 0);
    static const bool old_lean = [] { const char* e = std::getenv("DREAM_S1_HANG_LEAN"); return e && !std::strcmp(e, "old"); }();
    if (!old_lean && static_cast<std::int16_t>(m.read8(kHangSpeed) << 8 | m.read8(kHangSpeed + 1)) < 40) m.write8(kHangMoved, 4), m.write8(kHangMoved + 1, 0);  // 1,024: more than the bar's whole way
    return false;
}
// Every sprite of the race comes past here with the address of its picture's entry in r10: lines + 1, words a line, words in all, address (big-endian, ten bytes), and the next
// smaller one of the same pose right behind it. Everything after this goes by r10, the place on the road too. Three copies of the tables lie in the program; the race uses the first.
// (With arcade_full_speed = off the program is interpreted and this is not called.)
DC_HOOK_ENTRY(hang_on_rider) {
    if (!g_hang_on_riders) return false;
    struct Broken {
        std::uint32_t at[3];
        std::uint8_t entries[20];  // the broken one and the next smaller one
    };
    static constexpr Broken kBroken[] = {
        {{0x0C62463Au, 0x0C640E14u, 0x0C64F6B8u}, {0x00, 0x10, 0x00, 0x03, 0x00, 0x2D, 0x00, 0x80, 0x24, 0x50, 0x00, 0x0F, 0x00, 0x03, 0x00, 0x2A, 0x00, 0x80, 0x24, 0x23}},
        {{0x0C624D1Au, 0x0C6414F4u, 0x0C64FD98u}, {0x00, 0x10, 0x00, 0x04, 0x00, 0x3C, 0x00, 0x80, 0x64, 0x90, 0x00, 0x0F, 0x00, 0x03, 0x00, 0x2A, 0x00, 0x80, 0x64, 0x63}}};
    const std::uint32_t at = c.r[10] & 0x1FFFFFFFu;
    for (const Broken& b : kBroken) {
        if (at != b.at[0] && at != b.at[1] && at != b.at[2]) continue;
        for (std::uint32_t i = 0; i < 20; ++i)
            if (m.read8(c.r[10] + i) != b.entries[i]) return false;  // not the file this was found in
        c.r[10] += 10;
        break;
    }
    return false;
}
DC_HOOK_ENTRY(vga_notice_setup) {
    static const bool original = std::getenv("DREAM_S1_VGA_NOTICE") != nullptr;
    if (original || (c.pr & 0x1fffffffu) != 0x0c186e62u)  // only from the display check's VGA path
        return false;
    if (g_half) throw dream::sh4::SideStop{"the VGA notice", 0};
    g_vga_notice_skipped = true;
    std::fprintf(stderr, "shenmue: VGA notice skipped\n");
    return true;
}

namespace { bool task_enter(std::uint32_t fn, dream::sh4::Ctx& c, dream::Memory& m); }  // in the task probe below
DC_HOOK_ENTRY(vga_notice_task) {
    if (!g_vga_notice_skipped || g_half)
        return task_enter(0x0c186f08u, c, m);
    const std::uint32_t w = m.read32(0x8c2ab1b0u);
    if (w & 0x1000u) {
        m.write32(0x8c2ab1b0u, (w & ~0x1000u) | 0x100u);  // as if A were pressed at once
        g_vga_notice_skipped = false;
    }
    return task_enter(0x0c186f08u, c, m);
}

// ---- Title music with a VGA save (2026-12-21) ----------------------------------------------------
// With a save on the card made in VGA mode (display letter 'V' in the save) and a VGA cable (the
// port reports VGA), the start-up display check 0x8c186ddc calls the display-mode switch
// 0x8c186adc(3). That switch ends in a tail call to the system re-init 0x8c0f0270, which holds the
// sound CPU in reset, reloads its driver and banks, and never starts the title music again: the
// title screen went silent ~0.6 s after its music started. Same in the pure interpreter, so it is
// the game's own order of events. Without a save the check does not run and the game stays in the
// VGA mode it booted in. So a switch to VGA (3) while the cable is already VGA is skipped: the
// picture is the same (screenshots of the title, start menu and Ryo's room identical or the same
// scene), and the music plays on as with a blank card. DREAM_S1_VGA_RESWITCH=1 keeps the original
// (A/B). Found with DREAM_AICA_EVENTS, an interpreter return trace and entry logs (docs/PLAN.md).
DC_HOOK_ENTRY(display_mode_switch) {
    static const bool original = std::getenv("DREAM_S1_VGA_RESWITCH") != nullptr;
    const unsigned cable = (m.read16(0xff800030u) >> 8) & 3u;  // PDTRA bits 8-9: 0 = VGA
    if (original || c.r[4] != 3 || cable != 0)
        return false;
    if (g_half) throw dream::sh4::SideStop{"a switch of the display mode", 0};
    std::fprintf(stderr, "shenmue: switch to VGA skipped (already VGA)\n");
    return true;
}

// Real 60 fps (testing, 2026-12-22): the game advances motion time through one stepper at
// 0x0c093274 (time += step, with wrap/clamp; step in fr6, 1.0 per 30 fps frame). At 60 fps each
// step is halved so animations keep their speed.
bool motion_at_60();  // in the task probe below
void note_motion_step();  // in the task probe below
DC_HOOK_ENTRY(motion_step) {
    if (g_half) {
        if (half_now()) c.fr[6] *= 0.5f;
        return false;
    }
    note_motion_step();
    // DREAM_S1_MOTION_CALLERS=V (testing): at vblank V, log each motion step's caller chain (PR,
    // then code addresses found on the guest stack), to find the per-character update.
    if (static const unsigned long long at = [] { const char* e = std::getenv("DREAM_S1_MOTION_CALLERS"); return e ? std::strtoull(e, nullptr, 10) : 0ull; }(); at && g_vblank == at) {
        std::fprintf(stderr, "motion-caller pr %08x r4 %08x stack", c.pr, c.r[4]);
        int n = 0;
        for (std::uint32_t a2 = c.r[15]; a2 < c.r[15] + 0x400 && n < 14; a2 += 4) {
            const std::uint32_t w = m.read32(a2) & 0x1FFFFFFFu;
            if (w >= 0x0c010000u && w < 0x0c200000u && !(w & 1)) { std::fprintf(stderr, " %08x", w); ++n; }
        }
        std::fprintf(stderr, "\n");
    }
    // DREAM_S1_MOTION_HALF_OFF_FROM=V (testing): no halving from vblank V on.
    static const unsigned long long half_off = [] {
        const char* e = std::getenv("DREAM_S1_MOTION_HALF_OFF_FROM");
        return e ? std::strtoull(e, nullptr, 10) : ~0ull;
    }();
    if (g_fps60_on && motion_at_60() && g_vblank < half_off)
        c.fr[6] *= 0.5f;
    return false;
}

// The parts that take their motion step from the game's own speed value 8c20df3c (vblanks a step lasts), 2026-12-24.
// Read by fn_0c10bdc8 when a character is made (its speeds at +220, +224, +228, +276 = 0.5 * value), by fn_0c0f6f40 on every
// step of a cutscene's motions, by the root task 0c0efe40 for its wait and by the scripts' command "system value 2".
// DREAM_S1_PARTS=1 (testing): how often each of the runner's functions takes such steps, printed with the reports.
namespace { void part_note(int what); }  // in the task probe below
DC_HOOK_ENTRY(person_made) { part_note(1); return false; }
DC_HOOK_ENTRY(person_update) { part_note(2); return false; }
DC_HOOK_ENTRY(cutscene_motion) { part_note(3); return false; }
DC_HOOK_EXIT(cutscene_motion) {}
namespace {
void half_camera_view(dream::Memory& m);  // the half step's rules, in shenmue1_half_step.inc
void half_motion_log(const char* what, dream::sh4::Ctx& c, dream::Memory& m);
void half_motion_pose(dream::sh4::Ctx& c, dream::Memory& m);
void half_motion_pose_b(dream::sh4::Ctx& c, dream::Memory& m);
void half_blend_weight(dream::sh4::Ctx& c);
void half_motion_layer2(dream::sh4::Ctx& c, dream::Memory& m);
bool half_joint(dream::sh4::Ctx& c, dream::Memory& m, bool place);
void half_bone_weight(dream::sh4::Ctx& c, dream::Memory& m);
void half_camera_filter(dream::sh4::Ctx& c, dream::Memory& m);
void half_path_begin(dream::sh4::Ctx& c, dream::Memory& m);
void half_path_end(dream::Memory& m);
void half_walk_mix(dream::sh4::Ctx& c, dream::Memory& m);
bool half_camera_path(dream::Memory& m);
void half_camera_rule();
void half_camera_middle(dream::sh4::Ctx& c, dream::Memory& m);
bool half_object_pose(dream::sh4::Ctx& c, dream::Memory& m);
void half_change_blend(dream::sh4::Ctx& c, dream::Memory& m);
void half_scene_begin(dream::sh4::Ctx& c, dream::Memory& m);
void half_scene_end(dream::Memory& m);
void hang_done(dream::Memory& m);         // the physics of what hangs on a person has ended (src/shenmue1_half_step.inc)
extern std::uint32_t g_hang_open;         // the person it is worked out for
bool hide_asked(std::uint32_t fn, dream::sh4::Ctx& c);  // does a wall hide this piece of scenery: the question
void hide_answered(dream::sh4::Ctx& c);   // ... and the answer
void half_trail(dream::Memory& m, std::uint32_t object);  // the trail of a blow
void cloth_half(dream::sh4::Ctx& c, dream::Memory& m);    // a piece of cloth is about to be drawn: the half step puts it half way
void cloth_done(dream::Memory& m);                        // ... and has gone a step on
extern std::uint32_t g_cloth_open;                        // the joint it hangs from
void half_face(dream::sh4::Ctx& c, dream::Memory& m);     // a face goes on to its next expression
void half_face_end(dream::sh4::Ctx& c);
void half_body_push(dream::sh4::Ctx& c);
void half_look_turn(dream::sh4::Ctx& c, dream::Memory& m);
void half_look_follow(dream::sh4::Ctx& c, dream::Memory& m);
void half_look_end(dream::Memory& m);
void half_hand(dream::sh4::Ctx& c, dream::Memory& m);
void half_sky(dream::sh4::Ctx& c, dream::Memory& m);
void half_waves(dream::sh4::Ctx& c, dream::Memory& m);
void half_weather(dream::sh4::Ctx& c, dream::Memory& m);
[[noreturn]] void half_hold(std::uint32_t task, std::uint32_t why, std::uint64_t steps = 30);
}
DC_HOOK_ENTRY(camera_view) { if (half_now()) half_camera_view(m); else if (!g_half) part_note(5); return false; }
DC_HOOK_EXIT(camera_view) {}
DC_HOOK_ENTRY(motion_pose) { half_motion_log("pose", c, m); half_motion_pose(c, m); return false; }
DC_HOOK_ENTRY(motion_pose_b) { half_motion_log("poseb", c, m); half_motion_pose_b(c, m); return false; }
DC_HOOK_ENTRY(blend_weight) { half_motion_log("weight", c, m); if (half_now()) half_blend_weight(c); return false; }
DC_HOOK_ENTRY(motion_layer2) { half_motion_layer2(c, m); return false; }
DC_HOOK_ENTRY(joint_place) { return half_joint(c, m, true); }
DC_HOOK_ENTRY(joint_angles) { return half_joint(c, m, false); }
DC_HOOK_ENTRY(bone_weight) { if (half_now()) half_bone_weight(c, m); return false; }
DC_HOOK_ENTRY(camera_filter) { if (half_now()) half_camera_filter(c, m); return false; }
DC_HOOK_ENTRY(path_step) { if (half_now()) half_path_begin(c, m); return false; }
DC_HOOK_EXIT(path_step) { if (half_now()) half_path_end(m); }
DC_HOOK_ENTRY(walk_mix) { if (half_now()) half_walk_mix(c, m); return false; }
DC_HOOK_ENTRY(camera_path) { return half_now() && half_camera_path(m); }
DC_HOOK_ENTRY(camera_rule_a) { half_camera_rule(); return false; }
DC_HOOK_ENTRY(camera_rule_b) { half_camera_rule(); return false; }
// A wide picture (28 December 2026). The camera hands the library the angle up and down and the shape 4:3; with a wider shape the library widens the view to the sides and moves its own
// two side edges (what it leaves out as off screen) with it. The picture the game draws is then squeezed into its 640 points, and the engine draws it into a target of the wide shape.
// A call whose first instruction is interrupted, with another task taking over, is taken up again from that first instruction: its entry hook then runs a second time for the same call. What a hook changes for the
// wide picture must be changed once, so each of them asks here whether its work is done already.
namespace {
bool twice(bool done, const dream::sh4::Ctx& c, const char* what) {
    if (!done) return false;
    static const bool tell = std::getenv("DREAM_S1_FLAT_LOG") != nullptr;  // testing
    static unsigned told = 0;
    if (tell && told++ < 400) std::fprintf(stderr, "shenmue1: vblank %llu: wide: %s: this call begins a second time (pr %08x r15 %08x)\n", static_cast<unsigned long long>(g_vblank), what, c.pr, c.r[15]);
    return true;
}
}  // namespace
DC_HOOK_ENTRY(view_shape) {
    static const char* const test = std::getenv("DREAM_S1_WIDE_ALL");  // testing: 1 = nothing is left out as off screen; narrow = what the 4:3 view leaves out (known bad)
    if (g_wide_view > 1.0f || scene_file()) scene_note(m, g_half);
    if (!(g_wide_view > 1.0f) || twice(c.fr[4] > 1.34f, c, "the view's shape")) return false;  // the game asks for 4:3 and nothing else
    c.fr[4] *= g_wide_view;
    if (!test) return false;
    if (const auto fn = dream::sh4::find_function(0x8C1D4BE0u, &m)) fn(c, m);
    const bool narrow = !std::strcmp(test, "narrow");
    const auto at = [&](std::uint32_t i) { return 0x8C1EF400u + 4 * i; };
    if (!narrow)
        for (std::uint32_t i = 0; i < 16; ++i) m.write32(at(i), 0);
    else
        for (const std::uint32_t side : {0u, 4u}) {  // (cos, 0, sin) of half the view's angle, once to each side
            const float x = std::bit_cast<float>(m.read32(at(side))), z = std::bit_cast<float>(m.read32(at(side + 2)));
            const float a = std::atan2(std::fabs(z), std::fabs(x)), b = std::atan(std::tan(a) / g_wide_view);
            m.write32(at(side), std::bit_cast<std::uint32_t>(std::copysign(std::cos(b), x))), m.write32(at(side + 2), std::bit_cast<std::uint32_t>(std::copysign(std::sin(b), z)));
        }
    return true;
}
// The game has a test of its own for what stands in view (0x0C093F3C to 0x0C094162: people, things, walls), apart from the library's. This function hands it its numbers once a picture:
// fr4, fr5, fr6 = how far, fr7 = the view's half width at distance 1, fr8 = its half height. What a wall hides is looked up in 193 columns, 96 to a unit of sideways / distance: they reach over 45 degrees
// to each side. Where the wide view reaches farther, each column gets wider. (With the 4:3 view nothing is changed.)
DC_HOOK_ENTRY(view_test) {
    if (g_wide_view > 1.0f && twice(c.fr[7] > 1.34f * c.fr[8], c, "what is in view")) return false;
    const float reach = std::min(c.fr[7], 1.0f) * g_wide_view, columns = g_wide_view > 1.0f && reach > 1.0f ? 96.0f / reach : 96.0f;
    for (const std::uint32_t at : {0x8C0B526Cu, 0x8C0B5034u})
        if (m.read32(at) != std::bit_cast<std::uint32_t>(columns)) m.write32(at, std::bit_cast<std::uint32_t>(columns));
    if (g_wide_view > 1.0f) c.fr[7] *= g_wide_view;
    return false;
}
// What the game draws flat is worked out in points of its 640 x 480 screen. On a wide picture it is brought together by as much as the view is widened, around the middle: it keeps its shape
// and stands where the 4:3 picture has it. What covers the whole width (a fade) stays as it is and covers the wide picture. After the function the sheet is as the game left it.
namespace {
struct FlatKept { std::uint32_t at = 0, sp = 0; std::array<std::uint32_t, 4> x{}, now{}; };  // a sheet, the stack its call was made on, its corners as the game left them and as they were written
std::array<FlatKept, 16> g_flat_kept;  // the calls that are going on: one for each task that is drawing a flat piece
std::array<FlatKept, 20> g_sky_kept;
bool flat_there(const FlatKept& k, dream::Memory& m) {  // is the sheet still as it was written?
    for (std::uint32_t i = 0; i < 4; ++i)
        if (m.read32(k.at + 4 + 8 * i) != k.now[i]) return false;
    return true;
}
void flat_back(FlatKept& k, dream::Memory& m) {
    if (k.at && flat_there(k, m))
        for (std::uint32_t i = 0; i < 4; ++i) m.write32(k.at + 4 + 8 * i, k.x[i]);
    k.at = 0;
}
// Brings a sheet's corners together around the middle of the screen.
bool flat_narrow(FlatKept& k, dream::Memory& m, std::uint32_t at, bool all) {
    std::array<float, 4> x{};
    k.at = 0;
    for (std::uint32_t i = 0; i < 4; ++i) k.x[i] = m.read32(at + 4 + 8 * i), x[i] = std::bit_cast<float>(k.x[i]);
    const auto [lo, hi] = std::minmax_element(x.begin(), x.end());
    if (!all && *lo <= 0.5f && *hi >= 639.5f) return false;
    for (std::uint32_t i = 0; i < 4; ++i) m.write32(at + 4 + 8 * i, k.now[i] = std::bit_cast<std::uint32_t>(320.0f + (x[i] - 320.0f) / g_wide_view));
    k.at = at;
    return true;
}
// hud_layout = fit: the side of the screen a flat piece belongs to, by who draws it: the return address, and for the small pictures, lines of words and frames of fn_0c18136c, fn_0c18120c, fn_0c1812a8,
// fn_0c181728 and fn_0c18168c the one who asked for them (all five have put their own return address away at +88).
//   right (1): the clock (0c0ad932 on), the row of buttons beside it (0c12efdc, 0c12f00c), and one button that a task of its own draws (it returns to the task runner): only from 360 across and down;
//   left (-1): the row's sign PRACTICE; a choice ("Play / Don't Play", fn_0c17d60c); the screen for paying (0c0fc8e4 on: the price, the sum below it, the money); and the boxes that slide in from the left
//   (0c0e3de2 on: the things carried, a price or a thing won; 0c0e83b4 on: a list of up to nine lines). Each of them starts beyond the left edge and comes to rest 16 to 32 points from it.
// Numbers (fn_0c1815a4) and lines of words handed on by a call that does not come back (they return to 0c13a62c) go with the left box they lie on. All else stays: subtitles, text boxes, help, notebook, watch.
int flat_side(std::uint32_t from, float x, float y, bool& joins) {
    const auto in = [from](std::uint32_t a, std::uint32_t b) { return from >= a && from < b; };
    if (from == 0x0c17fbcau) return 2;  // the soft dark frame that some scenes lay around the picture: four corner pieces
    if (in(0x0c0ad932u, 0x0c0adb00u)) return 1;
    if (from == 0x0c12efdcu || from == 0x0c12f00cu) return x < 320.0f ? -1 : 1;
    if (from == 0x0c097092u) return x >= 360.0f && y >= 360.0f ? 1 : 0;
    if (in(0x0c17d60cu, 0x0c17d850u) || in(0x0c0fc8e4u, 0x0c0fd160u) || in(0x0c0e3de2u, 0x0c0e6200u) || in(0x0c0e83b4u, 0x0c0e893cu)) return -1;
    if (in(0x0c1530e0u, 0x0c1532bcu)) return -1;  // the round sign "Save / Settings" in Ryo's room
    joins = from == 0x0c1815d6u || from == 0x0c13a62cu;
    return 0;
}
void flat_note(const dream::sh4::Ctx& c, dream::Memory& m) {  // after flat_narrow: the corners as they will be drawn
    std::uint32_t from = c.pr & 0x1FFFFFFFu;
    if (from == 0x0c18146cu || from == 0x0c1812a0u || from == 0x0c181340u || from == 0x0c1817b6u || from == 0x0c18170cu) from = m.read32(c.r[15] + 88) & 0x1FFFFFFFu;
    std::array<float, 4> x{}, y{};
    for (std::uint32_t i = 0; i < 4; ++i) x[i] = std::bit_cast<float>(m.read32(c.r[4] + 4 + 8 * i)), y[i] = std::bit_cast<float>(m.read32(c.r[4] + 8 + 8 * i));
    FlatPiece p;
    p.x0 = *std::min_element(x.begin(), x.end()), p.x1 = *std::max_element(x.begin(), x.end()), p.y0 = *std::min_element(y.begin(), y.end()), p.y1 = *std::max_element(y.begin(), y.end());
    p.side = flat_side(from, 320.0f + ((x[0] + x[1] + x[2] + x[3]) / 4.0f - 320.0f) * g_wide_view, (y[0] + y[1] + y[2] + y[3]) / 4.0f, p.joins);
    p.at = g_flat_count;
    if (!g_hud_fit && p.side != 2) p.side = 0, p.joins = false;
    if ((p.side || p.joins) && g_flat_pieces.size() < 2048) g_flat_pieces.push_back(p);
}
void flat_log(const dream::sh4::Ctx& c, dream::Memory& m, char kind) {
    std::FILE* const f = flat_file();
    if (!f) return;
    std::fprintf(f, "%llu %c %08x %08x %.3g", static_cast<unsigned long long>(g_vblank), kind, c.pr & 0x1FFFFFFFu, m.read32(c.r[4]), static_cast<double>(c.fr[4]));
    for (std::uint32_t i = 0; i < 8; ++i) std::fprintf(f, " %.1f", static_cast<double>(std::bit_cast<float>(m.read32(c.r[4] + 4 + 4 * i))));
    const std::uint32_t from = c.pr & 0x1FFFFFFFu;
    if (from == 0x0c18146cu || from == 0x0c1812a0u || from == 0x0c181340u || from == 0x0c1817b6u || from == 0x0c18170cu)
        std::fprintf(f, " #%u @%08x", m.read16(c.r[14] + 28), m.read32(c.r[15] + 88) & 0x1FFFFFFFu);
    std::fputc('\n', f);
}
bool flat_in(dream::sh4::Ctx& c, dream::Memory& m, char kind) {
    FlatKept* k = nullptr;
    for (FlatKept& q : g_flat_kept)
        if (q.at && q.sp == c.r[15]) k = &q;
    if (k && twice(k->at == c.r[4] && flat_there(*k, m), c, "a flat piece")) return false;
    if (k) {  // a call on this stack that never came back
        static unsigned told = 0;
        if (flat_file() && told++ < 40) std::fprintf(stderr, "shenmue1: vblank %llu: wide: a flat piece: the call before never came back (r15 %08x)\n", static_cast<unsigned long long>(g_vblank), c.r[15]);
        flat_back(*k, m);
    }
    flat_log(c, m, kind);
    const std::uint32_t from = c.pr & 0x1FFFFFFFu;
    if (from == 0x0c1b8092u) g_wide_filled = g_vblank;  // the scroll with the list of moves
    if (from == 0x0c1847d6u) g_signs = true, scene_now(g_half) = {false, true};  // a sign or the writing on a white page around the title page's film
    if (from == 0x0c185060u) g_menu_flat = g_vblank;
    if (from == 0x0c1848deu || from == 0x0c185060u) g_signs = scene_now(g_half).signs = false;  // the title page, the start menu
    if (from == 0x0c1848deu) {  // the title page's clouds, the first of its seven sheets: 640 x 480 points of picture in the middle of a sheet of 1024 x 512, black around
        g_wide_clouds = g_vblank;
        return false;  // not brought together here: clouds_fold() does it when the picture is whole, and carries the clouds on to both edges
    }
    if (from == 0x0c185060u && m.read32(c.r[4] + 4) == 0xC3400000u && m.read32(c.r[4] + 8) == 0xC1800000u) {  // the start menu and its file pages (30 December 2026): the sheet behind them is as large as the title page's (-192, -16) and goes the same way
        g_wide_sheet = g_vblank;
        return false;
    }
    if (from >= 0x0c09af40u && from < 0x0c09b354u) {    // the sky: sky_sheets has brought it together
        g_wide_sky = g_vblank;
        return false;
    }
    if (!(g_wide_view > 1.0f)) {
        if (from == 0x0c1503b2u) card_note(c, m);
        return false;
    }
    static unsigned next = 0;
    if (!k) {
        const auto free = std::find_if(g_flat_kept.begin(), g_flat_kept.end(), [](const FlatKept& q) { return !q.at; });
        k = free != g_flat_kept.end() ? &*free : &g_flat_kept[next++ % g_flat_kept.size()];
    }
    k->sp = c.r[15];
    if (flat_narrow(*k, m, c.r[4], kind == 'p') && (g_hud_fit || from == 0x0c17fbcau)) flat_note(c, m);  // wide_page() puts it at its side
    if (from == 0x0c1503b2u) card_note(c, m);  // the corners as they will be drawn
    return false;
}
void flat_out(dream::sh4::Ctx& c, dream::Memory& m) {
    for (FlatKept& k : g_flat_kept)
        if (k.at && k.sp == c.r[15]) flat_back(k, m);
}
}  // namespace
DC_HOOK_ENTRY(sky_sheets) {
    if (g_wide_view > 1.0f)
        for (std::uint32_t i = 0; i < g_sky_kept.size(); ++i)
            if (FlatKept& k = g_sky_kept[i]; !k.at || !flat_there(k, m)) flat_narrow(k, m, 0x8C1F8F70u + 88u * i, true);
    return false;
}
DC_HOOK_EXIT(sky_sheets) {
    for (auto& k : g_sky_kept) flat_back(k, m);
}
DC_HOOK_ENTRY(flat_picture) { return flat_in(c, m, 'p'); }
DC_HOOK_EXIT(flat_picture) { flat_out(c, m); }
DC_HOOK_ENTRY(flat_colour) { return flat_in(c, m, 'c'); }
DC_HOOK_EXIT(flat_colour) { flat_out(c, m); }
DC_HOOK_ENTRY(camera_done) { if ((c.pr & 0x1FFFFFFFu) == 0x0c09ee6au) half_camera_middle(c, m); return false; }
DC_HOOK_ENTRY(object_pose) { return half_object_pose(c, m); }
DC_HOOK_ENTRY(change_blend) { half_motion_log("blend", c, m); half_change_blend(c, m); return false; }
DC_HOOK_ENTRY(look_turn) { if (g_half) half_look_turn(c, m); return false; }
DC_HOOK_EXIT(look_turn) { if (g_half) half_look_end(m); }
// DREAM_S1_LOOK_LOG=FILE (testing): one line for every look at a fixed rate: vblank, N = the game's step, H = half step, W = look-ahead,
// the person's motion record, the caller, wanted turn and nod, turn and nod now, the target and the own head point in the neck's frame, the neck's matrix.
void look_log(dream::sh4::Ctx& c, dream::Memory& m) {
    static FILE* const f = [] { const char* e = std::getenv("DREAM_S1_LOOK_LOG"); return e ? std::fopen(e, "w") : nullptr; }();
    if (!f) return;
    const auto w = [&](std::uint32_t a) { return static_cast<int>(static_cast<std::int16_t>(m.read16(a))); };
    const auto x = [&](std::uint32_t a) { return static_cast<double>(std::bit_cast<float>(m.read32(a))); };
    const std::uint32_t r = m.read32(0x8C2A2BA8u);
    std::fprintf(f, "%llu %c %08x %08x want %d %d now %d %d flags %08x %08x |", g_vblank, !g_half ? 'N' : g_half_whole ? 'W' : 'H', r, c.pr, w(c.r[4]), w(c.r[5]), w(r + 134u), w(r + 144u), m.read32(r), m.read32(r + 4u));
    for (std::uint32_t i = 0; i < 12u; i += 4u) std::fprintf(f, " %.4f", x(c.r[15] + 60u + i));
    std::fprintf(f, " |");
    for (std::uint32_t i = 0; i < 12u; i += 4u) std::fprintf(f, " %.4f", x(c.r[15] + 48u + i));
    std::fprintf(f, " | %08x", c.r[11]);
    if ((c.r[11] & 0x1F000000u) == 0x0C000000u)
        for (std::uint32_t i = 0; i < 64u; i += 4u) std::fprintf(f, " %.4f", x(c.r[11] + i));
    // the callers: words on the stack that stand behind a call
    std::fprintf(f, " | from");
    for (std::uint32_t p = c.r[15] + 72u, n = 0; p < c.r[15] + 72u + 0x600u && n < 9u; p += 4u) {
        const std::uint32_t v = m.read32(p), o = (v & 0x1FFFFFFFu) >= 0x0C010004u && (v & 0x1FFFFFFFu) < 0x0C1F2000u && !(v & 1u) ? m.read16(v - 4u) : 0u;
        if ((o & 0xF0FFu) == 0x400Bu || (o & 0xF000u) == 0xB000u) std::fprintf(f, " %08x", v), ++n;
    }
    std::fprintf(f, " | way %02x%02x%02x motion %d before %d times %.4f %.4f %.4f %.4f counts %d %d %d", m.read8(r + 89u), m.read8(r + 90u), m.read8(r + 91u), w(r + 104u), w(r + 106u),
                 x(r + 236u), x(r + 240u), x(r + 244u), x(r + 248u), w(r + 120u), w(r + 122u), w(r + 124u));
    std::fprintf(f, "\n");
}
DC_HOOK_ENTRY(look_follow) { look_log(c, m); if (g_half) half_look_follow(c, m); return false; }
DC_HOOK_EXIT(look_follow) { if (g_half) half_look_end(m); }
DC_HOOK_ENTRY(scene_curves) { half_scene_begin(c, m); return false; }
DC_HOOK_EXIT(scene_curves) { half_scene_end(m); }
DC_HOOK_ENTRY(hanging_things) { g_hang_open = c.r[5]; return false; }
DC_HOOK_EXIT(hanging_things) { hang_done(m); }
DC_HOOK_ENTRY(behind_wall) { return hide_asked(0x0c0b514cu, c); }
DC_HOOK_EXIT(behind_wall) { hide_answered(c); }
DC_HOOK_ENTRY(behind_wall_b) { return hide_asked(0x0c0b509cu, c); }
DC_HOOK_EXIT(behind_wall_b) { hide_answered(c); }
DC_HOOK_ENTRY(blow_trail) { half_trail(m, c.r[4]); return false; }
DC_HOOK_ENTRY(cloth_joint) { g_cloth_open = c.r[4]; cloth_half(c, m); return false; }
DC_HOOK_EXIT(cloth_joint) { cloth_done(m); }
DC_HOOK_ENTRY(face_step) { if (half_now()) half_face(c, m); return false; }
DC_HOOK_EXIT(face_step) { if (half_now()) half_face_end(c); }
DC_HOOK_ENTRY(body_push) { half_body_push(c); return false; }
DC_HOOK_ENTRY(hand_step) { if (half_now()) half_hand(c, m); return false; }
DC_HOOK_ENTRY(sky_layer) { if (half_now()) half_sky(c, m); return false; }
DC_HOOK_ENTRY(wave_step) { if (half_now()) half_waves(c, m); return false; }
DC_HOOK_ENTRY(weather_draw) { if (half_now()) half_weather(c, m); return false; }
// ---- The memory card --------------------------------------------------------------------------------------------------------------------
// The game hands its card library a request in several steps: the operation, then what it needs, then the names of the file. The library's
// thread goes on from an interrupt, at the end of the controllers' transfer once a vblank, and starts as soon as it sees the operation. When
// that interrupt came between the steps it looked for a file with no name, or half of one, found none and gave up: the player's save of 2026-12-24
// 06:22 after the arcade games. The library's turns are left out while a request is being handed over; they come again at the next vblank.
// One interrupt can bring several: each arcade game ends with a restart of the whole system, which enters the handler once more (four then).
// Testing: DREAM_S1_CARD_RACE=1 leaves it as in the original.
namespace {
constexpr std::uint64_t kCardHandingMost = 3'333'333;  // a vblank in SH-4 cycles; a request takes some hundred
int g_card_handing = 0;                 // functions that hand over a request, running right now
std::uint64_t g_card_handing_since = 0; // the clock when the first of them began
bool g_card_failed = false;             // loading, saving or reading blocks went wrong (the game's note of the card says "error", -6)
bool g_card_refused = false;            // the library did not take a save (the note was left at "busy", -2)
bool g_card_note_seen = false;          // the game has noticed that the slot is empty
// The end of a request is not seen when a task switch in an interrupt threw its calls away (see ResumeObserver in the engine's sh4/abi.h): one
// that has been open for longer than it can take is over.
bool card_handing(const dream::sh4::Ctx& c) {
    if (g_card_handing > 0 && c.cycles - g_card_handing_since > kCardHandingMost) g_card_handing = 0;
    return g_card_handing > 0;
}
// Testing, DREAM_S1_CARD_LOG=FILE: one line for each request: vblank, operation, cycles since that vblank began, since the library's last turn,
// for how long it was being handed over, and until the next turn.
struct CardLog {
    std::FILE* f = nullptr;
    std::uint64_t vblank_at = 0, turn_at = 0, start = 0, end = 0, left_at = 0;
    unsigned long long vblank = 0, seen = 0;
    std::uint32_t op = 0;
    bool open = false;
    CardLog() { if (const char* e = std::getenv("DREAM_S1_CARD_LOG")) f = std::fopen(e, "w"); }
    void begin(const dream::sh4::Ctx& c) {
        if (!f) return;
        if (open) write(0);
        vblank = g_vblank; vblank_at = g_vblank_at; start = c.cycles; end = 0; op = 0; open = true;
    }
    void finish(const dream::sh4::Ctx& c, dream::Memory& m) { if (f && open && !end) { end = c.cycles; op = m.read32(0x8C2355C0u); } }
    void write(std::uint64_t next) {
        std::fprintf(f, "%llu op %u at %lld after-turn %lld open %lld next-turn %lld\n", vblank, op, static_cast<long long>(start - vblank_at), static_cast<long long>(start - turn_at),
                     end ? static_cast<long long>(end - start) : -1ll, next ? static_cast<long long>(next - start) : -1ll);
        std::fflush(f);
        open = false;
    }
    void step(const dream::sh4::Ctx& c, dream::Memory& m) {
        if (!f) return;
        std::fprintf(f, "S %llu %lld %lld %u %08x\n", g_vblank, static_cast<long long>(c.cycles - g_vblank_at), static_cast<long long>(c.cycles - turn_at), m.read32(0x8C2223D0u),
                     m.read32(0x8C20DF5Cu));
    }
    void turn(const dream::sh4::Ctx& c, bool left_out) {
        if (!f) return;
        if (left_out && !left_at) left_at = c.cycles;
        if (!left_out && left_at) {
            std::fprintf(f, "%llu T next turn %llu cycles after the one left out\n", g_vblank, static_cast<unsigned long long>(c.cycles - left_at));
            left_at = 0;
        }
        if (open) write(c.cycles);
        turn_at = c.cycles;
    }
};
CardLog& card_log() { static CardLog l; return l; }
// Testing, DREAM_S1_CARD_FORCE=1: that interrupt comes inside every request, at another place each time. =V0:V1:CYCLES: inside the requests of
// vblanks V0 to V1, that many cycles after their beginning.
void card_force(dream::sh4::Ctx& c) {
    static unsigned long long v0 = 60, v1 = ~0ull, at = 0;
    static const bool on = [] {
        const char* e = std::getenv("DREAM_S1_CARD_FORCE");
        return e && (std::sscanf(e, "%llu:%llu:%llu", &v0, &v1, &at) == 3 || (*e == '1' && !e[1] && (v0 = 60, true)));
    }();
    static unsigned n = 0;
    if (!on || !g_sys || g_vblank < v0 || g_vblank > v1) return;
    g_sys->holly.raise(dream::holly::Irq::MapleDma);
    c.next_event = std::min<std::uint64_t>(c.next_event, c.cycles + (at ? at : 10u + 13u * (n++ % 50u)));
}
}
DC_HOOK_ENTRY(card_request) {
    if (g_half) return false;
    if (!card_handing(c)) {
        g_card_handing_since = c.cycles;
        card_log().begin(c);
    }
    ++g_card_handing;
    card_force(c);
    return false;
}
DC_HOOK_EXIT(card_request) {
    if (g_half || g_card_handing <= 0) return;
    if (--g_card_handing == 0) card_log().finish(c, m);
}
DC_HOOK_ENTRY(card_turn) {
    static const bool original = [] { const char* e = std::getenv("DREAM_S1_CARD_RACE"); return e && *e == '1'; }();
    if (g_half) return false;
    const bool handing = card_handing(c);
    card_log().turn(c, handing && !original);
    if (!handing) return false;
    std::fprintf(stderr, "shenmue1: memory card: vblank %llu: the card library's turn came while a request was being handed over%s (cycle %llu, at %08x, from %08x, operation %u, name begun %d)\n",
                 g_vblank, original ? "" : ": left out", static_cast<unsigned long long>(c.cycles), c.spc, c.pr, m.read32(0x8C2355C0u), m.read8(0x8C2355E4u) != 0);
    return !original;
}
// After any failed operation the game's note of the card (0x0c1f9658) keeps the error, and every further try ends there without asking the
// card, until the card is taken out and put back. Nobody can do that by hand here, so the port does it: the emulated controller says for half
// a second that its slot is empty (the card and its file are not touched), then that a card is in it; the game looks at the card afresh and
// "Retrying" is a real try. When: only in an open save window, and only when that note says "error" (-6: loading, saving or reading blocks went
// wrong) or a save was not taken at all (-2 left standing). Never for the game's normal answers: no card (-1), not formatted (-3), no file (-4),
// card full (-5); it gives those before it sends the library anything. Only while the library is idle, so never inside a block that is being
// read or written; and at most five times in one save window. Meanwhile the game's window stays as it is (it says that it tries again): the note says
// busy (-2) until the card has come, so that a quick press waits instead of ending in "no memory card". A card that is back after one or two
// vblanks is not always noticed by the library (seen 2026-12-24), hence the half second; when it has not come after five seconds it goes out
// once more. Testing: DREAM_S1_CARD_AGAIN=0 leaves it out.
//
// "Retrying" itself has a hole: it checks the card and then saves what is in its buffer, but the state of the game goes into that buffer only
// in the step before the first try. When it was the check before that step that failed, the buffer still holds the file as it was loaded: the
// game wrote that again and said that it was saved (seen 2026-12-24 in the replay of the player's session: the card held the old state).
// In that case the game's own functions that gather it are called right before that buffer is saved (save_gather), as its step before the first
// try does. Testing: DREAM_S1_CARD_AGAIN=1 leaves the hole.
namespace {
bool g_save_gathered = false;  // the present save window has put the state of the game into the buffer
// What the save window's step before the first try does (0x0c150cd6; for a resume point at the end of a part of the story 0x0c150d70): the same
// functions with the same values. Kinds of save (0x0c2223d0): 8 marks a resume point as used and 9 makes a new file: nothing to gather there.
void save_gather(dream::sh4::Ctx& c, dream::Memory& m) {
    static const bool off = [] { const char* e = std::getenv("DREAM_S1_CARD_AGAIN"); return e && *e == '1'; }();
    const std::uint32_t kind = m.read32(0x8C2223D0u), window = m.read32(0x8C2223D4u), buffer = m.read32(0x8C28F5DCu);
    if (off || g_save_gathered || !kind || kind == 8 || kind == 9 || (window >> 24) != 0x0Cu || buffer != c.r[4]) return;
    const dream::sh4::Ctx entry = c;
    const auto call = [&](std::uint32_t fn, std::uint32_t r4, std::uint32_t r5 = 0, std::uint32_t r6 = 0) {
        c.r[4] = r4, c.r[5] = r5, c.r[6] = r6;
        dream::sh4::call_indirect(c, m, fn);
    };
    const std::uint32_t slot = m.read32(window + 1512);
    if (kind == 7) {
        call(0x8C09DF7Eu, buffer + 26624);
    } else {
        call(0x8C09D24Au, buffer);
        call(0x8C09C8C4u, buffer + 1664 + 128 + 64 * slot, buffer + 2048 + 6144 * slot, m.read32(window + 1560));
        call(0x8C09D06Eu, slot);
    }
    const std::uint64_t cycles = c.cycles, next_event = c.next_event;
    c = entry;
    c.cycles = cycles;
    c.next_event = next_event;
    g_save_gathered = true;
    std::fprintf(stderr, "shenmue1: memory card: vblank %llu: the first try had not come to the state of the game: it is put into the save now (kind %u)\n", g_vblank, kind);
}
constexpr int kCardUses = 5;
int g_card_uses = 0;        // times the card was taken out in the present save window
bool g_card_came = false;   // the library has taken up a card since it was put back
unsigned long long g_card_out_since = 0, g_card_in_since = 0;  // the vblank at which it was taken out, put back (card_again)
// Another card lies in the slot than a moment ago (shenmue1_other_disc.inc): taken out and put back, so that the game looks at it afresh; card_again() does the rest.
void s1card_look_again() {
    const auto& hc = dream::host::host_controls();
    if (!hc.set_expansion_out || g_card_out_since) return;
    g_card_note_seen = false, g_card_out_since = g_vblank;
    hc.set_expansion_out(0, 0, true);
}
void card_again(dream::Memory& m) {
    const bool window = m.read32(0x8C2223D0u) != 0;  // a save window is open
    if (!window) g_save_gathered = false;
    static const bool off = [] { const char* e = std::getenv("DREAM_S1_CARD_AGAIN"); return e && *e == '0'; }();
    unsigned long long &out_since = g_card_out_since, &in_since = g_card_in_since;
    constexpr std::uint32_t kNote = 0x8C1F9658u;
    const auto& hc = dream::host::host_controls();
    if (off || !hc.set_expansion_out) { g_card_failed = g_card_refused = false; return; }
    if (out_since || in_since)  // no "no memory card" meanwhile
        if (static_cast<std::int32_t>(m.read32(kNote)) == -1) {
            m.write32(kNote, 0xFFFFFFFEu);
            g_card_note_seen = true;
        }
    if (out_since) {
        const unsigned long long out = g_vblank - out_since;
        if (out < 30 || (!g_card_note_seen && out < 120)) return;
        hc.set_expansion_out(0, 0, false);
        out_since = 0;
        in_since = g_vblank;
        g_card_came = g_card_failed = g_card_refused = false;
        return;
    }
    if (g_card_came) in_since = 0;
    if (!window && !in_since) g_card_uses = 0;
    const bool slow = in_since && g_vblank - in_since > 300 && (m.read32(0x8C233B24u) & 1u) == 0;  // the library sees no card in the slot
    const std::int32_t note = static_cast<std::int32_t>(m.read32(kNote));
    const bool failed = window && ((g_card_failed && note == -6) || (g_card_refused && note == -2));
    if ((!failed && !slow) || m.read32(0x8C2355BCu) != 0) return;  // busy: wait for the operation's end
    g_card_failed = g_card_refused = false;
    in_since = 0;
    if (g_card_uses >= kCardUses) return;
    ++g_card_uses;
    g_card_note_seen = false;
    out_since = g_vblank;
    hc.set_expansion_out(0, 0, true);
    std::fprintf(stderr, "shenmue1: memory card: vblank %llu: %s: the game is made to look at the card afresh (%d of %d)\n",
                 g_vblank, slow ? "the card was not noticed" : "an operation failed", g_card_uses, kCardUses);
}
// fast_card = on | off in settings.ini, on without a line. its note about loading the resume file and the saving messages stand for 17 seconds as in the
// original, and that is what makes every new start long. The game's card library hands the card one piece of a file per picture and leaves some
// between: a save file is 82 blocks in 328 pieces, about 980 pictures or 16.4 seconds, when saving and also when a resume point is loaded (the
// whole file is written back to mark it as used). While such a write runs under one of the game's messages it is only this pace that is waited
// for, so the program does not hold it to real time (fast_wait.h): the same steps in the same order, the same card, only sooner. It is asked for
// once the message has been on the screen for a second, in full, and it never lasts longer than the longest such write could take. No half steps
// meanwhile (half_not_now). Tests: DREAM_S1_FAST_CARD=on|off.
void fast_card(dream::Memory& m, dreamcomp::Settings& settings) {
    const auto& wait = dream::host::fast_wait();
    if (!wait.set || s1disc::g_reload.step || s1disc::end_hides()) return;
    constexpr unsigned kShown = 60, kLongest = 2400;
    static const bool off = [&] {
        const char* e = std::getenv("DREAM_S1_FAST_CARD");
        return (e ? std::string(e) : settings.get("fast_card", "on")) == "off";
    }();
    if (off) return;
    const bool writing = m.read32(0x8C2223D0u) != 0 &&                              // one of the game's save or load messages is open
                         static_cast<std::int32_t>(m.read32(0x8C1F9658u)) == -2 &&  // the game's note of the card: busy
                         m.read32(0x8C2355BCu) != 0 && m.read32(0x8C2355C0u) == 12u;  // the library is writing a file to the first card
    g_fast_busy = writing ? g_fast_busy + 1 : 0;
    wait.set(g_fast_busy > kShown && g_fast_busy < kLongest);
}
}
// The pages of the disc change and the saves around it (drawn at 0x0c151004, the page's number in r5). DREAM_S1_DISC_PAGES=1 (testing): one line whenever another page comes.
DC_HOOK_ENTRY(disc_page) {
    static const bool say = std::getenv("DREAM_S1_DISC_PAGES") != nullptr;
    static std::uint32_t last = ~0u;
    static unsigned long long seen = 0;
    if (g_half) return false;
    s1disc_page(c.r[5], m.read32(c.r[13] + 1512u));
    if (say && (c.r[5] != last || g_vblank > seen + 30))
        std::fprintf(stderr, "disc pages: vblank %llu: page %u, object %08x, from %08x, disc %u, box %u state %u\n", g_vblank, c.r[5], c.r[4], c.pr, m.read32(0x8C0200E4u), m.read32(0x8C227784u), m.read32(0x8C22778Cu));
    if (say && c.r[5] != last) std::fprintf(stderr, "disc pages:   the file's place %08x, %08x %08x %08x\n", m.read32(c.r[13] + 1512u), m.read32(c.r[13] + 1504u), m.read32(c.r[13] + 1508u), m.read32(c.r[13] + 1560u));
    if (say && c.r[5] != last)
        for (const std::uint32_t at : {c.r[14], c.r[4]})
            for (std::uint32_t i = 0; i < 64; i += 16)
                std::fprintf(stderr, "disc pages:   %08x: %08x %08x %08x %08x\n", at + i, m.read32(at + i), m.read32(at + i + 4), m.read32(at + i + 8), m.read32(at + i + 12));
    last = c.r[5];
    seen = g_vblank;
    return false;
}
// What the game's own card code reports. For every kind of failure the player sees only that it did not work and is tried again.
DC_HOOK_ENTRY(card_result) {
    if (g_half || c.r[4] != 0) return false;  // another slot
    // 11, 12 and 14 (loading, saving, reading blocks) are all the game ever asks for, and any result but 0 is "error" to it (0x0c09c36e).
    if (c.r[5] == 11 || c.r[5] == 12 || c.r[5] == 14) g_card_failed = c.r[6] != 0;
    if (c.r[5] == 1) g_card_failed = g_card_refused = false;  // a card came: the note is new
    if (c.r[6] || c.r[5] <= 2) {
        const char* what = c.r[5] == 1 ? "a card came" : c.r[5] == 2 ? "the card went" : c.r[5] == 11 ? "loading" : c.r[5] == 12 ? "saving" : c.r[5] == 14 ? "reading blocks" : "operation";
        std::fprintf(stderr, "shenmue1: memory card: vblank %llu: %s (operation %u): result %d\n", g_vblank, what, c.r[5], static_cast<std::int32_t>(c.r[6]));
        if (c.r[5] == 1) g_card_came = true;
    }
    return false;
}
DC_HOOK_ENTRY(card_save) {
    // From the steps that put the state of the game, or a new file, into the buffer first (return addresses in 0x0c150920).
    const std::uint32_t from = c.pr & 0x1FFFFFFFu;
    if (!g_half && (from == 0x0C150D26u || from == 0x0C150D80u || from == 0x0C150CD2u || from == 0x0C150E8Au)) g_save_gathered = true;
    if (!g_half && from == 0x0C150D36u) save_gather(c, m);  // "save as it is"
    return false;
}
DC_HOOK_EXIT(card_save) {
    if (!g_half && c.r[0]) std::fprintf(stderr, "shenmue1: memory card: vblank %llu: a save was not begun: %d (the game's note of the card: %d)\n", g_vblank, static_cast<std::int32_t>(c.r[0]), static_cast<std::int32_t>(m.read32(0x8C1F9658u)));
    if (!g_half && static_cast<std::int32_t>(c.r[0]) == -6 && static_cast<std::int32_t>(m.read32(0x8C1F9658u)) == -2) g_card_refused = true;
}
namespace { bool part_skip(std::uint32_t fn, dream::sh4::Ctx& c); void part_done(std::uint32_t fn); }
DC_HOOK_ENTRY(object_motion) { part_note(4); return part_skip(0x0c1834d0u, c); }
DC_HOOK_EXIT(object_motion) { part_done(0x0c1834d0u); }
DC_HOOK_ENTRY(part_0c09e2b2) { return part_skip(0x0c09e2b2u, c); }
DC_HOOK_EXIT(part_0c09e2b2) { part_done(0x0c09e2b2u); }
DC_HOOK_ENTRY(part_0c0a2e98) { return part_skip(0x0c0a2e98u, c); }
DC_HOOK_EXIT(part_0c0a2e98) { part_done(0x0c0a2e98u); }
DC_HOOK_ENTRY(part_0c0a62dc) { return part_skip(0x0c0a62dcu, c); }
DC_HOOK_EXIT(part_0c0a62dc) { part_done(0x0c0a62dcu); }
DC_HOOK_ENTRY(part_0c0ac1cc) { return part_skip(0x0c0ac1ccu, c); }
DC_HOOK_EXIT(part_0c0ac1cc) { part_done(0x0c0ac1ccu); }
DC_HOOK_ENTRY(part_0c0acd76) { return part_skip(0x0c0acd76u, c); }
DC_HOOK_EXIT(part_0c0acd76) { part_done(0x0c0acd76u); }
DC_HOOK_ENTRY(part_0c0ae758) { return part_skip(0x0c0ae758u, c); }
DC_HOOK_EXIT(part_0c0ae758) { part_done(0x0c0ae758u); }
DC_HOOK_ENTRY(part_0c0bbb60) { return part_skip(0x0c0bbb60u, c); }
DC_HOOK_EXIT(part_0c0bbb60) { part_done(0x0c0bbb60u); }
DC_HOOK_ENTRY(part_0c0bf100) { return part_skip(0x0c0bf100u, c); }
DC_HOOK_EXIT(part_0c0bf100) { part_done(0x0c0bf100u); }
DC_HOOK_ENTRY(part_0c0c8fb0) { return part_skip(0x0c0c8fb0u, c); }
DC_HOOK_EXIT(part_0c0c8fb0) { part_done(0x0c0c8fb0u); }
DC_HOOK_ENTRY(part_0c0d9492) { return part_skip(0x0c0d9492u, c); }
DC_HOOK_EXIT(part_0c0d9492) { part_done(0x0c0d9492u); }
DC_HOOK_ENTRY(part_0c0ddefc) { return part_skip(0x0c0ddefcu, c); }
DC_HOOK_EXIT(part_0c0ddefc) { part_done(0x0c0ddefcu); }
DC_HOOK_ENTRY(part_0c0e315e) { return part_skip(0x0c0e315eu, c); }
DC_HOOK_EXIT(part_0c0e315e) { part_done(0x0c0e315eu); }
DC_HOOK_ENTRY(part_0c0ee1ba) { return part_skip(0x0c0ee1bau, c); }
DC_HOOK_EXIT(part_0c0ee1ba) { part_done(0x0c0ee1bau); }
DC_HOOK_ENTRY(part_0c0f1564) { return part_skip(0x0c0f1564u, c); }
DC_HOOK_EXIT(part_0c0f1564) { part_done(0x0c0f1564u); }
DC_HOOK_ENTRY(part_0c0f5348) { return part_skip(0x0c0f5348u, c); }
DC_HOOK_EXIT(part_0c0f5348) { part_done(0x0c0f5348u); }
DC_HOOK_ENTRY(part_0c0f54e8) { return part_skip(0x0c0f54e8u, c); }
DC_HOOK_EXIT(part_0c0f54e8) { part_done(0x0c0f54e8u); }
DC_HOOK_ENTRY(part_0c0feb6a) { return part_skip(0x0c0feb6au, c); }
DC_HOOK_EXIT(part_0c0feb6a) { part_done(0x0c0feb6au); }
DC_HOOK_ENTRY(part_0c0feb6e) { return part_skip(0x0c0feb6eu, c); }
DC_HOOK_EXIT(part_0c0feb6e) { part_done(0x0c0feb6eu); }
DC_HOOK_ENTRY(part_0c0fedf6) { return part_skip(0x0c0fedf6u, c); }
DC_HOOK_EXIT(part_0c0fedf6) { part_done(0x0c0fedf6u); }
DC_HOOK_ENTRY(part_0c0feeea) { return part_skip(0x0c0feeeau, c); }
DC_HOOK_EXIT(part_0c0feeea) { part_done(0x0c0feeeau); }
DC_HOOK_ENTRY(part_0c0ff0f6) { return part_skip(0x0c0ff0f6u, c); }
DC_HOOK_EXIT(part_0c0ff0f6) { part_done(0x0c0ff0f6u); }
DC_HOOK_ENTRY(part_0c1136bc) { return part_skip(0x0c1136bcu, c); }
DC_HOOK_EXIT(part_0c1136bc) { part_done(0x0c1136bcu); }
DC_HOOK_ENTRY(part_0c132588) { return part_skip(0x0c132588u, c); }
DC_HOOK_EXIT(part_0c132588) { part_done(0x0c132588u); }
DC_HOOK_ENTRY(part_0c1454b8) { return part_skip(0x0c1454b8u, c); }
DC_HOOK_EXIT(part_0c1454b8) { part_done(0x0c1454b8u); }
DC_HOOK_ENTRY(part_0c16919c) { return part_skip(0x0c16919cu, c); }
DC_HOOK_EXIT(part_0c16919c) { part_done(0x0c16919cu); }
DC_HOOK_ENTRY(part_0c16a868) { return part_skip(0x0c16a868u, c); }
DC_HOOK_EXIT(part_0c16a868) { part_done(0x0c16a868u); }
DC_HOOK_ENTRY(part_0c16aab0) { return part_skip(0x0c16aab0u, c); }
DC_HOOK_EXIT(part_0c16aab0) { part_done(0x0c16aab0u); }
DC_HOOK_ENTRY(part_0c16c26c) { return part_skip(0x0c16c26cu, c); }
DC_HOOK_EXIT(part_0c16c26c) { part_done(0x0c16c26cu); }
DC_HOOK_ENTRY(part_0c171356) { return part_skip(0x0c171356u, c); }
DC_HOOK_EXIT(part_0c171356) { part_done(0x0c171356u); }
DC_HOOK_ENTRY(part_0c17c8bc) { return part_skip(0x0c17c8bcu, c); }
DC_HOOK_EXIT(part_0c17c8bc) { part_done(0x0c17c8bcu); }
DC_HOOK_ENTRY(part_0c191890) { return part_skip(0x0c191890u, c); }
DC_HOOK_EXIT(part_0c191890) { part_done(0x0c191890u); }
DC_HOOK_ENTRY(part_0c1b496c) { return part_skip(0x0c1b496cu, c); }
DC_HOOK_EXIT(part_0c1b496c) { part_done(0x0c1b496cu); }
DC_HOOK_ENTRY(script_sysvalue) { part_note(8 + static_cast<int>(m.read32(c.r[5]) & 15u)); return false; }

// Real 60 fps from boot (testing): DREAM_S1_FPS60=boot makes the game's own SetFrameRate(30)
// call (0x0c0efdba, interval = 60 / r4) ask for 60, so objects that take their time step from the
// interval when they are made (0.5 * interval) start with half steps.
DC_HOOK_ENTRY(set_frame_rate) {
    static const bool boot = [] {
        const char* e = std::getenv("DREAM_S1_FPS60");
        return e && std::strcmp(e, "boot") == 0;
    }();
    if (boot && !g_half && c.r[4] == 30) {
        std::fprintf(stderr, "shenmue1: frame rate 30 asked for, 60 given (DREAM_S1_FPS60=boot)\n");
        c.r[4] = 60;
    }
    return false;
}

// ---- task probe (generated by gen_taskprobe.py) ----
// Testing only. DREAM_S1_TASK_REPORT=F: for vblanks F..F+59, count each task function's calls,
// the store-queue bursts it sent to the TA (that is, whether it draws) and its time, then print
// the table. DREAM_S1_TASK_SKIP=addr,addr..: while 60 fps is on, those tasks run only on even
// vblanks (30 times a second, as before).
namespace {
struct TaskStat { unsigned long long calls = 0, bursts = 0, motion = 0; double us = 0; };
struct TaskOpen { std::uint32_t fn; std::uint64_t bursts; std::chrono::steady_clock::time_point t; };
std::vector<std::pair<std::uint32_t, TaskStat>> g_task_stats;
std::vector<TaskOpen> g_task_open;
unsigned long long task_report_from() {
    static const unsigned long long f = [] { const char* e = std::getenv("DREAM_S1_TASK_REPORT"); return e ? std::strtoull(e, nullptr, 10) : 0ull; }();
    return f;
}
std::vector<std::uint32_t> task_list(const char* env) {
    std::vector<std::uint32_t> v;
    if (const char* e = std::getenv(env))
        for (const char* q = e; *q;) { char* end = nullptr; const unsigned long x = std::strtoul(q, &end, 16); if (end == q) break; v.push_back(static_cast<std::uint32_t>(x) & 0x1FFFFFFFu); q = *end ? end + 1 : end; }
    return v;
}
// Game tasks that count frames, held at their own 30 steps at 60 fps (2026-12-23, the 30 vs 60
// checker on the road recording: each moved to 60 alone changed what happens or when):
// 0c1372d8 controller task (the kitten scene ran 19 s late; see task_enter for its pressed
// buttons on in-between frames), 0c1828b0 game clock (ran fast),
// 0c153524 area loader (areas opened early), 0c09ec10, 0c17ce5c, 0c1744bc, 0c14f584 event and
// fade timers (songs started early). The other 51 probed tasks run at 60 with half motion steps.
// Five more from the title and the house (2026-12-23, the player's recordings): 0c184c76, 0c1867c0 and
// 0c09e180 at the title (its wait before the intro demo ran twice as fast), 0c0ef41c while an area
// loads, 0c12ecca in the house (at 60 a replay there jumped to address 0). None of the twelve
// takes a motion step: they only decide when things happen, nothing on screen moves at 30.
// 0c1744bc is not held although its song starts 0.18 s early at 60 (2026-12-23): held, every other
// frame of a fade or screen change came out black at 60 fps (the player saw it flicker; measured on
// every frame of the road route's resume load, 38 dark/bright switches, none without it).
// 0c184c76 is not skipped either (2026-12-23): it animates the title's 2D pictures and fades and
// also writes their draw list each call (a list at 8cf00020, its end pointer at 8c058ea0), so
// skipped, every other frame at 60 had no title picture or fade over it and flickered black. It
// runs on every frame; after a call on an in-between frame its own state is put back
// (kHeldWords), so its fades and the wait before the intro demo still step 30 times a second.
// 0c11737c (2026-12-23, owner's choice: street people at 30 for now): one street person's
// update, called once per walker by the street task 0c114ce6. At 60 their waits and decisions ran
// twice as often: they walked at double speed and some turned in circles (the cat in the road).
// Holding the whole street task delayed loads; holding this one keeps Ryo's route and the load
// times of plain 60 (docs/findings/60fps-characters.md).
const std::uint32_t kHeld30[] = {0x0c1372d8u, 0x0c1828b0u, 0x0c153524u, 0x0c09ec10u,
                                 0x0c17ce5cu, 0x0c14f584u,
                                 0x0c1867c0u, 0x0c09e180u, 0x0c0ef41cu, 0x0c12eccau,
                                 0x0c11737cu,
                                 // the people's task (one call per person, ~42 a frame): their animation
                                 // clock (e.g. 8c22182c) stepped 1 a vblank at 60 against 1 every two
                                 // at 30, so faces and gestures in talks ran 2x. Held at 30 for now, as
                                 // for the street people (owner's choice, 2026-12-23).
                                 0x0c0aaa50u,
                                 // the menu repeat task: a held button repeats after 15 of its
                                 // calls, then once a call (countdowns at its state block +4..+20,
                                 // e.g. 8c3c5764). At 60 a held direction scrolled menus twice as
                                 // fast (2026-12-23).
                                 0x0c137464u};
// Held since 2026-12-24, when the redraw below made it possible to hold a task that draws:
// 0c1440ac  the button prompts of cutscenes and QTEs (state block 8c221eb0). It counts the time to press
//           in calls: limit 8c221eb4 (20 for the first QTE, 24 for later ones), count 8c221eb6, too late
//           when the count passes the limit; the prompt's blink too (shown for 8c221ed8 calls, hidden
//           for 8c221edc, 3 and 2 in the first QTE). At 60 both ran twice as fast: 21-22 vblanks to press
//           instead of 42, blink 5 vblanks instead of 10 (measured in the player's session at 59,082).
// 0c12e748  fades around loads, 0c184c76 the title's pictures and fades: until now they ran on every frame
//           and had their counters put back (kHeldWords); a small picture of 0c12e748 dropped out on
//           40 in-between pictures of that session.
// 0c1744bc  fades with a song: its song started 0.18 s early at 60.
const std::uint32_t kHeldDec24[] = {0x0c1440acu, 0x0c12e748u, 0x0c184c76u, 0x0c1744bcu};
// DREAM_S1_AS_BEFORE_UNTIL=V (testing): before vblank V the game's timing at 60 is that of 2026-12-23
// (those tasks not held, the prompts' copy of the buttons left alone), so a replay recorded on such a
// copy stays on its path up to V.
unsigned long long as_before_until() {
    static const unsigned long long v = [] {
        const char* e = std::getenv("DREAM_S1_AS_BEFORE_UNTIL");
        return e ? std::strtoull(e, nullptr, 10) : 0ull;
    }();
    return v;
}
// Tasks that run on every frame at 60 but whose counters step only on the first game frame of each
// two-vblank period: the words a call on an in-between frame changes are put back when it returns
// (found with DREAM_S1_TASK_DIFF: the words each call steps by the same amount).
struct HeldWords { std::uint32_t fn; std::uint32_t from, to; std::uint32_t except = 0; };  // words from..to-1 (but not except)
const HeldWords kHeldWords[] = {
    // its state block: a countdown (8c226e7c), a fade level stepping 4 a call (8c226e80), a count
    // (8c226e90), a float timer (8c226e94), and the words between them
    {0x0c184c76u, 0x8c226e70u, 0x8c226ea0u},
    // the screen-fade task around loads (state block 8c21e1f8): a pulse stepping 3 a call (+0, its
    // direction +2) and the countdown that holds the faded screen before the next fade (+8, with a
    // flag at +a). At 60 both ran twice as fast: the load hold took ~39 vblanks against ~60 at 30.
    // The fade level (+4, step +6) is left out, so a fade that ends on an in-between frame still
    // reaches its full level; its state byte (+e) is not in the range either.
    {0x0c12e748u, 0x8c21e1f8u, 0x8c21e204u, 0x8c21e1fcu},
};
struct HeldSave { std::uint32_t fn; std::uint32_t addr[12], value[12]; };
std::vector<HeldSave> g_held_saves;  // calls on an in-between frame still open, innermost last
const HeldWords* held_words(std::uint32_t fn) {
    if (std::getenv("DREAM_S1_TASK_SKIP"))
        return nullptr;  // testing: the listed tasks are skipped as before
    // DREAM_S1_HELD_WORDS=fn:from:to[:except] (testing, 2026-12-23): one more task whose words from..to-1
    // (at most 12) are put back after its calls on in-between frames, as for kHeldWords.
    static const HeldWords extra = [] {
        HeldWords h{0, 0, 0, 0};
        if (const char* e = std::getenv("DREAM_S1_HELD_WORDS")) {
            char* end = nullptr;
            h.fn = static_cast<std::uint32_t>(std::strtoul(e, &end, 16)) & 0x1FFFFFFFu;
            if (*end == ':') h.from = static_cast<std::uint32_t>(std::strtoul(end + 1, &end, 16));
            if (*end == ':') h.to = static_cast<std::uint32_t>(std::strtoul(end + 1, &end, 16));
            if (*end == ':') h.except = static_cast<std::uint32_t>(std::strtoul(end + 1, &end, 16));
        }
        return h;
    }();
    if (extra.fn && extra.fn == (fn & 0x1FFFFFFFu)) return &extra;
    for (const auto& h : kHeldWords)
        if (h.fn == (fn & 0x1FFFFFFFu)) return &h;
    return nullptr;
}
// DREAM_S1_PAD_ONCE_FROM=V (testing): before vblank V, presses count as in the copies before
// 2026-12-23 10:10 (the pressed words are not hidden on in-between frames, the menu repeat task
// 0c137464 is not held), so replays recorded on those copies stay in step up to V.
unsigned long long pad_once_from() {
    static const unsigned long long v = [] {
        const char* e = std::getenv("DREAM_S1_PAD_ONCE_FROM");
        return e ? std::strtoull(e, nullptr, 10) : 0ull;
    }();
    return v;
}
// DREAM_S1_PAD_COPY=0 (testing): the prompts' copy of the buttons is left alone, as before 2026-12-24.
bool pad_copy_as_before() {
    static const bool old = [] { const char* e = std::getenv("DREAM_S1_PAD_COPY"); return e && std::strcmp(e, "0") == 0; }();
    return old || g_vblank < as_before_until();
}
constexpr std::uint32_t kRunnerReturn = 0x0C097092u;  // the task runner fn_0c097074 calls every task from 0c09708e
bool task_skipped(std::uint32_t fn) {
    static const bool all = [] { const char* e = std::getenv("DREAM_S1_TASK_SKIP"); return e && std::strcmp(e, "all") == 0; }();
    static const std::vector<std::uint32_t> skip = [] {
        if (std::getenv("DREAM_S1_TASK_SKIP"))
            return task_list("DREAM_S1_TASK_SKIP");
        // DREAM_S1_TASK_HOLD_EXTRA=addr,..: testing, held as well as the default ones
        std::vector<std::uint32_t> v(std::begin(kHeld30), std::end(kHeld30));
        v.insert(v.end(), std::begin(kHeldDec24), std::end(kHeldDec24));
        for (std::uint32_t x : task_list("DREAM_S1_TASK_HOLD_EXTRA")) v.push_back(x);
        return v;
    }();
    static const std::vector<std::uint32_t> at60 = task_list("DREAM_S1_TASK_60");
    // DREAM_S1_TASK_HOLD_EXTRA_FROM=V (testing): the extra holds start at vblank V, so a replay
    // branched there compares against the same game state.
    static const std::vector<std::uint32_t> extra = task_list("DREAM_S1_TASK_HOLD_EXTRA");
    static const unsigned long long extra_from = [] {
        const char* e = std::getenv("DREAM_S1_TASK_HOLD_EXTRA_FROM");
        return e ? std::strtoull(e, nullptr, 10) : 0ull;
    }();
    fn &= 0x1FFFFFFFu;
    // DREAM_S1_HOLDS_OFF_FROM=V (testing): nothing is held from vblank V on.
    static const unsigned long long holds_off = [] {
        const char* e = std::getenv("DREAM_S1_HOLDS_OFF_FROM");
        return e ? std::strtoull(e, nullptr, 10) : ~0ull;
    }();
    if (g_vblank >= holds_off) return false;
    if (fn == 0x0c137464u && g_vblank < pad_once_from()) return false;
    if (g_vblank < as_before_until() && std::find(std::begin(kHeldDec24), std::end(kHeldDec24), fn) != std::end(kHeldDec24)) return false;
    // DREAM_S1_HOLD_FROM=fn:V (testing): that held task runs at 60 until vblank V, held from then.
    static const std::pair<std::uint32_t, unsigned long long> hold_from = [] {
        const char* e = std::getenv("DREAM_S1_HOLD_FROM");
        if (!e) return std::pair<std::uint32_t, unsigned long long>{0u, 0ull};
        char* end = nullptr;
        const std::uint32_t f = static_cast<std::uint32_t>(std::strtoul(e, &end, 16)) & 0x1FFFFFFFu;
        return std::pair<std::uint32_t, unsigned long long>{f, *end == ':' ? std::strtoull(end + 1, nullptr, 10) : 0ull};
    }();
    if (fn == hold_from.first && g_vblank < hold_from.second) return false;
    if (g_vblank < extra_from && std::find(extra.begin(), extra.end(), fn) != extra.end()) return false;
    if (all)
        return std::find(at60.begin(), at60.end(), fn) == at60.end();
    return std::find(skip.begin(), skip.end(), fn) != skip.end();
}
// Redraw of held tasks (2026-12-24, for every held task; before that only the clock 0c1828b0 and
// the button icons 0c12ecca had it). A held task often draws too: it appends its 2D polygons to the
// lists the game builds in RAM for each frame (list i ends at the pointer at 8c058e98 + 4 * i).
// Skipped on an in-between frame, its picture was missing on every other frame at 60 and flickered:
// the clock (measured on 3128 in-between frames of a recorded session), the button icons, and
// through 0c14f584 the message window and dimming of the question for saving and leaving, the
// question after saving, and the fade at the end of loading (the whole screen, up to 76 levels).
// So the words each real call appended are kept, and where the same call is skipped on the next
// in-between frame they are appended again, at the same place in the drawing order. The game's own
// state stays exactly as with the task held; running the task and putting its words back instead
// shifted the game's hour by a step, because a call can wait into the next frame.
// Only the last real frame's calls count: a task that comes back later never shows an old picture.
constexpr std::uint32_t kListEnds = 0x8C058E98u;
constexpr std::uint32_t kRedrawMax = 0xC0000u;  // bytes one call may append to one list (the largest list's room;
                                               // a scene task adds up to 190 KB in one call)
struct HeldCall {
    std::uint32_t fn = 0, r4 = 0;      // the task and its argument (a task can run once per person)
    std::uint32_t pr = 0, sp = 0;      // where it returns, and its R15 then
    std::uint32_t frame = 0;           // the game frame it ran in
    std::uint32_t start[5] = {};       // the lists' end pointers when it began
    std::size_t sent0 = 0;             // polygons sent straight to the Tile Accelerator: g_held_sent from here
    std::vector<std::uint32_t> words[5];
    std::vector<std::uint32_t> sent;   // those polygons: per burst its destination and 8 words
    bool open = true, used = false;
};
std::vector<std::uint32_t> g_held_sent;  // every burst sent while a held call is open
bool g_reboot_untap = false;             // the game restarted in this window: no call is open any more
std::vector<HeldCall> g_held_calls;    // real calls of held tasks on the last first-of-period frame
std::uint32_t g_held_calls_frame = 0;  // that game frame
std::uint32_t g_between_frame = 0;     // the in-between frame whose skipped calls are being redrawn
struct RedrawStats { std::uint64_t calls = 0, by_exit = 0, by_return = 0, by_level = 0, lost = 0, words = 0, again = 0, direct = 0; };
RedrawStats g_redraw_stats;
struct RedrawPerTask { std::uint32_t fn = 0; std::uint64_t calls = 0, by_level = 0, lost = 0, words = 0, direct = 0; };
std::vector<RedrawPerTask> g_redraw_tasks;
RedrawPerTask& redraw_task(std::uint32_t fn) {
    for (auto& t : g_redraw_tasks) if (t.fn == fn) return t;
    g_redraw_tasks.push_back({fn});
    return g_redraw_tasks.back();
}
std::uint32_t list_addr(std::uint32_t p) { return (p & 0x1FFFFFFFu) | 0x80000000u; }
bool redraw_off() {
    static const bool off = [] {
        for (const char* n : {"DREAM_S1_REDRAW", "DREAM_S1_CLOCK_REDRAW"})
            if (const char* e = std::getenv(n); e && std::strcmp(e, "0") == 0) return true;
        return false;
    }();
    return off;
}
// The call is over: keep what it appended.
void held_call_finish(HeldCall& h, dream::Memory& m) {
    h.open = false;
    RedrawPerTask& t = redraw_task(h.fn);
    ++t.calls;
    if (m.read32(0x8C20DF48u) != h.frame) {  // it waited into the next frame
        ++g_redraw_stats.lost;
        ++t.lost;
        static_cast<dream::mem::DcMemory&>(m).burst_tap = nullptr;
        return;
    }
    // Polygons it sent straight to the Tile Accelerator (2026-12-24: the people's task did in 535 of
    // 411,192 calls of a recorded session), up to 65536 bursts of 32 bytes (the scene's own drawing
    // task 0c0a0eda sends more than 4096).
    if (g_held_sent.size() > h.sent0 && g_held_sent.size() - h.sent0 <= 9u * 65536u) {
        h.sent.assign(g_held_sent.begin() + static_cast<std::ptrdiff_t>(h.sent0), g_held_sent.end());
        ++g_redraw_stats.direct;
        ++t.direct;
    }
    if (std::none_of(g_held_calls.begin(), g_held_calls.end(), [](const HeldCall& o) { return o.open; }))
        static_cast<dream::mem::DcMemory&>(m).burst_tap = nullptr;
    for (std::uint32_t i = 1; i < 5; ++i) {
        const std::uint32_t s0 = h.start[i] & 0x1FFFFFFFu, e0 = m.read32(kListEnds + 4u * i) & 0x1FFFFFFFu;
        if (!s0 || e0 <= s0 || e0 - s0 > kRedrawMax) continue;
        h.words[i].reserve((e0 - s0) / 4u);
        for (std::uint32_t a = list_addr(s0); a < list_addr(e0); a += 4) h.words[i].push_back(m.read32(a));
        g_redraw_stats.words += h.words[i].size();
        t.words += h.words[i].size();
    }
}
// A held task's real call begins.
void held_call_enter(std::uint32_t fn, dream::sh4::Ctx& c, dream::Memory& m) {
    const std::uint32_t gf = m.read32(0x8C20DF48u);
    if (gf != g_held_calls_frame || g_reboot_untap) {
        g_held_calls.clear();
        g_held_calls_frame = gf;
        g_reboot_untap = false;
        static_cast<dream::mem::DcMemory&>(m).burst_tap = nullptr;
    }
    if (g_held_calls.size() > 1024) return;
    HeldCall h;
    h.fn = fn & 0x1FFFFFFFu; h.r4 = c.r[4]; h.pr = c.pr; h.sp = c.r[15]; h.frame = gf;
    for (std::uint32_t i = 1; i < 5; ++i) h.start[i] = m.read32(kListEnds + 4u * i);
    auto& mem = static_cast<dream::mem::DcMemory&>(m);
    if (!mem.burst_tap) g_held_sent.clear();
    mem.burst_tap = &g_held_sent;
    h.sent0 = g_held_sent.size();
    g_held_calls.push_back(std::move(h));
    ++g_redraw_stats.calls;
}
// Its exit hook ran (no task switch while it was open).
void held_call_exit(std::uint32_t fn, dream::Memory& m) {
    for (std::size_t i = g_held_calls.size(); i-- > 0;)
        if (g_held_calls[i].open && g_held_calls[i].fn == (fn & 0x1FFFFFFFu)) {
            ++g_redraw_stats.by_exit;
            held_call_finish(g_held_calls[i], m);
            return;
        }
}
// Its exit hook will not run (a task switch threw its host frame away): the guest is back at its
// return address with its R15.
void held_call_resumed(dream::sh4::Ctx& c, dream::Memory& m, std::uint32_t pc) {
    if (g_new_way || g_half) return;
    for (std::size_t i = g_held_calls.size(); i-- > 0;)
        if (g_held_calls[i].open && ((g_held_calls[i].pr ^ pc) & 0x1FFFFFFFu) == 0 && g_held_calls[i].sp == c.r[15]) {
            ++g_redraw_stats.by_return;
            held_call_finish(g_held_calls[i], m);
            return;
        }
}
// Another task starts at the same or a higher stack level: the earlier call must be over. In the player's
// recorded session this was the first sign in 100,895 of 3,103,316 calls, all of them the area loader
// 0c153524 (32,071) and the street people 0c11737c (68,823), which never drew a word.
void held_call_level(dream::sh4::Ctx& c, dream::Memory& m) {
    for (std::size_t i = g_held_calls.size(); i-- > 0;)
        if (g_held_calls[i].open && c.r[15] >= g_held_calls[i].sp && c.r[15] - g_held_calls[i].sp < 0x2000u) {
            ++g_redraw_stats.by_level;
            ++redraw_task(g_held_calls[i].fn).by_level;
            held_call_finish(g_held_calls[i], m);
        }
}
// DREAM_S1_REDRAW_DIRECT=0 (testing): polygons sent straight to the Tile Accelerator are not sent again.
bool mem_direct_off() {
    static const bool off = [] { const char* e = std::getenv("DREAM_S1_REDRAW_DIRECT"); return e && std::strcmp(e, "0") == 0; }();
    return off;
}
// The same call is skipped on the in-between frame right after: draw what it drew.
std::size_t held_call_again(std::uint32_t fn, std::uint32_t r4, dream::Memory& m) {
    const std::uint32_t gf = m.read32(0x8C20DF48u);
    if (redraw_off() || gf - g_held_calls_frame > 2u) return 0;
    if (gf != g_between_frame) {
        g_between_frame = gf;
        for (HeldCall& h : g_held_calls) h.used = false;
    }
    for (HeldCall& h : g_held_calls) {
        if (h.used || h.open || h.fn != (fn & 0x1FFFFFFFu) || h.r4 != r4) continue;
        h.used = true;
        std::size_t n = 0;
        for (std::uint32_t i = 1; i < 5; ++i) {
            if (h.words[i].empty()) continue;
            const std::uint32_t end = m.read32(kListEnds + 4u * i);
            // the lists are filled from the same place every frame: never write outside this one
            const std::uint32_t s0 = h.start[i] & 0x1FFFFFFFu, e0 = end & 0x1FFFFFFFu;
            if ((s0 >> 20) != (e0 >> 20)) continue;
            for (std::size_t k = 0; k < h.words[i].size(); ++k)
                m.write32(list_addr(end) + 4u * static_cast<std::uint32_t>(k), h.words[i][k]);
            m.write32(kListEnds + 4u * i, end + 4u * static_cast<std::uint32_t>(h.words[i].size()));
            n += h.words[i].size();
        }
        if (!h.sent.empty() && !mem_direct_off()) {
            auto& mem = static_cast<dream::mem::DcMemory&>(m);
            for (std::size_t k = 0; k + 9 <= h.sent.size(); k += 9)
                if ((h.sent[k] & 0x1F800000u) == 0x10000000u)  // the polygon path, not textures
                    mem.send_burst(h.sent[k], &h.sent[k + 1]);
            n += h.sent.size() / 9 * 8;
        }
        if (n) ++g_redraw_stats.again;
        return n;
    }
    return 0;
}
// Smooth characters at 60 (2026-12-23):
// Ryo, the people and the camera follow tasks held at their 30 fps steps, so they move on every
// other frame. smooth_characters = on (settings.ini, default on; DREAM_S1_SMOOTH_CHARS=0|1 for
// tests) tells the presenter which renders are key frames (the held tasks took their step) and
// which are in-between; it then draws between two key frames their blend (dream::render
// half-rate smoothing), one vblank late. The game's own logic is not touched. Off at 30 fps.
bool g_frame_tick_drawn() { return g_new_way ? g_shown_tick : g_frame_tick; }
void half_rate_hint_for_frame() {
    dr::set_half_rate_hint(g_fps60_on && g_smooth_chars ? (g_frame_tick ? 1 : 2) : 0);
}
std::vector<std::uint32_t> g_task_stack;  // probed tasks open right now, innermost last
// A console restart in this window (host reboot: the NO after the resume save, the reset combo,
// a disc change) leaves the guest in the middle of whatever was running, so the calls still open
// never return. Their saved words must not be written back into the restarted game's memory
// (2026-12-23: after a disc change at 60, a held call's saves landed in the new title's RAM and
// the title stopped taking buttons), and the hidden controller words must not be put back.
std::uint64_t g_reboots = 0;
namespace {
struct RebootReset final : dream::host::Extension {
    const char* name() const override { return "shenmue1-reboot-reset"; }
    void on_reboot(dream::System&) override { forget(); }
    void forget() {
        ++g_reboots;
        g_held_saves.clear();
        g_held_calls.clear();
        g_reboot_untap = true;
        g_task_stack.clear();
        g_task_open.clear();
    }
};
RebootReset g_reboot_reset;
const bool g_observe_returns = [] { dream::sh4::set_resume_observer(held_call_resumed); return true; }();
dream::host::Register g_reboot_reset_reg(g_reboot_reset);
}  // namespace
struct TaskDiff {
    std::uint32_t fn = 0;
    unsigned long long from = 0;
    int want = 0, calls = 0, depth = 0;
    bool done = false;
    std::vector<std::uint32_t> before;
    struct Word { int changed = 0, steady = 0; std::uint32_t last_delta = 0; float last_fdelta = 0; std::uint32_t first = 0, now = 0; bool seen = false; };
    std::vector<Word> words;
};
TaskDiff& task_diff() {
    static TaskDiff d = [] {
        TaskDiff t;
        if (const char* e = std::getenv("DREAM_S1_TASK_DIFF")) {
            unsigned long fn = 0, from = 0, calls = 0;
            if (std::sscanf(e, "%lx,%lu,%lu", &fn, &from, &calls) == 3) {
                t.fn = static_cast<std::uint32_t>(fn); t.from = from; t.want = static_cast<int>(calls);
                t.words.resize(0x400000);
            }
        }
        return t;
    }();
    return d;
}
float as_float(std::uint32_t v) { float f; std::memcpy(&f, &v, 4); return f; }
void task_diff_enter(std::uint32_t fn, dream::Memory& m) {
    TaskDiff& d = task_diff();
    if (!d.fn || d.done || fn != d.fn || g_vblank < d.from) return;
    if (d.depth++ > 0) return;
    d.before.resize(0x400000);
    for (std::uint32_t i = 0; i < 0x400000u; ++i) d.before[i] = m.read32(0x8C000000u + 4u * i);
}
void task_diff_exit(std::uint32_t fn, dream::Memory& m) {
    TaskDiff& d = task_diff();
    if (!d.fn || d.done || fn != d.fn || d.depth == 0) return;
    if (--d.depth > 0) return;
    for (std::uint32_t i = 0; i < 0x400000u; ++i) {
        const std::uint32_t a = d.before[i], b = m.read32(0x8C000000u + 4u * i);
        TaskDiff::Word& w = d.words[i];
        if (!w.seen) { w.seen = true; w.first = a; }
        w.now = b;
        if (a == b) continue;
        const std::uint32_t delta = b - a;
        const float fd = as_float(b) - as_float(a);
        if (w.changed && (delta == w.last_delta || (fd != 0 && std::fabs(fd - w.last_fdelta) <= std::fabs(fd) * 1e-3f))) ++w.steady;
        ++w.changed; w.last_delta = delta; w.last_fdelta = fd;
    }
    if (++d.calls < d.want) return;
    d.done = true;
    std::fprintf(stderr, "task-diff 0c%06x: %d calls from vblank %llu; words changed on most calls by a steady step:\n",
                 d.fn & 0xFFFFFFu, d.calls, d.from);
    int shown = 0;
    for (std::uint32_t i = 0; i < 0x400000u && shown < 400; ++i) {
        const TaskDiff::Word& w = d.words[i];
        if (i >= 0xD800u && i < 0x10000u) continue;  // the game thread's stack (0x8c036000-0x8c040000)
        static const bool any = std::getenv("DREAM_S1_TASK_DIFF_ANY") != nullptr;  // every word changed on a third of the calls
        // DREAM_S1_TASK_DIFF_ALL (testing): every word the calls changed at least once.
        static const bool all_words = std::getenv("DREAM_S1_TASK_DIFF_ALL") != nullptr;
        if (all_words ? w.changed == 0 : any ? w.changed * 3 < d.calls : (w.changed * 10 < d.calls * 6 || w.steady * 10 < w.changed * 8)) continue;
        ++shown;
        std::fprintf(stderr, "task-diff  %08x changed %d steady %d step %08x (int %d, float %g) first %08x now %08x (float %g -> %g)\n",
                     0x8C000000u + 4u * i, w.changed, w.steady, w.last_delta, static_cast<int>(w.last_delta), w.last_fdelta,
                     w.first, w.now, as_float(w.first), as_float(w.now));
    }
    d.before.clear(); d.before.shrink_to_fit(); d.words.clear(); d.words.shrink_to_fit();
}
TaskStat& task_stat(std::uint32_t fn) {
    for (auto& p : g_task_stats) if (p.first == fn) return p.second;
    g_task_stats.push_back({fn, {}});
    return g_task_stats.back().second;
}
// DREAM_S1_NUDGE=task,addr,count,stride,offset,delta (testing): on in-between vblanks at 60, add
// delta to the three floats at addr + i*stride + offset (i < count) when that task starts, and put
// the words back when it ends. A yes/no test of what the drawing reads (0 changes game state).
struct Nudge { std::uint32_t task = 0, addr = 0, count = 0, stride = 0, offset = 0; float delta = 0; bool on = false;
               std::vector<std::uint32_t> saved; };
Nudge& nudge() {
    static Nudge n = [] {
        Nudge t;
        if (const char* e = std::getenv("DREAM_S1_NUDGE")) {
            unsigned long a[5] = {};
            float d = 0;
            if (std::sscanf(e, "%lx,%lx,%lu,%lu,%lu,%f", &a[0], &a[1], &a[2], &a[3], &a[4], &d) == 6) {
                t.task = static_cast<std::uint32_t>(a[0]); t.addr = static_cast<std::uint32_t>(a[1]);
                t.count = static_cast<std::uint32_t>(a[2]); t.stride = static_cast<std::uint32_t>(a[3]);
                t.offset = static_cast<std::uint32_t>(a[4]); t.delta = d;
            }
        }
        return t;
    }();
    return n;
}
void nudge_enter(std::uint32_t fn, dream::Memory& m) {
    Nudge& n = nudge();
    if (!n.task || fn != n.task || n.on || !g_fps60_on || g_frame_tick) return;
    n.saved.clear();
    for (std::uint32_t i = 0; i < n.count; ++i)
        for (std::uint32_t k = 0; k < 3; ++k) {
            const std::uint32_t a = n.addr + i * n.stride + n.offset + 4u * k;
            const std::uint32_t w = m.read32(a);
            n.saved.push_back(w);
            float f; std::memcpy(&f, &w, 4); f += n.delta;
            std::uint32_t w2; std::memcpy(&w2, &f, 4); m.write32(a, w2);
        }
    n.on = true;
}
void nudge_exit(std::uint32_t fn, dream::Memory& m) {
    Nudge& n = nudge();
    if (!n.on || fn != n.task) return;
    std::size_t j = 0;
    for (std::uint32_t i = 0; i < n.count; ++i)
        for (std::uint32_t k = 0; k < 3; ++k)
            m.write32(n.addr + i * n.stride + n.offset + 4u * k, n.saved[j++]);
    n.on = false;
}
// DREAM_S1_TASKLIST=FILE:V0:V1 (testing): once a vblank from V0 to V1, write the game's task list
// (the main loop 0c097074 runs the records from 8c1f4000 through their +12 links, calling +0 with
// the word at +60): "vblank tick record function argument" per task.
void tasklist_probe(dream::Memory& m) {
    static std::FILE* f = nullptr;
    static unsigned long long v0 = 0, v1 = 0, last = ~0ull;
    static bool init = false;
    if (!init) {
        init = true;
        if (const char* e = std::getenv("DREAM_S1_TASKLIST")) {
            std::string spec(e);
            const std::size_t b = spec.rfind(':'), a = b == std::string::npos ? b : spec.rfind(':', b - 1);
            if (a != std::string::npos) {
                v0 = std::strtoull(spec.c_str() + a + 1, nullptr, 10);
                v1 = std::strtoull(spec.c_str() + b + 1, nullptr, 10);
                f = std::fopen(spec.substr(0, a).c_str(), "w");
                std::fprintf(stderr, f ? "tasklist: on\n" : "tasklist: cannot open\n");
            }
        }
    }
    if (!f || g_vblank < v0 || g_vblank > v1 || g_vblank == last) return;
    last = g_vblank;
    std::fprintf(f, "pad %llu %d %04x %04x %04x %04x %04x\n", g_vblank, g_frame_tick ? 1 : 0, m.read16(0x8C21F57Cu),
                 m.read16(0x8C21F57Eu), m.read16(0x8C21F580u), m.read16(0x8C21F582u), m.read16(0x8C21F58Au));
    std::uint32_t rec = 0x8C1F4000u;
    for (int n = 0; n < 256; ++n) {
        const std::uint32_t fn = m.read32(rec), next = m.read32(rec + 12u);
        std::fprintf(f, "%llu %d %08x %08x %08x\n", g_vblank, g_frame_tick ? 1 : 0, rec & 0x1FFFFFFFu,
                     fn & 0x1FFFFFFFu, m.read32(rec + 60u));
        if (!next || (next & 0x1FFFFFFFu) == 0x0C1F4000u || next == rec) break;
        rec = next;
    }
    std::fflush(f);
}
// DREAM_S1_DRAWLOG=FILE:V0:V1 (testing, 2026-12-24): for vblanks V0..V1, one line per game frame:
// "F vblank gameframe tick" and then every probed task that drew: "T task held list0 list1 list2 list4",
// list0 = 32-byte bursts sent straight to the Tile Accelerator, the others = words it added to the
// lists the game builds in RAM (their end pointers: 8c058e98 + 4 * list). Nested tasks are taken out
// of the outer one. "O" = drawn outside every probed task since the last line.
struct DrawMark { std::uint32_t fn; std::uint32_t end[5]; std::uint64_t bursts; long long inner[5]; };
std::vector<DrawMark> g_draw_marks;
struct DrawLog {
    std::FILE* f = nullptr;
    unsigned long long v0 = 0, v1 = 0;
    std::uint32_t frame = 0xFFFFFFFFu;
    std::uint32_t last_end[5] = {};
    std::uint64_t last_bursts = 0;
    bool active() const { return f && g_vblank >= v0 && g_vblank <= v1; }
};
DrawLog& draw_log() {
    static DrawLog d = [] {
        DrawLog t;
        if (const char* e = std::getenv("DREAM_S1_DRAWLOG")) {
            std::string spec(e);
            const std::size_t b = spec.rfind(':'), a = b == std::string::npos ? b : spec.rfind(':', b - 1);
            if (a != std::string::npos) {
                t.v0 = std::strtoull(spec.c_str() + a + 1, nullptr, 10);
                t.v1 = std::strtoull(spec.c_str() + b + 1, nullptr, 10);
                t.f = std::fopen(spec.substr(0, a).c_str(), "w");
            }
            std::fprintf(stderr, t.f ? "drawlog: on\n" : "drawlog: cannot open\n");
        }
        return t;
    }();
    return d;
}
DrawMark draw_mark(std::uint32_t fn, dream::Memory& m) {
    DrawMark k{fn, {}, static_cast<dream::mem::DcMemory&>(m).device_bursts, {}};
    for (std::uint32_t i = 1; i < 5; ++i) k.end[i] = m.read32(kListEnds + 4u * i) & 0x1FFFFFFFu;
    return k;
}
bool task_skipped(std::uint32_t fn);
void draw_log_outside(const DrawMark& now) {  // what was drawn since the last line, outside every task
    DrawLog& d = draw_log();
    long long w[5] = {static_cast<long long>(now.bursts - d.last_bursts)};
    bool any = w[0] != 0;
    for (int i = 1; i < 5; ++i) {
        w[i] = now.end[i] >= d.last_end[i] ? (now.end[i] - d.last_end[i]) / 4 : 0;
        any = any || w[i];
    }
    if (any) std::fprintf(d.f, "O %lld %lld %lld %lld\n", w[0], w[1], w[2], w[4]);
}
bool draw_log_raw() { static const bool on = std::getenv("DREAM_S1_DRAWLOG_RAW") != nullptr; return on; }
void draw_log_enter(std::uint32_t fn, dream::Memory& m, bool skipped) {
    DrawLog& d = draw_log();
    if (!d.active()) { g_draw_marks.clear(); return; }
    const DrawMark k = draw_mark(fn, m);
    if (draw_log_raw()) std::fprintf(d.f, "R %s %08x depth %zu end2 %08x\n", skipped ? "skip " : "enter", fn, g_draw_marks.size(), k.end[2]);
    const std::uint32_t gf = m.read32(0x8C20DF48u);
    if (gf != d.frame) {
        d.frame = gf;
        std::fprintf(d.f, "F %llu %u %d %08x %08x %08x\n", g_vblank, gf, g_frame_tick ? 1 : 0, k.end[1], k.end[2], k.end[4]);
        g_draw_marks.clear();
        d.last_bursts = k.bursts;
        for (int i = 0; i < 5; ++i) d.last_end[i] = k.end[i];
    }
    if (g_draw_marks.empty()) draw_log_outside(k);
    if (skipped) { std::fprintf(d.f, "S %08x\n", fn); if (g_draw_marks.empty()) { d.last_bursts = k.bursts; for (int i = 0; i < 5; ++i) d.last_end[i] = k.end[i]; } return; }
    if (g_draw_marks.size() > 64) g_draw_marks.clear();
    g_draw_marks.push_back(k);
}
void draw_log_exit(std::uint32_t fn, dream::Memory& m) {
    DrawLog& d = draw_log();
    if (!d.active()) return;
    if (draw_log_raw()) std::fprintf(d.f, "R exit  %08x depth %zu end2 %08x\n", fn, g_draw_marks.size(), m.read32(kListEnds + 8u) & 0x1FFFFFFFu);
    for (std::size_t i = g_draw_marks.size(); i-- > 0;) {
        if (g_draw_marks[i].fn != fn) continue;
        const DrawMark now = draw_mark(fn, m), was = g_draw_marks[i];
        g_draw_marks.resize(i);
        long long w[5] = {static_cast<long long>(now.bursts - was.bursts)};
        for (int k = 1; k < 5; ++k) w[k] = (static_cast<long long>(now.end[k]) - was.end[k]) / 4;
        long long own[5]; bool any = false;
        for (int k = 0; k < 5; ++k) { own[k] = w[k] - was.inner[k]; any = any || own[k]; }
        if (any) std::fprintf(d.f, "T %08x %d %lld %lld %lld %lld\n", fn, task_skipped(fn) ? 1 : 0, own[0], own[1], own[2], own[4]);
        if (i) for (int k = 0; k < 5; ++k) g_draw_marks[i - 1].inner[k] += w[k];
        else { d.last_bursts = now.bursts; for (int k = 0; k < 5; ++k) d.last_end[k] = now.end[k]; }
        return;
    }
}
// DREAM_S1_COUNTERS=FILE:V0:V1 (testing, 2026-12-24): the sweep for things that run too fast at 60.
// For the game frames from vblank V0 to V1 the whole main memory is compared from one game frame to
// the next. At the end every word that changed on half or more of the in-between frames is written
// out: how often it changed on tick and on in-between frames, how often by the same step as the time
// before, that step as a whole number and as a float, first and last value. A frame counter that
// steps on both kinds runs twice as fast as at 30.
void counters_probe(dream::Memory& m) {
    static std::FILE* f = nullptr;
    static unsigned long long v0 = 0, v1 = 0;
    static bool init = false;
    if (!init) {
        init = true;
        if (const char* e = std::getenv("DREAM_S1_COUNTERS")) {
            const std::string spec(e);
            const std::size_t b = spec.rfind(':'), a = b == std::string::npos ? b : spec.rfind(':', b - 1);
            if (a != std::string::npos) {
                v0 = std::strtoull(spec.c_str() + a + 1, nullptr, 10);
                v1 = std::strtoull(spec.c_str() + b + 1, nullptr, 10);
                f = std::fopen(spec.substr(0, a).c_str(), "w");
            }
        }
    }
    if (!f || g_vblank < v0) return;
    constexpr std::size_t kWords = 0x400000;
    struct Word { std::uint16_t on_tick = 0, between = 0, steady = 0; std::uint16_t pad = 0; std::uint32_t step = 0; float fstep = 0; std::uint32_t v_first = 0, v_last = 0; };
    static std::vector<std::uint32_t> before, first;
    static std::vector<Word> words;
    static unsigned ticks = 0, betweens = 0;
    const auto* ram = reinterpret_cast<const std::uint32_t*>(static_cast<dream::mem::DcMemory&>(m).ram());
    const auto fl = [](std::uint32_t w) { float x; std::memcpy(&x, &w, 4); return x; };
    if (before.empty()) {
        before.assign(ram, ram + kWords);
        first = before;
        words.assign(kWords, {});
        return;
    }
    (g_frame_tick ? ticks : betweens) += 1;  // the game frame that has just ended
    for (std::size_t page = 0; page < kWords; page += 1024) {
        if (std::memcmp(ram + page, before.data() + page, 4096) == 0) continue;
        for (std::size_t i = page; i < page + 1024; ++i) {
            const std::uint32_t a = before[i], b = ram[i];
            if (a == b) continue;
            Word& w = words[i];
            const float fd = fl(b) - fl(a);
            if ((w.on_tick || w.between) && (b - a == w.step || (fd != 0 && std::fabs(fd - w.fstep) <= std::fabs(fd) * 1e-2f))) ++w.steady;
            ++(g_frame_tick ? w.on_tick : w.between);
            if (!w.v_first) w.v_first = static_cast<std::uint32_t>(g_vblank);
            w.v_last = static_cast<std::uint32_t>(g_vblank);
            w.step = b - a;
            w.fstep = fd;
            before[i] = b;
        }
    }
    if (g_vblank <= v1) return;
    std::fprintf(f, "frames: %u tick, %u in-between\n", ticks, betweens);
    for (std::size_t i = 0; i < kWords; ++i) {
        const Word& w = words[i];
        // DREAM_S1_COUNTERS_TICKS=1: also the words that step steadily on tick frames only (held tasks)
        static const bool ticks_too = std::getenv("DREAM_S1_COUNTERS_TICKS") != nullptr;
        if (ticks_too && !w.between && w.on_tick * 2u >= ticks && w.steady * 10u >= w.on_tick * 6u)
            std::fprintf(f, "%08x tick %u between 0 steady %u vblank %u-%u step %d float %g first %08x now %08x\n",
                         0x0C000000u + 4u * static_cast<std::uint32_t>(i), w.on_tick, w.steady, w.v_first, w.v_last,
                         static_cast<int>(w.step), static_cast<double>(w.fstep), first[i], before[i]);
        // on half of all in-between frames, or on eight or more with a mostly steady step
        if (w.between * 2u < betweens && !(w.between >= 8 && w.steady * 10u >= (w.on_tick + w.between) * 7u)) continue;
        if (!w.between) continue;
        std::fprintf(f, "%08x tick %u between %u steady %u vblank %u-%u step %d float %g first %08x now %08x\n",
                     0x0C000000u + 4u * static_cast<std::uint32_t>(i), w.on_tick, w.between, w.steady,
                     w.v_first, w.v_last, static_cast<int>(w.step), static_cast<double>(w.fstep), first[i], before[i]);
    }
    std::fclose(f);
    f = nullptr;
    std::fprintf(stderr, "shenmue1: counters written at vblank %llu\n", g_vblank);
}
// The controller task 0c1372d8 is held at 30, so the buttons it finds newly pressed stay in memory for
// three game frames at 60: from its call in one period's first frame, through the in-between frame, to its
// next call. Code that reads them every frame saw one press twice: Y opened the menu and closed it again
// at once (2026-12-23). For the whole in-between frame they read as nothing pressed and are put back
// before the next frame starts, so code that reads them before the task's call (the title's Start) still
// sees them once.
// The four ports' blocks are 20 bytes from 8c21f578: +8 the new presses the game reads, +10 the same with
// held buttons repeated (menu cursors; the repeat task 0c137464, also held at 30), +18 the new presses.
// The prompts read a copy (2026-12-24): 0c181a96 copies port A's held (+4), new (+8) and repeated (+10)
// buttons to 8c226a2c, +2 and +4 on every frame, after the choice box 0c17ce5c has run. The choice box is
// held at 30, so what it finds there was copied on the in-between frame, from the hidden words: "Play /
// Don't Play" never saw a press at 60 (seen while playing). The two event words of the copy are hidden and put back
// like the pad's own.
void hide_presses(bool hide, bool show, dream::Memory& m) {
    static bool hidden = false;
    static std::uint16_t words[12], copy_words[2];
    static std::uint64_t reboots = 0;
    static const std::uint32_t kPadOff[3] = {8u, 10u, 18u};
    static const std::uint32_t kPadCopy[2] = {0x8C226A2Eu, 0x8C226A30u};
    if (reboots != g_reboots) { hidden = false; reboots = g_reboots; }
    if (hide && !hidden) {
        for (std::uint32_t port = 0; port < 4; ++port)
            for (std::uint32_t k = 0; k < 3; ++k) {
                const std::uint32_t a = 0x8C21F578u + 20u * port + kPadOff[k];
                words[port * 3 + k] = m.read16(a);
                m.write16(a, 0);
            }
        for (int k = 0; k < 2 && !pad_copy_as_before(); ++k) {
            copy_words[k] = m.read16(kPadCopy[k]);
            m.write16(kPadCopy[k], 0);
        }
        hidden = true;
    } else if (hidden && show) {
        for (std::uint32_t port = 0; port < 4; ++port)
            for (std::uint32_t k = 0; k < 3; ++k) {
                const std::uint32_t a = 0x8C21F578u + 20u * port + kPadOff[k];
                if (m.read16(a) == 0)  // still as left (a reboot clears RAM)
                    m.write16(a, words[port * 3 + k]);
            }
        for (int k = 0; k < 2 && !pad_copy_as_before(); ++k)
            if (m.read16(kPadCopy[k]) == 0) m.write16(kPadCopy[k], copy_words[k]);
        hidden = false;
    }
}
// ---- Every part held until it is converted (2026-12-24, the plan of record for 60) -----------------
// At 60 the game's own code is the 30 game, step for step, until a part is converted to half steps: every
// task of the runner is held but the converted ones (kConverted60), and an in-between frame shows what the
// frame before it drew, each task's polygons at that task's place in the ring, plus what the converted
// tasks draw anew. hold_unconverted = off goes back to the way of 2026-12-23. Differences to holding by list:
// * The pace word 8c20df3c keeps the game's own 2 and reads 1 only while the root task 0c0efe40 waits for
//   the vblank. People and cutscenes take their motion step from it (0.5 * pace, fn_0c10bdc8 when a person
//   is made and fn_0c0f6f40 on every step), so with a 1 there a held task played them at half speed.
// * Whether a frame is a first or an in-between one is settled when that wait is over, by the game's own
//   rule at 30 (its picture is handed over at least two vblanks after the last one's), so the controller is
//   read and the tasks run on the same vblanks as at 30. A frame whose work goes past the next vblank gets no
//   in-between picture.
// * The root task's own calls that are not about the picture run on first frames only (kRootHeld).
// * A task that drew on the first frame and is gone on the in-between one is still drawn there (it was
//   for two vblanks at 30).
// * A task without a hook (code loaded from the disc, e.g. the arcade games) puts the whole game at its own
//   pace while it exists, and is written to the log. A scene that sets the pace 1 itself is left alone.
const std::uint32_t kConverted60[] = {0u};  // none yet
const std::uint32_t kRootHeld[] = {0x0c1372d8u,   // the controller
                                   0x0c0bdb0cu,   // polls a disc job (state 8c204d70)
                                   0x0c141d38u,   // the sound driver's once-a-frame call (0c038b56)
                                   0x0c0efc82u};  // the A+B+X+Y+Start check
#include "shenmue1_hooked_tasks.inc"
constexpr std::uint32_t kPace = 0x8C20DF3Cu, kVblanks = 0x8C20DF4Cu, kLastPass = 0x8C219028u;
constexpr std::uint32_t kRing = 0x8C1F4000u, kRingNow = 0x8C1F3FF8u;
// What one part of an object drew (the people's task 0c0aaa50): a stretch of each list, in words, and of what went straight to the TA.
struct SlotPiece { std::uint32_t fn = 0, part = 0, from[5] = {}, to[5] = {}; std::size_t sent_from = 0, sent_to = 0; };
struct SlotCall {
    std::vector<SlotPiece> pieces;            // by part, in the order they drew
    std::uint32_t slot = 0, fn = 0;           // the task's record in the ring, and its function
    std::uint32_t start[5] = {};              // the lists' end pointers when it began
    std::vector<std::uint32_t> words[5], sent;  // what it added to each list; polygons sent straight to the TA
    bool used = false;                        // drawn again on the in-between frame
};
std::vector<SlotCall> g_slots;   // the calls of held tasks on the last first frame, in ring order
std::size_t g_slots_n = 0;       // how many of them count (the vectors keep their room)
bool g_slot_open = false;        // the last one is running
std::uint64_t g_pass = 0, g_slots_pass = 0;  // game frames, counted here; the one g_slots belongs to
bool g_in_root = false, g_pass_started = true, g_pass_60 = false, g_converted_runs = false;
bool g_frame_converted = false;  // a converted task ran on the current frame
std::uint32_t g_tick_count = 0;  // the game's vblank count of the last first frame
struct NewWayStats { std::uint64_t ticks = 0, between = 0, own_pace = 0, again = 0, words = 0, direct = 0, gone = 0, gone_drew = 0, unhooked = 0, no_time = 0, late = 0, nothing = 0; };
NewWayStats g_nw;
bool hold_unconverted_now() {
    // DREAM_S1_HOLD_ALL_FROM=V (testing): only from vblank V.
    static const unsigned long long from = [] {
        const char* e = std::getenv("DREAM_S1_HOLD_ALL_FROM");
        return e ? std::strtoull(e, nullptr, 10) : 0ull;
    }();
    return g_rate60 && g_hold_unconverted && g_vblank >= from && g_vblank >= as_before_until();
}
bool converted60(std::uint32_t fn) {
    // Testing: more of them, from vblank DREAM_S1_TASK_60_FROM on (until then the run is the 30 game, step for step).
    static const std::vector<std::uint32_t> more = task_list("DREAM_S1_TASK_60");
    static const unsigned long long more_from = [] {
        const char* e = std::getenv("DREAM_S1_TASK_60_FROM");
        return e ? std::strtoull(e, nullptr, 10) : 0ull;
    }();
    fn &= 0x1FFFFFFFu;
    return std::find(std::begin(kConverted60), std::end(kConverted60), fn) != std::end(kConverted60) ||
           (g_vblank >= more_from && std::find(more.begin(), more.end(), fn) != more.end());
}
bool any_converted60() {
    static const bool any = kConverted60[0] != 0u || !task_list("DREAM_S1_TASK_60").empty();
    return any;
}
struct TaskDraw { std::uint32_t fn = 0; std::uint64_t calls = 0, drew = 0, words = 0, bursts = 0; };
std::vector<TaskDraw> g_task_draw;  // DREAM_S1_PARTS (testing): what each held task drew on first frames
void task_draw_report(unsigned long long frame) {
    if (std::getenv("DREAM_S1_PARTS"))
        for (const TaskDraw& t : g_task_draw)
            if (t.drew)
                std::fprintf(stderr, "shenmue1: drawing, vblank %llu: task %08x drew in %llu of %llu calls, %llu words, %llu bursts\n", frame, t.fn,
                             static_cast<unsigned long long>(t.drew), static_cast<unsigned long long>(t.calls), static_cast<unsigned long long>(t.words),
                             static_cast<unsigned long long>(t.bursts));
}
// Testing, DREAM_S1_SLOTS=FILE:V0:V1: one line per task that drew: vblank, task, its record, then for each list the texture words of its
// pieces, each with how many pieces have it ("0" = the pieces sent straight to the Tile Accelerator).
void slot_textures(const SlotCall& s) {
    static unsigned long long v0 = 0, v1 = 0;
    static std::FILE* f = [] {
        const char* e = std::getenv("DREAM_S1_SLOTS");
        if (!e) return static_cast<std::FILE*>(nullptr);
        const std::string spec(e);
        const std::size_t b = spec.rfind(':'), a = b == std::string::npos ? b : spec.rfind(':', b - 1);
        if (a == std::string::npos) return static_cast<std::FILE*>(nullptr);
        v0 = std::strtoull(spec.c_str() + a + 1, nullptr, 10);
        v1 = std::strtoull(spec.c_str() + b + 1, nullptr, 10);
        return std::fopen(spec.substr(0, a).c_str(), "w");
    }();
    if (!f || g_vblank < v0 || g_vblank > v1) return;
    std::vector<std::pair<std::uint32_t, unsigned>> n;
    const auto count = [&](const std::vector<std::uint32_t>& w, std::size_t step, std::size_t skip) {
        n.clear();
        for (std::size_t i = skip; i + 8 <= w.size(); i += step) {
            const std::uint32_t type = w[i] >> 29;
            if (type != 4u && type != 5u) continue;
            const std::uint32_t tex = (w[i] & 8u) ? w[i + 3] : 0u;
            auto at = std::find_if(n.begin(), n.end(), [&](const auto& x) { return x.first == tex; });
            if (at == n.end()) n.push_back({tex, 1u}); else ++at->second;
        }
    };
    const auto print = [&](int list) {
        if (n.empty()) return;
        std::fprintf(f, " | %d:", list);
        for (const auto& x : n) std::fprintf(f, " %08x*%u", x.first, x.second);
    };
    std::fprintf(f, "%llu %08x %08x", g_vblank, s.fn, s.slot);
    count(s.sent, 9, 1); print(0);
    for (int i = 1; i < 5; ++i) { count(s.words[i], 8, 0); print(i); }
    std::fprintf(f, "\n");
    std::fflush(f);
}
void part_end_any();  // below
void slot_end(dream::Memory& m) {
    if (!g_slot_open) return;
    part_end_any();
    g_slot_open = false;
    auto& mem = static_cast<dream::mem::DcMemory&>(m);
    mem.burst_tap = nullptr;
    if (!g_slots_n) return;
    SlotCall& s = g_slots[g_slots_n - 1];
    if (!g_held_sent.empty() && g_held_sent.size() <= 9u * 65536u) s.sent.assign(g_held_sent.begin(), g_held_sent.end());
    const std::uint8_t* ram = mem.ram();
    for (std::uint32_t i = 1; i < 5; ++i) {
        const std::uint32_t s0 = s.start[i] & 0x00FFFFFFu, e0 = m.read32(kListEnds + 4u * i) & 0x00FFFFFFu;
        if (!s0 || e0 <= s0 || e0 - s0 > kRedrawMax) continue;
        s.words[i].resize((e0 - s0) / 4u);
        std::memcpy(s.words[i].data(), ram + s0, s.words[i].size() * 4u);
    }
    auto t = std::find_if(g_task_draw.begin(), g_task_draw.end(), [&](const TaskDraw& x) { return x.fn == s.fn; });
    if (t == g_task_draw.end()) t = g_task_draw.insert(t, TaskDraw{s.fn});
    slot_textures(s);
    std::size_t words = 0;
    for (std::uint32_t i = 1; i < 5; ++i) words += s.words[i].size();
    ++t->calls; t->words += words; t->bursts += s.sent.size() / 9u;
    if (words || !s.sent.empty()) ++t->drew;
}
void slot_begin(std::uint32_t slot, std::uint32_t fn, dream::Memory& m) {
    if (g_slots_pass != g_pass) { g_slots_n = 0; g_slots_pass = g_pass; }
    if (g_slots_n == g_slots.size()) g_slots.emplace_back();
    SlotCall& s = g_slots[g_slots_n++];
    s.slot = slot; s.fn = fn; s.used = false; s.sent.clear(); s.pieces.clear();
    for (std::uint32_t i = 1; i < 5; ++i) { s.words[i].clear(); s.start[i] = m.read32(kListEnds + 4u * i); }
    g_held_sent.clear();
    static_cast<dream::mem::DcMemory&>(m).burst_tap = &g_held_sent;
    g_slot_open = true;
}
std::size_t slot_draw(SlotCall& s, dream::Memory& m, const SlotPiece* piece = nullptr) {  // all of it, or what one part drew
    if (!piece) s.used = true;
    if (redraw_off()) return 0;
    auto& mem = static_cast<dream::mem::DcMemory&>(m);
    std::size_t n = 0;
    for (std::uint32_t i = 1; i < 5; ++i) {
        const std::size_t w0 = piece ? piece->from[i] : 0, w1 = std::min<std::size_t>(piece ? piece->to[i] : s.words[i].size(), s.words[i].size());
        if (w1 <= w0) continue;
        const std::uint32_t end = m.read32(kListEnds + 4u * i), e0 = end & 0x00FFFFFFu;
        const std::uint32_t bytes = 4u * static_cast<std::uint32_t>(w1 - w0);
        // the lists are filled from the same place every frame: never write outside this one
        if (((s.start[i] & 0x00FFFFFFu) >> 20) != (e0 >> 20) || e0 + bytes > 0x01000000u) continue;
        if (mem.side) mem.side_keep(mem.ram() + e0, bytes);
        std::memcpy(mem.ram() + e0, s.words[i].data() + w0, bytes);
        m.write32(kListEnds + 4u * i, end + bytes);
        n += w1 - w0;
    }
    if (!mem_direct_off())
        for (std::size_t k = piece ? piece->sent_from : 0, last = std::min(piece ? piece->sent_to : s.sent.size(), s.sent.size()); k + 9 <= last; k += 9)
            if ((s.sent[k] & 0x1F800000u) == 0x10000000u) {  // the polygon path, not textures
                mem.send_burst(s.sent[k], &s.sent[k + 1]);
                n += 8;
                ++g_nw.direct;
            }
    if (n) ++g_nw.again;
    g_nw.words += n;
    return n;
}
// DREAM_S1_FRAMELOG=FILE (testing): one line for each game frame, at 30 and at 60: the vblank, the game's vblank count when
// the root's wait was over, that moment's cycle, the cycle at which the frame before had done its work, first frame or not.
std::uint64_t g_work_done = 0;
void frame_log(std::uint32_t fn, dream::Memory& m) {
    static std::FILE* f = [] { const char* e = std::getenv("DREAM_S1_FRAMELOG"); return e ? std::fopen(e, "wb") : nullptr; }();
    if (fn == 0x0c1ceb70u && std::getenv("DREAM_S1_PEEK")) pass_peek(!g_pass_60 ? 2 : g_frame_tick ? 1 : 0, m);
    if (!f || !g_sys) return;
    const auto now = static_cast<unsigned long long>(g_sys->sched.now());
    static std::uint32_t line = 0;
    if (fn == 0x0c1ceb70u)
        std::fprintf(f, "%llu %u %llu %llu %d", g_vblank, m.read32(kVblanks), now, static_cast<unsigned long long>(g_work_done),
                     !g_pass_60 ? 2 : g_frame_tick ? 1 : 0), line = g_sys->spg.scanline();
    else  // the controller: the picture is handed over, the frame's vblank count is stored
        std::fprintf(f, " %llu %u %u %u %u\n", now, m.read32(kLastPass), g_tick_count, line, g_sys->spg.spg_vblank_int);
}
// The root task's wait is over: a new game frame begins.
void pass_start(dream::Memory& m) {
    g_pass_started = true;
    if (g_pace_ours) { m.write32(kPace, 2); g_pace_ours = false; }
    ++g_pass;
    g_shown_tick = g_frame_tick;
    g_shown_converted = std::exchange(g_frame_converted, false);
    // The picture is handed over at the next vblank, and that count is the frame's. At 30 the next frame's is at least two
    // after the last one's: once the first of the two has gone by, the frame that begins now is that one, or the game
    // would come a vblank later than at 30 (found 2026-12-24 with DREAM_S1_FRAMELOG: a frame of 1.6 vblanks of work).
    g_frame_tick = !g_pass_60 || ((m.read32(kVblanks) - g_tick_count) & 0xFFFFu) >= 1u || g_slots_pass + 1 != g_pass;
    ++(!g_pass_60 ? g_nw.own_pace : g_frame_tick ? g_nw.ticks : g_nw.between);
    counters_probe(m);
    hide_presses(!g_frame_tick, g_frame_tick, m);
}
[[noreturn]] void half_root();  // shenmue1_half_step.inc
extern bool g_half_root;
bool root_enter(dream::sh4::Ctx&, dream::Memory& m) {
    if (g_half) half_root();
    static std::uint64_t reboots = 0;
    if (g_sys) g_work_done = g_sys->sched.now();
    if (reboots != g_reboots) {
        reboots = g_reboots;
        g_slot_open = false; g_slots_n = 0; g_pass_started = true; g_pace_ours = false; g_pass_60 = false; g_frame_tick = true;
        static_cast<dream::mem::DcMemory&>(m).burst_tap = nullptr;
    }
    slot_end(m);
    g_half_root = g_half_on;
    if (g_new_way && g_pass_60 && !g_frame_tick)  // tasks that drew on the first frame and are gone now
        for (std::size_t i = 0; i < g_slots_n; ++i)
            if (!g_slots[i].used) { ++g_nw.gone; if (slot_draw(g_slots[i], m)) ++g_nw.gone_drew; }
    if (const bool now = hold_unconverted_now(); now != g_new_way) {
        std::fprintf(stderr, "shenmue1: vblank %llu: %s\n", g_vblank, now ? "every part held at 30 steps until converted" : "parts held by list");
        g_new_way = now;
        g_held_calls.clear();
        g_held_saves.clear();
        hide_presses(false, true, m);
        g_frame_tick = true;
        g_slots_n = 0;
        if (now && g_pace_forced && m.read32(kPace) == 1) m.write32(kPace, 2);
        g_pace_forced = false;
    }
    if (!g_new_way) return false;
    g_in_root = true;
    g_pass_started = false;
    g_converted_runs = false;
    g_pass_60 = g_fps60_on && m.read32(kPace) == 2;
    bool something = between_always();  // a converted task exists: else this frame is the 30 game's, with no in-between pass
    if (g_pass_60)
        for (std::uint32_t i = 1; i < 300; ++i) {
            const std::uint32_t fn = m.read32(kRing + 64u * i) & 0x1FFFFFFFu;
            something = something || (fn && converted60(fn));
            if (!fn || std::binary_search(std::begin(kHookedTasks), std::end(kHookedTasks), fn)) continue;
            g_pass_60 = false;
            ++g_nw.unhooked;
            static std::vector<std::uint32_t> said;
            if (std::find(said.begin(), said.end(), fn) == said.end() && said.size() < 200) {
                said.push_back(fn);
                std::fprintf(stderr, "shenmue1: vblank %llu: task %08x has no hook: the game runs at its own pace while it exists\n", g_vblank, fn);
            }
        }
    // Only the frame after a first one can be an in-between frame. After any other (the game's own pace until now, or an
    // in-between one) the game waits as at 30, so that the next first frame is not a vblank early.
    // Nor when the next vblank is too near: handing a picture over takes a moment before it waits for that vblank, and a
    // miss (seen with 0.0034 of a vblank left, not with 0.0086) makes the next first frame a whole vblank late.
    if (g_pass_60 && g_slots_pass == g_pass) {
        const auto& spg = g_sys->spg;
        const std::uint32_t lines = spg.lines(), left = ((spg.spg_vblank_int & 0x3FFu) + lines - spg.scanline()) % lines;
        if (!something) ++g_nw.nothing;
        else if (left * 20u < lines) ++g_nw.no_time;
        else { m.write32(kPace, 1); g_pace_ours = true; }
    }
    return false;
}
void root_exit(dream::Memory& m) {
    if (!g_in_root) return;
    if (!g_pass_started) pass_start(m);
    g_in_root = false;
}
// A hooked function begins (new way). True: it is held and this is an in-between frame, do not run it.
void part_end_any();  // below
bool part_converted(std::uint32_t fn);
// The people's task runs once for each object. One with no converted part is held whole: the task also moves the place by the
// velocity and clears the "do not move" word +132, both set for the next step by tasks after it.
bool object_converted(std::uint32_t object, dream::Memory& m) {
    int n = 0;
    for (std::uint32_t p = m.read32(object + 152u); p && n < 64; p = m.read32(p + 12u), ++n)
        if (part_converted(m.read32(p + 20u) & 0x1FFFFFFFu)) return true;
    return false;
}
bool new_way_enter(std::uint32_t fn, dream::sh4::Ctx& c, dream::Memory& m) {
    const bool by_runner = (c.pr & 0x1FFFFFFFu) == kRunnerReturn;
    if (by_runner) part_end_any();
    if (g_in_root && by_runner) root_exit(m);  // its end was not seen
    if (g_in_root) {
        if (fn == 0x0c1de0d0u) return false;  // its 50 Hz arithmetic, before the wait
        if (!g_pass_started) pass_start(m);
        if (fn == 0x0c1372d8u) {  // the frame's vblank count is written by now
            if (g_frame_tick) g_tick_count = m.read32(kLastPass);
            else {  // the next frame is due as after the first one, at any pace
                if (((m.read32(kLastPass) - g_tick_count) & 0xFFFFu) > 1u) ++g_nw.late;
                m.write32(kLastPass, g_tick_count);
            }
        }
        return !g_frame_tick && std::find(std::begin(kRootHeld), std::end(kRootHeld), fn) != std::end(kRootHeld);
    }
    if (!by_runner) return false;
    const std::uint32_t slot = m.read32(kRingNow) & 0x1FFFFFFFu;
    if (g_slot_open) {
        if (g_slots[g_slots_n - 1].slot == slot && g_slots_pass == g_pass) return false;  // it jumped on into this function
        slot_end(m);
    }
    g_converted_runs = g_pass_60 && converted60(fn) && (fn != 0x0c0aaa50u || object_converted(c.r[4], m));
    if (g_converted_runs) g_frame_converted = true;
    if (!g_pass_60 || g_converted_runs) return false;
    if (g_frame_tick) { slot_begin(slot, fn, m); return false; }
    std::size_t n = 0;
    for (std::size_t i = 0; i < g_slots_n; ++i)
        if (!g_slots[i].used && g_slots[i].slot == slot) n += slot_draw(g_slots[i], m);
    if (draw_log().active()) std::fprintf(draw_log().f, "A %08x %zu\n", fn, n);
    return true;
}
void new_way_report(unsigned long long frame) {
    if (!g_nw.ticks) return;
    task_draw_report(frame);
    std::fprintf(stderr, "shenmue1: held until converted, vblank %llu: %llu first frames, %llu in-between, %llu at the game's own pace (%llu for a task "
                 "without a hook); %llu calls drawn again (%llu words, %llu bursts straight to the TA), %llu of tasks gone by then (%llu drew); "
                 "%llu without an in-between picture (the vblank too near), %llu in-between pictures a vblank late; %llu with nothing converted, "
                 "%llu in-between pictures were the one before\n",
                 frame, static_cast<unsigned long long>(g_nw.ticks), static_cast<unsigned long long>(g_nw.between),
                 static_cast<unsigned long long>(g_nw.own_pace), static_cast<unsigned long long>(g_nw.unhooked),
                 static_cast<unsigned long long>(g_nw.again), static_cast<unsigned long long>(g_nw.words),
                 static_cast<unsigned long long>(g_nw.direct), static_cast<unsigned long long>(g_nw.gone),
                 static_cast<unsigned long long>(g_nw.gone_drew), static_cast<unsigned long long>(g_nw.no_time),
                 static_cast<unsigned long long>(g_nw.late), static_cast<unsigned long long>(g_nw.nothing), g_repeats);
}
#include "shenmue1_half_step.inc"
// A sound our own question asked for, started as the game's menus start theirs (fn_0c17b3cc, r4 = which), between two tasks of the game. Interrupts
// wait until it is done.
void menu_sound(dream::sh4::Ctx& c, dream::Memory& m) {
    const dream::sh4::Ctx entry = c;
    c.r[4] = std::exchange(g_menu_sound, 0u);
    c.r[5] = c.r[6] = 0;
    c.sr |= dream::sh4::SR_IMASK;
    dream::sh4::call_indirect(c, m, 0x8C17B3CCu);
    const auto cycles = c.cycles;
    c = entry;
    c.cycles = c.next_event = cycles;  // looks for waiting interrupts at once
}
bool task_enter(std::uint32_t fn, dream::sh4::Ctx& c, dream::Memory& m) {
    if (g_half) return half_enter(fn, c, m);
    if (g_menu_sound && (c.pr & 0x1FFFFFFFu) == kRunnerReturn) menu_sound(c, m);
    if (g_half_on) half_record(fn, c, m);
    if ((fn == 0x0c1ceb70u || fn == 0x0c1372d8u) && !g_new_way) frame_log(fn, m);
    if (g_new_way) {
        const bool skip = new_way_enter(fn, c, m);
        if (fn == 0x0c1ceb70u || fn == 0x0c1372d8u) frame_log(fn, m);
        if (skip) { if (draw_log().f) draw_log_enter(fn, m, true); return true; }
    } else {
    held_call_level(c, m);
    // Held at 30: a held task runs in the first game frame of each two-vblank period, as it
    // would at 30 fps. Every other game frame would fall behind whenever a frame takes two
    // vblanks (13 % of them on the road), and the game's events then came later and later.
    {
        static std::uint32_t gf_last = 0xFFFFFFFFu;
        static unsigned long long period_last = ~0ull;
        static bool tick = true;
        const std::uint32_t gf = m.read32(0x8C20DF48u);
        if (gf != gf_last) {
            gf_last = gf;
            const unsigned long long period = g_vblank / 2;
            tick = period != period_last;
            if (tick) period_last = period;
            counters_probe(m);
            g_frame_tick = tick;
            hide_presses(g_fps60_on && !tick && task_skipped(0x0c1372d8u) && g_vblank >= pad_once_from(),
                         tick || !g_fps60_on, m);
        }
        const bool held = task_skipped(fn);
        if (g_fps60_on && !tick && held) {
            if (draw_log().f) draw_log_enter(fn, m, true);
            const std::size_t again = held_call_again(fn, c.r[4], m);
            if (draw_log().active()) std::fprintf(draw_log().f, "A %08x %zu\n", fn, again);
            return true;
        }
        if (g_fps60_on && held) held_call_enter(fn, c, m);
        static const unsigned long long words_off = [] {
            const char* e = std::getenv("DREAM_S1_HOLDS_OFF_FROM");
            return e ? std::strtoull(e, nullptr, 10) : ~0ull;
        }();
        if (g_fps60_on && !tick && g_vblank < words_off)
            if (const HeldWords* h = held_words(fn)) {
                HeldSave sv{fn, {}, {}};
                for (int i = 0; i < 12; ++i) {
                    const std::uint32_t a = h->from + 4u * static_cast<std::uint32_t>(i);
                    sv.addr[i] = a < h->to && a != h->except ? a : 0;
                    sv.value[i] = sv.addr[i] ? m.read32(a) : 0;
                }
                if (g_held_saves.size() > 16) g_held_saves.clear();
                g_held_saves.push_back(sv);
            }
    }
    }  // the old way
    if (draw_log().f) draw_log_enter(fn, m, false);
    if (g_task_stack.size() > 64) g_task_stack.clear();
    g_task_stack.push_back(fn);
    task_diff_enter(fn, m);
    tasklist_probe(m);
    nudge_enter(fn, m);
    const unsigned long long from = task_report_from();
    if (!from || g_vblank < from || g_vblank >= from + 60) return false;
    if (g_task_open.size() > 64) g_task_open.clear();
    g_task_open.push_back({fn, static_cast<dream::mem::DcMemory&>(m).device_bursts, std::chrono::steady_clock::now()});
    return false;
}
void task_exit(std::uint32_t fn, dream::Memory& m) {
    if (g_half) return;
    if (draw_log().f) draw_log_exit(fn, m);
    task_diff_exit(fn, m);
    nudge_exit(fn, m);
    if (!g_new_way) held_call_exit(fn, m);
    for (std::size_t i = g_held_saves.size(); i-- > 0;)
        if (g_held_saves[i].fn == fn) {
            for (int k = 0; k < 12; ++k)
                if (g_held_saves[i].addr[k]) m.write32(g_held_saves[i].addr[k], g_held_saves[i].value[k]);
            g_held_saves.resize(i);
            break;
        }
    for (std::size_t i = g_task_stack.size(); i-- > 0;)
        if (g_task_stack[i] == fn) { g_task_stack.resize(i); break; }
    for (std::size_t i = g_task_open.size(); i-- > 0;)
        if (g_task_open[i].fn == fn) {
            TaskStat& st = task_stat(fn);
            ++st.calls;
            st.bursts += static_cast<dream::mem::DcMemory&>(m).device_bursts - g_task_open[i].bursts;
            st.us += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - g_task_open[i].t).count();
            g_task_open.resize(i);
            return;
        }
}
}  // namespace
namespace {
struct PartRow { std::uint32_t fn = 0; unsigned long long n[24] = {}; };
std::vector<PartRow> g_parts;
void part_note(int what) {
    static const bool on = std::getenv("DREAM_S1_PARTS") != nullptr;
    if (!on || g_half) return;
    const std::uint32_t fn = g_task_stack.empty() ? 0u : g_task_stack.back();
    for (PartRow& r : g_parts) if (r.fn == fn) { ++r.n[what]; return; }
    g_parts.push_back({fn, {}});
    ++g_parts.back().n[what];
}
// The people's task 0c0aaa50 at 60 (2026-12-24): a person or thing is made of parts (tag, function), called one after the
// other from 0c0aaa8a. When the task is converted, its parts still run on first frames only until each is converted itself.
// DREAM_S1_PARTS_60=addr,...|all (testing): more of them.
#include "shenmue1_hooked_parts.inc"
bool part_known(std::uint32_t fn) { return std::any_of(std::begin(kPartKinds), std::end(kPartKinds), [&](const PartKind& k) { return k.fn == fn; }); }
const std::uint32_t kConvertedParts[] = {0u};  // none yet
unsigned long long g_part_runs[std::size(kPartKinds)][2] = {}, g_part_words[std::size(kPartKinds)][2] = {}, g_part_bursts[std::size(kPartKinds)][2] = {};
struct PartOpen { std::uint32_t fn = 0, object = 0, part = 0, motion = 0, count = 0; std::size_t k = 0, sent = 0; bool between = false; std::uint32_t ends[5] = {}; };
PartOpen g_part_open;
bool part_converted(std::uint32_t fn);
// A part runs: what it adds to the lists is counted; the movement part's blend between two motions counts steps, see part_done.
// The end of a part is not always seen by its exit hook (the movement part goes on in resumed code after a call inside it), so
// the next part or task also ends it.
void part_begin(std::uint32_t fn, std::size_t k, bool between, dream::sh4::Ctx& c) {
    g_part_open = {};
    if (!g_sys || k >= std::size(kPartKinds)) return;
    dream::Memory& m = g_sys->memory;
    g_part_open.fn = fn; g_part_open.object = c.r[4]; g_part_open.part = c.r[5]; g_part_open.k = k; g_part_open.between = between; g_part_open.sent = g_held_sent.size();
    for (std::uint32_t i = 1; i < 5; ++i) g_part_open.ends[i] = m.read32(0x8C058E98u + 4u * i);
    if (fn == 0x0c1136bcu && g_converted_runs && part_converted(fn)) {
        g_part_open.motion = c.r[5] + 20u;
        g_part_open.count = m.read16(g_part_open.motion + 120u);
    }
}
bool part_converted(std::uint32_t fn) {
    static const bool all = [] { const char* e = std::getenv("DREAM_S1_PARTS_60"); return e && std::strcmp(e, "all") == 0; }();
    static const std::vector<std::uint32_t> more = task_list("DREAM_S1_PARTS_60");
    return all || std::find(std::begin(kConvertedParts), std::end(kConvertedParts), fn) != std::end(kConvertedParts) ||
           std::find(more.begin(), more.end(), fn) != more.end();
}
bool part_skip(std::uint32_t fn, dream::sh4::Ctx& c) {
    if ((c.pr & 0x1FFFFFFFu) != 0x0c0aaa8eu) return false;
    if (g_half) return half_part_enter(fn, c);
    if (g_part_open.fn) part_done(g_part_open.fn);
    std::size_t k = 0;
    while (k < std::size(kPartKinds) && kPartKinds[k].fn != fn) ++k;
    const bool between = g_new_way && g_pass_60 && !g_frame_tick;
    if (k < std::size(kPartKinds)) ++g_part_runs[k][between];
    if (!between) {
        if (g_half_on && fn == 0x0c0a2e98u) { half_walls_seen(g_sys->memory, c.r[5]); half_base_walls(g_sys->memory, c.r[4], false); }
        if (g_half_on && fn == 0x0c1136bcu) half_points_seen(g_sys->memory, c.r[5] + 20u);
        if (g_half_on && fn == 0x0c1136bcu) half_base_seen(g_sys->memory, c.r[4]);
        if (g_half_on && fn == 0x0c0ddefcu) half_hand_seen(g_sys->memory, c.r[5]);
        part_begin(fn, k, false, c);
        return false;
    }
    if (!part_converted(fn)) return true;
    part_begin(fn, k, true, c);
    return false;
}
void part_done(std::uint32_t fn) {
    if (g_half) { if (g_half_part.fn == fn) half_part_end(g_sys->memory); return; }
    if (g_part_open.fn != fn || !g_sys) return;
    dream::Memory& m = g_sys->memory;
    const PartOpen& o = g_part_open;
    if (g_half_on && fn == 0x0c1136bcu) half_base_ended(m, o.object, o.part);
    if (g_half_on && fn == 0x0c0a2e98u) half_base_walls(m, o.object, true);
    for (std::uint32_t i = 1; i < 5; ++i) {
        const std::uint32_t e = m.read32(0x8C058E98u + 4u * i);
        if (e > o.ends[i]) g_part_words[o.k][o.between] += (e - o.ends[i]) / 4u;
    }
    if (g_held_sent.size() > o.sent) g_part_bursts[o.k][o.between] += (g_held_sent.size() - o.sent) / 9u;
    if (g_slot_open && g_slots_n) {  // where it lies in what the task drew, for the half step
        SlotCall& s = g_slots[g_slots_n - 1];
        SlotPiece p{fn, o.part};
        p.sent_from = o.sent; p.sent_to = std::max(o.sent, g_held_sent.size());
        bool any = p.sent_to > p.sent_from;
        for (std::uint32_t i = 1; i < 5; ++i) {
            const std::uint32_t s0 = s.start[i] & 0x00FFFFFFu, e0 = o.ends[i] & 0x00FFFFFFu, e1 = m.read32(kListEnds + 4u * i) & 0x00FFFFFFu;
            if (!s0 || e0 < s0 || e1 <= e0) continue;
            p.from[i] = (e0 - s0) / 4u; p.to[i] = (e1 - s0) / 4u;
            any = true;
        }
        if (any) s.pieces.push_back(p);
    }
    if (o.motion) {
        // A blend into a new motion lasts +122 steps, +120 counts them down (set by fn_0c10d0cc from +124). In half steps it takes
        // twice as many. Its first step is done here already, so the count goes on from there.
        const std::uint32_t n = m.read16(o.motion + 120u), t = m.read16(o.motion + 122u);
        static const bool say = std::getenv("DREAM_S1_BLENDLOG") != nullptr;  // testing
        if (say && (n || o.count)) std::fprintf(stderr, "shenmue1: blend, vblank %llu %s motion %08x: %u before, %u of %u now\n", g_vblank, o.between ? "in-between" : "first", o.motion, o.count, n, t);
        if (t && n == t - 1u && o.count != t && t < 0x4000u) {
            m.write16(o.motion + 122u, static_cast<std::uint16_t>(2u * t));
            m.write16(o.motion + 120u, static_cast<std::uint16_t>(2u * t - 1u));
        }
    }
    g_part_open.fn = 0;
}
void part_end_any() { if (g_part_open.fn) part_done(g_part_open.fn); }
void parts_report(unsigned long long frame) {
    if (std::getenv("DREAM_S1_PARTS"))
        for (std::size_t k = 0; k < std::size(kPartKinds); ++k)
            if (g_part_runs[k][0] || g_part_runs[k][1])
                std::fprintf(stderr, "shenmue1: parts, vblank %llu: part %s %08x called on %llu first and %llu in-between frames, drew %llu + %llu words, %llu + %llu bursts\n", frame,
                             kPartKinds[k].tag, kPartKinds[k].fn, g_part_runs[k][0], g_part_runs[k][1], g_part_words[k][0], g_part_words[k][1], g_part_bursts[k][0], g_part_bursts[k][1]);
    for (const PartRow& r : g_parts) {
        std::fprintf(stderr, "shenmue1: parts, vblank %llu: %08x motion steps %llu, characters made %llu, updated %llu, cutscene motions %llu, "
                     "object motions %llu, system values asked for:", frame, r.fn, r.n[0], r.n[1], r.n[2], r.n[3], r.n[4]);
        for (int i = 8; i < 24; ++i) if (r.n[i]) std::fprintf(stderr, " %d x%llu", i - 8, r.n[i]);
        std::fprintf(stderr, "\n");
    }
}
}  // namespace
// Whether a motion step taken now is one of a 60 fps task (half step) or of a task held at 30.
void note_motion_step() {
    part_note(0);
    const unsigned long long from = task_report_from();
    if (!from || g_vblank < from || g_vblank >= from + 60) return;
    ++task_stat(g_task_stack.empty() ? 0u : g_task_stack.back()).motion;
}
bool motion_at_60() {
    // Motion steps outside every probed task keep their full size (2026-12-23): halving them made
    // a replay of the player's house session jump to address 0 at 60 fps (twice, the same spot), and
    // without it the same replay runs on. DREAM_S1_UNTASKED_60=1 halves them (testing).
    static const bool untasked60 = std::getenv("DREAM_S1_UNTASKED_60") != nullptr;
    if (g_new_way) return g_converted_runs && part_converted(0x0c1136bcu);  // only inside a converted task whose movement part runs on every pass
    if (g_task_stack.empty())
        return untasked60;
    return !task_skipped(g_task_stack.back());
}
namespace {
void redraw_report(unsigned long long frame) {
    half_report(frame);
    new_way_report(frame);
    parts_report(frame);
    net_report(frame);
    const RedrawStats& r = g_redraw_stats;
    if (r.calls)
        std::fprintf(stderr, "shenmue1: redraw, vblank %llu: %llu held calls (end seen by exit hook %llu, at the return address %llu, "
                     "by stack level %llu, in a later frame %llu), %llu words kept, %llu drawn again, %llu sent polygons directly\n",
                     frame, static_cast<unsigned long long>(r.calls), static_cast<unsigned long long>(r.by_exit),
                     static_cast<unsigned long long>(r.by_return), static_cast<unsigned long long>(r.by_level),
                     static_cast<unsigned long long>(r.lost), static_cast<unsigned long long>(r.words),
                     static_cast<unsigned long long>(r.again), static_cast<unsigned long long>(r.direct));
    if (frame % 3600 == 0)
        for (const auto& t : g_redraw_tasks)
            std::fprintf(stderr, "shenmue1: redraw   task %08x: %llu calls, %llu words, end by level %llu, in a later frame %llu, direct %llu\n",
                         t.fn, static_cast<unsigned long long>(t.calls), static_cast<unsigned long long>(t.words),
                         static_cast<unsigned long long>(t.by_level), static_cast<unsigned long long>(t.lost),
                         static_cast<unsigned long long>(t.direct));
}
void task_probe_vblank() {
    const unsigned long long from = task_report_from();
    if (!from || g_vblank != from + 60) return;
    std::sort(g_task_stats.begin(), g_task_stats.end(), [](const auto& a, const auto& b) { return a.second.bursts > b.second.bursts; });
    std::fprintf(stderr, "shenmue1: task report, vblanks %llu..%llu (60 fps %s)\n", from, from + 59, g_fps60_on ? "on" : "off");
    for (const auto& p : g_task_stats)
        std::fprintf(stderr, "shenmue1: task %08x calls %llu ta-bursts %llu motion-steps %llu time %.0f us\n", p.first, p.second.calls, p.second.bursts, p.second.motion, p.second.us);
}
}  // namespace
// DREAM_S1_PERSON_LOG=V (testing): print each person's record (r4) passed to the people task at
// vblank V.
DC_HOOK_ENTRY(task_0c0aaa50) {
    static const unsigned long long log_at = [] {
        const char* e = std::getenv("DREAM_S1_PERSON_LOG");
        return e ? std::strtoull(e, nullptr, 10) : ~0ull;
    }();
    if (g_vblank == log_at)
        std::fprintf(stderr, "person: %08x\n", c.r[4]);
    return task_enter(0x0c0aaa50u, c, m);
}
DC_HOOK_EXIT(task_0c0aaa50) { task_exit(0x0c0aaa50u, m); }
DC_HOOK_ENTRY(task_0c097540) { return task_enter(0x0c097540u, c, m); }
DC_HOOK_EXIT(task_0c097540) { task_exit(0x0c097540u, m); }
DC_HOOK_ENTRY(task_0c137464) { return task_enter(0x0c137464u, c, m); }
DC_HOOK_EXIT(task_0c137464) { task_exit(0x0c137464u, m); }
DC_HOOK_ENTRY(task_0c0c9700) { return task_enter(0x0c0c9700u, c, m); }
DC_HOOK_EXIT(task_0c0c9700) { task_exit(0x0c0c9700u, m); }
DC_HOOK_ENTRY(task_0c0f0420) { return task_enter(0x0c0f0420u, c, m); }
DC_HOOK_EXIT(task_0c0f0420) { task_exit(0x0c0f0420u, m); }
DC_HOOK_ENTRY(task_0c143e74) { return task_enter(0x0c143e74u, c, m); }
DC_HOOK_EXIT(task_0c143e74) { task_exit(0x0c143e74u, m); }
DC_HOOK_ENTRY(task_0c1376b2) { return task_enter(0x0c1376b2u, c, m); }
DC_HOOK_EXIT(task_0c1376b2) { task_exit(0x0c1376b2u, m); }
DC_HOOK_ENTRY(task_0c1c756c) { return task_enter(0x0c1c756cu, c, m); }
DC_HOOK_EXIT(task_0c1c756c) { task_exit(0x0c1c756cu, m); }
DC_HOOK_ENTRY(task_0c0ea5b4) { return task_enter(0x0c0ea5b4u, c, m); }
DC_HOOK_EXIT(task_0c0ea5b4) { task_exit(0x0c0ea5b4u, m); }
DC_HOOK_ENTRY(task_0c142e3e) { return task_enter(0x0c142e3eu, c, m); }
DC_HOOK_EXIT(task_0c142e3e) { task_exit(0x0c142e3eu, m); }
DC_HOOK_ENTRY(task_0c17bc58) { return task_enter(0x0c17bc58u, c, m); }
DC_HOOK_EXIT(task_0c17bc58) { task_exit(0x0c17bc58u, m); }
DC_HOOK_ENTRY(task_0c0f1338) { return task_enter(0x0c0f1338u, c, m); }
DC_HOOK_EXIT(task_0c0f1338) { task_exit(0x0c0f1338u, m); }
DC_HOOK_ENTRY(task_0c153524) { return task_enter(0x0c153524u, c, m); }
DC_HOOK_EXIT(task_0c153524) { task_exit(0x0c153524u, m); }
DC_HOOK_ENTRY(task_0c0ebb20) { return task_enter(0x0c0ebb20u, c, m); }
DC_HOOK_EXIT(task_0c0ebb20) { task_exit(0x0c0ebb20u, m); }
DC_HOOK_ENTRY(task_0c09ec10) { return task_enter(0x0c09ec10u, c, m); }
DC_HOOK_EXIT(task_0c09ec10) { task_exit(0x0c09ec10u, m); }
DC_HOOK_ENTRY(task_0c180c00) { return task_enter(0x0c180c00u, c, m); }
DC_HOOK_EXIT(task_0c180c00) { task_exit(0x0c180c00u, m); }
DC_HOOK_ENTRY(task_0c114ce6) { return task_enter(0x0c114ce6u, c, m); }
DC_HOOK_EXIT(task_0c114ce6) { task_exit(0x0c114ce6u, m); }
DC_HOOK_ENTRY(task_0c11737c) { return task_enter(0x0c11737cu, c, m); }
DC_HOOK_EXIT(task_0c11737c) { task_exit(0x0c11737cu, m); }
DC_HOOK_ENTRY(task_0c15ec76) { return task_enter(0x0c15ec76u, c, m); }
DC_HOOK_EXIT(task_0c15ec76) { task_exit(0x0c15ec76u, m); }
DC_HOOK_ENTRY(task_0c1baf7c) { return task_enter(0x0c1baf7cu, c, m); }
DC_HOOK_EXIT(task_0c1baf7c) { task_exit(0x0c1baf7cu, m); }
DC_HOOK_ENTRY(task_0c1828b0) { return task_enter(0x0c1828b0u, c, m); }
DC_HOOK_EXIT(task_0c1828b0) { task_exit(0x0c1828b0u, m); }
DC_HOOK_ENTRY(task_0c0cca74) { return task_enter(0x0c0cca74u, c, m); }
DC_HOOK_EXIT(task_0c0cca74) { task_exit(0x0c0cca74u, m); }
DC_HOOK_ENTRY(task_0c0ac088) { return task_enter(0x0c0ac088u, c, m); }
DC_HOOK_EXIT(task_0c0ac088) { task_exit(0x0c0ac088u, m); }
DC_HOOK_ENTRY(task_0c0fc3d0) { return task_enter(0x0c0fc3d0u, c, m); }
DC_HOOK_EXIT(task_0c0fc3d0) { task_exit(0x0c0fc3d0u, m); }
DC_HOOK_ENTRY(task_0c17ce5c) { return task_enter(0x0c17ce5cu, c, m); }
DC_HOOK_EXIT(task_0c17ce5c) { task_exit(0x0c17ce5cu, m); }
DC_HOOK_ENTRY(task_0c1440ac) { return task_enter(0x0c1440acu, c, m); }
DC_HOOK_EXIT(task_0c1440ac) { task_exit(0x0c1440acu, m); }
DC_HOOK_ENTRY(task_0c12e748) { return task_enter(0x0c12e748u, c, m); }
DC_HOOK_EXIT(task_0c12e748) { task_exit(0x0c12e748u, m); }
DC_HOOK_ENTRY(task_0c0e7ec0) { return task_enter(0x0c0e7ec0u, c, m); }
DC_HOOK_EXIT(task_0c0e7ec0) { task_exit(0x0c0e7ec0u, m); }
DC_HOOK_ENTRY(task_0c15290e) { return task_enter(0x0c15290eu, c, m); }
DC_HOOK_EXIT(task_0c15290e) { task_exit(0x0c15290eu, m); }
DC_HOOK_ENTRY(task_0c137104) { return task_enter(0x0c137104u, c, m); }
DC_HOOK_EXIT(task_0c137104) { task_exit(0x0c137104u, m); }
DC_HOOK_ENTRY(task_0c177742) { return task_enter(0x0c177742u, c, m); }
DC_HOOK_EXIT(task_0c177742) { task_exit(0x0c177742u, m); }
DC_HOOK_ENTRY(task_0c0ba71c) { return task_enter(0x0c0ba71cu, c, m); }
DC_HOOK_EXIT(task_0c0ba71c) { task_exit(0x0c0ba71cu, m); }
DC_HOOK_ENTRY(task_0c1b86b0) { return task_enter(0x0c1b86b0u, c, m); }
DC_HOOK_EXIT(task_0c1b86b0) { task_exit(0x0c1b86b0u, m); }
DC_HOOK_ENTRY(task_0c1612dc) { return task_enter(0x0c1612dcu, c, m); }
DC_HOOK_EXIT(task_0c1612dc) { task_exit(0x0c1612dcu, m); }
DC_HOOK_ENTRY(task_0c1744bc) { return task_enter(0x0c1744bcu, c, m); }
DC_HOOK_EXIT(task_0c1744bc) { task_exit(0x0c1744bcu, m); }
DC_HOOK_ENTRY(task_0c114d54) { return task_enter(0x0c114d54u, c, m); }
DC_HOOK_EXIT(task_0c114d54) { task_exit(0x0c114d54u, m); }
DC_HOOK_ENTRY(task_0c12face) { return task_enter(0x0c12faceu, c, m); }
DC_HOOK_EXIT(task_0c12face) { task_exit(0x0c12faceu, m); }
DC_HOOK_ENTRY(task_0c099816) { return task_enter(0x0c099816u, c, m); }
DC_HOOK_EXIT(task_0c099816) { task_exit(0x0c099816u, m); }
DC_HOOK_ENTRY(task_0c0a0eda) { return task_enter(0x0c0a0edau, c, m); }
DC_HOOK_EXIT(task_0c0a0eda) { task_exit(0x0c0a0edau, m); }
DC_HOOK_ENTRY(task_0c0a47ac) { return task_enter(0x0c0a47acu, c, m); }
DC_HOOK_EXIT(task_0c0a47ac) { task_exit(0x0c0a47acu, m); }
DC_HOOK_ENTRY(task_0c0a4874) { return task_enter(0x0c0a4874u, c, m); }
DC_HOOK_EXIT(task_0c0a4874) { task_exit(0x0c0a4874u, m); }
DC_HOOK_ENTRY(task_0c0a48ca) { return task_enter(0x0c0a48cau, c, m); }
DC_HOOK_EXIT(task_0c0a48ca) { task_exit(0x0c0a48cau, m); }
DC_HOOK_ENTRY(task_0c18bc6c) { return task_enter(0x0c18bc6cu, c, m); }
DC_HOOK_EXIT(task_0c18bc6c) { task_exit(0x0c18bc6cu, m); }
DC_HOOK_ENTRY(task_0c11312e) { return task_enter(0x0c11312eu, c, m); }
DC_HOOK_EXIT(task_0c11312e) { task_exit(0x0c11312eu, m); }
DC_HOOK_ENTRY(task_0c1bc794) { return task_enter(0x0c1bc794u, c, m); }
DC_HOOK_EXIT(task_0c1bc794) { task_exit(0x0c1bc794u, m); }
DC_HOOK_ENTRY(task_0c0f2b40) { return task_enter(0x0c0f2b40u, c, m); }
DC_HOOK_EXIT(task_0c0f2b40) { task_exit(0x0c0f2b40u, m); }
DC_HOOK_ENTRY(task_0c1432d8) { return task_enter(0x0c1432d8u, c, m); }
DC_HOOK_EXIT(task_0c1432d8) { task_exit(0x0c1432d8u, m); }
DC_HOOK_ENTRY(task_0c14f584) {
    if (g_robot_window && !g_half) {
        const dream::sh4::Ctx entry = c;
        c.r[4] = static_cast<std::uint32_t>(std::exchange(g_robot_window, 0));
        dream::sh4::call_indirect(c, m, 0x8C14FE86u);
        const auto cycles = c.cycles, next = c.next_event;
        c = entry;
        c.cycles = cycles;
        c.next_event = next;
    }
    if (!g_half) card_log().step(c, m);
    return task_enter(0x0c14f584u, c, m);
}
DC_HOOK_EXIT(task_0c14f584) { task_exit(0x0c14f584u, m); }
DC_HOOK_ENTRY(task_0c181a96) { return task_enter(0x0c181a96u, c, m); }
DC_HOOK_EXIT(task_0c181a96) { task_exit(0x0c181a96u, m); }
DC_HOOK_ENTRY(task_0c0f2dce) { return task_enter(0x0c0f2dceu, c, m); }
DC_HOOK_EXIT(task_0c0f2dce) { task_exit(0x0c0f2dceu, m); }
DC_HOOK_ENTRY(task_0c1c1832) { return task_enter(0x0c1c1832u, c, m); }
DC_HOOK_EXIT(task_0c1c1832) { task_exit(0x0c1c1832u, m); }
DC_HOOK_ENTRY(task_0c13a270) { return task_enter(0x0c13a270u, c, m); }
DC_HOOK_EXIT(task_0c13a270) { task_exit(0x0c13a270u, m); }
DC_HOOK_ENTRY(task_0c0e4be8) { return task_enter(0x0c0e4be8u, c, m); }
DC_HOOK_EXIT(task_0c0e4be8) { task_exit(0x0c0e4be8u, m); }
DC_HOOK_ENTRY(task_0c0e051e) { return task_enter(0x0c0e051eu, c, m); }
DC_HOOK_EXIT(task_0c0e051e) { task_exit(0x0c0e051eu, m); }
DC_HOOK_ENTRY(task_0c0f2d92) { return task_enter(0x0c0f2d92u, c, m); }
DC_HOOK_EXIT(task_0c0f2d92) { task_exit(0x0c0f2d92u, m); }
DC_HOOK_ENTRY(task_0c1b4e9a) { return task_enter(0x0c1b4e9au, c, m); }
DC_HOOK_EXIT(task_0c1b4e9a) { task_exit(0x0c1b4e9au, m); }
DC_HOOK_ENTRY(task_0c0e7250) { return task_enter(0x0c0e7250u, c, m); }
DC_HOOK_EXIT(task_0c0e7250) { task_exit(0x0c0e7250u, m); }
DC_HOOK_ENTRY(task_0c0e562c) { return task_enter(0x0c0e562cu, c, m); }
DC_HOOK_EXIT(task_0c0e562c) { task_exit(0x0c0e562cu, m); }
DC_HOOK_ENTRY(task_0c1de0d0) { return task_enter(0x0c1de0d0u, c, m); }
DC_HOOK_EXIT(task_0c1de0d0) { task_exit(0x0c1de0d0u, m); }
DC_HOOK_ENTRY(task_0c1ceb70) { return task_enter(0x0c1ceb70u, c, m); }
DC_HOOK_EXIT(task_0c1ceb70) { task_exit(0x0c1ceb70u, m); }
DC_HOOK_ENTRY(task_0c1cf410) { return task_enter(0x0c1cf410u, c, m); }
DC_HOOK_EXIT(task_0c1cf410) { task_exit(0x0c1cf410u, m); }
DC_HOOK_ENTRY(task_0c1dc2e8) { return task_enter(0x0c1dc2e8u, c, m); }
DC_HOOK_EXIT(task_0c1dc2e8) { task_exit(0x0c1dc2e8u, m); }
DC_HOOK_ENTRY(task_0c1ce2d0) { return task_enter(0x0c1ce2d0u, c, m); }
DC_HOOK_EXIT(task_0c1ce2d0) { task_exit(0x0c1ce2d0u, m); }
DC_HOOK_ENTRY(task_0c1ceb50) { return task_enter(0x0c1ceb50u, c, m); }
DC_HOOK_EXIT(task_0c1ceb50) { task_exit(0x0c1ceb50u, m); }
DC_HOOK_ENTRY(task_0c1372d8) { return task_enter(0x0c1372d8u, c, m); }
DC_HOOK_EXIT(task_0c1372d8) { task_exit(0x0c1372d8u, m); }
DC_HOOK_ENTRY(task_0c1ccc00) { return task_enter(0x0c1ccc00u, c, m); }
DC_HOOK_EXIT(task_0c1ccc00) { task_exit(0x0c1ccc00u, m); }
DC_HOOK_ENTRY(task_0c0bdb0c) { return task_enter(0x0c0bdb0cu, c, m); }
DC_HOOK_EXIT(task_0c0bdb0c) { task_exit(0x0c0bdb0cu, m); }
DC_HOOK_ENTRY(task_0c141d38) { return task_enter(0x0c141d38u, c, m); }
DC_HOOK_EXIT(task_0c141d38) { task_exit(0x0c141d38u, m); }
DC_HOOK_ENTRY(task_0c0efc82) { return task_enter(0x0c0efc82u, c, m); }
DC_HOOK_EXIT(task_0c0efc82) { task_exit(0x0c0efc82u, m); }
DC_HOOK_ENTRY(task_0c09e180) { return task_enter(0x0c09e180u, c, m); }
DC_HOOK_EXIT(task_0c09e180) { task_exit(0x0c09e180u, m); }
DC_HOOK_ENTRY(task_0c0ef41c) { return task_enter(0x0c0ef41cu, c, m); }
DC_HOOK_EXIT(task_0c0ef41c) { task_exit(0x0c0ef41cu, m); }
DC_HOOK_ENTRY(task_0c12ecca) { return task_enter(0x0c12eccau, c, m); }
DC_HOOK_EXIT(task_0c12ecca) { task_exit(0x0c12eccau, m); }
DC_HOOK_ENTRY(task_0c184298) { return task_enter(0x0c184298u, c, m); }
DC_HOOK_EXIT(task_0c184298) { task_exit(0x0c184298u, m); }
DC_HOOK_ENTRY(task_0c184c76) {  // draws the start menu's pages
    options_note(m);
    return task_enter(0x0c184c76u, c, m);
}
DC_HOOK_EXIT(task_0c184c76) { task_exit(0x0c184c76u, m); }
DC_HOOK_ENTRY(task_0c1867c0) { return task_enter(0x0c1867c0u, c, m); }
DC_HOOK_EXIT(task_0c1867c0) { task_exit(0x0c1867c0u, m); }
// Every other function the game can start as a task (2026-12-24; list and method: game/shenmue1.toml).
DC_HOOK_ENTRY(task_0c0971b4) { return task_enter(0x0c0971b4u, c, m); }
DC_HOOK_EXIT(task_0c0971b4) { task_exit(0x0c0971b4u, m); }
DC_HOOK_ENTRY(task_0c097a4c) { return task_enter(0x0c097a4cu, c, m); }
DC_HOOK_EXIT(task_0c097a4c) { task_exit(0x0c097a4cu, m); }
DC_HOOK_ENTRY(task_0c097ce0) { return task_enter(0x0c097ce0u, c, m); }
DC_HOOK_EXIT(task_0c097ce0) { task_exit(0x0c097ce0u, m); }
DC_HOOK_ENTRY(task_0c098688) { return task_enter(0x0c098688u, c, m); }
DC_HOOK_EXIT(task_0c098688) { task_exit(0x0c098688u, m); }
DC_HOOK_ENTRY(task_0c0acf36) { return task_enter(0x0c0acf36u, c, m); }
DC_HOOK_EXIT(task_0c0acf36) { task_exit(0x0c0acf36u, m); }
DC_HOOK_ENTRY(task_0c0b97da) { return task_enter(0x0c0b97dau, c, m); }
DC_HOOK_EXIT(task_0c0b97da) { task_exit(0x0c0b97dau, m); }
DC_HOOK_ENTRY(task_0c0c9784) { return task_enter(0x0c0c9784u, c, m); }
DC_HOOK_EXIT(task_0c0c9784) { task_exit(0x0c0c9784u, m); }
DC_HOOK_ENTRY(task_0c0d9f9e) { return task_enter(0x0c0d9f9eu, c, m); }
DC_HOOK_EXIT(task_0c0d9f9e) { task_exit(0x0c0d9f9eu, m); }
DC_HOOK_ENTRY(task_0c0df4cc) { return task_enter(0x0c0df4ccu, c, m); }
DC_HOOK_EXIT(task_0c0df4cc) { task_exit(0x0c0df4ccu, m); }
DC_HOOK_ENTRY(task_0c0df9a8) { return task_enter(0x0c0df9a8u, c, m); }
DC_HOOK_EXIT(task_0c0df9a8) { task_exit(0x0c0df9a8u, m); }
DC_HOOK_ENTRY(task_0c0e007c) { return task_enter(0x0c0e007cu, c, m); }
DC_HOOK_EXIT(task_0c0e007c) { task_exit(0x0c0e007cu, m); }
DC_HOOK_ENTRY(task_0c0e1f14) { return task_enter(0x0c0e1f14u, c, m); }
DC_HOOK_EXIT(task_0c0e1f14) { task_exit(0x0c0e1f14u, m); }
DC_HOOK_ENTRY(task_0c0e5588) { return task_enter(0x0c0e5588u, c, m); }
DC_HOOK_EXIT(task_0c0e5588) { task_exit(0x0c0e5588u, m); }
DC_HOOK_ENTRY(task_0c0e561e) { return task_enter(0x0c0e561eu, c, m); }
DC_HOOK_EXIT(task_0c0e561e) { task_exit(0x0c0e561eu, m); }
DC_HOOK_ENTRY(task_0c0e6e90) { return task_enter(0x0c0e6e90u, c, m); }
DC_HOOK_EXIT(task_0c0e6e90) { task_exit(0x0c0e6e90u, m); }
DC_HOOK_ENTRY(task_0c0e7e4e) { return task_enter(0x0c0e7e4eu, c, m); }
DC_HOOK_EXIT(task_0c0e7e4e) { task_exit(0x0c0e7e4eu, m); }
DC_HOOK_ENTRY(task_0c0e8d6a) { return task_enter(0x0c0e8d6au, c, m); }
DC_HOOK_EXIT(task_0c0e8d6a) { task_exit(0x0c0e8d6au, m); }
DC_HOOK_ENTRY(task_0c0ee85a) { return task_enter(0x0c0ee85au, c, m); }
DC_HOOK_EXIT(task_0c0ee85a) { task_exit(0x0c0ee85au, m); }
DC_HOOK_ENTRY(task_0c0eea26) { return task_enter(0x0c0eea26u, c, m); }
DC_HOOK_EXIT(task_0c0eea26) { task_exit(0x0c0eea26u, m); }
DC_HOOK_ENTRY(task_0c0eecb4) { return task_enter(0x0c0eecb4u, c, m); }
DC_HOOK_EXIT(task_0c0eecb4) { task_exit(0x0c0eecb4u, m); }
DC_HOOK_ENTRY(task_0c0ef174) { return task_enter(0x0c0ef174u, c, m); }
DC_HOOK_EXIT(task_0c0ef174) { task_exit(0x0c0ef174u, m); }
DC_HOOK_ENTRY(task_0c0ef44e) { return task_enter(0x0c0ef44eu, c, m); }
DC_HOOK_EXIT(task_0c0ef44e) { task_exit(0x0c0ef44eu, m); }
DC_HOOK_ENTRY(task_0c0ef768) { return task_enter(0x0c0ef768u, c, m); }
DC_HOOK_EXIT(task_0c0ef768) { task_exit(0x0c0ef768u, m); }
DC_HOOK_ENTRY(task_0c0efc10) { return task_enter(0x0c0efc10u, c, m); }
DC_HOOK_EXIT(task_0c0efc10) { task_exit(0x0c0efc10u, m); }
DC_HOOK_ENTRY(task_0c0efc54) { return task_enter(0x0c0efc54u, c, m); }
DC_HOOK_EXIT(task_0c0efc54) { task_exit(0x0c0efc54u, m); }
DC_HOOK_ENTRY(task_0c0f2db0) { return task_enter(0x0c0f2db0u, c, m); }
DC_HOOK_EXIT(task_0c0f2db0) { task_exit(0x0c0f2db0u, m); }
DC_HOOK_ENTRY(task_0c0f54a2) { return task_enter(0x0c0f54a2u, c, m); }
DC_HOOK_EXIT(task_0c0f54a2) { task_exit(0x0c0f54a2u, m); }
DC_HOOK_ENTRY(task_0c0fc292) { return task_enter(0x0c0fc292u, c, m); }
DC_HOOK_EXIT(task_0c0fc292) { task_exit(0x0c0fc292u, m); }
DC_HOOK_ENTRY(task_0c113166) { return task_enter(0x0c113166u, c, m); }
DC_HOOK_EXIT(task_0c113166) { task_exit(0x0c113166u, m); }
DC_HOOK_ENTRY(task_0c12e66e) { return task_enter(0x0c12e66eu, c, m); }
DC_HOOK_EXIT(task_0c12e66e) { task_exit(0x0c12e66eu, m); }
DC_HOOK_ENTRY(task_0c131844) { return task_enter(0x0c131844u, c, m); }
DC_HOOK_EXIT(task_0c131844) { task_exit(0x0c131844u, m); }
DC_HOOK_ENTRY(task_0c131848) { return task_enter(0x0c131848u, c, m); }
DC_HOOK_EXIT(task_0c131848) { task_exit(0x0c131848u, m); }
DC_HOOK_ENTRY(task_0c137174) { return task_enter(0x0c137174u, c, m); }
DC_HOOK_EXIT(task_0c137174) { task_exit(0x0c137174u, m); }
DC_HOOK_ENTRY(task_0c138c18) { return task_enter(0x0c138c18u, c, m); }
DC_HOOK_EXIT(task_0c138c18) { task_exit(0x0c138c18u, m); }
DC_HOOK_ENTRY(task_0c13a720) { return task_enter(0x0c13a720u, c, m); }
DC_HOOK_EXIT(task_0c13a720) { task_exit(0x0c13a720u, m); }
DC_HOOK_ENTRY(task_0c143218) { return task_enter(0x0c143218u, c, m); }
DC_HOOK_EXIT(task_0c143218) { task_exit(0x0c143218u, m); }
DC_HOOK_ENTRY(task_0c14404c) { return task_enter(0x0c14404cu, c, m); }
DC_HOOK_EXIT(task_0c14404c) { task_exit(0x0c14404cu, m); }
DC_HOOK_ENTRY(task_0c14f46c) { return task_enter(0x0c14f46cu, c, m); }
DC_HOOK_EXIT(task_0c14f46c) { task_exit(0x0c14f46cu, m); }
DC_HOOK_ENTRY(task_0c14fd8c) { return task_enter(0x0c14fd8cu, c, m); }
DC_HOOK_EXIT(task_0c14fd8c) { task_exit(0x0c14fd8cu, m); }
DC_HOOK_ENTRY(task_0c15247c) { return task_enter(0x0c15247cu, c, m); }
DC_HOOK_EXIT(task_0c15247c) { task_exit(0x0c15247cu, m); }
DC_HOOK_ENTRY(task_0c17cad0) { return task_enter(0x0c17cad0u, c, m); }
DC_HOOK_EXIT(task_0c17cad0) { task_exit(0x0c17cad0u, m); }
DC_HOOK_ENTRY(task_0c17ec96) { return task_enter(0x0c17ec96u, c, m); }
DC_HOOK_EXIT(task_0c17ec96) { task_exit(0x0c17ec96u, m); }
DC_HOOK_ENTRY(task_0c17ed08) { return task_enter(0x0c17ed08u, c, m); }
DC_HOOK_EXIT(task_0c17ed08) { task_exit(0x0c17ed08u, m); }
DC_HOOK_ENTRY(task_0c17ed28) { return task_enter(0x0c17ed28u, c, m); }
DC_HOOK_EXIT(task_0c17ed28) { task_exit(0x0c17ed28u, m); }
DC_HOOK_ENTRY(task_0c17ed30) { return task_enter(0x0c17ed30u, c, m); }
DC_HOOK_EXIT(task_0c17ed30) { task_exit(0x0c17ed30u, m); }
DC_HOOK_ENTRY(task_0c17edb4) { return task_enter(0x0c17edb4u, c, m); }
DC_HOOK_EXIT(task_0c17edb4) { task_exit(0x0c17edb4u, m); }
DC_HOOK_ENTRY(task_0c17edc4) { return task_enter(0x0c17edc4u, c, m); }
DC_HOOK_EXIT(task_0c17edc4) { task_exit(0x0c17edc4u, m); }
DC_HOOK_ENTRY(task_0c17ede6) { return task_enter(0x0c17ede6u, c, m); }
DC_HOOK_EXIT(task_0c17ede6) { task_exit(0x0c17ede6u, m); }
DC_HOOK_ENTRY(task_0c17ee08) { return task_enter(0x0c17ee08u, c, m); }
DC_HOOK_EXIT(task_0c17ee08) { task_exit(0x0c17ee08u, m); }
DC_HOOK_ENTRY(task_0c17eeb2) { return task_enter(0x0c17eeb2u, c, m); }
DC_HOOK_EXIT(task_0c17eeb2) { task_exit(0x0c17eeb2u, m); }
DC_HOOK_ENTRY(task_0c17ef1c) { return task_enter(0x0c17ef1cu, c, m); }
DC_HOOK_EXIT(task_0c17ef1c) { task_exit(0x0c17ef1cu, m); }
DC_HOOK_ENTRY(task_0c17efda) { return task_enter(0x0c17efdau, c, m); }
DC_HOOK_EXIT(task_0c17efda) { task_exit(0x0c17efdau, m); }
DC_HOOK_ENTRY(task_0c17f008) { return task_enter(0x0c17f008u, c, m); }
DC_HOOK_EXIT(task_0c17f008) { task_exit(0x0c17f008u, m); }
DC_HOOK_ENTRY(task_0c17f4f8) { return task_enter(0x0c17f4f8u, c, m); }
DC_HOOK_EXIT(task_0c17f4f8) { task_exit(0x0c17f4f8u, m); }
DC_HOOK_ENTRY(task_0c17f9ac) { return task_enter(0x0c17f9acu, c, m); }
DC_HOOK_EXIT(task_0c17f9ac) { task_exit(0x0c17f9acu, m); }
DC_HOOK_ENTRY(task_0c17fd0a) { return task_enter(0x0c17fd0au, c, m); }
DC_HOOK_EXIT(task_0c17fd0a) { task_exit(0x0c17fd0au, m); }
DC_HOOK_ENTRY(task_0c180b6c) { return task_enter(0x0c180b6cu, c, m); }
DC_HOOK_EXIT(task_0c180b6c) { task_exit(0x0c180b6cu, m); }
DC_HOOK_ENTRY(task_0c181a7a) { return task_enter(0x0c181a7au, c, m); }
DC_HOOK_EXIT(task_0c181a7a) { task_exit(0x0c181a7au, m); }
DC_HOOK_ENTRY(task_0c181c24) { return task_enter(0x0c181c24u, c, m); }
DC_HOOK_EXIT(task_0c181c24) { task_exit(0x0c181c24u, m); }
DC_HOOK_ENTRY(task_0c181c92) { return task_enter(0x0c181c92u, c, m); }
DC_HOOK_EXIT(task_0c181c92) { task_exit(0x0c181c92u, m); }
DC_HOOK_ENTRY(task_0c181c9e) { return task_enter(0x0c181c9eu, c, m); }
DC_HOOK_EXIT(task_0c181c9e) { task_exit(0x0c181c9eu, m); }
DC_HOOK_ENTRY(task_0c1826ea) { return task_enter(0x0c1826eau, c, m); }
DC_HOOK_EXIT(task_0c1826ea) { task_exit(0x0c1826eau, m); }
DC_HOOK_ENTRY(task_0c1828a8) { return task_enter(0x0c1828a8u, c, m); }
DC_HOOK_EXIT(task_0c1828a8) { task_exit(0x0c1828a8u, m); }
DC_HOOK_ENTRY(task_0c183ad4) {  // the step of the start menu's Options page
    if (task_enter(0x0c183ad4u, c, m)) return true;
    if (g_half || !options_step(m)) return false;
    task_exit(0x0c183ad4u, m);  // its own exit hook does not run when it is left out
    return true;
}
DC_HOOK_EXIT(task_0c183ad4) { task_exit(0x0c183ad4u, m); }
DC_HOOK_ENTRY(task_0c183e98) { return task_enter(0x0c183e98u, c, m); }
DC_HOOK_EXIT(task_0c183e98) { task_exit(0x0c183e98u, m); }
DC_HOOK_ENTRY(task_0c183f46) { return task_enter(0x0c183f46u, c, m); }
DC_HOOK_EXIT(task_0c183f46) { task_exit(0x0c183f46u, m); }
DC_HOOK_ENTRY(task_0c183f5c) { return task_enter(0x0c183f5cu, c, m); }
DC_HOOK_EXIT(task_0c183f5c) { task_exit(0x0c183f5cu, m); }
DC_HOOK_ENTRY(task_0c1840c4) { return task_enter(0x0c1840c4u, c, m); }
DC_HOOK_EXIT(task_0c1840c4) { task_exit(0x0c1840c4u, m); }
DC_HOOK_ENTRY(task_0c1868d4) { return task_enter(0x0c1868d4u, c, m); }
DC_HOOK_EXIT(task_0c1868d4) { task_exit(0x0c1868d4u, m); }
DC_HOOK_ENTRY(task_0c186ddc) { return task_enter(0x0c186ddcu, c, m); }
DC_HOOK_EXIT(task_0c186ddc) { task_exit(0x0c186ddcu, m); }
DC_HOOK_ENTRY(task_0c18738a) { return task_enter(0x0c18738au, c, m); }
DC_HOOK_EXIT(task_0c18738a) { task_exit(0x0c18738au, m); }
DC_HOOK_ENTRY(task_0c192548) { return task_enter(0x0c192548u, c, m); }
DC_HOOK_EXIT(task_0c192548) { task_exit(0x0c192548u, m); }
DC_HOOK_ENTRY(task_0c19d514) { return task_enter(0x0c19d514u, c, m); }
DC_HOOK_EXIT(task_0c19d514) { task_exit(0x0c19d514u, m); }
DC_HOOK_ENTRY(task_0c19fbc8) { return task_enter(0x0c19fbc8u, c, m); }
DC_HOOK_EXIT(task_0c19fbc8) { task_exit(0x0c19fbc8u, m); }
DC_HOOK_ENTRY(task_0c1abbf2) { return task_enter(0x0c1abbf2u, c, m); }
DC_HOOK_EXIT(task_0c1abbf2) { task_exit(0x0c1abbf2u, m); }
DC_HOOK_ENTRY(task_0c1b61a4) { return task_enter(0x0c1b61a4u, c, m); }
DC_HOOK_EXIT(task_0c1b61a4) { task_exit(0x0c1b61a4u, m); }
DC_HOOK_ENTRY(task_0c1b6382) { return task_enter(0x0c1b6382u, c, m); }
DC_HOOK_EXIT(task_0c1b6382) { task_exit(0x0c1b6382u, m); }
DC_HOOK_ENTRY(task_0c0ef394) { return task_enter(0x0c0ef394u, c, m); }
DC_HOOK_EXIT(task_0c0ef394) { task_exit(0x0c0ef394u, m); }
DC_HOOK_ENTRY(task_0c184594) { return task_enter(0x0c184594u, c, m); }
DC_HOOK_EXIT(task_0c184594) { task_exit(0x0c184594u, m); }
DC_HOOK_ENTRY(task_0c1845ba) { return task_enter(0x0c1845bau, c, m); }
DC_HOOK_EXIT(task_0c1845ba) { task_exit(0x0c1845bau, m); }
DC_HOOK_ENTRY(task_0c18466c) { return task_enter(0x0c18466cu, c, m); }
DC_HOOK_EXIT(task_0c18466c) { task_exit(0x0c18466cu, m); }
DC_HOOK_ENTRY(task_0c1872fe) { return task_enter(0x0c1872feu, c, m); }
DC_HOOK_EXIT(task_0c1872fe) { task_exit(0x0c1872feu, m); }
// The first task of the ring: waits for the vblank, shows the frame before and starts the next one.
DC_HOOK_ENTRY(frame_root) { return root_enter(c, m); }
DC_HOOK_EXIT(frame_root) { root_exit(m); }
DC_HOOK_EXIT(vga_notice_task) { task_exit(0x0c186f08u, m); }

// DREAM_S1_MATPROBE=FILE:V0:V1 (testing): every call of the functions that load the transform
// matrix from memory, vblanks V0..V1: "vblank tick fn r4 r5 pr m[0] m[5] m[12] m[13] m[14]".
static void mat_probe(std::uint32_t fn, dream::sh4::Ctx& c, dream::Memory& m) {
    static std::FILE* f = nullptr;
    static unsigned long long v0 = 0, v1 = 0;
    static const bool on = [] {
        const char* e = std::getenv("DREAM_S1_MATPROBE");
        if (!e) return false;
        std::string s = e;
        const auto a = s.rfind(':'), b = s.rfind(':', a - 1);
        if (a == std::string::npos || b == std::string::npos) return false;
        v0 = std::strtoull(s.substr(b + 1, a - b - 1).c_str(), nullptr, 10);
        v1 = std::strtoull(s.substr(a + 1).c_str(), nullptr, 10);
        f = std::fopen(s.substr(0, b).c_str(), "w");
        std::fprintf(stderr, "matprobe: %s vblanks %llu-%llu file %s\n", f ? "on" : "cannot open", v0, v1, s.substr(0, b).c_str());
        return f != nullptr;
    }();
    if (!on || g_vblank < v0 || g_vblank > v1) return;
    const std::uint32_t r4 = c.r[4];
    auto fl = [&](std::uint32_t a) { std::uint32_t w = m.read32(a); float x; std::memcpy(&x, &w, 4); return x; };
    (void)fl;
    std::fprintf(f, "%llu %d %08x %08x %08x %08x %08x %.4f %.4f %.4f %.3f %.3f %.3f\n", g_vblank, g_frame_tick ? 1 : 0, fn, r4, c.r[5], c.pr, g_task_stack.empty() ? 0u : g_task_stack.back(),
                 static_cast<double>(c.xf[0]), static_cast<double>(c.xf[5]), static_cast<double>(c.xf[10]),
                 static_cast<double>(c.xf[12]), static_cast<double>(c.xf[13]), static_cast<double>(c.xf[14]));
}

// ---- Save states (dream/runtime/state_io.h; dreamcomp, 2026-12-26) ----------------------------------------------------------------------------
// What this file keeps beside the console's memory and what the game's next steps depend on: the save windows and the port's own question, the card
// that is being handed over, the start of an arcade program. What the half steps remember is left out: the first step after loading has no picture
// between two, the next one has. The same goes for everything of the old way of 60 steps, which begins afresh like after a restart of the console.
namespace {
// ---- Who drew what (boot/capture.h; dreamcomp, 2026-12-26) -------------------------------------------------------------------------------
// The lists of the last step, by task (g_slots); for people by the part of the person that drew. The words are the ones the graphics chip is handed.
void port_owners(const std::function<void(const std::uint32_t*, std::size_t, const dream::host::DrawOwner&)>& each) {
    std::vector<std::uint32_t> w;
    const auto sent = [&](const SlotCall& s, std::size_t a, std::size_t b, const dream::host::DrawOwner& o) {  // polygons sent straight to the TA: an address before every eight words
        w.clear();
        for (std::size_t k = a; k + 9 <= std::min(b, s.sent.size()); k += 9)
            if ((s.sent[k] & 0x1F800000u) == 0x10000000u) w.insert(w.end(), &s.sent[k] + 1, &s.sent[k] + 9);
        if (!w.empty()) each(w.data(), w.size(), o);
    };
    for (std::size_t n = 0; n < g_slots_n; ++n) {
        const SlotCall& s = g_slots[n];
        for (const SlotPiece& p : s.pieces) {
            const dream::host::DrawOwner o{s.fn, s.slot, p.fn, p.part};
            sent(s, p.sent_from, p.sent_to, o);
            for (int i = 1; i < 5; ++i)
                if (p.to[i] > p.from[i] && p.to[i] <= s.words[i].size()) each(s.words[i].data() + p.from[i], p.to[i] - p.from[i], o);
        }
        const dream::host::DrawOwner o{s.fn, s.slot, 0, 0};
        sent(s, 0, s.sent.size(), o);
        for (int i = 1; i < 5; ++i)
            if (!s.words[i].empty()) each(s.words[i].data(), s.words[i].size(), o);
    }
}

void port_state(dream::StateIo& s) {
    const auto lists = [&](std::vector<std::vector<dr::Vertex>>& v) {
        std::uint32_t n = static_cast<std::uint32_t>(v.size());
        s(n);
        if (s.loading()) v.assign(s.ok() && n < 4096 ? n : 0, {});
        for (auto& q : v) s.list(q);
    };
    const bool sticks = g_arcade_runs;  // the window has the arcade games' stick layout now
    s(g_save, g_ask, g_menu_sound, g_game_question_up, g_capture_armed, g_quitting, g_vga_notice_skipped);
    s(g_arcade_start, g_arcade_without, g_arcade_runs);
    s(g_card_handing, g_card_handing_since, g_card_failed, g_card_refused, g_card_note_seen, g_save_gathered, g_card_uses, g_card_came, g_card_out_since, g_card_in_since);
    s(g_yesno.have, g_yesno.tex_addr);
    s.list(g_yesno.polys), lists(g_yesno.verts), s.list(g_yesno.texels), lists(g_yesno.hot), lists(g_yesno.cold);
    s(g_closing.tex, g_closing.missing);
    s.list(g_closing.polys), lists(g_closing.verts), s.list(g_closing.letters);
    if (!s.loading()) return;
    g_reboot_reset.forget();
    g_signs = false, g_scene_loaded = true, g_wide_clouds = g_wide_sheet = g_menu_flat = 0;  // wide_page
    g_button = {}, g_button_loaded = true;                      // options_button
    // arcade_sticks sees at the next vblank whether one runs, and sets the stick layout if it is another one than now
    g_arcade_runs = false;
    if (sticks) sticks_now();
    // Loaded while the game ran (by number): numbers of vblanks and steps kept for later belong to the place before
    if (g_sys) g_vblank = g_sys->spg.frames(), g_vblank_at = g_sys->sched.now();  // the parts "clock" and "graphics" have been read before this one
    g_pass += 8;  // nothing half made or remembered of a step is taken for the last one's
    g_fast_busy = 0;
    g_slots_n = 0, g_slot_open = false;
    g_hang_steer = g_hang_rest_gone = 0;
}
}  // namespace
