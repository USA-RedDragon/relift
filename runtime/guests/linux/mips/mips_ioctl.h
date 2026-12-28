#ifndef RL_LINUX_MIPS_IOCTL_H
#define RL_LINUX_MIPS_IOCTL_H

#include "arch.h"
#include "gorder.h"
#include "mips_open.h"

#if defined(__linux__) && (defined(__x86_64__) || defined(__i386__) || defined(__aarch64__) || defined(__arm__) || defined(__riscv))
#include <errno.h>
#include <termios.h>
#endif

enum { MIPS_TCGETS = 0x540d, MIPS_TIOCGWINSZ = 0x40087468, MIPS_FIONREAD = 0x467f };

static inline int64_t lx_mips_tcgets(rl_ctx *c, uint64_t fd, uint64_t addr)
{
    int h = lx_host_fd((int)fd);
    if (h < 0)
        return -L_EBADF;
#if defined(__linux__) && (defined(__x86_64__) || defined(__i386__) || defined(__aarch64__) || defined(__arm__) || defined(__riscv))
    struct termios t;
    if (tcgetattr(h, &t) < 0)
        return -(int64_t)lx_errno(errno);
    if (!(t.c_lflag & FLUSHO)) {
        uint32_t local = t.c_lflag & ~(uint32_t)(IEXTEN | TOSTOP);
        if (t.c_lflag & IEXTEN)
            local |= 0x100;
        if (t.c_lflag & TOSTOP)
            local |= 0x8000;
        struct {
            uint32_t flags[4];
            uint8_t line, cc[23];
        } out = {
            {t.c_iflag, t.c_oflag, t.c_cflag, local}, t.c_line,
            {t.c_cc[VINTR], t.c_cc[VQUIT], t.c_cc[VERASE], t.c_cc[VKILL], t.c_cc[VMIN], t.c_cc[VTIME],
             t.c_cc[VEOL2], t.c_cc[VSWTC], t.c_cc[VSTART], t.c_cc[VSTOP], t.c_cc[VSUSP], 0,
             t.c_cc[VREPRINT], t.c_cc[VDISCARD], t.c_cc[VWERASE], t.c_cc[VLNEXT], t.c_cc[VEOF], t.c_cc[VEOL]},
        };
        return lx_put_as(addr, &out, "4w24b") ? 0 : -L_EFAULT;
    }
#else
    (void)addr;
    if (!hio_isatty(h))
        return -L_ENOTTY;
#endif
    rl_guest_stop_at(c, lx_arch_name, c->pc - 4, "unsupported %s TCGETS host termios layout or flags", lx_arch_name);
    return LX_PENDING;
}

static inline int64_t lx_mips_ioctl(rl_ctx *c, uint8_t *mem, uint64_t fd, uint32_t request, uint64_t addr)
{
    uint64_t args[6] = {fd, 0, addr};
    switch (request) {
    case MIPS_TCGETS: {
        lx_mutex_lock(&lx_big);
        int64_t result = lx_mips_tcgets(c, fd, addr);
        lx_mutex_unlock(&lx_big);
        return lx_mips_file_result(c, lx_arch_name, result);
    }
    case MIPS_TIOCGWINSZ: args[1] = L_TIOCGWINSZ; break;
    case MIPS_FIONREAD: args[1] = L_FIONREAD; break;
    default:
        rl_guest_stop_at(c, lx_arch_name, c->pc - 4, "unsupported %s ioctl request 0x%x", lx_arch_name, request);
        return LX_PENDING;
    }
    return lx_mips_file_result(c, lx_arch_name, lx_dispatch(c, mem, NR_ioctl, args));
}

#endif
