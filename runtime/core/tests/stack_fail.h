#if defined(__linux__)
enum { FAIL_ARGC = 173 };
static bool fail_argp;
static void (*observe_failure)(void);
void *__real_calloc(size_t n, size_t size);
void *__wrap_calloc(size_t n, size_t size);
void *__wrap_calloc(size_t n, size_t size)
{
    if (fail_argp && n == FAIL_ARGC + 1 && size == sizeof(uint64_t)) {
        fail_argp = false;
        if (observe_failure)
            observe_failure();
        return NULL;
    }
    return __real_calloc(n, size);
}
#endif
