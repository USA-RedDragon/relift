/**
 * @file wasi.c
 * @brief WASI preview1 for lifted modules, forwarded to uvwasi
 * (runtime/third_party/uvwasi). Each import has the lifted signature: its
 * arguments are the window slots c->fp[0..n] and its errno goes to
 * c->fp[0]. Guest pointers are module offsets; every one is checked against
 * the memory size before it becomes a host pointer, and structures cross in
 * the wasm layout through uvwasi's serdes. proc_exit unwinds the lifted
 * frames as a trap instead of calling exit.
 */
#include "wasm.h"

#include <stdlib.h>

#include "uvwasi.h"
#include "wasi_serdes.h"

static uvwasi_t g_wasi;
static int g_ready;

int rl_wasi_init_sockets(int argc, const char **argv, const char **envp, int npre,
                         const char **guest, const char **host, int nsock, const rl_wasi_socket *sockets)
{
    if (argc < 0 || npre < 0 || nsock < 0 || (nsock && !sockets))
        return -1;
    uvwasi_options_t o;
    uvwasi_options_init(&o);
    uvwasi_preopen_t *pre = calloc(npre > 0 ? (size_t)npre : 1, sizeof *pre);
    uvwasi_preopen_socket_t *net = nsock ? calloc((size_t)nsock, sizeof *net) : NULL;
    if (!pre || (nsock && !net)) {
        free(pre);
        free(net);
        return -1;
    }
    for (int i = 0; i < npre; i++) {
        pre[i].mapped_path = guest[i];
        pre[i].real_path = host[i];
    }
    for (int i = 0; i < nsock; i++) {
        net[i].address = sockets[i].address;
        net[i].port = sockets[i].port;
        net[i].connect = sockets[i].connect;
    }
    o.argc = (uvwasi_size_t)argc;
    o.argv = argv;
    o.envp = envp;
    o.preopenc = (uvwasi_size_t)npre;
    o.preopens = pre;
    o.preopen_socketc = (uvwasi_size_t)nsock;
    o.preopen_sockets = net;
    uvwasi_errno_t e = uvwasi_init(&g_wasi, &o);
    free(net);
    free(pre);
    if (e != UVWASI_ESUCCESS)
        return -1;
    g_ready = 1;
    return 0;
}

int rl_wasi_init(int argc, const char **argv, const char **envp, int npre, const char **guest, const char **host)
{
    return rl_wasi_init_sockets(argc, argv, envp, npre, guest, host, 0, NULL);
}

#define A32(i) ((uint32_t)c->fp[i])
#define A64(i) (c->fp[i])
#define RET(e)                                                                                                         \
    do {                                                                                                               \
        c->fp[0] = (uint64_t)(e);                                                                                      \
        return RL_OK;                                                                                                  \
    } while (0)
#define CHECK(p, n)                                                                                                    \
    do {                                                                                                               \
        if (!g_ready)                                                                                                  \
            RET(UVWASI_ENOSYS);                                                                                        \
        if ((uint64_t)(p) + (uint64_t)(n) > rl_wasm_size(c))                                                               \
            RET(UVWASI_EFAULT);                                                                                        \
    } while (0)
#define READY()                                                                                                        \
    do {                                                                                                               \
        if (!g_ready)                                                                                                  \
            RET(UVWASI_ENOSYS);                                                                                        \
    } while (0)
#define W(name) RL_LIFTED(rlw_wasi_snapshot_preview1__##name)

static uvwasi_errno_t put32(rl_ctx *c, uint8_t *mem, uint32_t at, uint32_t v)
{
    if ((uint64_t)at + 4 > rl_wasm_size(c))
        return UVWASI_EFAULT;
    uvwasi_serdes_write_uint32_t(mem, at, v);
    return UVWASI_ESUCCESS;
}

