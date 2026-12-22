#ifndef RELIFT_NVN_DEPTH_H
#define RELIFT_NVN_DEPTH_H

#include "nvn_pipe.h"

bool nvn_depth_plan(nvn_pipe_key *k, const nvn_gfx *st, bool clamp, bool bounds, bool clip, bool zero_one);

typedef struct nvn_depth_mask {
    vimg image;
    staging data;
    struct depth_scratch *owner;
} nvn_depth_mask;

bool nvn_depth_attachment(vimg *v, VkFormat format, VkExtent3D size);
bool nvn_depth_snapshot(replay *r, nvn_depth_mask *mask, VkFormat format);
bool nvn_depth_release(replay *r, nvn_depth_mask *mask);
float nvn_depth_bound(float value);

#endif
