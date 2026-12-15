#include "once.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    char entry[] = "TEST=AB";
    const char *env[] = {"TESTING=bad", entry, NULL};
    once_config cfg = {.size = sizeof cfg, .version = ONCE_ABI, .environment = env};
    once_instance *instance = NULL;
    assert(!once_open(&cfg, &instance));
    entry[5] = 'Z';
    uint64_t out = 0;
    assert(!once_call_exercise(instance, 1, &out) && out == 112);
    assert(!once_call_exercise(instance, 0, &out) && out == 112);
    assert(!once_thread_detach(instance));
    assert(!once_call_exercise(instance, 0, &out) && out == 100);
    assert(!once_close(instance));
    puts("SysV: once, mutex, copied environment and per-thread errno OK");
}
