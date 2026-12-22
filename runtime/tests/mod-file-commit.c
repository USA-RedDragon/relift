#include "../guests/switch/fs.c"
#include <assert.h>
#include <sys/resource.h>

int main(void)
{
    struct rlimit limit = {32, 32};
    assert(!setrlimit(RLIMIT_NOFILE, &limit));
    fs_save s = {.mount = "./slot"};
    assert(!mkdir(s.mount, 0700));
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
    fs_save_event *list = commit_events(&s);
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
    puts("96 pending events on one parent under RLIMIT_NOFILE=32 passed");
}
