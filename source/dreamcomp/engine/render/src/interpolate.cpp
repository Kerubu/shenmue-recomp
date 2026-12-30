#include "dream/render/interpolate.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace dream::render {

namespace {
int g_half_rate_hint = 0;
}
void set_half_rate_hint(int hint) { g_half_rate_hint = hint; }
int half_rate_hint() { return g_half_rate_hint; }

namespace {

bool same(const Polygon& a, const Polygon& b) {
    return a.count == b.count && a.pcw == b.pcw && a.isp == b.isp && a.tsp == b.tsp &&
           a.tcw == b.tcw && a.tsp1 == b.tsp1 && a.tcw1 == b.tcw1;
}

// A screen position, bit for bit. Neighbouring strips of one model share their edge vertices
// exactly, so this is how a vertex is recognised in another strip (dreamcomp).
struct PosKey {
    std::uint32_t x, y, z;
    bool operator==(const PosKey& o) const { return x == o.x && y == o.y && z == o.z; }
};
struct PosHash {
    std::size_t operator()(const PosKey& k) const {
        std::uint64_t h = k.x * 0x9E3779B97F4A7C15ull;
        h ^= (h >> 29) + k.y * 0xBF58476D1CE4E5B9ull;
        h ^= (h >> 31) + k.z * 0x94D049BB133111EBull;
        return static_cast<std::size_t>(h ^ (h >> 32));
    }
};
PosKey key_of(const Vertex& v) {
    PosKey k;
    std::memcpy(&k.x, &v.x, 4);
    std::memcpy(&k.y, &v.y, 4);
    std::memcpy(&k.z, &v.z, 4);
    return k;
}

}  // namespace

MatchStats match_frames(const Frame& older, const Frame& newer, unsigned window,
                        std::vector<StripPair>& out) {
    out.clear();
    MatchStats st;
    for (std::uint32_t l = 0; l < newer.lists.size(); ++l) {
        const auto& A = older.lists[l];
        const auto& B = newer.lists[l];
        st.strips_a += static_cast<std::uint32_t>(A.size());
        st.strips_b += static_cast<std::uint32_t>(B.size());
        for (const auto& p : B) st.vertices_b += p.count;
        std::size_t i = 0, j = 0;
        while (i < A.size() && j < B.size()) {
            if (same(A[i], B[j])) {
                out.push_back({l, static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(j)});
                ++st.matched;
                st.matched_vertices += B[j].count;
                ++i;
                ++j;
                continue;
            }
            // The nearest resynchronisation: older has extra strips, or newer has new ones.
            std::size_t skip_a = 0, skip_b = 0;
            for (unsigned d = 1; d <= window; ++d) {
                if (i + d < A.size() && same(A[i + d], B[j])) {
                    skip_a = d;
                    break;
                }
                if (j + d < B.size() && same(A[i], B[j + d])) {
                    skip_b = d;
                    break;
                }
            }
            if (skip_a)
                i += skip_a;
            else if (skip_b)
                j += skip_b;
            else {
                ++i;
                ++j;
            }
        }
    }
    return st;
}

