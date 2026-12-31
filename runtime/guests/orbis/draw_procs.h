#ifndef RL_ORBIS_DRAW_PROCS_H
#define RL_ORBIS_DRAW_PROCS_H

#include "vkdev.h"
#include "vkacct_native.h"

#define DRAW_PROCS(X) \
    X(CreateSampler) X(DestroySampler) X(CreateImage) X(GetImageMemoryRequirements) X(AllocateMemory) X(BindImageMemory) X(CreateImageView) \
    X(CreateRenderPass) X(CreateFramebuffer) X(CreateShaderModule) X(CreatePipelineLayout) X(CreateGraphicsPipelines) \
    X(CreateComputePipelines) X(CmdDispatch) \
    X(CreateCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer) X(CmdPipelineBarrier) X(CmdCopyBufferToImage) \
    X(CmdBeginRenderPass) X(CmdBindPipeline) X(CmdDraw) X(CmdEndRenderPass) X(CmdCopyImageToBuffer) X(EndCommandBuffer) \
    X(CmdBindIndexBuffer) X(CmdDrawIndexed) X(DestroyRenderPass) X(DestroyFramebuffer) X(DestroyImageView)

#define DRAW_SLOT(name) DRAW_SLOT_##name,
enum {
    DRAW_PROCS(DRAW_SLOT)
    DRAW_SLOT_CmdClearColorImage,
    DRAW_SLOT_CmdDrawIndexedIndirect,
    DRAW_PROC_COUNT
};
#undef DRAW_SLOT

void rl_orbis_draw_load(rlvk_dev *v);

static inline bool draw_procs_ready(const rlvk_dev *v)
{
    return v->extra.owner == v && v->extra.load == rl_orbis_draw_load && v->extra.device == v->device &&
           v->extra.resolver == v->vkGetDeviceProcAddr;
}

#define DRAW_PROC(v, name)                                                                                         \
    (draw_procs_ready(v) ? (v)->extra.entries[DRAW_SLOT_##name]                                                    \
                         : rl_vkacct_native((v)->vkGetDeviceProcAddr((v)->device, "vk" #name)))

#endif
