/**
 * @file linux.h
 * @brief The Linux guest: what the generated program.c hands the runtime
 * and the entry point it calls. A program is a Linux executable (aarch64, or i386 in the i386 build), with
 * its program interpreter and libraries when it is dynamically linked; the
 * runtime is the kernel it runs on.
 */
#ifndef RL_LINUX_H
#define RL_LINUX_H

#include <relift/abi_core.h>
#include <stdbool.h>
#include <stdint.h>

/** @brief What the pages of a segment are for, as the ELF program header says. */
enum rl_linux_segment_perm {
    /** @brief Read only. */
    RL_LINUX_R = 0,
    /** @brief Read and write. */
    RL_LINUX_RW = 1,
    /** @brief Read and execute. */
    RL_LINUX_RX = 2,
    /** @brief Read, write and execute. */
    RL_LINUX_RWX = 3
};

/** @brief One loadable segment. */
typedef struct rl_linux_segment {
    /** @brief Guest address. */
    uint64_t addr;
    /** @brief Size in memory; the bytes past file_size read as zero. */
    uint64_t mem_size;
    /** @brief Where its bytes start in rl_linux_program.image. */
    uint64_t image_offset;
    /** @brief How many bytes the image holds for it. */
    uint64_t file_size;
    /** @brief enum rl_linux_segment_perm. */
    uint32_t perm;
} rl_linux_segment;

/** @brief What a file of the program is to the process. */
enum rl_linux_role {
    /** @brief The executable the kernel starts. */
    RL_LINUX_MAIN = 0,
    /** @brief The program interpreter: mapped and entered by the kernel. */
    RL_LINUX_INTERPRETER = 1,
    /** @brief A library the interpreter maps from the file system. */
    RL_LINUX_LIBRARY = 2,
    /** @brief A file the program reads that is not code (a plugin directory's configuration): it opens by path and has no segments. */
    RL_LINUX_DATA = 3,
    /** @brief The vDSO (i386): mapped at start like the executable, lifted with the program. */
    RL_LINUX_VDSO = 4
};

/**
 * @brief One file of the program: an executable, the program interpreter or
 * a library, placed at the address its code was lifted for.
 */
typedef struct rl_linux_module {
    /** @brief The file's name, for reports. */
    const char *name;
    /** @brief enum rl_linux_role. */
    uint32_t role;
    /** @brief The guest paths the file answers to when it is opened. */
    const char *const *paths;
    /** @brief Number of paths. */
    uint32_t path_count;
    /** @brief The file as it is on disk. */
    const uint8_t *file;
    /** @brief Its size. */
    uint64_t file_size;
    /** @brief The loadable segments, by address; image_offset is a file offset. */
    const rl_linux_segment *segments;
    /** @brief Number of segments. */
    uint32_t segment_count;
    /** @brief The page-aligned guest address the first segment loads at. */
    uint64_t base;
    /** @brief Bytes from base to the end of the last segment, page rounded. */
    uint64_t span;
    /** @brief The alignment of base the loader asks of the file. */
    uint64_t align;
    /** @brief Guest address of the entry point. */
    uint64_t entry;
    /** @brief Guest address of the program headers, 0 when none are mapped. */
    uint64_t phdr;
    /** @brief Size of one program header. */
    uint32_t phent;
    /** @brief Number of program headers. */
    uint32_t phnum;
    /** @brief The file's GNU property note asks for BTI: the kernel makes its executable pages guarded (arm64). */
    bool bti;
} rl_linux_module;

/** @brief A symbol of a library the guest loads: its guest address. */
typedef struct rl_linux_sym {
    /** @brief The library's soname. */
    const char *soname;
    /** @brief The symbol. */
    const char *name;
    /** @brief Its guest address. */
    uint64_t addr;
} rl_linux_sym;

/** @brief A program as the build describes it. */
typedef struct rl_linux_program {
    /** @brief The program's name, for reports. */
    const char *name;
    /** @brief The guest path of the executable: what /proc/self/exe and AT_EXECFN name, and what $ORIGIN of the executable is. */
    const char *exec_path;
    /** @brief The files, the executable first. */
    const rl_linux_module *modules;
    /** @brief Number of modules. */
    uint32_t module_count;
    /** @brief The lowest guest address any module loads at. */
    uint64_t code_lo;
    /** @brief One above the highest. */
    uint64_t code_hi;
    /** @brief The stack size the file asks for; the main stack is the kernel's default either way. */
    uint64_t stack_size;
    /** @brief AT_HWCAP: the features of the CPU the program was lifted for. */
    uint64_t hwcap;
    /** @brief AT_HWCAP2: the rest of those features. */
    uint64_t hwcap2;
    /** @brief Lifted units to register. */
    const rl_unit *const *units;
    /** @brief Number of units. */
    uint32_t unit_count;
    /** @brief RL_IMAGE_ID_BYTES bytes identifying the program to hot-loaded units. */
    const uint8_t *image_id;
    /** @brief The class maps of the executable pages (rl_code_map), or NULL for none. */
    const rl_code_map *const *code_maps;
    /** @brief Number of code maps. */
    uint32_t code_map_count;
    /**
     * @brief The host directory that is the guest's root file system (the
     * sysroot of the import), or NULL to use the host's paths as they are:
     * an absolute guest path whose first component the directory holds
     * opens below it, except /proc, /dev, /sys, /tmp and /run.
     */
    const char *root;
    /** @brief i386 only: the guest address of the vDSO page (vdso_i386.h), page aligned and inside the range the units cover; 0 for a program without one. */
    uint64_t vdso_base;
    /** @brief i386 only: the kernel's READ_IMPLIES_EXEC personality, set for an executable that asks for an executable stack: mmap and mprotect asking read access then also grant execute access. */
    bool read_implies_exec;
    /** @brief The guest address of the thunk slot window (16 bytes a slot, page aligned, inside the range the units cover), or 0 for none. */
    uint64_t thunk_base;
    /** @brief Number of slots in the window. */
    uint32_t thunk_slots;
    /** @brief Symbols of the guest's own copies of split libraries (a wrapped library that keeps some names lifted): what tg_guest_symbol answers, and where exported variables of a wrapped library live. */
    const rl_linux_sym *syms;
    /** @brief Number of entries in syms. */
    uint32_t sym_count;
    /** @brief The thunk stub files the guest's loader preloads, a space separated LD_PRELOAD value, or NULL. */
    const char *preload;
    /** @brief The wrapped host libraries (thunkgen's tg_lib tables), or NULL. */
    const void *const *thunk_libs;
    /** @brief Number of entries in thunk_libs. */
    uint32_t thunk_lib_count;
} rl_linux_program;

/**
 * @brief Starts the program: argv[0] is the program's own name, the rest are
 * its arguments, and the environment is the host's. Returns the program's
 * exit status.
 */
int rl_linux_main(const rl_linux_program *p, int argc, char **argv);

#endif
