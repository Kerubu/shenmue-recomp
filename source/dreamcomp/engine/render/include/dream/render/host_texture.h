// host_texture.h -- pictures of the host's own for a polygon to show (dreamcomp). The address in a texture control word reaches 16 MB, the video memory ends at 8: a word whose address lies behind
// it names one of these. The guest's memory is not touched, and a saved state knows nothing of them.
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

namespace dream::render {

struct HostTexture {
    std::uint32_t width = 0, height = 0;  // as the polygon's TSP word says them
    std::vector<std::uint32_t> pixels;    // RGBA8888, row 0 first
};

// The word that shows picture `n` (0 to 255): not twiddled, not compressed, a colour with its own alpha.
constexpr std::uint32_t host_texture_word(std::uint32_t n) { return 2u << 27 | 1u << 26 | 0x100000u | (n & 0xFFu); }
// Gives picture `n`, once and before the first list that shows it: the renderer keeps what it has read. From any thread.
void set_host_texture(std::uint32_t n, HostTexture picture);
// The picture a word names; none when it names a place in the video memory, or no picture was given.
std::shared_ptr<const HostTexture> host_texture(std::uint32_t tcw);

}  // namespace dream::render