static uvwasi_errno_t put64(rl_ctx *c, uint8_t *mem, uint32_t at, uint64_t v)
{
    if ((uint64_t)at + 8 > rl_wasm_size(c))
        return UVWASI_EFAULT;
    uvwasi_serdes_write_uint64_t(mem, at, v);
    return UVWASI_ESUCCESS;
}

static uvwasi_errno_t strings(rl_ctx *c, uint8_t *mem, uint32_t ptrs, uint32_t buf, int env)
{
    uvwasi_size_t n, size;
    uvwasi_errno_t e = env ? uvwasi_environ_sizes_get(&g_wasi, &n, &size) : uvwasi_args_sizes_get(&g_wasi, &n, &size);
    if (e)
        return e;
    if ((uint64_t)ptrs + 4u * (uint64_t)n > rl_wasm_size(c) || (uint64_t)buf + size > rl_wasm_size(c))
        return UVWASI_EFAULT;
    char **host = calloc(n ? n : 1, sizeof *host);
    if (!host)
        return UVWASI_ENOMEM;
    e = env ? uvwasi_environ_get(&g_wasi, host, (char *)mem + buf) : uvwasi_args_get(&g_wasi, host, (char *)mem + buf);
    for (uvwasi_size_t i = 0; !e && i < n; i++)
        uvwasi_serdes_write_uint32_t(mem, ptrs + 4u * i, (uint32_t)((uint8_t *)host[i] - mem));
    free(host);
    return e;
}

static uvwasi_errno_t sizes(rl_ctx *c, uint8_t *mem, uint32_t pn, uint32_t ps, int env)
{
    if ((uint64_t)pn + 4 > rl_wasm_size(c) || (uint64_t)ps + 4 > rl_wasm_size(c))
        return UVWASI_EFAULT;
    uvwasi_size_t n, size;
    uvwasi_errno_t e = env ? uvwasi_environ_sizes_get(&g_wasi, &n, &size) : uvwasi_args_sizes_get(&g_wasi, &n, &size);
    if (!e)
        e = put32(c, mem, pn, n);
    if (!e)
        e = put32(c, mem, ps, size);
    return e;
}

/* coverage: wasm/wasi args_get */
W(args_get) { READY(); RET(strings(c, mem, A32(0), A32(1), 0)); }
/* coverage: wasm/wasi args_sizes_get */
W(args_sizes_get) { READY(); RET(sizes(c, mem, A32(0), A32(1), 0)); }
/* coverage: wasm/wasi environ_get */
W(environ_get) { READY(); RET(strings(c, mem, A32(0), A32(1), 1)); }
/* coverage: wasm/wasi environ_sizes_get */
W(environ_sizes_get) { READY(); RET(sizes(c, mem, A32(0), A32(1), 1)); }

/* coverage: wasm/wasi clock_res_get */
W(clock_res_get)
{
    CHECK(A32(1), 8);
    uvwasi_timestamp_t t;
    uvwasi_errno_t e = uvwasi_clock_res_get(&g_wasi, A32(0), &t);
    RET(e ? e : put64(c, mem, A32(1), t));
}

/* coverage: wasm/wasi clock_time_get */
W(clock_time_get)
{
    CHECK(A32(2), 8);
    uvwasi_timestamp_t t;
    uvwasi_errno_t e = uvwasi_clock_time_get(&g_wasi, A32(0), A64(1), &t);
    RET(e ? e : put64(c, mem, A32(2), t));
}

