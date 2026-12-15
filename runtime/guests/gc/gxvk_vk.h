/**
 * @file gxvk_vk.h
 * @brief The Vulkan 1.0 graphics types and entry points the GameCube renderer (gxvk.c) needs beyond the core's
 * compute-only vkmin.h: render passes, framebuffers, graphics pipelines and draw commands. Values and layouts are
 * the Vulkan specification's; names carry gxv_/GXV_ so they never meet a real vulkan.h.
 */
#ifndef RELIFT_GC_GXVK_VK_H
#define RELIFT_GC_GXVK_VK_H

#include "vkmin.h"

enum {
    GXV_ST_PIPELINE_VERTEX_INPUT_STATE = 19,
    GXV_ST_PIPELINE_INPUT_ASSEMBLY_STATE = 20,
    GXV_ST_PIPELINE_VIEWPORT_STATE = 22,
    GXV_ST_PIPELINE_RASTERIZATION_STATE = 23,
    GXV_ST_PIPELINE_MULTISAMPLE_STATE = 24,
    GXV_ST_PIPELINE_DEPTH_STENCIL_STATE = 25,
    GXV_ST_PIPELINE_COLOR_BLEND_STATE = 26,
    GXV_ST_PIPELINE_DYNAMIC_STATE = 27,
    GXV_ST_GRAPHICS_PIPELINE_CREATE_INFO = 28,
    GXV_ST_FRAMEBUFFER_CREATE_INFO = 37,
    GXV_ST_RENDER_PASS_CREATE_INFO = 38,
    GXV_ST_RENDER_PASS_BEGIN_INFO = 43,

    GXV_FORMAT_R32_SFLOAT = 100,
    GXV_FORMAT_R32G32_SFLOAT = 103,
    GXV_FORMAT_R32G32B32_SFLOAT = 106,
    GXV_FORMAT_R32G32B32A32_SFLOAT = 109,
    GXV_FORMAT_D32_SFLOAT = 126,

    GXV_IMAGE_USAGE_TRANSFER_SRC = 0x1,
    GXV_IMAGE_USAGE_COLOR_ATTACHMENT = 0x10,
    GXV_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT = 0x20,
    GXV_BUFFER_USAGE_VERTEX_BUFFER = 0x80,

    GXV_LAYOUT_COLOR_ATTACHMENT = 2,
    GXV_LAYOUT_DEPTH_STENCIL_ATTACHMENT = 3,
    GXV_LAYOUT_SHADER_READ_ONLY = 5,
    GXV_LAYOUT_TRANSFER_SRC = 6,
    GXV_LAYOUT_TRANSFER_DST = 7,

    GXV_STAGE_TOP_OF_PIPE = 0x1,
    GXV_STAGE_VERTEX_INPUT = 0x4,
    GXV_STAGE_VERTEX_SHADER = 0x8,
    GXV_STAGE_FRAGMENT_SHADER = 0x80,
    GXV_STAGE_EARLY_FRAGMENT_TESTS = 0x100,
    GXV_STAGE_LATE_FRAGMENT_TESTS = 0x200,
    GXV_STAGE_COLOR_ATTACHMENT_OUTPUT = 0x400,
    GXV_STAGE_TRANSFER = 0x1000,
    GXV_STAGE_HOST = 0x4000,

    GXV_ACCESS_VERTEX_ATTRIBUTE_READ = 0x4,
    GXV_ACCESS_INPUT_ATTACHMENT_READ = 0x10,
    GXV_ACCESS_SHADER_READ = 0x20,
    GXV_ACCESS_COLOR_ATTACHMENT_READ = 0x80,
    GXV_ACCESS_COLOR_ATTACHMENT_WRITE = 0x100,
    GXV_ACCESS_DEPTH_STENCIL_READ = 0x200,
    GXV_ACCESS_DEPTH_STENCIL_WRITE = 0x400,
    GXV_ACCESS_TRANSFER_READ = 0x800,
    GXV_ACCESS_TRANSFER_WRITE = 0x1000,
    GXV_ACCESS_HOST_READ = 0x2000,
    GXV_ACCESS_HOST_WRITE = 0x4000,

    GXV_SHADER_STAGE_VERTEX = 0x1,
    GXV_SHADER_STAGE_FRAGMENT = 0x10,

