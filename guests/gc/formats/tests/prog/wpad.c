/* A libogc program that reads the Wii Remote through WPAD (libogc's own
 * wiiuse and Bluetooth stack on the IOS HLE): the buttons, the IR pointer
 * and the Nunchuk. It prints each change through the debug UART and ends
 * with "wpad done". Built by build-wpad.sh. */
#include <gccore.h>
#include <stdio.h>
#include <wiiuse/wpad.h>

int main(void)
{
	u32 type = 0, last_btn = 0xffffffff, last_nc = 0xffffffff;
	int last_ir = -1, last_x = -1, last_y = -1;
	int frames, rc, connected = 0;

	SYS_STDIO_Report(true);
	VIDEO_Init();
	/* A black framebuffer on screen, so the console counts fields as a game's would. */
	GXRModeObj *mode = VIDEO_GetPreferredMode(NULL);
	u32 *xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(mode));
	VIDEO_Configure(mode);
	VIDEO_ClearFrameBuffer(mode, xfb, COLOR_BLACK);
	VIDEO_SetNextFramebuffer(xfb);
	VIDEO_SetBlack(false);
	VIDEO_Flush();
	VIDEO_WaitVSync();
	rc = WPAD_Init();
	printf("wpad init %d\n", rc);
	WPAD_SetDataFormat(0, WPAD_FMT_BTNS_ACC_IR);
	for (frames = 0; frames < 3600; frames++) {
		VIDEO_WaitVSync();
		WPAD_ScanPads();
		rc = WPAD_Probe(0, &type);
		if (rc != WPAD_ERR_NONE)
			continue;
		if (!connected) {
			connected = 1;
			printf("connected at %d type %u\n", frames, (unsigned)type);
		}
		WPADData *d = WPAD_Data(0);
		if (d->btns_h != last_btn) {
			last_btn = d->btns_h;
			printf("buttons %04x\n", (unsigned)last_btn);
		}
		if (d->ir.valid != last_ir || (d->ir.valid && (d->ir.x != last_x || d->ir.y != last_y))) {
			last_ir = d->ir.valid;
			last_x = d->ir.x;
			last_y = d->ir.y;
			printf("ir %d %d %d\n", last_ir, last_x, last_y);
		}
		if (d->exp.type == WPAD_EXP_NUNCHUK) {
			u32 nc = ((u32)d->exp.nunchuk.js.pos.x << 16) | ((u32)d->exp.nunchuk.js.pos.y << 8) |
				 d->exp.nunchuk.btns_held;
			if (nc != last_nc) {
				last_nc = nc;
				printf("nunchuk %d %d %02x\n", d->exp.nunchuk.js.pos.x, d->exp.nunchuk.js.pos.y,
				       (unsigned)d->exp.nunchuk.btns_held);
			}
		}
		if (last_btn & WPAD_BUTTON_HOME)
			break;
	}
	printf("wpad done\n");
	for (;;)
		__asm__ volatile("b .");
}