/* coverage: wasm/wasi fd_advise */
W(fd_advise) { (void)mem; READY(); RET(uvwasi_fd_advise(&g_wasi, A32(0), A64(1), A64(2), (uvwasi_advice_t)A32(3))); }
/* coverage: wasm/wasi fd_allocate */
W(fd_allocate) { (void)mem; READY(); RET(uvwasi_fd_allocate(&g_wasi, A32(0), A64(1), A64(2))); }
/* coverage: wasm/wasi fd_close */
W(fd_close) { (void)mem; READY(); RET(uvwasi_fd_close(&g_wasi, A32(0))); }
/* coverage: wasm/wasi fd_datasync */
W(fd_datasync) { (void)mem; READY(); RET(uvwasi_fd_datasync(&g_wasi, A32(0))); }
/* coverage: wasm/wasi fd_sync */
W(fd_sync) { (void)mem; READY(); RET(uvwasi_fd_sync(&g_wasi, A32(0))); }
/* coverage: wasm/wasi fd_fdstat_set_flags */
W(fd_fdstat_set_flags) { (void)mem; READY(); RET(uvwasi_fd_fdstat_set_flags(&g_wasi, A32(0), (uvwasi_fdflags_t)A32(1))); }
/* coverage: wasm/wasi fd_fdstat_set_rights */
W(fd_fdstat_set_rights) { (void)mem; READY(); RET(uvwasi_fd_fdstat_set_rights(&g_wasi, A32(0), A64(1), A64(2))); }
/* coverage: wasm/wasi fd_filestat_set_size */
W(fd_filestat_set_size) { (void)mem; READY(); RET(uvwasi_fd_filestat_set_size(&g_wasi, A32(0), A64(1))); }
/* coverage: wasm/wasi fd_filestat_set_times */
W(fd_filestat_set_times)
{
    (void)mem;
    READY();
    RET(uvwasi_fd_filestat_set_times(&g_wasi, A32(0), A64(1), A64(2), (uvwasi_fstflags_t)A32(3)));
}
/* coverage: wasm/wasi fd_renumber */
W(fd_renumber) { (void)mem; READY(); RET(uvwasi_fd_renumber(&g_wasi, A32(0), A32(1))); }

/* coverage: wasm/wasi fd_fdstat_get */
W(fd_fdstat_get)
{
    CHECK(A32(1), UVWASI_SERDES_SIZE_fdstat_t);
    uvwasi_fdstat_t s;
    uvwasi_errno_t e = uvwasi_fd_fdstat_get(&g_wasi, A32(0), &s);
    if (!e)
        uvwasi_serdes_write_fdstat_t(mem, A32(1), &s);
    RET(e);
}

/* coverage: wasm/wasi fd_filestat_get */
W(fd_filestat_get)
{
    CHECK(A32(1), UVWASI_SERDES_SIZE_filestat_t);
    uvwasi_filestat_t s;
    uvwasi_errno_t e = uvwasi_fd_filestat_get(&g_wasi, A32(0), &s);
    if (!e)
        uvwasi_serdes_write_filestat_t(mem, A32(1), &s);
    RET(e);
}

/* coverage: wasm/wasi fd_prestat_get */
W(fd_prestat_get)
{
    CHECK(A32(1), UVWASI_SERDES_SIZE_prestat_t);
    uvwasi_prestat_t s;
    uvwasi_errno_t e = uvwasi_fd_prestat_get(&g_wasi, A32(0), &s);
    if (!e)
        uvwasi_serdes_write_prestat_t(mem, A32(1), &s);
    RET(e);
}

/* coverage: wasm/wasi fd_prestat_dir_name */
W(fd_prestat_dir_name)
{
    CHECK(A32(1), A32(2));
    RET(uvwasi_fd_prestat_dir_name(&g_wasi, A32(0), (char *)mem + A32(1), A32(2)));
}

/** Reads n wasm iovecs at at into host ones, checking every buffer. */
static uvwasi_errno_t iovs(rl_ctx *c, uint8_t *mem, uint32_t at, uint32_t n, uvwasi_iovec_t **out)
{
    if ((uint64_t)at + (uint64_t)n * UVWASI_SERDES_SIZE_iovec_t > rl_wasm_size(c))
        return UVWASI_EFAULT;
    *out = calloc(n ? n : 1, sizeof **out);
    if (!*out)
        return UVWASI_ENOMEM;
    uvwasi_errno_t e = uvwasi_serdes_readv_iovec_t(mem, (size_t)rl_wasm_size(c), at, *out, n);
    if (e)
        free(*out);
    return e;
}

