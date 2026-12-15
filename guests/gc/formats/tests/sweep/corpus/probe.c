/* Fixed scenes: one data selector per DOL, identical executable sections.
 * The guest checks feedback and a nonblank XFB; compare full frames separately. */
#include <gccore.h>
#include <malloc.h>
#include <stdio.h>
#include <string.h>

enum { RTT = 1, TOKEN, PEEK, BBOX, FREEZE, AA, INDIRECT, FOG, ZTEX, NBT3, TEXMTX, DLIST, ALT };
static volatile u32 selector = 0x47584300 | CASE_ID;
static const char *const names[] = { "", "rtt", "token", "peek", "bbox", "zfreeze", "aa", "indirect", "fog",
                                    "ztex", "nbt3", "texmtx", "dlist", "altquad" };
static u8 which;
static u8 list[4096] ATTRIBUTE_ALIGN(32);
static u8 texture[3][64 * 64 * 4] ATTRIBUTE_ALIGN(32);
static f32 normals[][3] ATTRIBUTE_ALIGN(32) = { {0, 0, 1}, {0, 1, 0}, {1, 0, 0} };
static volatile u32 tokens, finishes;
static volatile u16 seen;
static void token(u16 value) { seen = value; tokens++; }
static void finish(void) { finishes++; }
static const u32 coral = 0xed503aff, blue = 0x218edbff;
static bool tex;
static u8 matrix = GX_TEXMTX0;

static void vertex(float x, float y, float z, u32 color, float s, float t)
{
    if (which == TEXMTX)
        GX_MatrixIndex1x8(matrix);
    GX_Position3f32(x, y, -z);
    if (which == NBT3) {
        GX_Normal1x8(0);
        GX_Normal1x8(1);
        GX_Normal1x8(2);
    }
    GX_Color1u32(color);
    if (tex)
        GX_TexCoord2f32(s, t);
}

static void rect(int x, int y, int w, int h, float z, u32 color)
{
    GX_Begin(which == ALT ? 0x88 : GX_QUADS, GX_VTXFMT0, 4);
    vertex(x, y, z, color, 0, 0);
    vertex(x+w, y, z, color, 1, 0);
    vertex(x+w, y+h, z, color, 1, 1);
    vertex(x, y+h, z, color, 0, 1);
    GX_End();
}

static void bind(void *data, u8 format, int size, u8 unit)
{
    GXTexObj obj;
    GX_InitTexObj(&obj, data, size, size, format, GX_REPEAT, GX_REPEAT, GX_FALSE);
    GX_InitTexObjFilterMode(&obj, GX_NEAR, GX_NEAR);
    GX_LoadTexObj(&obj, unit);
}

