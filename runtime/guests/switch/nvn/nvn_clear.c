#include "nvn_memory.h"
/**
 * @file nvn_clear.c
 * @brief Partial clears. Vulkan's attachment clear has no write masks; a triangle lets the attachment unit merge
 * the selected components or stencil bits, including multisample and sRGB targets, without reading texels on the CPU.
 */
#include "nvn_clear_spv.h"
#include "nvn_vk.h"

#include <stdlib.h>

/** @brief Device-lifetime pipelines. Zero color mask identifies stencil, with its mask and reference dynamic. */
typedef struct clear_pipe {
    VkFormat format;
    VkSampleCountFlagBits samples;
    uint32_t mask;
    VkPipeline pipeline;
    struct clear_pipe *next;
} clear_pipe;

static clear_pipe *pipes;
static VkPipelineLayout layout;
static VkShaderModule vert, frag[3];

static VkShaderModule shader(const uint32_t *code, size_t size)
{
    VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size,
                                    .pCode = code };
    VkShaderModule module;
    return VK(vkCreateShaderModule)(g.dev, &ci, NULL, &module) == VK_SUCCESS ? module : NULL;
}

static VkPipeline pipeline_of(VkFormat format, VkSampleCountFlagBits samples, uint32_t mask)
{
    for (clear_pipe *p = pipes; p; p = p->next)
        if (p->format == format && p->samples == samples && p->mask == mask)
            return p->pipeline;
    if (!layout) {
        VkPushConstantRange range = { VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16 };
        VkPipelineLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                          .pushConstantRangeCount = 1, .pPushConstantRanges = &range };
        if (VK(vkCreatePipelineLayout)(g.dev, &li, NULL, &layout) != VK_SUCCESS)
            return NULL;
    }
    if (!vert)
        vert = shader(clear_vert, sizeof clear_vert);
    uint32_t kind = nvn_vk_format_kind(format);
    if (mask && !frag[kind]) {
        static const uint32_t *const code[] = { clear_vec4, clear_ivec4, clear_uvec4 };
        static const size_t sizes[] = { sizeof clear_vec4, sizeof clear_ivec4, sizeof clear_uvec4 };
        frag[kind] = shader(code[kind], sizes[kind]);
    }
    if (!vert || (mask && !frag[kind]))
        return NULL;
    VkPipelineShaderStageCreateInfo stages[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = vert, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = frag[kind], .pName = "main" },
    };
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                  .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkPipelineViewportStateCreateInfo vp = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                             .viewportCount = 1, .scissorCount = 1 };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                  .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1.0f };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                .rasterizationSamples = samples };
    VkPipelineColorBlendAttachmentState ba = { .colorWriteMask = mask };
    VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                               .attachmentCount = mask ? 1 : 0, .pAttachments = &ba };
    VkStencilOpState replace = { .compareOp = VK_COMPARE_OP_ALWAYS, .passOp = VK_STENCIL_OP_REPLACE };
    VkPipelineDepthStencilStateCreateInfo ds = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
                                                 .stencilTestEnable = !mask, .front = replace, .back = replace };
    VkDynamicState states[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE };
    VkPipelineDynamicStateCreateInfo dyn = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                             .dynamicStateCount = mask ? 2 : 4, .pDynamicStates = states };
    VkPipelineRenderingCreateInfo ri = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                         .colorAttachmentCount = cb.attachmentCount, .pColorAttachmentFormats = &format,
                                         .depthAttachmentFormat = mask ? VK_FORMAT_UNDEFINED : format,
                                         .stencilAttachmentFormat = mask ? VK_FORMAT_UNDEFINED : format };
    VkGraphicsPipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri,
                                        .stageCount = mask ? 2 : 1, .pStages = stages, .pVertexInputState = &vi,
                                        .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs,
                                        .pMultisampleState = &ms, .pDepthStencilState = &ds, .pColorBlendState = &cb,
                                        .pDynamicState = &dyn, .layout = layout };
    clear_pipe *p = malloc(sizeof *p);
    if (!p)
        return NULL;
    *p = (clear_pipe){ .format = format, .samples = samples, .mask = mask, .next = pipes };
    if (VK(vkCreateGraphicsPipelines)(g.dev, NULL, 1, &ci, NULL, &p->pipeline) != VK_SUCCESS) {
        free(p);
        return NULL;
    }
    pipes = p;
    return p->pipeline;
}

bool nvn_clear_draw(const nvn_gfx *st, const rt *target, VkRect2D rect, const uint8_t *color, uint32_t mask,
                    uint32_t stencil)
{
    VkFormat f = target->format ? target->format : target->v->format;
    VkPipeline p = pipeline_of(f, nvn_vk_sample_bits(&target->v->d), color ? mask : 0);
    if (!p)
        return false;
    VkViewport vp = { (float)rect.offset.x, (float)rect.offset.y, (float)rect.extent.width, (float)rect.extent.height,
                      0, 1 };
    nvn_dyn_reset();
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    VK(vkCmdSetViewport)(g.cb, 0, 1, &vp);
    VK(vkCmdSetScissor)(g.cb, 0, 1, &rect);
    if (color) {
        nvn_cmd_push(layout, VK_SHADER_STAGE_FRAGMENT_BIT, 16, color);
    } else {
        VK(vkCmdSetStencilWriteMask)(g.cb, VK_STENCIL_FACE_FRONT_AND_BACK, mask);
        VK(vkCmdSetStencilReference)(g.cb, VK_STENCIL_FACE_FRONT_AND_BACK, stencil & 0xff);
    }
    nvn_cond_begin(st);
    VK(vkCmdDraw)(g.cb, 3, 1, 0, 0);
    nvn_cond_end(st);
    return true;
}
