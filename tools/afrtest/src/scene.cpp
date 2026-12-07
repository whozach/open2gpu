// Open2GPU afrtest: synthetic GPU-bound scene. SPDX-License-Identifier: MIT
#include "scene.h"

#include "metrics/submit_trace.h"
#include "vk/check.h"

#include <stdexcept>

namespace afrtest {

namespace {
const uint32_t kVertSpv[] = {
#include "fullscreen.vert.inc"
};
const uint32_t kFragSpv[] = {
#include "scene.frag.inc"
};

struct Push {
    uint32_t frame, steps, width, height;
};

constexpr VkFormat kFormat = VK_FORMAT_R8G8B8A8_UNORM;
}  // namespace

using namespace o2g::core;

SyntheticScene::SyntheticScene(Device& dev, const Config& cfg) : dev_(dev), cfg_(cfg) {
    if (cfg_.inflight == 0) throw std::invalid_argument("inflight must be >= 1");
    VkDevice d = dev_.handle();

    // ---- pipeline
    VkPushConstantRange pcr{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo lci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    lci.pushConstantRangeCount = 1;
    lci.pPushConstantRanges = &pcr;
    O2G_CHECK(vkCreatePipelineLayout(d, &lci, nullptr, &layout_));

    VkShaderModule vs = createShaderModule(dev_, kVertSpv, sizeof kVertSpv);
    VkShaderModule fs = createShaderModule(dev_, kFragSpv, sizeof kFragSpv);
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs;
    stages[0].pName = "main";
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fs;
    stages[1].pName = "main";

    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba{};
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;
    const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;
    VkFormat fmt = kFormat;
    VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.colorAttachmentCount = 1;
    ri.pColorAttachmentFormats = &fmt;

    VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pci.pNext = &ri;
    pci.stageCount = 2;
    pci.pStages = stages;
    pci.pVertexInputState = &vi;
    pci.pInputAssemblyState = &ia;
    pci.pViewportState = &vp;
    pci.pRasterizationState = &rs;
    pci.pMultisampleState = &ms;
    pci.pColorBlendState = &cb;
    pci.pDynamicState = &ds;
    pci.layout = layout_;
    const VkResult pr = vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &pci, nullptr, &pipe_);
    vkDestroyShaderModule(d, vs, nullptr);
    vkDestroyShaderModule(d, fs, nullptr);
    O2G_CHECK(pr);

    // ---- per-frame slots
    VkQueryPoolCreateInfo qci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qci.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qci.queryCount = 2 * cfg_.inflight;
    O2G_CHECK(vkCreateQueryPool(d, &qci, nullptr, &queries_));
    timeline_ = createTimelineSemaphore(dev_, 0);

    slots_.resize(cfg_.inflight);
    for (Slot& s : slots_) {
        s.target = createImage2D(dev_, {cfg_.width, cfg_.height}, kFormat,
                                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                 /*shareWithTransfer=*/true);
        s.cmd = allocateCommandBuffer(dev_, dev_.graphics());
    }
}

SyntheticScene::~SyntheticScene() {
    VkDevice d = dev_.handle();
    vkDeviceWaitIdle(d);
    for (Slot& s : slots_) {
        destroy(dev_, s.target);
        if (s.cmd) vkFreeCommandBuffers(d, dev_.graphics().pool, 1, &s.cmd);
    }
    if (timeline_) vkDestroySemaphore(d, timeline_, nullptr);
    if (queries_) vkDestroyQueryPool(d, queries_, nullptr);
    if (pipe_) vkDestroyPipeline(d, pipe_, nullptr);
    if (layout_) vkDestroyPipelineLayout(d, layout_, nullptr);
}

uint64_t SyntheticScene::vramBytes() const { return dev_.deviceLocalAllocated(); }

const SyntheticScene::Slot& SyntheticScene::slotOf(uint64_t frame) const {
    std::lock_guard<std::mutex> lk(slotMu_);
    for (const Slot& s : slots_)
        if (s.frame == frame) return s;
    throw std::logic_error("frame " + std::to_string(frame) + " is not in the ring");
}

VkImage SyntheticScene::image(uint64_t frame) const { return slotOf(frame).target.image; }

void SyntheticScene::submit(uint64_t frame, uint32_t steps) {
    const uint32_t si = uint32_t(submitted_++ % cfg_.inflight);
    Slot& s = slots_[si];
    {
        std::lock_guard<std::mutex> lk(slotMu_);
        s.frame = frame;
    }

    VkCommandBuffer cb = s.cmd;
    using o2g::core::SubmitCall;
    using o2g::core::SubmitTrace;
    using o2g::core::traceKey;
    const uint64_t devKey = traceKey(dev_.handle());
    {
        SubmitTrace::Call t(SubmitCall::CmdReset, devKey);
        O2G_CHECK(vkResetCommandBuffer(cb, 0));
    }
    SubmitTrace* tr = SubmitTrace::active();
    const int64_t rec0 = tr ? tr->now() : 0;
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    O2G_CHECK(vkBeginCommandBuffer(cb, &bi));

    vkCmdResetQueryPool(cb, queries_, 2 * si, 2);
    vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, queries_, 2 * si);

