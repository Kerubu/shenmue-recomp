#include "marks.h"

#ifdef DREAMCOMP_PRE_RELEASE
#include <SDL3/SDL_filesystem.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

#include "dream/runtime/host_ext.h"
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "imstb_truetype.h"

namespace dreamcomp::frontend {
namespace {

std::filesystem::path beside() {
    const char* const base = SDL_GetBasePath();
    return base ? std::filesystem::path(reinterpret_cast<const char8_t*>(base)) : std::filesystem::path();
}
// The text in white with a dark edge, as premultiplied RGBA; `cover` of it hides the game.
dream::host::Mark write(const std::string& text, float high, float cover) {
    static const std::vector<unsigned char> file = [] {
        std::ifstream in(beside() / "frontend" / "fonts" / "Inter-Regular.ttf", std::ios::binary);
        return std::vector<unsigned char>(std::istreambuf_iterator<char>(in), {});
    }();
    dream::host::Mark mark;
    stbtt_fontinfo font;
    if (file.size() < 1000 || !stbtt_InitFont(&font, file.data(), 0)) return mark;
    const float size = stbtt_ScaleForPixelHeight(&font, high);
    int up = 0, down = 0, gap = 0;
    stbtt_GetFontVMetrics(&font, &up, &down, &gap);
    float wide = 0;
    const auto step = [&](std::size_t i) {
        int a = 0, l = 0;
        stbtt_GetCodepointHMetrics(&font, text[i], &a, &l);
        return size * static_cast<float>(a + (i + 1 < text.size() ? stbtt_GetCodepointKernAdvance(&font, text[i], text[i + 1]) : 0));
    };
    for (std::size_t i = 0; i < text.size(); ++i) wide += step(i);
    const int edge = std::max(1, static_cast<int>(high / 18.0f + 0.5f)), w = static_cast<int>(std::ceil(wide)) + 2 * edge + 2, h = static_cast<int>(std::ceil(high)) + 2 * edge + 2;
    std::vector<float> light(static_cast<std::size_t>(w) * h);
    float x = static_cast<float>(edge);
    for (std::size_t i = 0; i < text.size(); ++i) {
        int bw = 0, bh = 0, bx = 0, by = 0;
        const float whole = std::floor(x);
        unsigned char* const b = stbtt_GetCodepointBitmapSubpixel(&font, size, size, x - whole, 0, text[i], &bw, &bh, &bx, &by);
        for (int j = 0; b && j < bh; ++j)
            for (int k = 0; k < bw; ++k) {
                const int X = static_cast<int>(whole) + bx + k, Y = edge + static_cast<int>(size * static_cast<float>(up)) + by + j;
                if (X >= 0 && X < w && Y >= 0 && Y < h) light[static_cast<std::size_t>(Y) * w + X] = std::max(light[static_cast<std::size_t>(Y) * w + X], static_cast<float>(b[j * bw + k]) / 255.0f);
            }
        stbtt_FreeBitmap(b, nullptr);
        x += step(i);
    }
    mark.w = static_cast<std::uint32_t>(w), mark.h = static_cast<std::uint32_t>(h), mark.rgba.resize(light.size());
    for (int y = 0; y < h; ++y)
        for (int k = 0; k < w; ++k) {
            const float l = light[static_cast<std::size_t>(y) * w + k];
            const float d = k >= edge && y >= edge ? light[static_cast<std::size_t>(y - edge) * w + k - edge] : 0.0f;
            const auto grey = static_cast<std::uint32_t>(255.0f * cover * l + 0.5f), solid = static_cast<std::uint32_t>(255.0f * cover * (l + (1.0f - l) * 0.6f * d) + 0.5f);
            mark.rgba[static_cast<std::size_t>(y) * w + k] = grey * 0x010101u | solid << 24;
        }
    return mark;
}

}  // namespace

void pre_release_mark() {
    dream::host::host_controls().marks = [](std::uint32_t w, std::uint32_t h) -> const std::vector<dream::host::Mark>& {
        static std::vector<dream::host::Mark> marks(1);
        static std::uint32_t was_w = 0, was_h = 0;
        static std::uint64_t made = 0;
        if (w != was_w || h != was_h) {
            was_w = w, was_h = h;
            const float high = static_cast<float>(h);
            dream::host::Mark& k = marks[0];
            k = write("Pre-Release", std::max(11.0f, high * 0.024f), 0.45f);
            k.made = ++made;
            k.x = static_cast<int>(w) - static_cast<int>(k.w) - static_cast<int>(high * 0.006f), k.y = static_cast<int>(h) - static_cast<int>(k.h) - static_cast<int>(high * 0.002f);
        }
        return marks;
    };
}

}  // namespace dreamcomp::frontend
#endif
