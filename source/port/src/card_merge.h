// One save of the game put onto another memory card, the rest of that card left as it is (30 December 2026).
//
// The game keeps its four places (Resume, File 1 to 3) in one file, SHENMUE1_000 (80 blocks), and writes all of it from its memory at every save. After a save state, or after the change of the disc
// at the end of one, its memory holds the places of another card than the player's: written straight to the player's card they would go over what is there. So the run goes on on a card of its own, and
// of every save only what is new goes over.
//
// The file: 70 its checksum (16 bits, the console's own), 1792 + 64 k the head of place k (0 Resume, 1 to 3 the files), 2048 + 6144 k its contents, from 26624 what all places share (settings, collected
// things, a mark that is new at every save).
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace card_merge {
using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t kCard = 131072, kBlock = 512, kFile = 80 * kBlock, kHead = 1792, kBody = 2048, kBodySize = 6144, kShared = 26624;
inline unsigned u16(const Bytes& b, std::size_t at) { return b[at] | b[at + 1] << 8; }

struct Card {
    bool formatted = false;
    int files = 0;
    std::size_t entry = 0;            // of the game's file in the directory; 0: not there
    std::vector<unsigned> blocks;     // the game's file, in order
};
inline std::optional<Card> look(const Bytes& c) {
    if (c.size() != kCard) return std::nullopt;
    Card r;
    const std::size_t root = 255 * kBlock;
    if (!std::all_of(c.begin() + root, c.begin() + root + 16, [](std::uint8_t x) { return x == 0x55; })) return r;
    r.formatted = true;
    const unsigned fat = u16(c, root + 0x46);
    unsigned dir = u16(c, root + 0x4A);
    if (fat > 255) return std::nullopt;
    const auto next = [&](unsigned b) { return u16(c, fat * kBlock + 2 * b); };
    for (int left = static_cast<int>(u16(c, root + 0x4C)); left > 0; --left) {
        if (dir > 255) return std::nullopt;
        for (std::size_t e = dir * kBlock; e < (dir + 1) * kBlock; e += 32) {
            if (c[e] != 0x33 && c[e] != 0xCC) continue;
            ++r.files;
            if (std::memcmp(&c[e + 4], "SHENMUE1_000", 12) != 0) continue;
            if (r.entry || u16(c, e + 24) != kFile / kBlock) return std::nullopt;
            r.entry = e;
            unsigned b = u16(c, e + 2);
            for (std::size_t n = 0; n < kFile / kBlock; ++n) {
                if (b >= 200 || std::find(r.blocks.begin(), r.blocks.end(), b) != r.blocks.end()) return std::nullopt;
                r.blocks.push_back(b);
                b = next(b);
            }
            if (b != 0xFFFA) return std::nullopt;
        }
        dir = next(dir);
    }
    return r;
}
inline Bytes file_of(const Bytes& c, const Card& k) {
    Bytes f;
    for (const unsigned b : k.blocks) f.insert(f.end(), c.begin() + b * kBlock, c.begin() + (b + 1) * kBlock);
    return f;
}
inline unsigned checksum(const Bytes& f) {
    unsigned c = 0;
    for (std::size_t i = 0; i < f.size(); ++i) {
        c ^= (i == 70 || i == 71 ? 0u : f[i]) << 8;
        for (int k = 0; k < 8; ++k) c = (c & 0x8000u ? c << 1 ^ 0x1021u : c << 1) & 0xFFFFu;
    }
    return c;
}
inline bool same(const Bytes& a, const Bytes& b, std::size_t at, std::size_t n) { return std::memcmp(&a[at], &b[at], n) == 0; }

enum class What { nothing, merged, whole, refused };
struct Result {
    What what = What::refused;
    std::string why;    // refused: for the log
    unsigned places = 0;  // merged: bit k = place k is new
    Bytes card;         // merged, whole: what is to stand on the player's card
};
// own: the player's card (empty: there is none yet); before, now: the run's card before and after the save; resume: the game's last save window was the one of the Resume File.
inline Result merge(const Bytes& own, const Bytes& before, const Bytes& now, bool resume) {
    const auto no = [](const char* why) { return Result{What::refused, why, 0, {}}; };
    const auto n = look(now), b = look(before);
    if (!n || !b) return no("the card of this run can not be read");
    if (n->blocks.empty()) return {What::nothing, "", 0, {}};
    const Bytes N = file_of(now, *n);
    if (checksum(N) != u16(N, 70)) return no("the file the game has written is not whole");
    const Bytes B = b->blocks.empty() ? Bytes(kFile, 0) : file_of(before, *b);
    if (!b->blocks.empty() && N == B) return {What::nothing, "", 0, {}};
    if (own.empty()) return {What::whole, "", 0, now};
    const auto o = look(own);
    if (!o) return no("the player's card can not be read");
    if (!o->formatted || o->files == 0) return {What::whole, "", 0, now};
    if (o->blocks.empty()) return no("the player's card holds other files and none of this game");
    const Bytes O = file_of(own, *o);
    if (checksum(O) != u16(O, 70)) return no("the game's file on the player's card is not whole");
    unsigned saved = 0, marked = 0;
    for (unsigned k = 0; k < 4; ++k) {
        if (!same(N, B, kBody + kBodySize * k, kBodySize)) saved |= 1u << k;
        else if (!same(N, B, kHead + 64 * k, 64)) marked |= 1u << k;
    }
    if ((saved & (saved - 1u)) != 0) {  // the game's memory held yet another card: only the Resume File can be told apart
        if (!resume || !(saved & 1u)) return no("more than one file is new");
        saved = 1u;
    }
    for (unsigned k = 0; k < 4; ++k)  // a mark (a Resume File that was used) or an emptied place counts only where the player's card holds that very file
        if ((marked >> k & 1u) && same(O, B, kHead + 64 * k, 64) && same(O, B, kBody + kBodySize * k, kBodySize)) saved |= 1u << k;
    Bytes out = O;
    for (unsigned k = 0; k < 4; ++k)
        if (saved >> k & 1u) {
            std::memcpy(&out[kHead + 64 * k], &N[kHead + 64 * k], 64);
            std::memcpy(&out[kBody + kBodySize * k], &N[kBody + kBodySize * k], kBodySize);
        }
    if (!saved) return {What::nothing, "", 0, {}};
    for (std::size_t i = kShared; i < kFile; i += 4)  // shared: what is new since then, word by word
        if (!same(N, B, i, 4)) std::memcpy(&out[i], &N[i], 4);
    const unsigned sum = checksum(out);
    out[70] = static_cast<std::uint8_t>(sum), out[71] = static_cast<std::uint8_t>(sum >> 8);
    Result r{What::merged, "", saved, own};
    for (std::size_t i = 0; i < o->blocks.size(); ++i) std::memcpy(&r.card[o->blocks[i] * kBlock], &out[i * kBlock], kBlock);
    std::memcpy(&r.card[o->entry + 16], &now[n->entry + 16], 8);  // the file's date
    // What came out is read again as the game would.
    const auto t = look(r.card);
    if (!t || t->blocks != o->blocks || t->files != o->files || file_of(r.card, *t) != out || checksum(out) != u16(out, 70)) return no("the new card does not read as it should");
    for (unsigned k = 0; k < 4; ++k) {
        const Bytes& from = saved >> k & 1u ? N : O;
        if (!same(out, from, kHead + 64 * k, 64) || !same(out, from, kBody + kBodySize * k, kBodySize)) return no("the new card does not hold what it should");
    }
    return r;
}
}  // namespace card_merge
