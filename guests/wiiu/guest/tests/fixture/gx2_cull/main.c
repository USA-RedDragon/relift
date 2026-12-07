/* gx2_cull: GX2 culling and facing in four quadrants (relift test program, built from wut's gx2_triangle
 * sample, which is public domain). Each quadrant draws two triangles, one counter-clockwise and one clockwise as
 * given in clip space (x right, y up): red is CCW, green is CW. The quadrants differ only in
 * GX2SetCullOnlyControl:
 *   top left:     front CCW, cull back
 *   top right:    front CW,  cull back
 *   bottom left:  front CCW, cull front
 *   bottom right: front CW,  cull front
 * where "top" is clip-space y > 0. Colours are constant per triangle. */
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

/* One quadrant's six vertices with its lower-left corner at (ox, oy): a CCW triangle on the left, a CW one on
 * the right. */
#define QUAD(ox, oy)                                                                                              \
    V(ox + 0.1f, oy + 0.1f), V(ox + 0.45f, oy + 0.1f), V(ox + 0.275f, oy + 0.9f),                                 \
        V(ox + 0.55f, oy + 0.1f), V(ox + 0.725f, oy + 0.9f), V(ox + 0.9f, oy + 0.1f)

static const float sPositionData[] = {QUAD(-1.0f, 0.0f), QUAD(0.0f, 0.0f), QUAD(-1.0f, -1.0f), QUAD(0.0f, -1.0f)};

#define RED 1.0f, 0.0f, 0.0f, 1.0f
#define GREEN 0.0f, 1.0f, 0.0f, 1.0f
#define QCOL RED, RED, RED, GREEN, GREEN, GREEN
static const float sColourData[] = {QCOL, QCOL, QCOL, QCOL};

static const struct {
    GX2FrontFace face;
    BOOL cullFront, cullBack;
} sModes[4] = {
    {GX2_FRONT_FACE_CCW, FALSE, TRUE},
    {GX2_FRONT_FACE_CW, FALSE, TRUE},
    {GX2_FRONT_FACE_CCW, TRUE, FALSE},
    {GX2_FRONT_FACE_CW, TRUE, FALSE},
};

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
    for (int q = 0; q < 4; q++) {
        GX2SetCullOnlyControl(sModes[q].face, sModes[q].cullFront, sModes[q].cullBack);
        GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES, 6, 6 * q, 1);
    }
    GX2SetCullOnlyControl(GX2_FRONT_FACE_CCW, FALSE, FALSE);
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
        WHBGfxClearColor(0.0f, 0.0f, 1.0f, 1.0f);
        draw(&group, &pos, &col);
        WHBGfxFinishRenderTV();
        WHBGfxBeginRenderDRC();
        WHBGfxClearColor(0.0f, 0.0f, 1.0f, 1.0f);
        draw(&group, &pos, &col);
        WHBGfxFinishRenderDRC();
        WHBGfxFinishRender();
    }
    WHBGfxShutdown();
    WHBProcShutdown();
    return 0;
}
