// See step_target.h.
#include "dream/render/vk/step_target.h"

#include <algorithm>
#include <cmath>

namespace dream::render::vk {

bool StepTarget::create(Context& ctx, std::uint32_t width, std::uint32_t height) {
    destroy();
    ctx_ = &ctx;
    extent_ = {width, height};
    const VkFormat depth_format = pick_depth_format(ctx.physical_device());
    depth_aspect_ = format_has_stencil(depth_format) ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
    if (!width || !height ||
        !colour_.create(ctx, VK_FORMAT_R8G8B8A8_UNORM, extent_, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT) ||
        !depth_.create(ctx, depth_format, extent_, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, depth_aspect_)) {
        error_ = "could not create the attachments of the step target";
        return false;
    }
    // Both passes are compatible with the offscreen target's (offscreen.cpp), so the renderer's pipelines serve here too: the same formats, the same
    // subpass, the same dependency. The first clears, the next ones go on with what is there.
    for (int k = 0; k < 2; ++k) {
        VkAttachmentDescription a[2]{};
        a[0].format = VK_FORMAT_R8G8B8A8_UNORM;
        a[0].samples = VK_SAMPLE_COUNT_1_BIT;
        a[0].loadOp = k ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
        a[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        a[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        a[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        a[0].initialLayout = k ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        a[0].finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        a[1].format = depth_format;
        a[1].samples = VK_SAMPLE_COUNT_1_BIT;
        a[1].loadOp = k ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
        a[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        a[1].stencilLoadOp = a[1].loadOp;
        a[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
        a[1].initialLayout = k ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        a[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        const VkAttachmentReference colour{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}, depth{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &colour;
        subpass.pDepthStencilAttachment = &depth;
        VkSubpassDependency after{};
        after.srcSubpass = 0;
        after.dstSubpass = VK_SUBPASS_EXTERNAL;
        after.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        after.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        after.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
        after.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        VkRenderPassCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        ci.attachmentCount = 2;
        ci.pAttachments = a;
        ci.subpassCount = 1;
        ci.pSubpasses = &subpass;
        ci.dependencyCount = 1;
        ci.pDependencies = &after;
        if (vkCreateRenderPass(ctx.device(), &ci, nullptr, k ? &next_ : &first_) != VK_SUCCESS) {
            error_ = "vkCreateRenderPass failed for the step target";
            return false;
        }
    }
    const VkImageView views[2] = {colour_.view(), depth_.view()};
    VkFramebufferCreateInfo fb{};
    fb.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fb.renderPass = first_;
    fb.attachmentCount = 2;
    fb.pAttachments = views;
    fb.width = width;
    fb.height = height;
    fb.layers = 1;
    VkCommandPoolCreateInfo cp{};
    cp.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cp.queueFamilyIndex = ctx.queue_family();
    cp.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkFenceCreateInfo fc{};
    fc.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (vkCreateFramebuffer(ctx.device(), &fb, nullptr, &framebuffer_) != VK_SUCCESS || vkCreateCommandPool(ctx.device(), &cp, nullptr, &pool_) != VK_SUCCESS ||
        vkCreateFence(ctx.device(), &fc, nullptr, &fence_) != VK_SUCCESS) {
        error_ = "could not create the step target";
        return false;
    }
    VkCommandBufferAllocateInfo ca{};
    ca.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ca.commandPool = pool_;
    ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ca.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(ctx.device(), &ca, &cmd_) != VK_SUCCESS) {
        error_ = "vkAllocateCommandBuffers failed for the step target";
        return false;
    }
    return true;
}

void StepTarget::destroy() {
    if (ctx_ && ctx_->device()) {
        VkDevice dev = ctx_->device();
        ctx_->wait_idle();
        if (fence_) vkDestroyFence(dev, fence_, nullptr);
        if (pool_) vkDestroyCommandPool(dev, pool_, nullptr);
        if (framebuffer_) vkDestroyFramebuffer(dev, framebuffer_, nullptr);
        if (first_) vkDestroyRenderPass(dev, first_, nullptr);
        if (next_) vkDestroyRenderPass(dev, next_, nullptr);
    }
    fence_ = VK_NULL_HANDLE, pool_ = VK_NULL_HANDLE, cmd_ = VK_NULL_HANDLE, framebuffer_ = VK_NULL_HANDLE, first_ = next_ = VK_NULL_HANDLE;
    colour_.destroy();
    depth_.destroy();
    chunks_.clear();
    ctx_ = nullptr;
}

bool StepTarget::room(VkDeviceSize bytes) {
    if (!chunks_.empty() && used_ + bytes <= kChunk)
        return true;
    chunks_.emplace_back();
    used_ = 0;
    if (chunks_.size() <= 24 && chunks_.back().ensure(*ctx_, kChunk, VK_BUFFER_USAGE_TRANSFER_DST_BIT))
        return true;
    chunks_.pop_back();
    failed_ = true;
    error_ = "no memory left for the steps of this picture";
    return false;
}

// Inside the render pass, right after a draw call: ends the pass, copies the rectangle, goes on. What is bound (pipeline, textures, buffers, viewport,
// scissor, push constants) belongs to the command buffer and stays.
void StepTarget::after(VkCommandBuffer cmd, const Renderer::Drawn& d, const Frame& frame, const FrameGeometry& geometry) {
    Step s;
    s.poly = d.poly;
    s.first = d.first, s.count = d.count, s.blended = d.blended, s.alpha_test = d.alpha_test, s.occluder = d.occluder;
    float x0 = 0, y0 = 0, x1 = static_cast<float>(extent_.width), y1 = static_cast<float>(extent_.height);
    if (d.poly) {
        x0 = y0 = 1e30f, x1 = y1 = -1e30f;
        for (std::uint32_t i = d.first; i < d.first + d.count; ++i) {
            const Vertex& v = frame.vertices[i];
            x0 = std::min(x0, v.x), y0 = std::min(y0, v.y), x1 = std::max(x1, v.x), y1 = std::max(y1, v.y);
        }
        const float sx = static_cast<float>(extent_.width) / geometry.width, sy = static_cast<float>(extent_.height) / geometry.height;
        x0 = (x0 - geometry.left) * sx, x1 = (x1 - geometry.left) * sx, y0 = (y0 - geometry.top) * sy, y1 = (y1 - geometry.top) * sy;
    }
    const auto clamp = [](float v, std::uint32_t most) { return static_cast<std::int32_t>(std::clamp(v, 0.0f, static_cast<float>(most))); };
    const std::int32_t left = clamp(std::floor(x0) - 1, extent_.width), top = clamp(std::floor(y0) - 1, extent_.height);
    const std::int32_t right = clamp(std::ceil(x1) + 1, extent_.width), bottom = clamp(std::ceil(y1) + 1, extent_.height);
    Copy c{0, 0, {{left, top}, {static_cast<std::uint32_t>(std::max(0, right - left)), static_cast<std::uint32_t>(std::max(0, bottom - top))}}};
    const VkDeviceSize bytes = 4ull * c.rect.extent.width * c.rect.extent.height;
    if (!bytes || d.occluder || failed_ || !room(bytes)) {  // off the screen, or depth only: the picture cannot be other than before
        c.rect.extent = {0, 0};
        steps.push_back(s);
        copies_.push_back(c);
        return;
    }
    c.buffer = chunks_.size() - 1, c.at = used_;
    used_ += bytes;
    vkCmdEndRenderPass(cmd);
    VkBufferImageCopy r{};
    r.bufferOffset = c.at;
    r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    r.imageOffset = {left, top, 0};
    r.imageExtent = {c.rect.extent.width, c.rect.extent.height, 1};
    vkCmdCopyImageToBuffer(cmd, colour_.image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, chunks_.back().handle(), 1, &r);
    VkImageMemoryBarrier b[2]{};
    b[0].sType = b[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    b[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    b[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b[0].newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    b[0].image = colour_.image();
    b[0].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    b[1].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    b[1].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    b[1].oldLayout = b[1].newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    b[1].image = depth_.image();
    b[1].subresourceRange = {depth_aspect_, 0, 1, 0, 1};
    for (auto& i : b) i.srcQueueFamilyIndex = i.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, 0, 0,
                         nullptr, 0, nullptr, 2, b);
    VkRenderPassBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    bi.renderPass = next_;
    bi.framebuffer = framebuffer_;
    bi.renderArea.extent = extent_;
    vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
    steps.push_back(s);
    copies_.push_back(c);
}

bool StepTarget::render(Renderer& renderer, const Frame& frame, const FrameGeometry& geometry) {
    steps.clear(), rgb.clear(), copies_.clear();
    chunks_.clear();
    used_ = 0, failed_ = false;
    if (!ctx_ || !cmd_)
        return false;
    vkResetCommandBuffer(cmd_, 0);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(cmd_, &bi) != VK_SUCCESS)
        return false;
    renderer.prepare(cmd_, frame);
    VkClearValue clears[2]{};
    clears[0].color = {{0.0f, 0.0f, 0.0f, 1.0f}};
    clears[1].depthStencil = {0.0f, 0};
    VkRenderPassBeginInfo rp{};
    rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rp.renderPass = first_;
    rp.framebuffer = framebuffer_;
    rp.renderArea.extent = extent_;
    rp.clearValueCount = 2;
    rp.pClearValues = clears;
    vkCmdBeginRenderPass(cmd_, &rp, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(extent_.width), static_cast<float>(extent_.height), 0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, extent_};
    vkCmdSetViewport(cmd_, 0, 1, &viewport);
    vkCmdSetScissor(cmd_, 0, 1, &scissor);
    renderer.after_draw = [&](VkCommandBuffer cmd, const Renderer::Drawn& d) { after(cmd, d, frame, geometry); };
    renderer.draw(cmd_, frame, geometry, extent_);
    renderer.after_draw = nullptr;
    vkCmdEndRenderPass(cmd_);
    if (vkEndCommandBuffer(cmd_) != VK_SUCCESS)
        return false;
    vkResetFences(ctx_->device(), 1, &fence_);
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd_;
    if (ctx_->submit(si, fence_) != VK_SUCCESS || vkWaitForFences(ctx_->device(), 1, &fence_, VK_TRUE, 20'000'000'000ull) != VK_SUCCESS) {
        error_ = "the graphics card did not finish the steps of this picture";
        return false;
    }
    // What each step really changed.
    now_.assign(static_cast<std::size_t>(extent_.width) * extent_.height, 0xFF000000u);
    for (std::size_t i = 0; i < steps.size(); ++i) {
        const Copy& c = copies_[i];
        if (!c.rect.extent.width)
            continue;
        const auto* px = reinterpret_cast<const std::uint32_t*>(static_cast<const std::uint8_t*>(chunks_[c.buffer].mapped()) + c.at);
        const std::uint32_t w = c.rect.extent.width, h = c.rect.extent.height, left = static_cast<std::uint32_t>(c.rect.offset.x), top = static_cast<std::uint32_t>(c.rect.offset.y);
        std::uint32_t x0 = w, y0 = h, x1 = 0, y1 = 0, n = 0;
        for (std::uint32_t y = 0; y < h; ++y) {
            const std::uint32_t* was = &now_[static_cast<std::size_t>(top + y) * extent_.width + left];
            for (std::uint32_t x = 0; x < w; ++x)
                if ((px[y * w + x] ^ was[x]) & 0xFFFFFFu) x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = y, ++n;
        }
        Step& s = steps[i];
        s.changed = n;
        s.at = rgb.size();
        if (n) s.x = static_cast<std::uint16_t>(left + x0), s.y = static_cast<std::uint16_t>(top + y0), s.w = static_cast<std::uint16_t>(x1 - x0 + 1), s.h = static_cast<std::uint16_t>(y1 - y0 + 1);
        for (std::uint32_t y = y0; n && y <= y1; ++y)
            for (std::uint32_t x = x0; x <= x1; ++x) {
                const std::uint32_t p = px[y * w + x];
                rgb.push_back(static_cast<std::uint8_t>(p)), rgb.push_back(static_cast<std::uint8_t>(p >> 8)), rgb.push_back(static_cast<std::uint8_t>(p >> 16));
            }
        for (std::uint32_t y = 0; y < h; ++y) std::copy_n(px + static_cast<std::size_t>(y) * w, w, &now_[static_cast<std::size_t>(top + y) * extent_.width + left]);
    }
    chunks_.clear();
    return !failed_;
}

}  // namespace dream::render::vk
