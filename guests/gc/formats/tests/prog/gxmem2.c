/* A Wii homebrew that draws one GX quad whose vertex colour is an indexed
 * attribute in MEM2 (the arena libogc gives from 0x90000000): red over the
 * black clear. A front end that reads only MEM1 draws the quad black. */

#include <gccore.h>
#include <malloc.h>
#include <stdio.h>
#include <string.h>

#define FIFO_SIZE (256 * 1024)

static void quad(void)
{
	GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
	GX_Position3f32(160, 120, -1);
	GX_Color1x8(0);
	GX_Position3f32(480, 120, -1);
	GX_Color1x8(0);
	GX_Position3f32(480, 360, -1);
	GX_Color1x8(0);
	GX_Position3f32(160, 360, -1);
	GX_Color1x8(0);
	GX_End();
}

int main(void)
{
	SYS_STDIO_Report(true);
	VIDEO_Init();
	GXRModeObj *mode = VIDEO_GetPreferredMode(NULL);
	u32 *xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(mode));
	VIDEO_Configure(mode);
	VIDEO_SetNextFramebuffer(xfb);
	VIDEO_SetBlack(false);
	VIDEO_Flush();
	VIDEO_WaitVSync();

	void *fifo = memalign(32, FIFO_SIZE);
	memset(fifo, 0, FIFO_SIZE);
	GX_Init(fifo, FIFO_SIZE);
	GX_SetCopyClear((GXColor){0, 0, 0, 255}, 0x00ffffff);
	GX_SetViewport(0, 0, mode->fbWidth, mode->efbHeight, 0, 1);
	u32 lines = GX_SetDispCopyYScale(GX_GetYScaleFactor(mode->efbHeight, mode->xfbHeight));
	GX_SetScissor(0, 0, mode->fbWidth, mode->efbHeight);
	GX_SetDispCopySrc(0, 0, mode->fbWidth, mode->efbHeight);
	GX_SetDispCopyDst(mode->fbWidth, lines);
	GX_SetCopyFilter(mode->aa, mode->sample_pattern, GX_TRUE, mode->vfilter);
	GX_SetFieldMode(mode->field_rendering, mode->viHeight == 2 * mode->xfbHeight ? GX_ENABLE : GX_DISABLE);
	GX_SetCullMode(GX_CULL_NONE);
	GX_SetDispCopyGamma(GX_GM_1_0);

	Mtx44 proj;
	guOrtho(proj, 0, mode->efbHeight - 1, 0, mode->fbWidth - 1, 0, 300);
	GX_LoadProjectionMtx(proj, GX_ORTHOGRAPHIC);
	Mtx view;
	guMtxIdentity(view);
	GX_LoadPosMtxImm(view, GX_PNMTX0);

	/* The colour array: four bytes at the start of the MEM2 arena. */
	u8 *colours = (u8 *)(((u32)SYS_GetArena2Lo() + 31) & ~31u);
	SYS_SetArena2Lo(colours + 32);
	colours[0] = 255;
	colours[1] = 0;
	colours[2] = 0;
	colours[3] = 255;
	DCFlushRange(colours, 32);
	printf("gxmem2: colours at %08x\n", (unsigned)MEM_VIRTUAL_TO_PHYSICAL(colours));

	GX_ClearVtxDesc();
	GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
	GX_SetVtxDesc(GX_VA_CLR0, GX_INDEX8);
	GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
	GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
	GX_SetArray(GX_VA_CLR0, colours, 4);
	GX_SetNumChans(1);
	GX_SetNumTexGens(0);
	GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
	GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
	GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);

	for (int frame = 0;; frame++) {
		quad();
		GX_DrawDone();
		GX_CopyDisp(xfb, GX_TRUE);
		GX_DrawDone();
		VIDEO_SetNextFramebuffer(xfb);
		VIDEO_Flush();
		VIDEO_WaitVSync();
		if (frame == 3)
			printf("gxmem2: drawn\n");
	}
}
