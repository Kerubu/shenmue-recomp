// Rendering a frame at the guest's own resolution (WP2.3 step 6).
//
// The renderer draws into an image of its own rather than straight into the window. Two reasons,
// and both matter more than the extra copy costs:
//
//   * The guest expects the frame to end up in video memory, at the address FB_W_SOF1 names. A
//     title that renders geometry and then writes pixels over it, or samples what it just drew as
//     a texture, only works when the rendered frame is really there. That needs the pixels back on
//     the host, which needs somewhere to read them from.
//   * Render size and window size stop being the same number. Drawing at two or four times the
//     guest's resolution is then a change to one argument rather than a change to the design.
//
// The readback is synchronous: record, submit, wait. A frame is a megabyte or so and the guest is
// blocked on the render anyway, which is exactly what the hardware makes it do.
#pragma once

#include <cstdint>
#include <string>

#include "dream/render/vk/context.h"
#include "dream/render/vk/renderer.h"
#include "dream/render/vk/resources.h"
#include "dream/render/vk/small_picture.h"

#include <vulkan/vulkan.h>

namespace dream::render::vk {

class Offscreen {
public:
    Offscreen() = default;
    ~Offscreen();
    Offscreen(const Offscreen&) = delete;
    Offscreen& operator=(const Offscreen&) = delete;

    // Colour and depth attachments at `width` by `height`, a render pass that leaves the colour
    // image ready to copy, and the command buffer and fence used to submit one frame.
    bool create(Context& ctx, std::uint32_t width, std::uint32_t height);
    void destroy();

    // The render pass the renderer's pipelines are built against. Valid after create().
    VkRenderPass render_pass() const noexcept { return render_pass_; }
    VkExtent2D extent() const noexcept { return extent_; }
    std::uint32_t width() const noexcept { return extent_.width; }
    std::uint32_t height() const noexcept { return extent_.height; }

    // Draws one decoded frame and waits for it to finish. Afterwards pixels() holds the result.
    bool render(Renderer& renderer, const Frame& frame, const FrameGeometry& geometry);

    // The last rendered frame as RGBA8888, width() * height() pixels, row 0 at the top. Null
    // before the first successful render().
    // The rendered frame on the host. With `readback` off (dreamcomp's direct present) the copy
    // is made here, on the first call after a render, so anything that needs the pixels --
    // screenshots, F11, overlays, framebuffer write-back -- still gets them, and a frame nobody
    // asks for never leaves the GPU.
    const std::uint32_t* pixels() noexcept;
    // false: render() leaves the colour image ready to sample (sampled_view()) and skips the copy.
    bool readback = true;
    // With `readback` off (dreamcomp): copies the picture to memory as well, in the same submission, and leaves the image ready to sample. pixels() then only waits for the drawing to end, so it may be
    // called on another thread as long as nobody else uses this target.
    bool copy_too = false;
    bool copied() const noexcept { return host_frame_ || have_pixels_; }  // pixels() needs no submission of its own
    // With `readback` off (dreamcomp, 2026-12-29): the small picture of the safety check is worked out together with the picture, on the graphics card (small_picture.h).
    // means() waits for the drawing to end, like pixels(); null when the last picture has none. means_plan(): the plan the last picture's means were made with.
    std::shared_ptr<const SmallPlan> small_plan;
    const float* means() noexcept { return has_means_ && wait() ? small_.means() : nullptr; }
    std::shared_ptr<const SmallPlan> means_plan() const noexcept { return has_means_ ? small_.plan() : nullptr; }
    const std::uint32_t* pixels_again() noexcept;  // testing: the image as it is now, copied once more (only with `readback` off)
    VkImageView sampled_view() const noexcept { return colour_.view(); }
    bool has_frame() const noexcept { return frames > 0; }
    // Save states (dreamcomp, 2026-12-26): puts width() * height() pixels into the image, as if it had been drawn. Only with `writable` set before create().
    bool writable = false;
    bool put(const std::uint32_t* rgba);

    const std::string& error() const noexcept { return error_; }
    std::uint64_t frames = 0;

private:
    Context* ctx_ = nullptr;
    VkExtent2D extent_{};
    AttachmentImage colour_, depth_;
    VkRenderPass render_pass_ = VK_NULL_HANDLE;
    VkFramebuffer framebuffer_ = VK_NULL_HANDLE;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkCommandBuffer cmd_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    HostBuffer readback_;
    HostBuffer put_;  // put()
    SmallPicture small_;
    bool has_means_ = false;
    bool have_pixels_ = false;
    bool copy_to_host();
    // Pipelining (dreamcomp): render() returns once the frame is submitted; the CPU waits for it
    // only when it next needs the command buffer or the pixels.
    bool pending_ = false;
    bool host_frame_ = false;  // the last render already copied the frame to the host
public:
    // Blocks until the last submitted render has finished on the GPU. False on a device timeout.
    bool wait();
    std::string error_;
};

}  // namespace dream::render::vk
