/* A Wii homebrew built with libogc's ordinary start-up: crt0, SYS_Init with its
 * IOS reload, ES queries and SYSCONF read, LWP threads, VIDEO_Init and
 * WPAD_Init (Bluetooth). It reports what the IOS answered through the debug
 * UART and draws one frame of colour bars into the external framebuffer. */

#include <gccore.h>
#include <wiiuse/wpad.h>
#include <network.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static u32 yuy2(u8 y, u8 u, u8 v)
{
	return (u32)y << 24 | (u32)u << 16 | (u32)y << 8 | v;
}

static void bars(u32 *xfb, const GXRModeObj *mode)
{
	/* Colour bars as YUY2 pairs (Y0 Cb Y1 Cr): white, yellow, cyan, green, magenta, red, blue, black. */
	static const u32 colors[8] = {
		0xeb80eb80, 0xd210d292, 0xaaa5aa10, 0x903a9022,
		0x6acc6adc, 0x515551ef, 0x29f0296e, 0x10801080,
	};
	unsigned w = mode->fbWidth / 2;
	for (unsigned y = 0; y < mode->xfbHeight; y++)
		for (unsigned x = 0; x < w; x++) {
			u32 c = colors[x * 8 / w];
			if (y > mode->xfbHeight * 3 / 4)
				c = yuy2((u8)(16 + x * 219 / w), 128, 128);
			xfb[y * w + x] = c;
		}
}

int main(void)
{
	SYS_STDIO_Report(true);
	printf("wiiboot: ios %d rev %d\n", (int)IOS_GetVersion(), (int)IOS_GetRevision());
	u64 title = 0;
	s32 es = ES_GetTitleID(&title);
	printf("wiiboot: es title %d %08x%08x\n", (int)es, (unsigned)(title >> 32), (unsigned)title);
	u32 titles = 0;
	printf("wiiboot: es titles %d %u\n", (int)ES_GetNumTitles(&titles), (unsigned)titles);
	printf("wiiboot: sysconf %d lang %d aspect %d\n", (int)CONF_Init(), (int)CONF_GetLanguage(),
	       (int)CONF_GetAspectRatio());

	VIDEO_Init();
	GXRModeObj *mode = VIDEO_GetPreferredMode(NULL);
	printf("wiiboot: video progressive %d component %d mode %u %ux%u\n", (int)CONF_GetProgressiveScan(),
	       (int)VIDEO_HaveComponentCable(), (unsigned)mode->viTVMode, (unsigned)mode->fbWidth,
	       (unsigned)mode->xfbHeight);
	u32 *xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(mode));
	VIDEO_Configure(mode);
	bars(xfb, mode);
	VIDEO_SetNextFramebuffer(xfb);
	VIDEO_SetBlack(false);
	VIDEO_Flush();
	VIDEO_WaitVSync();

	printf("wiiboot: wpad init %d\n", (int)WPAD_Init());
	u32 type = 0xff;
	WPAD_ScanPads();
	printf("wiiboot: wpad probe %d type %u\n", (int)WPAD_Probe(0, &type), (unsigned)type);
	/* The console has no network: libogc's net_init must fail, not wait. */
	printf("wiiboot: net init %d\n", (int)net_init());
	for (int i = 0; i < 3; i++)
		VIDEO_WaitVSync();
	printf("wiiboot: frame drawn\n");
	for (;;)
		VIDEO_WaitVSync();
}