    GXV_TOPOLOGY_POINT_LIST = 0,
    GXV_TOPOLOGY_LINE_LIST = 1,
    GXV_TOPOLOGY_TRIANGLE_LIST = 3,

    GXV_CULL_NONE = 0,
    GXV_CULL_FRONT = 1,
    GXV_CULL_BACK = 2,
    GXV_CULL_FRONT_AND_BACK = 3,
    GXV_FRONT_FACE_CLOCKWISE = 1,

    GXV_COMPARE_ALWAYS = 7,

    GXV_BLEND_ZERO = 0,
    GXV_BLEND_ONE = 1,
    GXV_BLEND_SRC_COLOR = 2,
    GXV_BLEND_ONE_MINUS_SRC_COLOR = 3,
    GXV_BLEND_DST_COLOR = 4,
    GXV_BLEND_ONE_MINUS_DST_COLOR = 5,
    GXV_BLEND_SRC_ALPHA = 6,
    GXV_BLEND_ONE_MINUS_SRC_ALPHA = 7,
    GXV_BLEND_DST_ALPHA = 8,
    GXV_BLEND_ONE_MINUS_DST_ALPHA = 9,
    GXV_BLEND_OP_ADD = 0,
    GXV_BLEND_OP_REVERSE_SUBTRACT = 2,

    GXV_LOAD_OP_LOAD = 0,
    GXV_STORE_OP_STORE = 0,
    GXV_LOAD_OP_DONT_CARE = 2,
    GXV_STORE_OP_DONT_CARE = 1,

    GXV_DYNAMIC_VIEWPORT = 0,
    GXV_DYNAMIC_SCISSOR = 1,

    GXV_FILTER_NEAREST = 0,
    GXV_FILTER_LINEAR = 1,
    GXV_ADDRESS_REPEAT = 0,
    GXV_ADDRESS_MIRRORED_REPEAT = 1,
    GXV_ADDRESS_CLAMP_TO_EDGE = 2,

    GXV_PIPELINE_BIND_POINT_GRAPHICS = 0,
    GXV_SUBPASS_CONTENTS_INLINE = 0,
};

#define GXV_SUBPASS_EXTERNAL (~0u)

typedef struct gxv_vertex_binding {
    uint32_t binding, stride;
    int32_t inputRate;
} gxv_vertex_binding;

typedef struct gxv_vertex_attribute {
    uint32_t location, binding;
    int32_t format;
    uint32_t offset;
} gxv_vertex_attribute;

typedef struct gxv_vertex_input_state {
    int32_t sType;
    const void *pNext;
    rlvk_flags flags;
    uint32_t vertexBindingDescriptionCount;
    const gxv_vertex_binding *pVertexBindingDescriptions;
    uint32_t vertexAttributeDescriptionCount;
    const gxv_vertex_attribute *pVertexAttributeDescriptions;
} gxv_vertex_input_state;

typedef struct gxv_input_assembly_state {
    int32_t sType;
    const void *pNext;
    rlvk_flags flags;
    int32_t topology;
    uint32_t primitiveRestartEnable;
} gxv_input_assembly_state;

typedef struct gxv_viewport {
    float x, y, width, height, minDepth, maxDepth;
} gxv_viewport;

typedef struct gxv_rect2d {
    int32_t x, y;
    uint32_t width, height;
} gxv_rect2d;

typedef struct gxv_viewport_state {
    int32_t sType;
    const void *pNext;
    rlvk_flags flags;
    uint32_t viewportCount;
    const gxv_viewport *pViewports;
    uint32_t scissorCount;
    const gxv_rect2d *pScissors;
} gxv_viewport_state;

typedef struct gxv_rasterization_state {
    int32_t sType;
    const void *pNext;
    rlvk_flags flags;
    uint32_t depthClampEnable;
    uint32_t rasterizerDiscardEnable;
    int32_t polygonMode;
    rlvk_flags cullMode;
    int32_t frontFace;
    uint32_t depthBiasEnable;
    float depthBiasConstantFactor, depthBiasClamp, depthBiasSlopeFactor;
    float lineWidth;
} gxv_rasterization_state;

