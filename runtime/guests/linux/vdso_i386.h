/**
 * @file vdso_i386.h
 * @brief The i386 vDSO page: guest code the build lifts like the program's
 * own and the runtime maps at rl_linux_program.vdso_base. It holds
 * __kernel_vsyscall (the sysenter entry AT_SYSINFO names), and the signal
 * return trampolines a handler without SA_RESTORER returns through.
 */
#ifndef RL_LINUX_VDSO_I386_H
#define RL_LINUX_VDSO_I386_H

#include <stdint.h>

/** @brief Bytes of the page that hold code. */
#define LX_I386_VDSO_BYTES 0x40
/** @brief __kernel_vsyscall: push ecx, edx, ebp; mov ebp, esp; sysenter; the int 0x80 restart path; the return label. */
#define LX_I386_VDSO_VSYSCALL 0x00
/** @brief The address sysenter returns to: pop ebp, pop edx, pop ecx, ret. */
#define LX_I386_VDSO_SYSENTER_RETURN 0x10
/** @brief __kernel_sigreturn: pop eax; mov eax, 119; int 0x80. */
#define LX_I386_VDSO_SIGRETURN 0x20
/** @brief __kernel_rt_sigreturn: mov eax, 173; int 0x80. */
#define LX_I386_VDSO_RT_SIGRETURN 0x30

/** @brief The page's code bytes, LX_I386_VDSO_BYTES of them. */
const uint8_t *lx_i386_vdso_code(void);

#endif
