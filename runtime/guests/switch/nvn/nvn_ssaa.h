#ifndef NVN_SSAA_H
#define NVN_SSAA_H

#include "nvn_vk.h"

/** @brief Replace all attachments with bounded scratch images, or leave the entire pass native. Owner only. */
void nvn_ssaa_begin(const nvn_gfx *st, uint32_t scale, VkRenderingInfo *ri, VkRenderingAttachmentInfo *ca,
                    VkRenderingAttachmentInfo *da);
/** @brief Resolve written attachments before their original images can be read. Owner only. */
void nvn_ssaa_end(uint32_t writes);
/** @brief Convert guest viewports and scissors to the open pass's raster coordinates. Owner only. */
void nvn_ssaa_viewports(VkViewport *vp, VkRect2D *sc, uint32_t count);

#endif
