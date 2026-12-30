// See host_texture.h.
#include "dream/render/host_texture.h"

#include <mutex>
#include <unordered_map>
#include <utility>

namespace dream::render {
namespace {
std::mutex g_lock;
std::unordered_map<std::uint32_t, std::shared_ptr<const HostTexture>> g_pictures;
}  // namespace

void set_host_texture(std::uint32_t n, HostTexture picture) {
    auto p = std::make_shared<const HostTexture>(std::move(picture));
    std::lock_guard<std::mutex> lock(g_lock);
    g_pictures[host_texture_word(n)] = std::move(p);
}

std::shared_ptr<const HostTexture> host_texture(std::uint32_t tcw) {
    if (!(tcw & 0x100000u)) return nullptr;
    std::lock_guard<std::mutex> lock(g_lock);
    const auto it = g_pictures.find(tcw);
    return it == g_pictures.end() ? nullptr : it->second;
}

}  // namespace dream::render
