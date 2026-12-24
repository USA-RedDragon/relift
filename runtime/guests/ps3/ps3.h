/**
 * @file ps3.h
 * @brief The PlayStation 3 guest layer: a decrypted PPU program lifted to C
 * runs under a small LV2 (.work/design/ps3-guest.md sections 3, 4, 5.3 and
 * 9). The kernel's system calls (lv2.c), the sysPrxForUser imports bound by
 * FNID (sysprx.c), SPU thread groups running lifted SPU images
 * (spu_thread.c), a host folder as /dev_hdd0 (fs.c) and the start of a
 * program (run.c).
 *
 * This header names no CPU context: the PPU side (every file but
 * spu_thread.c) builds over the PowerPC layer, spu_thread.c over the SPU
 * layer, and they meet only through the functions here.
 */
#ifndef RELIFT_PS3_H
#define RELIFT_PS3_H

#include "core.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * @brief The guest memory map of a process (ps3-guest.md section 9, psdevwiki):
 *
 * | Range | What |
 * |---|---|
 * | 0x00010000.. | the ELF's text, 0x10000000.. its data (PT_LOAD segments) |
 * | 0x30000000..0x3D4FFFFF | user memory, sys_memory_allocate (RL_PS3_USER_BASE, RL_PS3_USER_MEMORY) |
 * | 0x70000000..0x7000FFFF | reserved by the runtime: the import window (RL_PS3_IMPORT_BASE, RL_PS3_IMPORT_SIZE) |
 * | 0x70010000..0x7001FFFF | reserved by the runtime: the RSX control register, context and labels (RL_PS3_RSX_BASE, RL_PS3_RSX_SIZE) |
 * | 0xC0000000..0xCFFFFFFF | RSX local memory (rsx.h RL_PS3_RSX_LOCAL_BASE) |
 * | 0xD0000000.. | the PPU stack |
 * | 0xF0000000.. | SPU thread local store mirrors |
 *
 * The console's mmapper gives areas across 0x30000000..0xBFFFFFFF; the import window and the RSX block are not
 * console ranges (a program finds the RSX block only through cellGcmGetControlRegister, cellGcmGetLabelAddress and
 * the context _cellGcmInitBody gives), so every allocator refuses both (rl_ps3_reserved).
 */
/** @brief The first import descriptor (relift-ps3's program::IMPORT_BASE, which a test compares with this value); code addresses follow the descriptors. */
#define RL_PS3_IMPORT_BASE 0x70000000u
/** @brief The bytes the runtime reserves for the import window: 12 per import, so at most 5461 imports. */
#define RL_PS3_IMPORT_SIZE 0x10000u
/** @brief The runtime's RSX block, right after the import window (rsx.h lays it out). */
#define RL_PS3_RSX_BASE 0x70010000u
/** @brief The bytes the runtime reserves for the RSX block. */
#define RL_PS3_RSX_SIZE 0x10000u
/** @brief The first address of user memory that sys_memory_allocate gives out (ps3-guest.md section 9, psdevwiki). */
#define RL_PS3_USER_BASE 0x30000000u
/** @brief The user memory sys_memory_get_user_memory_size reports, inferred: the value the IR shim gives (guests/ps3/guest/tests/ps3.rs). */
#define RL_PS3_USER_MEMORY 0x0D500000u
/** @brief The SPU thread local store mirrors: 0x100000 bytes per SPU thread (ps3-guest.md section 9). */
#define RL_PS3_SPU_LS_BASE 0xF0000000u
/** @brief The distance between two SPU threads' local store mirrors. */
#define RL_PS3_SPU_LS_STRIDE 0x100000u
/** @brief SPU threads a run may have at once (six SPUs are a game's). */
#define RL_PS3_SPU_MAX 6u

