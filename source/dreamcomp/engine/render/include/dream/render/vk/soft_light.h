// The limit of light (dreamcomp, 2026-12-29). While the game runs faster than its own clock (the speed key), cuts and bright pictures follow one another several times as
// fast as they were made to. So every picture handed to the window then goes through here, bars, displays and menus with it: the light that is shown moves towards the light
// that is due by no more than a fixed part of full white in one picture, for red, green and blue each. However the game's pictures jump, a point can not brighten or darken
// by a tenth of white faster than that part allows. It is a limit, not a mix of pictures: what stands still is shown as it is.
//
// The window draws into render_pass()/framebuffer() instead of its own while it holds; record() then works out the light and draws it into the window's own pass.
#pragma once

#include <cstdint>

#include "dream/render/vk/resources.h"
#include <vulkan/vulkan.h>

namespace dream::render::vk {

class Context;

class SoftLight {
public:
    SoftLight() = default;
    ~SoftLight();
    SoftLight(const SoftLight&) = delete;
    SoftLight& operator=(const SoftLight&) = delete;

    // Everything for a window of this size and these formats. `depth` is the window's own depth picture. False when the card can not do it (once and for all).
    bool ensure(Context& ctx, VkRenderPass window_pass, VkFormat colour, VkFormat depth_format, VkImageView depth, VkExtent2D extent);
    void destroy();
    [[nodiscard]] bool ready() const noexcept { return framebuffer_ != VK_NULL_HANDLE; }
    [[nodiscard]] VkRenderPass render_pass() const noexcept { return pass_; }
    [[nodiscard]] VkFramebuffer framebuffer() const noexcept { return framebuffer_; }

    // Behind the drawing of a picture. `most`: of full white, in this picture. `afresh`: the picture is taken as it is and the limit counts from the next one on.
    void record(VkCommandBuffer cmd, float most, bool afresh, VkRenderPass window_pass, VkFramebuffer window);

private:
    bool make(Context& ctx, VkRenderPass window_pass, VkFormat colour, VkFormat depth_format, VkImageView depth, VkExtent2D extent);

    VkDevice device_ = VK_NULL_HANDLE;
    VkExtent2D extent_{};
    AttachmentImage scene_;                    // the window's picture as it would be shown
    VkBuffer light_ = VK_NULL_HANDLE;          // what is shown, linear: two words a point
    VkDeviceMemory memory_ = VK_NULL_HANDLE;
    VkRenderPass pass_ = VK_NULL_HANDLE;       // as the window's own, but the picture is read afterwards
    VkFramebuffer framebuffer_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet set_ = VK_NULL_HANDLE;
    VkPipelineLayout pipe_layout_ = VK_NULL_HANDLE;
    VkPipeline move_ = VK_NULL_HANDLE, show_ = VK_NULL_HANDLE;
    bool broken_ = false;
};

}  // namespace dream::render::vk
