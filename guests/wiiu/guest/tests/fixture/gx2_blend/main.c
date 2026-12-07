/* gx2_blend: GX2 colour blending in four vertical strips over a cleared TV (relift test program, built from wut's
 * gx2_triangle sample, which is public domain). Every strip is one flat-colour quad with alpha; the strips differ in
 * GX2SetBlendControl:
 *   1: red,   alpha 0.5,  SRC_ALPHA / INV_SRC_ALPHA, add
 *   2: green, alpha 0.25, SRC_ALPHA / INV_SRC_ALPHA, add
 *   3: white, alpha 0.5,  ONE / ONE, add (alpha channel separately SRC_ALPHA / ZERO)
 *   4: white, alpha 1,    BLEND_FACTOR / ZERO, constant (0.25, 0.5, 0.75, 1)
 * The clear is (0.2, 0.4, 0.6, 1). */
#include <gfd.h>
#include <gx2/draw.h>
#include <gx2/registers.h>
#include <gx2/shaders.h>
#include <gx2r/buffer.h>
#include <gx2r/draw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <whb/gfx.h>
#include <whb/log.h>
#include <whb/proc.h>
#include <coreinit/debug.h>

#define V(x, y) (x), (y), 0.0f, 1.0f
/* A quad of two triangles, x0..x1, y -0.8..0.8. */
#define STRIP(x0, x1) V(x0, -0.8f), V(x1, -0.8f), V(x1, 0.8f), V(x0, -0.8f), V(x1, 0.8f), V(x0, 0.8f)

static const float sPositionData[] = {STRIP(-0.9f, -0.45f), STRIP(-0.45f, 0.0f), STRIP(0.0f, 0.45f),
                                      STRIP(0.45f, 0.9f)};

#define C6(r, g, b, a) r, g, b, a, r, g, b, a, r, g, b, a, r, g, b, a, r, g, b, a, r, g, b, a
static const float sColourData[] = {C6(1.0f, 0.0f, 0.0f, 0.5f), C6(0.0f, 1.0f, 0.0f, 0.25f),
                                    C6(1.0f, 1.0f, 1.0f, 0.5f), C6(1.0f, 1.0f, 1.0f, 1.0f)};

static void buffer(GX2RBuffer *b, const float *data, uint32_t count)
{
    b->flags = GX2R_RESOURCE_BIND_VERTEX_BUFFER | GX2R_RESOURCE_USAGE_CPU_READ | GX2R_RESOURCE_USAGE_CPU_WRITE |
               GX2R_RESOURCE_USAGE_GPU_READ;
    b->elemSize = 4 * 4;
    b->elemCount = count;
    GX2RCreateBuffer(b);
    void *p = GX2RLockBufferEx(b, 0);
    memcpy(p, data, b->elemSize * count);
    GX2RUnlockBufferEx(b, 0);
}

static void draw(WHBGfxShaderGroup *group, GX2RBuffer *pos, GX2RBuffer *col)
{
    GX2SetFetchShader(&group->fetchShader);
    GX2SetVertexShader(group->vertexShader);
    GX2SetPixelShader(group->pixelShader);
    GX2RSetAttributeBuffer(pos, 0, pos->elemSize, 0);
    GX2RSetAttributeBuffer(col, 1, col->elemSize, 0);
    GX2SetColorControl(GX2_LOGIC_OP_COPY, 1, FALSE, TRUE);
    GX2SetBlendConstantColor(0.25f, 0.5f, 0.75f, 1.0f);
    GX2SetBlendControl(GX2_RENDER_TARGET_0, GX2_BLEND_MODE_SRC_ALPHA, GX2_BLEND_MODE_INV_SRC_ALPHA,
                       GX2_BLEND_COMBINE_MODE_ADD, FALSE, GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_ZERO,
                       GX2_BLEND_COMBINE_MODE_ADD);
    GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES, 6, 0, 1);
    GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES, 6, 6, 1);
    GX2SetBlendControl(GX2_RENDER_TARGET_0, GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_ONE, GX2_BLEND_COMBINE_MODE_ADD, TRUE,
                       GX2_BLEND_MODE_SRC_ALPHA, GX2_BLEND_MODE_ZERO, GX2_BLEND_COMBINE_MODE_ADD);
    GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES, 6, 12, 1);
    GX2SetBlendControl(GX2_RENDER_TARGET_0, GX2_BLEND_MODE_BLEND_FACTOR, GX2_BLEND_MODE_ZERO, GX2_BLEND_COMBINE_MODE_ADD,
                       FALSE, GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_ZERO, GX2_BLEND_COMBINE_MODE_ADD);
    GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES, 6, 18, 1);
    GX2SetColorControl(GX2_LOGIC_OP_COPY, 0, FALSE, TRUE);
}

int main(int argc, char **argv)
{
    WHBProcInit();
    WHBGfxInit();
    FILE *f = fopen("/vol/content/pos_col_shader.gsh", "r");
    if (!f)
        OSFatal("Failed to open shader");
    fseek(f, 0, SEEK_END);
    uint32_t n = ftell(f);
    rewind(f);
    void *data = malloc(n);
    if (!data || fread(data, 1, n, f) != n)
        OSFatal("Failed to read shader data");
    fclose(f);
    WHBGfxShaderGroup group = {0};
    if (!WHBGfxLoadGFDShaderGroup(&group, 0, data))
        OSFatal("WHBGfxLoadGFDShaderGroup returned FALSE");
    WHBGfxInitShaderAttribute(&group, "aPosition", 0, 0, GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32);
    WHBGfxInitShaderAttribute(&group, "aColour", 1, 0, GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32);
    WHBGfxInitFetchShader(&group);
    free(data);
    GX2RBuffer pos = {0}, col = {0};
    buffer(&pos, sPositionData, 24);
    buffer(&col, sColourData, 24);
    while (WHBProcIsRunning()) {
        WHBGfxBeginRender();
        WHBGfxBeginRenderTV();
        WHBGfxClearColor(0.2f, 0.4f, 0.6f, 1.0f);
        draw(&group, &pos, &col);
        WHBGfxFinishRenderTV();
        WHBGfxBeginRenderDRC();
        WHBGfxClearColor(0.2f, 0.4f, 0.6f, 1.0f);
        draw(&group, &pos, &col);
        WHBGfxFinishRenderDRC();
        WHBGfxFinishRender();
    }
    WHBGfxShutdown();
    WHBProcShutdown();
    return 0;
}