/** @brief CELL_OK. */
#define RL_PS3_OK 0u
/** @brief CELL_EINVAL. */
#define RL_PS3_EINVAL 0x80010002u
/** @brief CELL_ENOMEM. */
#define RL_PS3_ENOMEM 0x80010004u
/** @brief CELL_ENOENT. */
#define RL_PS3_ENOENT 0x80010006u
/** @brief CELL_ESRCH. */
#define RL_PS3_ESRCH 0x80010005u
/** @brief CELL_EBADF. */
#define RL_PS3_EBADF 0x8001002Bu
/** @brief CELL_EAGAIN. */
#define RL_PS3_EAGAIN 0x80010001u
/** @brief CELL_EDEADLK. */
#define RL_PS3_EDEADLK 0x80010008u
/** @brief CELL_EPERM. */
#define RL_PS3_EPERM 0x80010009u
/** @brief CELL_EBUSY (PSL1GHT ppu/librt/lv2errno.c). */
#define RL_PS3_EBUSY 0x8001000Au
/** @brief CELL_ETIMEDOUT. */
#define RL_PS3_ETIMEDOUT 0x8001000Bu
/** @brief CELL_ESTAT, the target thread is in the wrong state (psdevwiki, LV2 error codes). */
#define RL_PS3_ESTAT 0x8001000Fu
/** @brief CELL_ECANCELED. */
#define RL_PS3_ECANCELED 0x80010013u
/** @brief CELL_EISCONN. */
#define RL_PS3_EISCONN 0x80010015u
/** @brief CELL_ENOTCONN. */
#define RL_PS3_ENOTCONN 0x80010016u

/** @brief Reserves the 4 GiB guest window once (nothing mapped); false when it cannot. */
bool rl_ps3_mem_init(void);
/** @brief The guest window: 4 GiB, guest address 0 at the returned host address. */
uint8_t *rl_ps3_mem(void);
/** @brief A big-endian 32-bit load from guest address a. */
uint32_t rl_ps3_ld32(uint32_t a);
/** @brief A big-endian 64-bit load. */
uint64_t rl_ps3_ld64(uint32_t a);
/** @brief A big-endian 32-bit store. */
void rl_ps3_st32(uint32_t a, uint32_t v);
/** @brief A big-endian 64-bit store. */
void rl_ps3_st64(uint32_t a, uint64_t v);
/** @brief Whether [addr, addr + size) touches a range the runtime reserves (the import window or the RSX block). */
bool rl_ps3_reserved(uint64_t addr, uint64_t size);
/** @brief Whether [addr, addr + size) touches a PT_LOAD segment of the loaded program. */
bool rl_ps3_loaded(uint64_t addr, uint64_t size);
/**
 * @brief Loads the PT_LOAD segments of a 64-bit big-endian PowerPC ELF into the guest window; gives the code range and
 * the entry descriptor. False for a malformed ELF or a segment that reaches user memory.
 */
bool rl_ps3_load(const uint8_t *elf, size_t len, uint64_t *lo, uint64_t *hi, uint32_t *desc);
/** @brief Maps [addr, addr + size) of the guest window read-write, zero-filled; false when it cannot. */
bool rl_ps3_map(uint64_t addr, uint64_t size);

/** @brief The import of an import window code address, from the program's import table. */
typedef struct rl_ps3_import {
    /** @brief The library, such as sysPrxForUser. */
    const char *library;
    /** @brief The FNID. */
    uint32_t nid;
    /** @brief The code address its descriptor holds. */
    uint32_t code;
} rl_ps3_import;

/** @brief Whether a guest address is the code address of an import descriptor (the import window after the descriptors). */
const rl_ps3_import *rl_ps3_import_at(uint64_t addr);
/** @brief Binds the program's imports: each stub slot gets its descriptor in the import window. False on a malformed table. */
bool rl_ps3_bind_imports(const uint8_t *elf, size_t len);
/** @brief The name of a sysPrxForUser FNID the layer implements, or NULL. */
const char *rl_ps3_import_name(uint32_t nid);

