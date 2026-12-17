/* Exercise real Android init/drain with platform services stubbed on Linux. */
#include "core.h"
#include "hostlib.h"
#include <relift/finish.h>
#include <relift/settings.h>
#include <SDL3/SDL.h>
#include <android/log.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

void rl_set_asset_loader(rl_asset_loader f) { (void)f; }
void rl_report_set_dir(const char *s) { (void)s; }
void rl_hostlib_on_gpu_driver_failed(void (*f)(const char *)) { (void)f; }
void rl_hostlib_on_gpu_driver_loaded(void (*f)(const char *)) { (void)f; }
void rl_hostlib_set_driver_choice(bool offered) { (void)offered; }
void rl_settings_set_app(const char *name) { (void)name; }
void *SDL_GetAndroidJNIEnv(void) { return NULL; }
void *SDL_GetAndroidActivity(void) { return NULL; }
const char *SDL_GetAndroidInternalStoragePath(void) { return NULL; }
void *SDL_LoadFile(const char *name, size_t *size) { (void)name; (void)size; return NULL; }
void SDL_free(void *p) { (void)p; }
int __android_log_write(int priority, const char *tag, const char *text)
{ (void)priority; (void)tag; (void)text; return 0; }
int __android_log_print(int priority, const char *tag, const char *format, ...)
{ (void)priority; (void)tag; (void)format; return 0; }

static int drains, waits;
int __wrap_usleep(useconds_t delay)
{
    /* An empty log pipe should need only the drain's final 5 ms interval. */
    if (delay == 5000)
        ++drains;
    else
        ++waits;
    return 0;
}
int __wrap_nanosleep(const struct timespec *duration, struct timespec *remain)
{ (void)duration; (void)remain; ++waits; return 0; }

static int relift_info_main(void) { return 91; }
static int rl_nds_main(int *program, int argc, char **argv)
{ (void)program; (void)argc; (void)argv; return 42; }
#include "entry.h"

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    int report = dup(STDERR_FILENO); /* Android init diverts stderr to logcat. */
    if (report < 0)
        return 2;
    int status = strcmp(argv[1], "android") == 0 ? SDL_main(1, argv) : rl_finish_main(42);
    return dprintf(report, "status=%d drains=%d waits=%d\n", status, drains, waits) < 0;
}
