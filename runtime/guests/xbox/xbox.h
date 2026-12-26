/**
 * @file xbox.h
 * @brief The original Xbox under the IA-32 layer, with no BIOS and no
 * kernel code: 64 MiB of RAM at guest address 0 and again at 0x80000000
 * (physical = address & 0x03FFFFFF), titles at 0x10000, the device windows
 * (NV2A, APU, ACI, OHCI, NVNet, flash) reserved for the device layers, and
 * the xboxkrnl exports a title imports by ordinal served high-level.
 *
 * A title's kernel thunk table holds ordinals (bit 31 set); rl_xbox_bind_thunks
 * replaces each with the guest address of the export: a host stub for a
 * function (registered as lifted code by rl_xbox_kernel_unit), a word of the
 * kernel data page for a variable. An ordinal with no implementation stops
 * the program with a report naming it. RELIFT_XBOX_TRACE set in the environment
 * writes each kernel call (export, caller, EAX on return) to stderr.
 *
 * Facts: nxdk's lib/xboxkrnl (xboxkrnl.h, xboxkrnl.exe.def) and the
 * xboxdevwiki Memory, Kernel and SMBus pages.
 */
#ifndef RELIFT_XBOX_H
#define RELIFT_XBOX_H

#include "x86.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Main RAM's size (retail). */
#define RL_XBOX_RAM_SIZE 0x04000000u
/** @brief The mask that turns a RAM address (either view) into its physical address. */
#define RL_XBOX_PHYS_MASK 0x03FFFFFFu
/** @brief The kernel's view of RAM: physical address p is also at RL_XBOX_RAM_MIRROR + p. */
#define RL_XBOX_RAM_MIRROR 0x80000000u
/** @brief Where a title's image is loaded. */
#define RL_XBOX_TITLE_BASE 0x00010000u
/** @brief The window of the kernel stubs and the kernel data page, in a range no retail title maps. */
#define RL_XBOX_KERNEL 0x8F000000u
/** @brief The kernel window's size. */
#define RL_XBOX_KERNEL_SIZE 0x00020000u
/**
 * @brief The first kernel stub; the stub of ordinal n is at RL_XBOX_KSTUBS + n * RL_XBOX_KSTUB_SIZE. The stubs are code
 * addresses only (nothing reads their bytes), in the 64 KiB below the title that the kernel keeps, so the IA-32
 * layer's flat dispatch table covers them and the title with no gap of gigabytes.
 */
#define RL_XBOX_KSTUBS 0x0000C000u
/** @brief The bytes each kernel stub covers. */
#define RL_XBOX_KSTUB_SIZE 16u
/** @brief The kernel data page: the exported variables. */
#define RL_XBOX_KDATA (RL_XBOX_KERNEL + 0x10000u)
/** @brief The NV2A register window. */
#define RL_XBOX_NV2A 0xFD000000u
/** @brief The NV2A window's size. */
#define RL_XBOX_NV2A_SIZE 0x01000000u
/** @brief The APU register window. */
#define RL_XBOX_APU 0xFE800000u
/** @brief The APU window's size. */
#define RL_XBOX_APU_SIZE 0x00080000u
/** @brief The ACI (AC'97) register window. */
#define RL_XBOX_ACI 0xFEC00000u
/** @brief The ACI window's size. */
#define RL_XBOX_ACI_SIZE 0x00001000u
/** @brief The first USB (OHCI) controller. */
#define RL_XBOX_OHCI0 0xFED00000u
/** @brief The second USB (OHCI) controller. */
#define RL_XBOX_OHCI1 0xFED08000u
/** @brief Each OHCI controller's window size. */
#define RL_XBOX_OHCI_SIZE 0x00001000u
/** @brief The NIC (NVNet) register window. */
#define RL_XBOX_NVNET 0xFEF00000u
/** @brief The NVNet window's size. */
#define RL_XBOX_NVNET_SIZE 0x00001000u
/** @brief The flash ROM window, to the top of the address space. */
#define RL_XBOX_FLASH 0xFF000000u
/** @brief The flash window's size. */
#define RL_XBOX_FLASH_SIZE 0x01000000u
/** @brief The highest kernel ordinal. */
#define RL_XBOX_ORDINALS 378u
/** @brief KeQueryPerformanceFrequency: the ACPI timer's rate in Hz. */
#define RL_XBOX_PERF_HZ 3375000u

/** @brief Receives what DbgPrint writes. */
typedef void rl_xbox_sink(void *user, const char *bytes, size_t n);

/** @brief The machine. */
typedef struct rl_xbox rl_xbox;