typedef struct gxv_multisample_state {
    int32_t sType;
    const void *pNext;
    rlvk_flags flags;
    int32_t rasterizationSamples;
    uint32_t sampleShadingEnable;
    float minSampleShading;
    const uint32_t *pSampleMask;
    uint32_t alphaToCoverageEnable;
    uint32_t alphaToOneEnable;
} gxv_multisample_state;

typedef struct gxv_stencil_op_state {
    int32_t failOp, passOp, depthFailOp, compareOp;
    uint32_t compareMask, writeMask, reference;
} gxv_stencil_op_state;

typedef struct gxv_depth_stencil_state {
    int32_t sType;
    const void *pNext;
    rlvk_flags flags;
    uint32_t depthTestEnable;
    uint32_t depthWriteEnable;
    int32_t depthCompareOp;
    uint32_t depthBoundsTestEnable;
    uint32_t stencilTestEnable;
    gxv_stencil_op_state front, back;
    float minDepthBounds, maxDepthBounds;
} gxv_depth_stencil_state;

typedef struct gxv_blend_attachment {
    uint32_t blendEnable;
    int32_t srcColorBlendFactor, dstColorBlendFactor, colorBlendOp;
    int32_t srcAlphaBlendFactor, dstAlphaBlendFactor, alphaBlendOp;
    rlvk_flags colorWriteMask;
} gxv_blend_attachment;

typedef struct gxv_color_blend_state {
    int32_t sType;
    const void *pNext;
    rlvk_flags flags;
    uint32_t logicOpEnable;
    int32_t logicOp;
    uint32_t attachmentCount;
    const gxv_blend_attachment *pAttachments;
    float blendConstants[4];
} gxv_color_blend_state;

typedef struct gxv_dynamic_state {
    int32_t sType;
    const void *pNext;
    rlvk_flags flags;
    uint32_t dynamicStateCount;
    const int32_t *pDynamicStates;
} gxv_dynamic_state;

typedef struct gxv_stage {
    int32_t sType;
    const void *pNext;
    rlvk_flags flags;
    rlvk_flags stage;
    rlvk_handle module;
    const char *pName;
    const void *pSpecializationInfo;
} gxv_stage;

typedef struct gxv_graphics_pipeline_create_info {
    int32_t sType;
    const void *pNext;
    rlvk_flags flags;
    uint32_t stageCount;
    const gxv_stage *pStages;
    const gxv_vertex_input_state *pVertexInputState;
    const gxv_input_assembly_state *pInputAssemblyState;
    const void *pTessellationState;
    const gxv_viewport_state *pViewportState;
    const gxv_rasterization_state *pRasterizationState;
    const gxv_multisample_state *pMultisampleState;
    const gxv_depth_stencil_state *pDepthStencilState;
    const gxv_color_blend_state *pColorBlendState;
    const gxv_dynamic_state *pDynamicState;
    rlvk_handle layout;
    rlvk_handle renderPass;
    uint32_t subpass;
    rlvk_handle basePipelineHandle;
    int32_t basePipelineIndex;
} gxv_graphics_pipeline_create_info;

typedef struct gxv_attachment_description {
    rlvk_flags flags;
    int32_t format, samples, loadOp, storeOp, stencilLoadOp, stencilStoreOp, initialLayout, finalLayout;
} gxv_attachment_description;

typedef struct gxv_attachment_reference {
    uint32_t attachment;
    int32_t layout;
} gxv_attachment_reference;

typedef struct gxv_subpass_description {
    rlvk_flags flags;
    int32_t pipelineBindPoint;
    uint32_t inputAttachmentCount;
    const gxv_attachment_reference *pInputAttachments;
    uint32_t colorAttachmentCount;
    const gxv_attachment_reference *pColorAttachments;
    const gxv_attachment_reference *pResolveAttachments;
    const gxv_attachment_reference *pDepthStencilAttachment;
    uint32_t preserveAttachmentCount;
    const uint32_t *pPreserveAttachments;
} gxv_subpass_description;

typedef struct gxv_subpass_dependency {
    uint32_t srcSubpass, dstSubpass;
    rlvk_flags srcStageMask, dstStageMask, srcAccessMask, dstAccessMask, dependencyFlags;
} gxv_subpass_dependency;

