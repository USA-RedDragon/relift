/** @file main.c
 * @brief Boot a statically linked cartridge, with optional FAT storage. */
#include "core.h"
#include <gccore.h>
#include <fat.h>
#include <ogc/lwp_watchdog.h>
#include <sdcard/wiisd_io.h>
#include <unistd.h>
#include <string.h>
#include <wiiuse/wpad.h>

extern int rl_cartridge_main(int argc, char **argv);

uint64_t rl_clock_ns(void) { return ticks_to_microsecs(gettime()) * 1000ull; }
void rl_sleep_ns(uint64_t ns)
{
    while (ns >= 1000000000u) {
        usleep(1000000);
        ns -= 1000000000u;
    }
    usleep((ns + 999) / 1000);
}

int main(int argc, char **argv)
{
    SYS_STDIO_Report(true);
    setvbuf(stdout, NULL, _IONBF, 0);
    PAD_Init();
    WPAD_Init();
    bool mounted = fatMountSimple("sd", &__io_wiisd);
    if (mounted)
        chdir("sd:/");
#ifdef RL_WII_TEST_SD
    char marker[12] = {0};
    FILE *file = mounted ? fopen("sd:/probe.txt", "rb") : NULL;
    if (!file || fread(marker, 1, 11, file) != 11 || strcmp(marker, "wii-scratch"))
        return 2;
    fclose(file);
#endif
#ifdef RL_WII_TEST
#ifndef RL_WII_TEST_FRAMES
#define RL_WII_TEST_FRAMES "30"
#endif
    char *args[] = {"relift", "--frames", RL_WII_TEST_FRAMES, "--stats",
#ifdef RL_WII_TEST_SD
                    "--dump-ram", "sd:/ram.bin", "--png", "sd:/frame.png", "--wav", "sd:/pcm.wav",
#endif
                    NULL};
    argc = sizeof args / sizeof *args - 1;
    argv = args;
#endif
    uint64_t start = rl_clock_ns();
    int rc = rl_cartridge_main(argc, argv);
    printf("DONE rc=%d time_us=%llu\n", rc, (unsigned long long)((rl_clock_ns() - start) / 1000));
    if (mounted)
        fatUnmount("sd:");
    WPAD_Shutdown();
    return rc;
}