    // Old contents are never read (no temporal dependency): UNDEFINED discards.
    imageBarrier(cb, s.target.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                 VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_COPY_BIT, 0,
                 VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                 VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

    VkRenderingAttachmentInfo att{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    att.imageView = s.target.view;
    att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;  // full-screen triangle writes every pixel
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rinfo{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rinfo.renderArea = {{0, 0}, {cfg_.width, cfg_.height}};
    rinfo.layerCount = 1;
    rinfo.colorAttachmentCount = 1;
    rinfo.pColorAttachments = &att;
    vkCmdBeginRendering(cb, &rinfo);
    VkViewport viewport{0, 0, float(cfg_.width), float(cfg_.height), 0, 1};
    VkRect2D scissor{{0, 0}, {cfg_.width, cfg_.height}};
    vkCmdSetViewport(cb, 0, 1, &viewport);
    vkCmdSetScissor(cb, 0, 1, &scissor);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_);
    const Push push{uint32_t(frame), steps, cfg_.width, cfg_.height};
    vkCmdPushConstants(cb, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRendering(cb);

    vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, queries_, 2 * si + 1);

    // Leave the frame ready for a copy (to GPU0, or a readback).
    imageBarrier(cb, s.target.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                 VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                 VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
                 VK_ACCESS_2_TRANSFER_READ_BIT);
    O2G_CHECK(vkEndCommandBuffer(cb));
    if (tr) tr->record(SubmitCall::CmdRecord, rec0, tr->now(), devKey, 0);

    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cbi.commandBuffer = cb;
    VkSemaphoreSubmitInfo sig{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    sig.semaphore = timeline_;
    sig.value = frame + 1;
    sig.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 sub{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    sub.commandBufferInfoCount = 1;
    sub.pCommandBufferInfos = &cbi;
    sub.signalSemaphoreInfoCount = 1;
    sub.pSignalSemaphoreInfos = &sig;
    SubmitTrace::Call t(SubmitCall::QueueSubmit, devKey, traceKey(dev_.graphics().queue));
    O2G_CHECK(vkQueueSubmit2(dev_.graphics().queue, 1, &sub, VK_NULL_HANDLE));
}

SyntheticScene::Result SyntheticScene::wait(uint64_t frame, uint64_t timeoutNs) {
    const uint32_t si = uint32_t(&slotOf(frame) - slots_.data());
    if (waitTimeline(dev_, timeline_, frame + 1, timeoutNs) == VK_TIMEOUT)
        throw std::runtime_error(dev_.label() + ": frame " + std::to_string(frame) + " timed out");
    uint64_t ts[2]{};
    O2G_CHECK(vkGetQueryPoolResults(dev_.handle(), queries_, 2 * si, 2, sizeof ts, ts,
                                    sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
    Result r;
    r.frame = frame;
    r.tsBegin = ts[0];
    r.tsEnd = ts[1];
    return r;
}

}  // namespace afrtest
