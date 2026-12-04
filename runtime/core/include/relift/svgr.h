/**
 * @file svgr.h
 * @brief A small CPU rasterizer for the SVG that relift's own pictures use (core/padart.h): paths with lines, arcs and
 * beziers, circles and rectangles, fills and strokes with round, butt and square ends, nonzero and even-odd rules,
 * linear gradients, clip paths, `translate`/`scale`/`matrix` transforms, and the CSS of a `<style>` element (classes,
 * descendant selectors, `var(--name, fallback)`, inline `style`). It is not a general SVG renderer: filters, masks,
 * patterns, `use`, nested `svg`, dashes and radial gradients are ignored. Text is handed to a callback, so the host
 * draws it with its own font.
 *
 * It draws antialiased with source-over into premultiplied RGBA8, so a caller draws the picture straight onto a card
 * it has already filled, or into a transparent buffer it keeps.
 */
#ifndef RELIFT_SVGR_H
#define RELIFT_SVGR_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Where a text run sits on its x: the run starts there, is centered on it or ends there. */
enum { RL_SVGR_TEXT_START, RL_SVGR_TEXT_MIDDLE, RL_SVGR_TEXT_END };

/**
 * @brief Draws one run of text. (x, cy) is the run's anchor in buffer pixels, cy the middle of the line; px the font
 * size in pixels; rgb is 0xRRGGBB and alpha 0..1 with the element's opacity applied; bold is the font weight.
 */
typedef void (*rl_svgr_text_fn)(void *user, float x, float cy, float px, int anchor, const char *s, uint32_t rgb,
                                float alpha, bool bold);

/** @brief How and where to draw. Zero every member you do not need. */
typedef struct rl_svgr_opts {
    /** @brief The buffer: w by h pixels of premultiplied RGBA, rows stride bytes apart (0: w * 4). */
    uint8_t *px;
    uint32_t w, h;
    size_t stride;
    /**
     * @brief Where the view box's origin lands in the buffer and how many pixels one view unit takes. With scale 0 the
     * view box is fitted into the whole buffer and centered.
     */
    float ox, oy, scale;
    /** @brief When not NULL, only the element with this id (and what is inside it) is drawn. */
    const char *only;
    /**
     * @brief With only set and tint_stroke > 0: the shapes of that element are drawn as a highlight instead of in their
     * own colors, filled with tint_rgb at tint_alpha (no fill when 0: the ring alone, the control keeps its own colors) and outlined with a ring tint_stroke view units wide. Gradients,
     * faint overlays and hidden shapes stay out.
     */
    uint32_t tint_rgb;
    float tint_alpha, tint_stroke;
    /** @brief Draws the picture's `<text>`; NULL skips text. */
    rl_svgr_text_fn text;
    void *user;
} rl_svgr_opts;

/** @brief The root's view box. False when there is no `<svg>` with one. */
RL_RUNTIME_API bool rl_svgr_view_box(const char *svg, size_t len, float *x, float *y, float *w, float *h);

/** @brief Draws svg as o says. False for a bad buffer, no `<svg>` root or out of memory; drawn shapes stay. */
RL_RUNTIME_API bool rl_svgr_render(const char *svg, size_t len, const rl_svgr_opts *o);

#endif