/** @brief The guest descriptor (4 KiB pages, 32-bit addresses) to pass to rl_core_init with rl_x86_cpu(). */
RL_RUNTIME_API const rl_guest_desc *rl_xbox_guest(void);
/**
 * @brief A new machine: reserves the 4 GiB space, maps RAM in both views, the
 * kernel window, and the device windows with no access. The current machine
 * until destroyed. NULL when the host could not reserve the space or another
 * machine exists.
 */
RL_RUNTIME_API rl_xbox *rl_xbox_create(void);
/** @brief Frees the machine. */
RL_RUNTIME_API void rl_xbox_destroy(rl_xbox *m);
/** @brief Guest address 0 in host memory: the mem lifted code gets. */
RL_RUNTIME_API uint8_t *rl_xbox_mem(rl_xbox *m);
/** @brief The machine's address space (device layers map their windows in it). */
RL_RUNTIME_API rl_vm *rl_xbox_vm(rl_xbox *m);
/** @brief Sets where DbgPrint's text goes (default: the host's stdout). */
RL_RUNTIME_API void rl_xbox_set_sink(rl_xbox *m, rl_xbox_sink *sink, void *user);
/** @brief Whether len bytes at guest address va are RAM (either view). */
RL_RUNTIME_API bool rl_xbox_is_ram(uint32_t va, uint32_t len);
/**
 * @brief Copies a title image to guest address base and marks its pages taken
 * so the kernel's allocators never hand them out. False when it is not in RAM.
 */
RL_RUNTIME_API bool rl_xbox_load_image(rl_xbox *m, uint32_t base, const uint8_t *bytes, size_t len);
/**
 * @brief Binds the kernel thunk table at guest address table: each word with
 * bit 31 set is an ordinal and becomes the export's address, up to the
 * terminating zero. Returns the number of slots bound, or -1 at an ordinal
 * outside 1 to RL_XBOX_ORDINALS (with a stop report).
 */
RL_RUNTIME_API int rl_xbox_bind_thunks(rl_xbox *m, uint32_t table);
/** @brief The guest address of an export (its stub or its variable), 0 for an ordinal outside the table. */
RL_RUNTIME_API uint32_t rl_xbox_export_addr(uint32_t ordinal);
/** @brief The export's name, or NULL. */
RL_RUNTIME_API const char *rl_xbox_export_name(uint32_t ordinal);
/** @brief Whether the export has a host implementation (a function) or is a variable of the data page. */
RL_RUNTIME_API bool rl_xbox_export_served(uint32_t ordinal);
/** @brief The unit of the kernel stubs, to register with the title's units. */
RL_RUNTIME_API const rl_unit *rl_xbox_kernel_unit(void);
/**
 * @brief Runs export ordinal as if lifted code called it: the arguments on the
 * guest stack (and in ECX/EDX for a fastcall export) above the return address
 * at ESP. Returns the return address after the callee's pops, or RL_PENDING
 * with a pending record (a stop or an exit).
 */
RL_RUNTIME_API uint64_t rl_xbox_kcall(rl_ctx *c, uint8_t *mem, uint32_t ordinal);
/** @brief The last stop's summary (empty when none), for tests and the run report. */
RL_RUNTIME_API const char *rl_xbox_last_stop(rl_xbox *m);

/** @brief A title built by relift: its lifted unit and its XBE image, as the stage writes them. */
typedef struct rl_xbox_program {
    /** @brief The title's lifted code. */
    const rl_unit *unit;
    /** @brief The memory image from base (headers and sections, zero fill included). */
    const uint8_t *image;
    uint32_t base, size;
    /** @brief The entry point (decoded). */
    uint32_t entry;
    /** @brief The kernel thunk table (decoded). */
    uint32_t thunks;
    /** @brief The XBE's stack size (0: 64 KiB). */
    uint32_t stack_size;
    /** @brief The TLS directory's raw data [start, end) and zero fill, 0 when the title has none. */
    uint32_t tls_start, tls_end, tls_zero, tls_index;
    /** @brief The span of the title's lifted code. */
    uint32_t code_lo, code_hi;
} rl_xbox_program;

/**
 * @brief Runs a title: the machine, the title's code and the kernel stubs in the dispatch table, the image loaded and
 * its thunks bound, the first thread with its stack, TLS and KPCR (FS), then the entry. Returns the exit status: 0
 * after HalReturnToFirmware, the stop code after a stop report.
 */
RL_RUNTIME_API int rl_xbox_main(const rl_xbox_program *p, int argc, char **argv);

#endif
