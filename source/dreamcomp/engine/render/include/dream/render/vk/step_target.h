// A frame drawn in single steps (dreamcomp, 2026-12-26; the F9 capture, runtime/boot/capture.h): after every draw call the rectangle it can have
// touched is copied out, so that the picture can be followed from the first strip to the last. A target of its own beside the one whose picture is shown:
// nothing of that one changes. One submission for the whole frame; the render pass is ended and taken up again between two draw calls.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "dream/render/vk/context.h"
#include "dream/render/vk/renderer.h"
#include "dream/render/vk/resources.h"

#include <vulkan/vulkan.h>

namespace dream::render::vk {

class StepTarget {
public:
    // One draw call: what drew, and where in the picture something is other than before it (w = 0: nothing).
    struct Step {
        const Polygon* poly = nullptr;  // null: the shadow volumes, all of them together
        std::uint32_t first = 0, count = 0;  // its vertices in Frame::vertices
        bool blended = false, alpha_test = false, occluder = false;
        std::uint16_t x = 0, y = 0, w = 0, h = 0;  // the changed rectangle
        std::uint32_t changed = 0;  // points in it that are other than before
        std::size_t at = 0;         // where its w * h * 3 bytes lie in `rgb`
    };
    StepTarget() = default;
    ~StepTarget() { destroy(); }
    StepTarget(const StepTarget&) = delete;
    StepTarget& operator=(const StepTarget&) = delete;

    bool create(Context& ctx, std::uint32_t width, std::uint32_t height);
    void destroy();
    // Draws the frame; steps, rgb and last() then hold the result. `renderer` must be the one the frame has just been drawn with: its textures are taken as they are.
    bool render(Renderer& renderer, const Frame& frame, const FrameGeometry& geometry);

    std::vector<Step> steps;
    std::vector<std::uint8_t> rgb;                 // the changed rectangles, one after the other, three bytes a point
    const std::vector<std::uint32_t>& last() const noexcept { return now_; }  // the finished picture, RGBA8888
    std::uint32_t width() const noexcept { return extent_.width; }
    std::uint32_t height() const noexcept { return extent_.height; }
    const std::string& error() const noexcept { return error_; }

private:
    struct Copy { std::size_t buffer; VkDeviceSize at; VkRect2D rect; };
    void after(VkCommandBuffer cmd, const Renderer::Drawn& d, const Frame& frame, const FrameGeometry& geometry);
    bool room(VkDeviceSize bytes);
    static constexpr VkDeviceSize kChunk = 64ull << 20;
    Context* ctx_ = nullptr;
    VkExtent2D extent_{};
    AttachmentImage colour_, depth_;
    VkRenderPass first_ = VK_NULL_HANDLE, next_ = VK_NULL_HANDLE;
    VkFramebuffer framebuffer_ = VK_NULL_HANDLE;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkCommandBuffer cmd_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    VkImageAspectFlags depth_aspect_ = 0;
    std::vector<HostBuffer> chunks_;
    VkDeviceSize used_ = 0;
    std::vector<Copy> copies_;
    std::vector<std::uint32_t> now_;
    bool failed_ = false;
    std::string error_;
};

}  // namespace dream::render::vk
