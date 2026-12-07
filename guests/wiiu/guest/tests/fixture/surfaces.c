/* GX2CalcSurfaceSizeAndAlignment and GX2CalcTVSize/GX2CalcDRCSize on a spread of surfaces: the layouts the
 * oracles' GX2 gives (tile mode, size, alignment, pitch, swizzle, mip sizes and offsets). */
#include <coreinit/debug.h>
#include <gx2/display.h>
#include <gx2/surface.h>
#include <string.h>

static void show(const char *name, GX2SurfaceDim dim, uint32_t w, uint32_t h, uint32_t d, uint32_t mips,
                 GX2SurfaceFormat fmt, GX2SurfaceUse use, GX2TileMode tile, GX2AAMode aa)
{
    GX2Surface s;
    memset(&s, 0, sizeof s);
    s.dim = dim;
    s.width = w;
    s.height = h;
    s.depth = d;
    s.mipLevels = mips;
    s.format = fmt;
    s.use = use;
    s.tileMode = tile;
    s.aa = aa;
    GX2CalcSurfaceSizeAndAlignment(&s);
    OSReport("%s: tile %u mips %u size %u align %u pitch %u swizzle %08x mipsize %u\n", name, s.tileMode, s.mipLevels,
             s.imageSize, s.alignment, s.pitch, s.swizzle, s.mipmapSize);
    for (uint32_t i = 0; i + 1 < s.mipLevels && i < 13; i++)
        OSReport("%s: mip offset %u = %u\n", name, i, s.mipLevelOffset[i]);
}

int main(void)
{
    const GX2SurfaceFormat rgba8 = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
    show("tv1080", GX2_SURFACE_DIM_TEXTURE_2D, 1920, 1080, 1, 1, rgba8, GX2_SURFACE_USE_TEXTURE_COLOR_BUFFER_TV,
         GX2_TILE_MODE_DEFAULT, GX2_AA_MODE1X);
    show("tv720", GX2_SURFACE_DIM_TEXTURE_2D, 1280, 720, 1, 1, rgba8, GX2_SURFACE_USE_TEXTURE_COLOR_BUFFER_TV,
         GX2_TILE_MODE_DEFAULT, GX2_AA_MODE1X);
    show("drc", GX2_SURFACE_DIM_TEXTURE_2D, 854, 480, 1, 1, rgba8, GX2_SURFACE_USE_TEXTURE_COLOR_BUFFER_TV,
         GX2_TILE_MODE_DEFAULT, GX2_AA_MODE1X);
    show("depth", GX2_SURFACE_DIM_TEXTURE_2D, 1920, 1080, 1, 1, GX2_SURFACE_FORMAT_FLOAT_R32,
         GX2_SURFACE_USE_DEPTH_BUFFER | GX2_SURFACE_USE_TEXTURE, GX2_TILE_MODE_DEFAULT, GX2_AA_MODE1X);
    show("tex64mips", GX2_SURFACE_DIM_TEXTURE_2D, 64, 64, 1, 7, rgba8, GX2_SURFACE_USE_TEXTURE, GX2_TILE_MODE_DEFAULT,
         GX2_AA_MODE1X);
    show("tex300x200mips", GX2_SURFACE_DIM_TEXTURE_2D, 300, 200, 1, 9, rgba8, GX2_SURFACE_USE_TEXTURE,
         GX2_TILE_MODE_DEFAULT, GX2_AA_MODE1X);
    show("bc1", GX2_SURFACE_DIM_TEXTURE_2D, 256, 256, 1, 9, GX2_SURFACE_FORMAT_UNORM_BC1, GX2_SURFACE_USE_TEXTURE,
         GX2_TILE_MODE_DEFAULT, GX2_AA_MODE1X);
    show("bc3", GX2_SURFACE_DIM_TEXTURE_2D, 512, 128, 1, 4, GX2_SURFACE_FORMAT_UNORM_BC3, GX2_SURFACE_USE_TEXTURE,
         GX2_TILE_MODE_DEFAULT, GX2_AA_MODE1X);
    show("linear", GX2_SURFACE_DIM_TEXTURE_2D, 100, 30, 1, 1, rgba8, GX2_SURFACE_USE_TEXTURE,
         GX2_TILE_MODE_LINEAR_ALIGNED, GX2_AA_MODE1X);
    show("tex1d", GX2_SURFACE_DIM_TEXTURE_1D, 256, 1, 1, 1, rgba8, GX2_SURFACE_USE_TEXTURE, GX2_TILE_MODE_DEFAULT,
         GX2_AA_MODE1X);
    show("r8small", GX2_SURFACE_DIM_TEXTURE_2D, 16, 16, 1, 1, GX2_SURFACE_FORMAT_UNORM_R8, GX2_SURFACE_USE_TEXTURE,
         GX2_TILE_MODE_DEFAULT, GX2_AA_MODE1X);
    show("rgba16f", GX2_SURFACE_DIM_TEXTURE_2D, 640, 360, 1, 1, GX2_SURFACE_FORMAT_FLOAT_R16_G16_B16_A16,
         GX2_SURFACE_USE_TEXTURE | GX2_SURFACE_USE_COLOR_BUFFER, GX2_TILE_MODE_DEFAULT, GX2_AA_MODE1X);
    show("array", GX2_SURFACE_DIM_TEXTURE_2D_ARRAY, 128, 128, 6, 1, rgba8, GX2_SURFACE_USE_TEXTURE,
         GX2_TILE_MODE_DEFAULT, GX2_AA_MODE1X);
    show("cube", GX2_SURFACE_DIM_TEXTURE_CUBE, 64, 64, 6, 7, rgba8, GX2_SURFACE_USE_TEXTURE, GX2_TILE_MODE_DEFAULT,
         GX2_AA_MODE1X);
    show("tex3d", GX2_SURFACE_DIM_TEXTURE_3D, 32, 32, 32, 1, rgba8, GX2_SURFACE_USE_TEXTURE, GX2_TILE_MODE_DEFAULT,
         GX2_AA_MODE1X);
    show("msaa4", GX2_SURFACE_DIM_TEXTURE_2D_MSAA, 1280, 720, 1, 1, rgba8, GX2_SURFACE_USE_COLOR_BUFFER,
         GX2_TILE_MODE_DEFAULT, GX2_AA_MODE4X);
    uint32_t size, unk;
    GX2CalcTVSize(GX2_TV_RENDER_MODE_WIDE_1080P, rgba8, GX2_BUFFERING_MODE_DOUBLE, &size, &unk);
    OSReport("tv size 1080p double %u\n", size);
    GX2CalcTVSize(GX2_TV_RENDER_MODE_WIDE_720P, rgba8, GX2_BUFFERING_MODE_DOUBLE, &size, &unk);
    OSReport("tv size 720p double %u\n", size);
    /* Not GX2CalcTVSize of 480p wide: Cemu (6635520 for triple), decaf-emu (4919040) and the aligned surface
     * (4976640) all differ, and no console figure is at hand. */
    GX2CalcDRCSize(GX2_DRC_RENDER_MODE_SINGLE, rgba8, GX2_BUFFERING_MODE_DOUBLE, &size, &unk);
    OSReport("drc size double %u\n", size);
    return 0;
}
