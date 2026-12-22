#define pthread_create test_pthread_create
#include "../../present.c"
#undef pthread_create
#include <stdarg.h>
#include <assert.h>
#include <unistd.h>

void rl_window_size(rl_window *w, uint32_t *width, uint32_t *height)
{
    (void)w;
    *width = *height = 0;
}
void rl_render_window_size_set(uint32_t width, uint32_t height) { assert(!width && !height); }

static const char *setting;
static char message[1024];
const char *rl_setting_str(const char *key) { return strcmp(key, "present.capture") == 0 ? setting : ""; }
uint32_t rl_setting_enum(const char *key) { (void)key; return 0; }
int rl_settings_watch(rl_settings_watcher fn, void *user) { (void)fn; (void)user; return 0; }
void rl_log(int level, const char *tag, const char *fmt, ...)
{
    (void)level; (void)tag;
    va_list args;
    va_start(args, fmt);
    vsnprintf(message, sizeof message, fmt, args);
    va_end(args);
}
bool rl_fg_wanted(void) { return false; }
#if defined(__linux__)
void rl_place_role_enter(rl_place_role role) { (void)role; }
#endif
bool rl_flashwatch_open(rl_flashwatch *f, const char *spec) { (void)f; (void)spec; return false; }
static rlvk_result pool(rlvk_handle d, const rlvk_command_pool_create_info *i, const void *a, rlvk_handle *o) { (void)d; (void)i; (void)a; *o = 1; return 0; }
static rlvk_result command(rlvk_handle d, const rlvk_command_buffer_allocate_info *i, rlvk_handle *o) { (void)d; (void)i; *o = 1; return 0; }
static rlvk_result fence(rlvk_handle d, const rlvk_fence_create_info *i, const void *a, rlvk_handle *o) { (void)d; (void)i; (void)a; *o = 1; return 0; }
static rlvk_result semaphore(rlvk_handle d, const rlvk_semaphore_create_info *i, const void *a, rlvk_handle *o) { (void)d; (void)i; (void)a; *o = 1; return 0; }
const rlvk_dev *rl_vkdev(void)
{
    static const rlvk_dev device = { .surfaces = true, .vkCreateCommandPool = pool, .vkAllocateCommandBuffers = command, .vkCreateFence = fence, .vkCreateSemaphore = semaphore };
    return &device;
}
int test_pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*start)(void *), void *arg)
{
    (void)thread; (void)attr;
    ((rl_present *)arg)->quit = true;
    start(arg);
    return 0;
}
int main(int argc, char **argv)
{
    const char *tmp = getenv("TMPDIR");
    assert(tmp && (argc == 3 || argc == 6 || argc == 7));
    size_t size = strlen(tmp) + strlen(argv[1]) + 12;
    char *spec = malloc(size);
    assert(spec);
    if (argc == 7) {
        assert(chdir(tmp) == 0);
        snprintf(spec, size, "%s", argv[1]);
    } else {
        snprintf(spec, size, "%s/capture:%s", tmp, argv[1]);
    }
    setting = spec;
    rl_window window = {0};
    rl_present *p = rl_present_open(&window);
    assert(p);
    if (argc >= 6) {
        char expected[1024];
        if (argc == 7)
            snprintf(expected, sizeof expected, "%s", argv[2]);
        else
            snprintf(expected, sizeof expected, "%s/capture%s", tmp, argv[2]);
        if (strcmp(p->pc_dir, expected) || p->pc_every != strtoull(argv[3], NULL, 10) ||
            p->pc_from != strtoull(argv[4], NULL, 10) || p->pc_to != strtoull(argv[5], NULL, 10)) {
            fprintf(stderr, "valid capture lost: dir=%s every=%llu from=%llu to=%llu log=%s\n", p->pc_dir,
                    (unsigned long long)p->pc_every, (unsigned long long)p->pc_from,
                    (unsigned long long)p->pc_to, message);
            return 1;
        }
        return 0;
    }
    if (p->pc_dir[0] || !strstr(message, "present.capture") || !strstr(message, argv[2])) {
        fprintf(stderr, "overflow interval accepted or diagnostic missing: dir=%s every=%llu log=%s\n", p->pc_dir, (unsigned long long)p->pc_every, message);
        return 1;
    }
    return 0;
}
