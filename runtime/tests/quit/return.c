/** A cooperative guest closes its window and returns to generated main.
 * Run via wine.py: a CRT return would hang in detach.dll after flushing. */
#include <relift/finish.h>
#include <relift/window.h>
#include "quit.h"

#include <stdio.h>
#include <windows.h>

static void close_guest(void *user, rl_window *window, int event)
{
    if (!user && !window && event == RL_WINDOW_CLOSE)
        putchar('l');
}

static int guest_main(void)
{
    if (!LoadLibraryA(".\\detach.dll"))
        return 85;
    rl_window_set_quit_grace(600);
    rl_window_set_events(close_guest, NULL);
    setvbuf(stdout, NULL, _IOFBF, 4096);
    putchar('s');
    fflush(stdout);
    rl_quit_request(143);
    putchar('f'); /* teardown complete, still buffered */
    return 42;
}

int main(void) { return rl_finish_main(guest_main()); }