/** @brief Hashes an SPU image as relift-ps3's spu::content_hash does (64-bit FNV-1a). */
uint64_t rl_ps3_spu_hash(const uint8_t *bytes, size_t n);
/** @brief Registers a lifted SPU unit (named spu_<hash>); false when the name holds no hash or the table is full. */
bool rl_ps3_spu_add_unit(const rl_unit *unit);
/** @brief The bytes an SPU ELF at guest address image occupies, 0 when it is not an SPU ELF. */
size_t rl_ps3_spu_elf_size(uint32_t image);
/** @brief The stop signal of sys_spu_thread_exit (PSL1GHT spu/include/sys/spu_thread.h). */
#define RL_PS3_SPU_STOP_THREAD_EXIT 0x102u
/** @brief The stop signal of sys_spu_thread_group_exit (PSL1GHT spu/include/sys/spu_thread.h). */
#define RL_PS3_SPU_STOP_GROUP_EXIT 0x101u
/**
 * @brief Starts an SPU thread on a host thread of its own: the ELF at guest address image loaded into SPU thread
 * index's local store mirror, args in r3 to r6, the unit of the image's hash. False with why set when it cannot start.
 */
bool rl_ps3_spu_start(unsigned index, uint32_t image, const uint64_t args[4], char *why, size_t n);
/**
 * @brief Waits for SPU thread index to stop. Gives the stop signal and the outbound mailbox word (its exit status).
 * False with why set when a missed transfer, guard or a stop not modelled stopped it.
 */
bool rl_ps3_spu_join(unsigned index, uint32_t *stop, uint32_t *status, char *why, size_t n);
/** @brief rl_ps3_spu_start then rl_ps3_spu_join. */
bool rl_ps3_spu_run(uint32_t image, const uint64_t args[4], unsigned index, uint32_t *stop, uint32_t *status, char *why,
                    size_t n);
/** @brief Writes SPU thread index's inbound mailbox, waiting while it is full; false when the thread is not running. */
bool rl_ps3_spu_write_mb(unsigned index, uint32_t v);
/** @brief Writes signal notification register which (0 or 1) of SPU thread index; false when it is not running. */
bool rl_ps3_spu_write_signal(unsigned index, unsigned which, uint32_t v);
/** @brief Reads size (1, 2, 4, 8, aligned) big-endian bytes at addr of SPU thread index's local store. */
bool rl_ps3_spu_ls_read(unsigned index, uint32_t addr, unsigned size, uint64_t *v);
/** @brief Writes size (1, 2, 4, 8, aligned) big-endian bytes at addr of SPU thread index's local store. */
bool rl_ps3_spu_ls_write(unsigned index, uint32_t addr, unsigned size, uint64_t v);

/** @brief The Cell reservation granule in bytes (an SPU line, a PPU reservation). */
#define RL_PS3_LINE 128u
/** @brief Records the reservation generations of the line at guest address line (resv.c), waiting out a store in progress. */
void rl_ps3_resv_snapshot(uint64_t line, uint32_t gens[RL_PS3_LINE / 16u]);
/**
 * @brief Atomically with every PPU conditional store and SPU line store: when the line's generations are still gens
 * and its bytes at dst are still seen, copies the 128 bytes at src to dst and moves the generations on.
 */
bool rl_ps3_resv_commit(uint64_t line, const uint32_t gens[RL_PS3_LINE / 16u], const uint8_t *seen, uint8_t *dst,
                        const uint8_t *src);
/** @brief Moves the generations of every 16-byte granule [ea, ea + size) touches on (a plain store by an SPU). */
void rl_ps3_resv_touch(uint64_t ea, uint64_t size);

