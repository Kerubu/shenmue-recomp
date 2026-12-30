// A picture mixed with two others, in linear light (dreamcomp, 2026-12-28).
//
// Every colour of `h` goes `part` per cent of the way to the mean of `a` and `b`. Used for an extra picture that the check against flashing holds back as it was drawn (HostControls::extra_net_mix): `a` and `b` are the game's pictures before and after it.
// RGBA, eight bits each; the last byte stays h's. In linear light, because the check works on means in linear light: the mean of a mixed picture is the mix of the means.
#pragma once
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace dream::boot {

// The same for the means the check works on: one colour of them.
inline void mix_means(const std::vector<float>& a, const std::vector<float>& h, const std::vector<float>& b, unsigned part, std::vector<float>& to) {
    const float m = static_cast<float>(part) / 100.0f;
    const std::size_t n = h.size();
    to.resize(n);
    const float *__restrict p = a.data(), *__restrict q = h.data(), *__restrict r = b.data();
    float* __restrict t = to.data();
    for (std::size_t i = 0; i < n; ++i) t[i] = q[i] + m * (0.5f * (p[i] + r[i]) - q[i]);
}

inline void mix_pictures(const std::uint32_t* a, const std::uint32_t* h, const std::uint32_t* b, std::size_t n, unsigned part, std::vector<std::uint32_t>& to) {
    static const std::array<std::uint32_t, 256> linear = [] {
        std::array<std::uint32_t, 256> t{};
        for (int i = 0; i < 256; ++i) {
            const double v = i / 255.0;
            t[static_cast<std::size_t>(i)] = static_cast<std::uint32_t>(std::lround(65535.0 * (v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4))));
        }
        return t;
    }();
    static const std::vector<std::uint8_t> back = [] {
        std::vector<std::uint8_t> t(65536);
        for (int i = 0; i < 65536; ++i) {
            const double v = i / 65535.0;
            t[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(std::lround(255.0 * (v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1 / 2.4) - 0.055)));
        }
        return t;
    }();
    to.resize(n);
    const std::uint32_t own = 200 - 2 * part, both = part;  // of 200
    const std::uint8_t* const code = back.data();
    const auto one = [&](std::uint32_t p, std::uint32_t q, std::uint32_t r) { return std::uint32_t{code[(linear[q & 255] * own + (linear[p & 255] + linear[r & 255]) * both + 100) / 200]}; };
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint32_t p = a[i], q = h[i], r = b[i];
        to[i] = p == q && q == r ? q : one(p, q, r) | one(p >> 8, q >> 8, r >> 8) << 8 | one(p >> 16, q >> 16, r >> 16) << 16 | (q & 0xFF000000u);
    }
}

}  // namespace dream::boot