bool blend_frames(const Frame& older, const Frame& newer, const BlendOptions& opt,
                  std::vector<StripPair>& pairs, Frame& out, BlendStats& stats) {
    out = newer;
    stats = BlendStats{};
    stats.match = match_frames(older, newer, opt.window, pairs);
    // Camera cut test: the median movement of paired, on-screen first vertices.
    std::vector<float> motion;
    motion.reserve(pairs.size());
    for (const auto& p : pairs) {
        const Vertex& va = older.vertices[older.lists[p.list][p.a].first];
        const Vertex& vb = newer.vertices[newer.lists[p.list][p.b].first];
        if (vb.x >= 0.0f && vb.x <= 640.0f && vb.y >= 0.0f && vb.y <= 480.0f)
            motion.push_back(std::hypot(vb.x - va.x, vb.y - va.y));
    }
    if (!motion.empty()) {
        std::nth_element(motion.begin(), motion.begin() + motion.size() / 2, motion.end());
        stats.median_motion = motion[motion.size() / 2];
    }
    if (stats.median_motion > opt.cut_median) {
        stats.cut = true;
        return false;
    }
    const float t = opt.t;
    // Watertight edges (dreamcomp): a vertex the newer frame has in several strips must land in
    // the same place in all of them, or the in-between frame shows cracks along the seams where
    // strips meet -- a strip left unblended (unpaired, or an implausible jump) next to blended
    // neighbours, or two neighbours paired with older vertices that disagree. The first blended
    // position recorded for a newer-frame position wins and is applied to every copy of it.
    // DREAM_INTERP_SEAMS_OLD=1 turns this off.
    static const bool seams_old = std::getenv("DREAM_INTERP_SEAMS_OLD") != nullptr;
    // Disagreeing seams (dreamcomp, 2026-12-21): the same newer-frame vertex blended to two places
    // by two strips means one of them is paired with the wrong older strip (one vertex is one
    // vertex in both frames). Letting the first blend win dragged the other strip's corner there:
    // a thin spike for one in-between frame (Ryo's collar on Passport's character screen). Both
    // strips are left unblended instead, and every copy of their vertices stays at its newer
    // position. DREAM_INTERP_SEAMS_FIRST=1 keeps first-wins.
    static const bool seams_first = std::getenv("DREAM_INTERP_SEAMS_FIRST") != nullptr;
    struct Moved {
        Vertex v;
        std::uint32_t pair;
    };
    static thread_local std::unordered_map<PosKey, Moved, PosHash> moved;
    static thread_local std::vector<std::uint8_t> bad;
    static thread_local std::unordered_map<PosKey, std::uint8_t, PosHash> pinned;
    pinned.clear();
    moved.clear();
    bad.assign(pairs.size(), 0);
    if (!seams_old) moved.reserve(newer.vertices.size());
    for (std::uint32_t pi = 0; pi < pairs.size(); ++pi) {
        const auto& p = pairs[pi];
        const Polygon& pa = older.lists[p.list][p.a];
        const Polygon& pb = out.lists[p.list][p.b];
        bool ok = true;
        for (std::uint32_t k = 0; k < pb.count && ok; ++k) {
            const Vertex& va = older.vertices[pa.first + k];
            const Vertex& vb = out.vertices[pb.first + k];
            ok = std::isfinite(va.x) && std::isfinite(va.y) && std::isfinite(va.z) &&
                 std::isfinite(vb.x) && std::isfinite(vb.y) && std::isfinite(vb.z) &&
                 std::abs(vb.x - va.x) <= opt.max_jump && std::abs(vb.y - va.y) <= opt.max_jump;
        }
        // Coherence (dreamcomp): a strip of a real moving mesh moves nearly as one piece between
        // two game frames; a strip paired with the wrong older strip (same vertex count, other
        // place in the mesh) has vertices going every which way, and blending it tears or spikes
        // the mesh for one frame (Fuku-san's sleeve and head, 2026-12-20). Such a strip is left
        // at its newer position, which also counts against the frame's confidence below.
        if (ok && opt.max_spread > 0.0f && pb.count > 0) {
            float mx = 0.0f, my = 0.0f;
            for (std::uint32_t k = 0; k < pb.count; ++k) {
                mx += out.vertices[pb.first + k].x - older.vertices[pa.first + k].x;
                my += out.vertices[pb.first + k].y - older.vertices[pa.first + k].y;
            }
            mx /= static_cast<float>(pb.count);
            my /= static_cast<float>(pb.count);
            for (std::uint32_t k = 0; k < pb.count && ok; ++k) {
                const float dx = out.vertices[pb.first + k].x - older.vertices[pa.first + k].x - mx;
                const float dy = out.vertices[pb.first + k].y - older.vertices[pa.first + k].y - my;
                ok = std::abs(dx) <= opt.max_spread && std::abs(dy) <= opt.max_spread;
            }
        }
        if (!ok) {
            ++stats.jumped_strips;
            continue;
        }
        for (std::uint32_t k = 0; k < pb.count; ++k) {
            const Vertex& va = older.vertices[pa.first + k];
            Vertex& vb = out.vertices[pb.first + k];
            const PosKey key = key_of(vb);
            vb.x = va.x + (vb.x - va.x) * t;
            vb.y = va.y + (vb.y - va.y) * t;
            vb.z = va.z + (vb.z - va.z) * t;
            if (!seams_old) {
                const auto [it, fresh] = moved.emplace(key, Moved{vb, pi});
                if (!fresh) {
                    const float d = std::hypot(it->second.v.x - vb.x, it->second.v.y - vb.y);
                    if (d > 1.0f) ++stats.disagreements;
                    // 3 guest px: smaller gaps do not show and are common (rounding, near-still
                    // strips); unblending for them dropped twice as many in-between frames.
                    if (d > 3.0f && !seams_first) bad[pi] = bad[it->second.pair] = 1;
                    if (d > stats.max_disagree) {
                        stats.max_disagree = d;
                        stats.disagree_x = it->second.v.x;
                        stats.disagree_y = it->second.v.y;
                    }
                }
            }
        }
        ++stats.blended_strips;
    }
    // Strips in a disagreement are taken back to their newer positions, and their vertices out of
    // `moved`, so every copy of those vertices (in neighbouring strips too) stays where it is.
    bool any_bad = false;
    if (!seams_old && !seams_first) {
        for (std::uint32_t pi = 0; pi < pairs.size(); ++pi) {
            if (!bad[pi]) continue;
            any_bad = true;
            const Polygon& pb = newer.lists[pairs[pi].list][pairs[pi].b];
            for (std::uint32_t k = 0; k < pb.count; ++k) {
                const PosKey key = key_of(newer.vertices[pb.first + k]);
                moved.erase(key);
                pinned.emplace(key, 1);
            }
            ++stats.reverted_strips;
            --stats.blended_strips;
        }
    }
    std::uint32_t loose = 0;
    if (!seams_old && !moved.empty()) {
        for (std::size_t i = 0; i < out.vertices.size(); ++i) {
            const Vertex& n = newer.vertices[i];
            const auto it = moved.find(key_of(n));
            Vertex& v = out.vertices[i];
            if (it == moved.end()) {
                if (any_bad) {
                    v.x = n.x;
                    v.y = n.y;
                    v.z = n.z;
                }
                // Only what can be seen counts: strips far off screen jump a lot and show nothing.
                // Vertices held back by a disagreement do not count: every copy of them is held
                // back, so the mesh stays closed, and they lag by at most half a game frame.
                if (n.x >= 0.0f && n.x <= 640.0f && n.y >= 0.0f && n.y <= 480.0f &&
                    (!any_bad || pinned.find(key_of(n)) == pinned.end()))
                    ++loose;
                continue;
            }
            v.x = it->second.v.x;
            v.y = it->second.v.y;
            v.z = it->second.v.z;
        }
    }
    // Confidence (dreamcomp): a vertex left at its newer position while the scene around it moves
    // halfway is out of step with its neighbours -- separate meshes cross, decals leave their
    // surfaces, scenery flickers. When more than `max_loose` of the frame's vertices are in that
    // state, the in-between frame is not trusted and the real frame is shown instead.
    stats.loose_vertices = loose;
    if (!seams_old && !out.vertices.empty() &&
        static_cast<float>(loose) > opt.max_loose * static_cast<float>(out.vertices.size())) {
        out = newer;
        stats.untrusted = true;
        return false;
    }
    // Blended depths lie between the two frames': keep the projection range covering both.
    out.min_z = std::min(older.min_z, newer.min_z);
    out.max_z = std::max(older.max_z, newer.max_z);
    return true;
}

}  // namespace dream::render
