/**
 * @file nvn_gs_table.h
 * @brief How a geometry program run as compute (gscomp.rs) gets its input primitives: the vertices of each primitive
 * of a draw, in the order the host assembles them for a geometry shader. Plain C, shared with the known-answer runner
 * (gpus/sm86/kat/gscomp/grun.c), which checks it against a device's real geometry shader.
 */
#ifndef RELIFT_NVN_GS_TABLE_H
#define RELIFT_NVN_GS_TABLE_H

#include <stdint.h>

/** @brief The vertices of an input primitive of a geometry program after draw mode mode; 0 for a mode none takes. */
static inline uint32_t nvn_gs_corners(uint32_t mode)
{
    switch (mode) {
    case 0: return 1;
    case 1:
    case 3: return 2;
    case 4:
    case 5:
    case 6: return 3;
    case 10:
    case 11: return 4;
    case 12:
    case 13: return 6;
    default: return 0;
    }
}

/**
 * @brief The position in the draw's vertices (0 to count - 1) of vertex k of input primitive p of draw mode: a strip's
 * odd triangles swap their last two vertices, a fan's primitive is (p + 1, p + 2, 0), and a triangle strip with
 * adjacency is the table measured below. count is the draw's vertices.
 */
static inline uint32_t nvn_gs_vertex_at(uint32_t mode, uint32_t p, uint32_t k, uint32_t count)
{
    switch (mode) {
    case 0: return p;
    case 1: return 2 * p + k;
    case 3: return p + k;
    case 4: return 3 * p + k;
    case 5: return (p & 1u) ? (k == 0 ? p : k == 1 ? p + 2 : p + 1) : p + k;
    case 6: return k == 2 ? 0 : p + 1 + k;
    case 10: return 4 * p + k;
    case 11: return p + k;
    case 12: return 6 * p + k;
    default: {
        /* Measured on the RTX 3090's geometry stage (gpus/sm86/kat/gscomp, trianglestripadj-in): primitive p of a strip
         * of count vertices is (2p, prev, 2p + 2, far, 2p + 4, 2p + 3) when even, with prev 2p - 2 (1 for the first)
         * and far 2p + 6 (2p + 5 for the last); (2p, 2p + 3, 2p + 4, far, 2p + 2, 2p - 2) when odd. */
        uint32_t far = 2 * p + 6 < count ? 2 * p + 6 : 2 * p + 5;
        if (p & 1u) {
            const uint32_t v[6] = { 2 * p, 2 * p + 3, 2 * p + 4, far, 2 * p + 2, 2 * p - 2 };
            return v[k];
        }
        const uint32_t v[6] = { 2 * p, p ? 2 * p - 2 : 1, 2 * p + 2, far, 2 * p + 4, 2 * p + 3 };
        return v[k];
    }
    }
}

#endif
