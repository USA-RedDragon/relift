#include <coreinit/screen.h>
#include <coreinit/core.h>
#include <coreinit/thread.h>
#include <coreinit/foreground.h>
#include <proc_ui/procui.h>
#include <whb/proc.h>
#include <string.h>
static const char msg[] = "hello relift";
int main(void) {
    WHBProcInit();
    OSScreenInit();
    OSScreenPutFontEx(SCREEN_TV, 0, 0, msg);
    while (WHBProcIsRunning()) { OSSleepTicks(OSMillisecondsToTicks(16)); }
    OSScreenShutdown();
    WHBProcShutdown();
    return 0;
}
