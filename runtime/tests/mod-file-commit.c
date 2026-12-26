#include "../guests/switch/fs.c"
#include <assert.h>
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#else
#include <sys/resource.h>
#endif

int main(void)
{
    fs_save s = {.mount = "./slot"};
#ifdef _WIN32
    assert(!_mkdir(s.mount));
#else
    struct rlimit limit = {32, 32};
    assert(!setrlimit(RLIMIT_NOFILE, &limit));
    assert(!mkdir(s.mount, 0700));
#endif
    for (unsigned i = 0; i < 96; ++i) {
        fs_save_path *p = calloc(1, sizeof *p);
        assert(p);
        snprintf(p->relative, sizeof p->relative, "file%u", i);
        char name[64];
        snprintf(name, sizeof name, "./slot/file%u", i);
        FILE *f = fopen(name, "wb");
        assert(f && !fclose(f));
        p->dirty = true;
        p->next = s.paths;
        s.paths = p;
    }
#ifdef _WIN32
    DWORD before, during, after;
    assert(GetProcessHandleCount(GetCurrentProcess(), &before));
#endif
    fs_save_event *list = commit_events(&s);
#ifdef _WIN32
    assert(GetProcessHandleCount(GetCurrentProcess(), &during));
    assert(during == before + 1);
#endif
    unsigned count = 0;
    rl_save_parent *first = list ? list->parent : NULL;
    while (list) {
        fs_save_event *next = list->next;
        assert(list->parent && list->parent == first);
        rl_save_parent_release(list->parent);
        free(list);
        list = next;
        ++count;
    }
    assert(count == 96);
#ifdef _WIN32
    assert(GetProcessHandleCount(GetCurrentProcess(), &after));
    assert(after == before);
    printf("%u pending events share one parent handle (%lu -> %lu -> %lu)\n", count,
           (unsigned long)before, (unsigned long)during, (unsigned long)after);
#else
    puts("96 pending events on one parent under RLIMIT_NOFILE=32 passed");
#endif
}
