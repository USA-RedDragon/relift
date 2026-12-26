/**
 * @file imports.c
 * @brief rl_vita_import: an import stub's call runs the function its
 * library and function NID name, under the kernel lock, and gives the token
 * to a better ready thread at the end. Arguments and results follow the ARM
 * procedure call standard (r0 to r3, then the stack; the result in r0). An
 * import this layer does not implement stops the program with a report
 * naming its library and function (the names program.c carries from the
 * NID database), or their NIDs when the database has no name.
 */
#include "vita.h"

#include <stdio.h>

uint32_t vita_arg(rl_ctx *c, unsigned i)
{
    if (i < 4)
        return c->r[i];
    return vita_read32(c->r[13] + 4u * (i - 4u));
}

/** @brief The implemented import of lib_nid and fn_nid, or NULL. */
static const vita_hle *find(uint32_t lib_nid, uint32_t fn_nid)
{
    const vita_hle *const tables[] = { vita_hle_threads, vita_hle_sysmem, vita_hle_clib, vita_hle_process,
                                       vita_hle_io,      vita_hle_display, vita_hle_ctrl, vita_hle_fs };
    const uint32_t counts[] = { vita_hle_threads_count, vita_hle_sysmem_count, vita_hle_clib_count, vita_hle_process_count,
                                vita_hle_io_count,      vita_hle_display_count, vita_hle_ctrl_count, vita_hle_fs_count };
    for (unsigned k = 0; k < sizeof counts / sizeof counts[0]; k++)
        for (uint32_t i = 0; i < counts[k]; i++)
            if (tables[k][i].lib_nid == lib_nid && tables[k][i].fn_nid == fn_nid)
                return &tables[k][i];
    return NULL;
}

/** @brief The names of the import lib_nid and fn_nid from program.c, or NULL. */
static const rl_vita_import_name *names(uint32_t lib_nid, uint32_t fn_nid)
{
    const rl_vita_program *p = vita_p.prog;
    for (uint32_t i = 0; p && i < p->import_count; i++)
        if (p->imports[i].lib_nid == lib_nid && p->imports[i].fn_nid == fn_nid)
            return &p->imports[i];
    return NULL;
}

int vita_stop(rl_ctx *c, const char *what)
{
    uint32_t code = rl_stop_code(c, "vita", "%s", what);
    vita_process_exit(code);
    return rl_pend_exit_process(c, code);
}

int rl_vita_import(rl_ctx *c, uint8_t *mem, uint32_t lib_nid, uint32_t fn_nid, uint32_t stub)
{
    (void)mem;
    vita_lock();
    vita_thread *t = vita_self(c);
    if (vita_p.exiting || !t)
        vita_park();
    const vita_hle *h = find(lib_nid, fn_nid);
    int r;
    if (!h) {
        const rl_vita_import_name *n = names(lib_nid, fn_nid);
        char lib[48], fn[96], what[256];
        if (n && n->library)
            snprintf(lib, sizeof lib, "%s", n->library);
        else
            snprintf(lib, sizeof lib, "library 0x%08X", lib_nid);
        if (n && n->function)
            snprintf(fn, sizeof fn, "%s", n->function);
        else
            snprintf(fn, sizeof fn, "function 0x%08X", fn_nid);
        snprintf(what, sizeof what,
                 "import %s of %s (library NID 0x%08X, function NID 0x%08X) called from stub 0x%08x is not implemented",
                 fn, lib, lib_nid, fn_nid, stub);
        r = vita_stop(c, what);
    } else {
        r = h->fn(c, t);
        if (r == RL_OK)
            vita_resched_point(t);
    }
    vita_unlock();
    return r;
}

int rl_vita_svc(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    vita_lock();
    char what[128];
    snprintf(what, sizeof what, "SVC #0x%02X in %s state: a user module calls the kernel through its imports",
             code & 0xFFu, (code & 0x100u) ? "Thumb" : "ARM");
    int r = vita_stop(c, what);
    vita_unlock();
    return r;
}