static uvwasi_errno_t transfer(rl_ctx *c, uint8_t *mem, int write, int positional)
{
    uint32_t out = positional ? A32(4) : A32(3);
    if ((uint64_t)out + 4 > rl_wasm_size(c))
        return UVWASI_EFAULT;
    uint32_t at = A32(1), count = A32(2);
    uint32_t stride = write ? UVWASI_SERDES_SIZE_ciovec_t : UVWASI_SERDES_SIZE_iovec_t;
    if ((uint64_t)at + (uint64_t)count * stride > rl_wasm_size(c))
        return UVWASI_EFAULT;
    enum { STACK_IOVS = 8 };
    union {
        uvwasi_iovec_t in[STACK_IOVS];
        uvwasi_ciovec_t out[STACK_IOVS];
    } scratch;
    int heap = count > STACK_IOVS;
    void *v = heap ? calloc(count, write ? sizeof *scratch.out : sizeof *scratch.in)
                   : (write ? (void *)scratch.out : (void *)scratch.in);
    if (!v)
        return UVWASI_ENOMEM;
    size_t size = (size_t)rl_wasm_size(c);
    uvwasi_errno_t e = write ? uvwasi_serdes_readv_ciovec_t(mem, size, at, v, count)
                             : uvwasi_serdes_readv_iovec_t(mem, size, at, v, count);
    uvwasi_size_t n = 0;
    if (!e) {
        if (write)
            e = positional ? uvwasi_fd_pwrite(&g_wasi, A32(0), v, count, A64(3), &n)
                           : uvwasi_fd_write(&g_wasi, A32(0), v, count, &n);
        else
            e = positional ? uvwasi_fd_pread(&g_wasi, A32(0), v, count, A64(3), &n)
                           : uvwasi_fd_read(&g_wasi, A32(0), v, count, &n);
    }
    if (heap)
        free(v);
    return e ? e : put32(c, mem, out, n);
}

/* coverage: wasm/wasi fd_read */
W(fd_read) { READY(); RET(transfer(c, mem, 0, 0)); }
/* coverage: wasm/wasi fd_write */
W(fd_write) { READY(); RET(transfer(c, mem, 1, 0)); }
/* coverage: wasm/wasi fd_pread */
W(fd_pread) { READY(); RET(transfer(c, mem, 0, 1)); }
/* coverage: wasm/wasi fd_pwrite */
W(fd_pwrite) { READY(); RET(transfer(c, mem, 1, 1)); }

/* coverage: wasm/wasi fd_readdir */
W(fd_readdir)
{
    CHECK(A32(4), 4);
    CHECK(A32(1), A32(2));
    uvwasi_size_t used = 0;
    uvwasi_errno_t e = uvwasi_fd_readdir(&g_wasi, A32(0), mem + A32(1), A32(2), A64(3), &used);
    RET(e ? e : put32(c, mem, A32(4), used));
}

/* coverage: wasm/wasi fd_seek */
W(fd_seek)
{
    CHECK(A32(3), 8);
    uvwasi_filesize_t at;
    uvwasi_errno_t e = uvwasi_fd_seek(&g_wasi, A32(0), (uvwasi_filedelta_t)A64(1), (uvwasi_whence_t)A32(2), &at);
    RET(e ? e : put64(c, mem, A32(3), at));
}

/* coverage: wasm/wasi fd_tell */
W(fd_tell)
{
    CHECK(A32(1), 8);
    uvwasi_filesize_t at;
    uvwasi_errno_t e = uvwasi_fd_tell(&g_wasi, A32(0), &at);
    RET(e ? e : put64(c, mem, A32(1), at));
}

#define PATH(p, n) CHECK(p, n)

