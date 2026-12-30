// Geometry interpolation between two consecutive display lists (dreamcomp addition).
//
// Dreamcast games transform vertices on the CPU, so a display list holds screen-space geometry and
// no matrices. To draw a frame between two game frames, each strip of the newer frame is paired
// with the same strip of the older one and their vertex positions are blended. Strips carry no
// identity; pairing relies on games emitting their scene in a stable order, which
// docs/INTERPOLATION.md (dreamcomp) measures per game. A strip pairs with one of the same signature
// -- the parameter words (PCW/ISP/TSP/TCW) and vertex count -- in submission order, skipping at most
// `window` unmatched strips on either side (objects appearing, disappearing or clipped differently).
#pragma once

#include <cstdint>
#include <vector>

#include "dream/render/display_list.h"

namespace dream::render {

struct StripPair {
    std::uint32_t list = 0;  // list index
    std::uint32_t a = 0;     // polygon index in the older frame's list
    std::uint32_t b = 0;     // polygon index in the newer frame's list
};

struct MatchStats {
    std::uint32_t strips_a = 0, strips_b = 0, matched = 0;
    std::uint32_t vertices_b = 0, matched_vertices = 0;
};

MatchStats match_frames(const Frame& older, const Frame& newer, unsigned window,
                        std::vector<StripPair>& out);

struct BlendOptions {
    float t = 0.5f;               // 0 = older, 1 = newer
    unsigned window = 8;          // match lookahead
    float max_jump = 64.0f;       // a paired vertex moving further (guest px) is not blended
    float cut_median = 40.0f;     // median movement above this: a camera cut, no blending at all
    float max_loose = 0.0f;       // share of vertices left unblended above which the frame is not blended (dreamcomp)
    float max_spread = 0.0f;      // a strip whose vertices move this far apart (guest px) is not blended; 0 = off (dreamcomp)
};

struct BlendStats {
    MatchStats match;
    std::uint32_t blended_strips = 0, jumped_strips = 0;
    float median_motion = 0.0f;
    bool cut = false;
    bool untrusted = false;           // too many unblended vertices (dreamcomp)
    std::uint32_t loose_vertices = 0;
    // Shared vertices whose blended positions disagree between the strips that hold them
    // (dreamcomp): more than 1 guest px apart, the largest gap, and where it is.
    std::uint32_t disagreements = 0;
    std::uint32_t reverted_strips = 0;  // strips left unblended because of a disagreement
    float max_disagree = 0.0f, disagree_x = 0.0f, disagree_y = 0.0f;
};

// `out` becomes `newer` with every paired, plausibly moving strip's positions (x, y and 1/w)
// blended towards `older`. Texture coordinates and colours come from `newer`. Returns false (and
// leaves `out` equal to `newer`) on a camera cut. `pairs` is scratch storage, kept by the caller.
bool blend_frames(const Frame& older, const Frame& newer, const BlendOptions& opt,
                  std::vector<StripPair>& pairs, Frame& out, BlendStats& stats);

// Half-rate smoothing (dreamcomp, 2026-12-23): a port whose game runs one frame per vblank but
// moves some things only every second frame (Shenmue I at 60 fps, its characters held at their
// 30 fps steps) says, from its on_frame hook, which renders are key frames (1: the things held at
// 30 took their step) and which are in-between (2). The presenter then draws, one vblank late,
// each key frame and between two key frames their blend at t = 0.5, so the held things move in
// 60 even steps. 0 (default): no hint, nothing changes.
void set_half_rate_hint(int hint);
int half_rate_hint();

}  // namespace dream::render
