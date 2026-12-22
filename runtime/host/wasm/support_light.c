/** @file support_light.c
 * @brief Single-threaded WASI stand-ins for the report, log and port services (core/report.c, log.c, ports.c) of a
 * guest that does not carry the menu: stops and logs go to stderr and no control has a binding. A guest that links
 * the menu (menu_host.c) links the real core files instead.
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

#include <relift/ports.h>

rl_control_ref rl_ports_find(const char *port, const char *control)
{
    (void)port;
    (void)control;
    return RL_PORT_NONE;
}

float rl_ports_read(rl_control_ref ref)
{
    (void)ref;
    return 0.0f;
}

bool rl_report_unknown(uint64_t key, const char *tag, const char *fmt, ...)
{
    (void)key;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "%s: unknown ", tag);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    return false;
}
