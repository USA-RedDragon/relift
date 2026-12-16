/** @file support.c
 * @brief Single-threaded WASI: propagate exit through the lifted ABI, report stops on stderr.
 */
#include "core.h"
#include <stdlib.h>

static const rl_report_guest *guest;
static const char *module;
static const char *name;

void rl_report_set_guest(const rl_report_guest *g) { guest = g; }
bool rl_report_peek(uint64_t a, void *out, size_t n) { return guest && guest->peek && guest->peek(a, out, n); }
void rl_report_info(const char *key, const char *value)
{
    if (key && value)
        name = value;
}
void rl_report_module(const char *label, uint64_t base, uint64_t size, const char *id)
{
    (void)base;
    (void)size;
    (void)id;
    module = label;
}

int rl_report_stop(rl_ctx *c, const char *kind, const char *summary, const rl_miss_info *m, char *path, size_t n)
{
    (void)c;
    if (path && n)
        path[0] = 0;
    fprintf(stderr, "%s (%s): %s: %s", name ? name : "relift", module ? module : "?", kind, summary);
    if (m)
        fprintf(stderr, " at 0x%llx", (unsigned long long)m->target);
    fputc('\n', stderr);
    return -1;
}

void rl_log(int level, const char *tag, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "%s[%d]: ", tag, level);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

int rl_pend_exit_process(rl_ctx *c, uint32_t code)
{
    rl_common(c)->pend = (rl_pending){.kind = RL_PEND_EXIT_PROCESS, .code = code, .sp = RL_SP_NONE};
    return RL_PENDING;
}

void rl_process_exit(uint32_t code) { exit((int)code); }
