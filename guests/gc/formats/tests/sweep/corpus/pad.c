/* Standard SI pad probe. Hold A in both runners for the whole test. */
#include <gccore.h>
#include <stdio.h>

int main(void)
{
    SYS_STDIO_Report(true);
    VIDEO_Init();
    PAD_Init();
    PADStatus status[4] = {0};
    u32 motors = 0;
    for (int frame = 0; frame < 30; frame++) {
        VIDEO_WaitVSync();
        motors = PAD_Read(status);
        if (!status[0].err && frame >= 5) break;
    }
    PAD_ControlMotor(0, PAD_MOTOR_RUMBLE);
    const PADStatus *s = status;
    printf("pad %s err=%d buttons=%04x stick=%d,%d c=%d,%d lr=%d,%d motors=%08x\n",
           !s->err && (s->button & PAD_BUTTON_A) ? "PASS" : "FAIL", s->err,
           s->button, s->stickX, s->stickY, s->substickX, s->substickY, s->triggerL, s->triggerR, motors);
    fflush(stdout);
    VIDEO_WaitVSync();
    PAD_ControlMotor(0, PAD_MOTOR_STOP);
    for (;;) VIDEO_WaitVSync();
}