/* coverage: wasm/wasi path_create_directory */
W(path_create_directory)
{
    PATH(A32(1), A32(2));
    RET(uvwasi_path_create_directory(&g_wasi, A32(0), (const char *)mem + A32(1), A32(2)));
}

/* coverage: wasm/wasi path_filestat_get */
W(path_filestat_get)
{
    PATH(A32(2), A32(3));
    CHECK(A32(4), UVWASI_SERDES_SIZE_filestat_t);
    uvwasi_filestat_t s;
    uvwasi_errno_t e = uvwasi_path_filestat_get(&g_wasi, A32(0), A32(1), (const char *)mem + A32(2), A32(3), &s);
    if (!e)
        uvwasi_serdes_write_filestat_t(mem, A32(4), &s);
    RET(e);
}

/* coverage: wasm/wasi path_filestat_set_times */
W(path_filestat_set_times)
{
    PATH(A32(2), A32(3));
    RET(uvwasi_path_filestat_set_times(&g_wasi, A32(0), A32(1), (const char *)mem + A32(2), A32(3), A64(4), A64(5),
                                       (uvwasi_fstflags_t)A32(6)));
}

/* coverage: wasm/wasi path_link */
W(path_link)
{
    PATH(A32(2), A32(3));
    PATH(A32(5), A32(6));
    RET(uvwasi_path_link(&g_wasi, A32(0), A32(1), (const char *)mem + A32(2), A32(3), A32(4),
                         (const char *)mem + A32(5), A32(6)));
}

/* coverage: wasm/wasi path_open */
W(path_open)
{
    CHECK(A32(8), 4);
    PATH(A32(2), A32(3));
    uvwasi_fd_t fd;
    uvwasi_errno_t e = uvwasi_path_open(&g_wasi, A32(0), A32(1), (const char *)mem + A32(2), A32(3),
                                        (uvwasi_oflags_t)A32(4), A64(5), A64(6), (uvwasi_fdflags_t)A32(7), &fd);
    RET(e ? e : put32(c, mem, A32(8), fd));
}

/* coverage: wasm/wasi path_readlink */
W(path_readlink)
{
    CHECK(A32(5), 4);
    PATH(A32(1), A32(2));
    CHECK(A32(3), A32(4));
    uvwasi_size_t used = 0;
    uvwasi_errno_t e = uvwasi_path_readlink(&g_wasi, A32(0), (const char *)mem + A32(1), A32(2),
                                            (char *)mem + A32(3), A32(4), &used);
    RET(e ? e : put32(c, mem, A32(5), used));
}

/* coverage: wasm/wasi path_remove_directory */
W(path_remove_directory)
{
    PATH(A32(1), A32(2));
    RET(uvwasi_path_remove_directory(&g_wasi, A32(0), (const char *)mem + A32(1), A32(2)));
}

/* coverage: wasm/wasi path_rename */
W(path_rename)
{
    PATH(A32(1), A32(2));
    PATH(A32(4), A32(5));
    RET(uvwasi_path_rename(&g_wasi, A32(0), (const char *)mem + A32(1), A32(2), A32(3), (const char *)mem + A32(4),
                           A32(5)));
}

/* coverage: wasm/wasi path_symlink */
W(path_symlink)
{
    PATH(A32(0), A32(1));
    PATH(A32(3), A32(4));
    RET(uvwasi_path_symlink(&g_wasi, (const char *)mem + A32(0), A32(1), A32(2), (const char *)mem + A32(3), A32(4)));
}

/* coverage: wasm/wasi path_unlink_file */
W(path_unlink_file)
{
    PATH(A32(1), A32(2));
    RET(uvwasi_path_unlink_file(&g_wasi, A32(0), (const char *)mem + A32(1), A32(2)));
}

