// The small picture the safety check for extra pictures looks at (runtime/boot/flash_net.h: 240 to 320 by 180 weighted means of the linear colours), worked out by the
// graphics card in the same submission that draws the picture (dreamcomp, 2026-12-29). Copying the whole picture to memory and adding it up there took the time of a
// shown picture and more at five times the console's resolution, on one thread; here it costs next to nothing at any resolution, and the means are the same to the bit.
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "dream/render/vk/resources.h"

#include <vulkan/vulkan.h>

namespace dream::render::vk {

class Context;

// Which points of a picture each mean is made of, as the shaders read it (shaders/small_down.comp).
struct SmallPlan {
    std::uint32_t width = 0, height = 0;    // the picture's
    std::uint32_t across = 0, down = 0;     // how many means
    std::uint32_t most_x = 0, most_y = 0;   // weights kept for each
    std::vector<std::uint32_t> words;       // 256 linear values; first, count and weights of the rows, then of the columns (floats by their bits)
};

class SmallPicture {
public:
    SmallPicture() = default;
    ~SmallPicture();
    SmallPicture(const SmallPicture&) = delete;
    SmallPicture& operator=(const SmallPicture&) = delete;

    // Records the work for `picture`, which is ready to be sampled by compute shaders. False: this card or this plan can't; nothing was recorded then.
    // Call it only while nothing recorded here before is still running.
    bool record(Context& ctx, VkCommandBuffer cmd, VkImageView picture, std::shared_ptr<const SmallPlan> plan);
    // across * down reds, then as many greens, then blues. Valid once the submission has ended.
    const float* means() const noexcept { return static_cast<const float*>(out_.mapped()); }
    const std::shared_ptr<const SmallPlan>& plan() const noexcept { return plan_; }
    void destroy();

private:
    struct Pipes;  // the shaders, shared by all
    struct Local {  // memory of the card's own
        VkDevice device = VK_NULL_HANDLE;
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
        bool ensure(const Context& ctx, VkDeviceSize bytes);
        void destroy();
    };
    std::shared_ptr<Pipes> pipes_;
    VkDevice device_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet set_ = VK_NULL_HANDLE;
    VkImageView view_ = VK_NULL_HANDLE;
    Local words_, columns_;
    HostBuffer out_;
    std::shared_ptr<const SmallPlan> plan_;
    bool broken_ = false;
};

}  // namespace dream::render::vk
