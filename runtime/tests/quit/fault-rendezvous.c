/* Include the renderer to exercise its private fault callback without a GPU.
 * The harness links with --gc-sections to discard the unused renderer code. */
#include "gxvk.c"
#include <signal.h>

static rl_gxvk renderer;
static gx_snapshot snapshot = { .owner = &renderer };

static void sink(void) { (void)write(STDOUT_FILENO, "sink ran\n", sizeof "sink ran\n" - 1); }

static void on_signal(int sig)
{
    (void)sig;
    land_copy(&snapshot);
}

int main(void)
{
    /* Force the eventfd write in land_copy -> rendezvous to return EBADF. */
    rl_report_prepare();
    renderer.request = eventfd(0, EFD_CLOEXEC);
    if (renderer.request < 0 || close(renderer.request) || !rl_at_runtime_finish(sink))
        return 2;
    struct sigaction sa = { .sa_handler = on_signal };
    if (sigemptyset(&sa.sa_mask) || sigaction(SIGUSR1, &sa, NULL) || raise(SIGUSR1))
        return 3;
    return 4; /* rendezvous must not return to the handler */
}