/** @brief Sets the host folder that holds dev_hdd0 (copied). */
bool rl_ps3_fs_init(const char *root);
/** @brief Mounts the host folder dir as /dev_bdvd, read only (copied); NULL unmounts. */
bool rl_ps3_fs_mount_bdvd(const char *dir);
/** @brief Closes every open file and forgets the folders; false when a close failed. */
bool rl_ps3_fs_shutdown(void);
/** @brief sys_fs_open: the guest path, the CELL_FS_O_ flags; gives the descriptor. */
uint32_t rl_ps3_fs_open(const char *path, uint32_t flags, uint32_t *fd);
/** @brief sys_fs_read: up to size bytes to dst; gives the bytes read. */
uint32_t rl_ps3_fs_read(uint32_t fd, void *dst, uint64_t size, uint64_t *nread);
/** @brief sys_fs_write: size bytes from src; gives the bytes written. */
uint32_t rl_ps3_fs_write(uint32_t fd, const void *src, uint64_t size, uint64_t *written);
/** @brief sys_fs_close. */
uint32_t rl_ps3_fs_close(uint32_t fd);
/** @brief sys_fs_fstat: the size of an open file. */
uint32_t rl_ps3_fs_size(uint32_t fd, uint64_t *size);
/** @brief sys_fs_lseek: whence 0 (set), 1 (current) or 2 (end); gives the new position. */
uint32_t rl_ps3_fs_lseek(uint32_t fd, int64_t offset, uint32_t whence, uint64_t *pos);

/** @brief The PowerPC layer's trap hook (rl_ppc_set_trap_hook): `sc` is an LV2 system call, any other trap stops. */
int rl_ps3_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint32_t insn);
/** @brief The PowerPC layer's miss hook (rl_ppc_set_miss_hook): an import window code address only, else NULL. */
rl_fn rl_ps3_miss(rl_ctx *c, uint64_t target);

/**
 * @brief sys_memory_allocate: size bytes of user memory from RL_PS3_USER_BASE upward, in 1 MiB pages when flags has
 * 0x400 and 64 KiB pages otherwise; gives the address in addr. CELL_ENOMEM when the rest of the budget is too small,
 * CELL_EINVAL for size 0.
 */
uint32_t rl_ps3_memory_allocate(uint64_t size, uint64_t flags, uint32_t *addr);
/** @brief sys_memory_get_user_memory_size: the budget and what is left of it. */
void rl_ps3_user_memory(uint32_t *total, uint32_t *available);
/** @brief Forgets every user memory allocation and mapper area and block (a new process). */
void rl_ps3_memory_reset(void);
/** @brief Takes size bytes from the user memory budget (a mapper block); false when too few are left. */
bool rl_ps3_memory_take(uint64_t size);
/** @brief Gives size bytes back to the user memory budget. */
void rl_ps3_memory_give(uint64_t size);
/** @brief Forgets the mapper's areas and blocks (mmapper.c). */
void rl_ps3_mmapper_reset(void);
/** @brief The mapper system calls 330 (allocate_address), 331 (free_address) and 337 (search_and_map): false for another n. */
bool rl_ps3_mmapper_call(rl_ctx *c, uint64_t n, uint64_t *ret);
/** @brief sysPrxForUser sys_mmapper_ op 0 allocate_memory(size, flags, id*), 1 free_memory(id), 2 map_memory(addr, id, flags), 3 unmap_memory(addr, id*). */
uint64_t rl_ps3_hle_mmapper(rl_ctx *c, unsigned op);

/** @brief The PT_TLS segment of the loaded program (zeros when it has none): the image's address and its bytes in the file and in memory. */
void rl_ps3_tls(uint32_t *va, uint32_t *file, uint32_t *mem);
/**
 * @brief Fills a thread's TLS block at guest address block (size bytes at most) with the program's TLS image and gives
 * the thread pointer for r13: the block plus 0x7000, the PowerPC64 ELF TLS bias, inferred from the PSL1GHT newlib's
 * __getreent, which reads its first .tbss variable at r13 - 0x7000.
 */