/* coverage: wasm/wasi poll_oneoff */
W(poll_oneoff)
{
    CHECK(A32(3), 4);
    uint32_t in = A32(0), out = A32(1), n = A32(2);
    CHECK(in, (uint64_t)n * UVWASI_SERDES_SIZE_subscription_t);
    CHECK(out, (uint64_t)n * UVWASI_SERDES_SIZE_event_t);
    uvwasi_subscription_t *s = calloc(n ? n : 1, sizeof *s);
    uvwasi_event_t *ev = calloc(n ? n : 1, sizeof *ev);
    uvwasi_errno_t e = UVWASI_ENOMEM;
    uvwasi_size_t got = 0;
    if (s && ev) {
        for (uint32_t i = 0; i < n; i++)
            uvwasi_serdes_read_subscription_t(mem, in + i * UVWASI_SERDES_SIZE_subscription_t, &s[i]);
        e = uvwasi_poll_oneoff(&g_wasi, s, ev, n, &got);
        for (uint32_t i = 0; !e && i < got; i++)
            uvwasi_serdes_write_event_t(mem, out + i * UVWASI_SERDES_SIZE_event_t, &ev[i]);
    }
    free(s);
    free(ev);
    RET(e ? e : put32(c, mem, A32(3), got));
}

/* coverage: wasm/wasi proc_exit */
W(proc_exit)
{
    c->exit_code = A32(0);
    return (uint64_t)rl_wasm_trap(c, mem, RL_WASM_TRAP_EXIT, 0);
}

/* coverage: wasm/wasi proc_raise */
W(proc_raise) { (void)mem; READY(); RET(uvwasi_proc_raise(&g_wasi, (uvwasi_signal_t)A32(0))); }
/* coverage: wasm/wasi sched_yield */
W(sched_yield) { (void)mem; READY(); RET(uvwasi_sched_yield(&g_wasi)); }

/* coverage: wasm/wasi random_get */
W(random_get)
{
    CHECK(A32(0), A32(1));
    RET(uvwasi_random_get(&g_wasi, mem + A32(0), A32(1)));
}

/* coverage: wasm/wasi sock_accept */
W(sock_accept)
{
    CHECK(A32(2), 4);
    uvwasi_fd_t fd;
    uvwasi_errno_t e = uvwasi_sock_accept(&g_wasi, A32(0), (uvwasi_fdflags_t)A32(1), &fd);
    RET(e ? e : put32(c, mem, A32(2), fd));
}

/* coverage: wasm/wasi sock_recv */
W(sock_recv)
{
    CHECK(A32(4), 4);
    CHECK(A32(5), 2);
    uvwasi_iovec_t *v;
    uvwasi_errno_t e = iovs(c, mem, A32(1), A32(2), &v);
    if (e)
        RET(e);
    uvwasi_size_t n = 0;
    uvwasi_roflags_t fl = 0;
    e = uvwasi_sock_recv(&g_wasi, A32(0), v, A32(2), (uvwasi_riflags_t)A32(3), &n, &fl);
    free(v);
    if (!e)
        e = put32(c, mem, A32(4), n);
    if (!e)
        uvwasi_serdes_write_uint16_t(mem, A32(5), fl);
    RET(e);
}

/* coverage: wasm/wasi sock_send */
W(sock_send)
{
    CHECK(A32(4), 4);
    uvwasi_iovec_t *v;
    uvwasi_errno_t e = iovs(c, mem, A32(1), A32(2), &v);
    if (e)
        RET(e);
    uvwasi_size_t n = 0;
    e = uvwasi_sock_send(&g_wasi, A32(0), (const uvwasi_ciovec_t *)v, A32(2), (uvwasi_siflags_t)A32(3), &n);
    free(v);
    RET(e ? e : put32(c, mem, A32(4), n));
}

/* coverage: wasm/wasi sock_shutdown */
W(sock_shutdown) { (void)mem; READY(); RET(uvwasi_sock_shutdown(&g_wasi, A32(0), (uvwasi_sdflags_t)A32(1))); }
