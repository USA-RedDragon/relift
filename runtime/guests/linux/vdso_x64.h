/**
 * @file vdso_x64.h
 * @brief The x86-64 vDSO: a small ELF shared object (vdso_x64/vdso.S) that
 * exports __vdso_clock_gettime, __vdso_gettimeofday, __vdso_time and
 * __vdso_clock_getres at version LINUX_2.6, each a `syscall` into the
 * layer, which is where the kernel's own versions end up when the clock is
 * not readable in user space. A build lifts it as the module of role
 * RL_LINUX_VDSO and the auxiliary vector's AT_SYSINFO_EHDR names its ELF
 * header, as libc expects; a program without the module (the layer's tests)
 * gets the same bytes copied to rl_linux_program.vdso_base.
 */
#ifndef RL_LINUX_VDSO_X64_H
#define RL_LINUX_VDSO_X64_H

#include <stdint.h>

/** @brief Bytes of the guest address space the image's segments cover. */
#define LX_X64_VDSO_SPAN 0x3000u

/** @brief The image's bytes (the file vdso_x64/vdso_x64.so). */
const uint8_t *lx_x64_vdso_image(void);
/** @brief Their count. */
uint32_t lx_x64_vdso_size(void);

#endif