uint32_t rl_ps3_tls_init(uint32_t block, uint32_t size);
/** @brief A new kernel object id (0x01000001 upward), safe from any host thread. */
uint32_t rl_ps3_new_id(void);
/** @brief Forgets every PPU thread and kernel object of ppu_sync.c and makes main_thread the main PPU thread, its stack [stack, stack + size). */
void rl_ps3_threads_reset(struct rl_thread *main_thread, uint32_t stack, uint32_t size);
/** @brief Whether the calling PPU thread is ending (sys_ppu_thread_exit): the caller unwinds it. */
bool rl_ps3_thread_exiting(void);
/**
 * @brief The PPU thread (41 to 53), semaphore (90 to 94, 114), mutex (100 to 104), lightweight mutex (95 to 99),
 * condition variable (105 to 110), lightweight condition variable (111 to 116) and event queue and port (128 to 138)
 * system calls: false when n is none of them, else the value for r3 in *ret; *stop when the thread ends.
 */
bool rl_ps3_sync_call(rl_ctx *c, uint64_t n, uint64_t *ret, bool *stop);
/** @brief sysPrxForUser sys_ppu_thread_create(id*, entry descriptor, arg, priority, stack size, flags, name): created and started. */
uint64_t rl_ps3_hle_thread_create(rl_ctx *c);
/** @brief sysPrxForUser sys_ppu_thread_exit(value). */
uint64_t rl_ps3_hle_thread_exit(rl_ctx *c);
/** @brief sysPrxForUser sys_ppu_thread_get_id(id*). */
uint64_t rl_ps3_hle_thread_get_id(rl_ctx *c);
/** @brief sysPrxForUser sys_time_get_system_time: microseconds of the host's monotonic clock. */
uint64_t rl_ps3_hle_system_time(rl_ctx *c);
/** @brief sysPrxForUser sys_lwmutex_ op 0 create(mutex*, attr*), 1 destroy, 2 lock(mutex*, timeout), 3 trylock, 4 unlock. */
uint64_t rl_ps3_hle_lwmutex(rl_ctx *c, unsigned op);
/** @brief sysPrxForUser sys_lwcond_ op 0 create(cond*, lwmutex*, attr*), 1 destroy, 2 wait(cond*, timeout), 3 signal, 4 signal_all. */
uint64_t rl_ps3_hle_lwcond(rl_ctx *c, unsigned op);

/** @brief The exit of the process (sys_process_exit): records the status. */
void rl_ps3_exit(int status);
/** @brief Whether the process exited, and its status. */
bool rl_ps3_exited(int *status);

/**
 * @brief Loads the PPU ELF into the guest window, binds its imports, registers the lifted PPU unit and the SPU units
 * (NULL-terminated), and runs from the entry descriptor until the process exits. root is the host folder of
 * dev_hdd0. Gives the exit status, or 64 + a step number when it could not start, or 1 when the run stopped.
 */
int rl_ps3_run(const rl_unit *ppu, const rl_unit *const *spu, const uint8_t *elf, size_t len, const char *root);

/** @brief A built program: what `relift build` embeds and hands to rl_ps3_main. */
typedef struct rl_ps3_program {
    /** @brief The lifted PPU unit. */
    const rl_unit *ppu;
    /** @brief The lifted SPU units, NULL-terminated. */
    const rl_unit *const *spu;
    /** @brief The decrypted PPU ELF. */
    const uint8_t *elf;
    /** @brief Its length in bytes. */
    size_t elf_len;
    /** @brief The host folder that holds dev_hdd0 when no --root is given. */
    const char *root;
    /** @brief The host folder mounted as /dev_bdvd when no --dev-bdvd is given, or NULL for none. */
    const char *bdvd;
} rl_ps3_program;

/**
 * @brief The main of a built program: `--root DIR` names the folder that holds dev_hdd0 and `--dev-bdvd DIR` the
 * folder mounted as /dev_bdvd, each defaulting to the program's own. Gives what rl_ps3_run gives, or 2 for an unknown
 * option.
 */
int rl_ps3_main(const rl_ps3_program *p, int argc, char **argv);

#endif