typedef struct gxv_render_pass_create_info {
    int32_t sType;
    const void *pNext;
    rlvk_flags flags;
    uint32_t attachmentCount;
    const gxv_attachment_description *pAttachments;
    uint32_t subpassCount;
    const gxv_subpass_description *pSubpasses;
    uint32_t dependencyCount;
    const gxv_subpass_dependency *pDependencies;
} gxv_render_pass_create_info;

typedef struct gxv_framebuffer_create_info {
    int32_t sType;
    const void *pNext;
    rlvk_flags flags;
    rlvk_handle renderPass;
    uint32_t attachmentCount;
    const rlvk_handle *pAttachments;
    uint32_t width, height, layers;
} gxv_framebuffer_create_info;

typedef struct gxv_render_pass_begin_info {
    int32_t sType;
    const void *pNext;
    rlvk_handle renderPass;
    rlvk_handle framebuffer;
    gxv_rect2d renderArea;
    uint32_t clearValueCount;
    const void *pClearValues;
} gxv_render_pass_begin_info;

typedef struct gxv_clear_depth_stencil {
    float depth;
    uint32_t stencil;
} gxv_clear_depth_stencil;

typedef union gxv_clear_value {
    rlvk_clear_color color;
    gxv_clear_depth_stencil depth;
} gxv_clear_value;

typedef struct gxv_clear_attachment {
    rlvk_flags aspectMask;
    uint32_t colorAttachment;
    gxv_clear_value clearValue;
} gxv_clear_attachment;

typedef struct gxv_clear_rect {
    gxv_rect2d rect;
    uint32_t baseArrayLayer, layerCount;
} gxv_clear_rect;

/** @brief The entry points gxvk loads from the device, as X(name, return type, parameters). */
#define GXV_FNS(X)                                                                                                    \
    X(vkCmdUpdateBuffer, void, (rlvk_handle, rlvk_handle, rlvk_size, rlvk_size, const void *))                        \
    X(vkCreateGraphicsPipelines, rlvk_result,                                                                       \
      (rlvk_handle, rlvk_handle, uint32_t, const gxv_graphics_pipeline_create_info *, const void *, rlvk_handle *))  \
    X(vkCreateRenderPass, rlvk_result, (rlvk_handle, const gxv_render_pass_create_info *, const void *, rlvk_handle *)) \
    X(vkDestroyRenderPass, void, (rlvk_handle, rlvk_handle, const void *))                                          \
    X(vkCreateFramebuffer, rlvk_result, (rlvk_handle, const gxv_framebuffer_create_info *, const void *, rlvk_handle *)) \
    X(vkDestroyFramebuffer, void, (rlvk_handle, rlvk_handle, const void *))                                         \
    X(vkCreateImageView, rlvk_result, (rlvk_handle, const rlvk_image_view_create_info *, const void *, rlvk_handle *)) \
    X(vkDestroyImageView, void, (rlvk_handle, rlvk_handle, const void *))                                           \
    X(vkCreateSampler, rlvk_result, (rlvk_handle, const rlvk_sampler_create_info *, const void *, rlvk_handle *))    \
    X(vkDestroySampler, void, (rlvk_handle, rlvk_handle, const void *))                                             \
    X(vkResetDescriptorPool, rlvk_result, (rlvk_handle, rlvk_handle, rlvk_flags))                                   \
    X(vkCmdBeginRenderPass, void, (rlvk_handle, const gxv_render_pass_begin_info *, int32_t))                      \
    X(vkCmdEndRenderPass, void, (rlvk_handle))                                                                      \
    X(vkCmdBindVertexBuffers, void, (rlvk_handle, uint32_t, uint32_t, const rlvk_handle *, const rlvk_size *))      \
    X(vkCmdDraw, void, (rlvk_handle, uint32_t, uint32_t, uint32_t, uint32_t))                                       \
    X(vkCmdSetViewport, void, (rlvk_handle, uint32_t, uint32_t, const gxv_viewport *))                              \
    X(vkCmdSetScissor, void, (rlvk_handle, uint32_t, uint32_t, const gxv_rect2d *))                                 \
    X(vkCmdClearAttachments, void,                                                                                  \
      (rlvk_handle, uint32_t, const gxv_clear_attachment *, uint32_t, const gxv_clear_rect *))

#endif