static void textured(void)
{
    tex = true;
    GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GX_SetVtxAttrFmt(0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    GX_SetNumTexGens(1);
    GX_SetTexCoordGen(0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    GX_SetTevOrder(0, 0, 0, GX_COLOR0A0);
    GX_SetTevOp(0, GX_REPLACE);
    GX_InvalidateTexAll();
}

static void tiles(void)
{
    /* 8x8 I8, two 8x4 tiles. Re-use the intensity as indirect alpha or Z. */
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++)
            texture[0][8*y+x] = 24 + 24*x + 8*y;
    DCFlushRange(texture[0], 64);
    textured();
    bind(texture[0], GX_TF_I8, 8, 0);
    if (which == INDIRECT) {
        f32 warp[2][3] = { { .5f, 0, 0 }, { 0, -.5f, 0 } };
        bind(texture[0], GX_TF_I8, 8, 1);
        GX_SetNumIndStages(1);
        GX_SetIndTexOrder(0, 0, 1);
        GX_SetIndTexCoordScale(0, 0, 0);
        GX_SetIndTexMatrix(GX_ITM_0, warp, -4);
        GX_SetTevIndirect(0, 0, GX_ITF_8, GX_ITB_ST, GX_ITM_0, GX_ITW_OFF, GX_ITW_OFF, 0, 0, GX_ITBA_OFF);
    } else if (which == NBT3) {
        GXLightObj light = {0};
        GX_InitLightPos(&light, 700, 420, 800);
        GX_LoadLightObj(&light, GX_LIGHT0);
        Mtx id;
        guMtxIdentity(id);
        GX_LoadNrmMtxImm(id, 0);
        DCFlushRange(normals, sizeof normals);
        GX_SetArray(GX_VA_NRM, normals, sizeof normals[0]);
        GX_SetVtxDesc(GX_VA_NBT, GX_INDEX8);
        GX_SetVtxAttrFmt(0, GX_VA_NBT, GX_NRM_NBT3, GX_F32, 0);
        GX_SetNumTexGens(2);
        GX_SetTexCoordGen(1, GX_TG_BUMP0, GX_TG_TEXCOORD0, GX_IDENTITY);
        GX_SetTevOrder(0, 1, 0, GX_COLOR0A0);
    } else if (which == TEXMTX) {
        Mtx m;
        guMtxIdentity(m);
        GX_LoadTexMtxImm(m, GX_TEXMTX0, GX_MTX2x4);
        m[0][3] = .5f;
        GX_LoadTexMtxImm(m, GX_TEXMTX1, GX_MTX2x4);
        GX_SetTexCoordGen(0, GX_TG_MTX2x4, GX_TG_TEX0, GX_TEXMTX0);
        GX_SetVtxDesc(GX_VA_TEX0MTXIDX, GX_DIRECT);
        rect(64, 80, 240, 320, .4f, blue);
        matrix = GX_TEXMTX1;
        rect(336, 80, 240, 320, .4f, blue);
        return;
    } else {
        GX_SetZCompLoc(GX_FALSE);
        /* I8 repeats intensity in RGB; U24 spans the full depth range. */
        GX_SetZTexture(GX_ZT_REPLACE, GX_TF_Z24X8, 0);
    }
    rect(64, 80, 512, 320, .25f, blue);
    if (which == ZTEX) {
        GX_SetZTexture(GX_ZT_DISABLE, GX_TF_Z8, 0);
        GX_SetTevOp(0, GX_PASSCLR);
        rect(64, 152, 512, 176, .5f, coral);
    }
}

static void copied(void)
{
    static const u8 fmt[] = { GX_TF_RGBA8, GX_TF_RGB565, GX_TF_RGB5A3 };
    rect(0, 0, 64, 64, .5f, blue);
    rect(0, 0, 32, 32, .4f, coral);
    rect(32, 32, 32, 32, .4f, 0x84e043ff);
    for (int i = 0; i < 3; i++) {
        DCInvalidateRange(texture[i], sizeof texture[i]);
        GX_SetTexCopySrc(0, 0, 64, 64);
        GX_SetTexCopyDst(64, 64, fmt[i], GX_FALSE);
        GX_CopyTex(texture[i], i == 2);
        GX_PixModeSync();
    }
    GX_DrawDone();
    /* Sample the three completed copies in the next field. */
    VIDEO_WaitVSync();
    textured();
    for (int i = 0; i < 3; i++) {
        bind(texture[i], fmt[i], 64, 0);
        rect(24 + 200*i, 144, 192, 192, .3f, blue);
    }
}

static bool scene(void)
{
    if (which == RTT) {
        copied();
    } else if (which == INDIRECT || which == NBT3 || which == TEXMTX || which == ZTEX) {
        tiles();
    } else if (which == DLIST) {
        DCInvalidateRange(list, sizeof list);
        GX_BeginDispList(list, sizeof list);
        GX_SetVtxAttrFmt(0, GX_VA_CLR0, GX_CLR_RGB, GX_RGB8, 0);
        GX_Begin(GX_QUADS, 0, 4);
        for (int i = 0; i < 4; i++) {
            GX_Position3f32(i == 1 || i == 2 ? 544 : 96, i >= 2 ? 384 : 96, -.5f);
            GX_Color3u8(32, 168, 224);
        }
        GX_End();
        u32 size = GX_EndDispList();
        if (!size) return false;
        GX_CallDispList(list, size);
        /* No VAT restore before this FIFO tail: decoding its three-byte
         * colors depends on executing the list at the call. */
        GX_Begin(GX_QUADS, 0, 4);
        for (int i = 0; i < 4; i++) {
            GX_Position3f32(i == 1 || i == 2 ? 448 : 192, i >= 2 ? 320 : 160, -.4f);
            GX_Color3u8(237, 80, 58);
        }
        GX_End();
    } else if (which == FREEZE) {
        rect(96, 96, 448, 288, .4f, blue);
        GX_SetCoPlanar(GX_TRUE);
        rect(192, 160, 256, 160, .8f, coral);
        GX_SetCoPlanar(GX_FALSE);
    } else if (which == FOG) {
        GXFogAdjTbl table = {{ 256, 270, 288, 314, 342, 372, 402, 435, 470, 508 }};
        GX_SetFog(GX_FOG_ORTHO_LIN, 0, 1, 0, 1, (GXColor){ 20, 40, 240, 255 });
        GX_SetFogRangeAdj(GX_TRUE, 320, &table);
        rect(16, 80, 608, 320, .45f, coral);
    } else if (which == AA) {
        GX_Begin(GX_TRIANGLES, 0, 3);
        vertex(95, 390, .3f, blue, 0, 0);
        vertex(319, 56, .3f, coral, 0, 0);
        vertex(545, 390, .3f, 0x84e043ff, 0, 0);
        GX_End();
    } else {
        if (which == BBOX) GX_ClearBoundingBox();
        rect(96, 96, 448, 288, .5f, blue);
        if (which == ALT) rect(192, 160, 256, 160, .4f, coral);
    }
    if (which == TOKEN) {
        GX_SetDrawSyncCallback(token);
        GX_SetDrawDoneCallback(finish);
        GX_SetDrawSync(0x3141);
        GX_SetDrawDone();
        GX_Flush();
        for (unsigned i = 0; i < 1000000 && (!finishes || !tokens); i++) __asm__ volatile("nop");
        u16 value = GX_GetDrawSync();
        GX_SetDrawSyncCallback(NULL);
        GX_SetDrawDoneCallback(NULL);
        printf("callbacks %u %u token %04x/%04x\n", tokens, finishes, seen, value);
        return finishes == 1 && tokens == 1 && seen == 0x3141 && value == seen;
    }
    GX_DrawDone();
    if (which == BBOX) {
        u16 t, b, l, r;
        GX_ReadBoundingBox(&t, &b, &l, &r);
        printf("bounds %u %u %u %u\n", l, r, t, b);
        return l == 96 && r == 543 && t == 96 && b == 383;
    }
    if (which == PEEK) {
        GXColor before, after;
        u32 z, p;
        GX_PeekARGB(320, 240, &before);
        GX_PeekZ(320, 240, &z);
        GX_PokeColorUpdate(GX_TRUE);
        GX_PokeBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_COPY);
        GX_PokeZMode(GX_TRUE, GX_ALWAYS, GX_TRUE);
        GX_PokeARGB(320, 240, (GXColor){ 210, 70, 20, 255 });
        GX_PokeZ(320, 240, 0x123456);
        GX_PeekARGB(320, 240, &after);
        GX_PeekZ(320, 240, &p);
        printf("peek %u %u %u %x -> %u %u %u %x\n", before.r, before.g, before.b, z, after.r, after.g, after.b, p);
        return before.b == 219 && z >= 0x7ffffe && z <= 0x800001 && after.r == 210 && after.g == 70 &&
               after.b == 20 && p == 0x123456;
    }
    return true;
}

int main(void)
{
    which = selector & 255;
    VIDEO_Init();
    SYS_STDIO_Report(true);
    GXRModeObj *mode = &TVNtsc480IntDf;
    void *xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(mode));
    VIDEO_Configure(mode);
    VIDEO_SetNextFramebuffer(xfb);
    VIDEO_SetBlack(FALSE);
    VIDEO_Flush();
    void *fifo = memalign(32, 256 * 1024);
    memset(fifo, 0, 256 * 1024);
    GX_Init(fifo, 256 * 1024);
    GX_SetViewport(0, 0, 640, 480, 0, 1);
    GX_SetScissor(0, 0, 640, 480);
    GX_SetDispCopyYScale(1);
    GX_SetDispCopySrc(0, 0, 640, 480);
    GX_SetDispCopyDst(640, 480);
    GX_SetCopyClear((GXColor){0, 0, 0, 255}, 0xffffff);
    GX_SetPixelFmt(which == AA ? GX_PF_RGB565_Z16 : GX_PF_RGB8_Z24, GX_ZC_LINEAR);
    GX_SetCopyFilter(which == AA, TVNtsc480IntAa.sample_pattern, GX_FALSE, mode->vfilter);
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_COPY);
    GX_SetColorUpdate(GX_TRUE);
    GX_CopyDisp(xfb, GX_TRUE);
    GX_DrawDone();
    Mtx id;
    Mtx44 proj;
    guMtxIdentity(id);
    guOrtho(proj, 0, 480, 0, 640, 0, 1);
    GX_LoadPosMtxImm(id, 0);
    GX_LoadProjectionMtx(proj, GX_ORTHOGRAPHIC);
    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    GX_SetVtxAttrFmt(0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    GX_SetNumChans(1);
    GX_SetNumTexGens(0);
    GX_SetNumTevStages(1);
    GX_SetTevOrder(0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GX_SetTevOp(0, GX_PASSCLR);
    bool ok = scene();
    for (int i = 2; i <= 61; i++) {
        GX_CopyDisp(xfb, GX_FALSE);
        GX_DrawDone();
        if (i == 2) {
            volatile u8 *pixels = xfb;
            unsigned lit = 0;
            for (int x = 48; x < 640; x += 32) lit += pixels[2*(240*640+x)] > 20;
            /* Feedback tests have their own verdict, independent of XFB
             * writeback. For picture tests reject blank or partial scenes. */
            bool feedback = which == TOKEN || which == PEEK || which == BBOX;
            unsigned minimum = which == AA ? 6 : 12;
            if (which == RTT) minimum = 18;
            printf("GX %s %s lit=%u\n", names[which], ok && (feedback || lit >= minimum) ? "PASS" : "FAIL", lit);
            fflush(stdout);
        }
        VIDEO_WaitVSync();
    }
    for (;;) VIDEO_WaitVSync();
}
