/**
 * @file loader.h
 * @brief The program description relift emits for a Switch title and the
 * entry that loads it: modules, entry point and the NPDM settings.
 */
#ifndef RELIFT_LOADER_H
#define RELIFT_LOADER_H

#include <relift/abi_core.h>
#include <relift/arm64/native.h>
#include <relift/mods.h>

/** @brief Map an executable native thunk for each host entry, four bytes apart, advancing code_free. Zero on failure. */
RL_RUNTIME_API uint64_t rl_switch_native_bank(uint64_t *code_free, const rl_fn_entry *entries, uint32_t count);

/** @brief One NSO module as relift lifted it. All offsets are from base. */
typedef struct rl_switch_module {
    /** @brief Module name for reports. */
    const char *name;
    /** @brief Guest load address (relift lifted the code at this address). */
    uint64_t base;
    /** @brief Text, rodata and data at their offsets from base, without bss. */
    const uint8_t *image;
    /** @brief Bytes at image. */
    uint64_t image_size;
    /** @brief Text segment offset and size. */
    uint64_t text_off, text_size;
    /** @brief Rodata segment offset and size. */
    uint64_t ro_off, ro_size;
    /** @brief Data segment offset and size. */
    uint64_t data_off, data_size;
    /** @brief Zero-filled bytes right after data. */
    uint64_t bss_size;
    /** @brief Build id as lower-case hex, NULL when unknown. Data mods match cheat files against the main module's. */
    const char *build_id;
} rl_switch_module;

typedef struct rl_memory_step {
    double through;
    uint32_t mib;
} rl_memory_step;

typedef struct rl_switch_mod_budget {
    uint32_t mib;
    const char *key;
    const rl_memory_step *steps;
    uint32_t count;
} rl_switch_mod_budget;

/** @brief A whole program: its modules and the settings its NPDM gives. */
typedef struct rl_switch_program {
    /** @brief Modules in load order. */
    const rl_switch_module *modules;
    /** @brief Number of modules. */
    uint32_t module_count;
    /** @brief Guest address of the first module's entry (its text start). */
    uint64_t entry;
    /** @brief NPDM address space type (0 32-bit, 1 36-bit, 2 32-bit without alias, 3 39-bit). */
    uint32_t address_space_type;
    /** @brief Main thread priority. */
    int32_t main_prio;
    /** @brief Main thread ideal core. */
    int32_t main_core;
    /** @brief Main thread stack size in bytes; 0 keeps the runtime default. */
    uint64_t main_stack_size;
    /** @brief Program id (svcGetInfo 18). */
    uint64_t program_id;
    /** @brief Lifted units linked into the program (NULL for none, as in a hot-loading dev build). */
    const rl_unit *const *units;
    /** @brief Number of entries in units. */
    uint32_t unit_count;
    /** @brief Bundled code mods (relift/mods.h), or NULL for none. */
    const rl_mods *mods;
    /** @brief The image id (RL_IMAGE_ID_BYTES bytes) of the guest image set, or NULL when the units carry it. */
    const uint8_t *image_id;
    /** @brief The class maps of the modules' executable pages (rl_code_map), or NULL for none. */
    const rl_code_map *const *code_maps;
    /** @brief Number of entries in code_maps. */
    uint32_t code_map_count;
    /** @brief The console the program was built for (enum rl_switch_console). */
    uint32_t console;
    /** @brief NPDM system resource size in bytes. */
    uint64_t system_resource_size;
    /**
     * @brief The program's display version (the control data's display version field), or NULL when the build has none;
     * the NPDM-less and test programs leave it NULL.
     */
    const char *display_version;
    /** @brief Base application pool in MiB, or zero to keep the console default. */
    uint32_t application_memory_mib;
    /** @brief Extra MiB per bundled mod in declaration order (mods->count entries), or NULL. */
    const rl_switch_mod_budget *mod_memory_mib;
    const rl_switch_module *nros;
    uint32_t nro_count;
    const uint8_t (*nrr_hashes)[32];
    uint32_t nrr_count;
} rl_switch_program;

/**
 * @brief Native execution of one module on an arm64 host (relift/arm64/native.h): its patched text and the island
 * the patch table branches to, built together at build time. Offsets are from the module base.
 */
typedef struct rl_switch_native_module {
    /** @brief The module's text with every patch site turned into a branch to its stub; text_size bytes. */
    const uint8_t *text;
    /** @brief The island: stubs, then at slots_off the slot block (rl_arm64_native_slots) the loader fills. */
    const uint8_t *island;
    /** @brief Island offset from the module base: after the module's bss, aligned to 16 KiB. */
    uint64_t island_off;
    /** @brief Executable bytes at the island start, a multiple of 16 KiB; the rest is read-write. */
    uint64_t island_code_size;
    /** @brief Island bytes. */
    uint64_t island_size;
    /** @brief Offset of the slot block from the island start, at or after island_code_size. */
    uint64_t slots_off;
    /** @brief Offset of the exit stub from the island start. */
    uint64_t exit_off;
    /** @brief Trap sites with pc and ret as offsets from the module base. */
    const struct rl_arm64_native_site *sites;
    /** @brief Number of sites. */
    uint32_t site_count;
} rl_switch_native_module;

/**
 * @brief Makes rl_switch_main run the program natively: one entry per module of the program, and the host address
 * every guest region moves up by (rl_hos_config.native_origin). Call before rl_switch_main. Returns -1 on a host
 * that cannot run A64 code.
 * hooks is the host call table the modules' entry sites index (copied; NULL with hook_count 0 for none). It is
 * refused with -1 when a function is NULL or an entry site's hook index is not in it, and a call that fails or
 * replaces an earlier one leaves no earlier modules or hooks behind.
 */
RL_RUNTIME_API int rl_switch_set_native(const rl_switch_native_module *mods, uint32_t count, uint64_t origin,
                                        const rl_arm64_native_hook *hooks, uint32_t hook_count);

/**
 * @brief A runtime extension the loader consults while it loads a program,
 * such as the Vulkan forwarding layer. Every function may be NULL.
 */
typedef struct rl_switch_hook {
    /** @brief Name for logs. */
    const char *name;
    /**
     * @brief Called once the process is up, before modules are mapped.
     * *code_free is the first free page after the modules in the code
     * region; the hook may claim pages there (rl_hos_reserve_at) and advance
     * it, which keeps its guest addresses next to the lifted code. Returns 0,
     * or -1 to stop loading.
     */
    int (*start)(void *user, uint64_t *code_free);
    /** @brief Guest address an undefined symbol of a module resolves to, 0 when the hook has none. */
    uint64_t (*import)(void *user, const char *symbol);
    /** @brief Host function that replaces a function a module defines, NULL to keep the module's code. */
    rl_fn (*replace)(void *user, const char *symbol);
    /**
     * @brief Told the name and guest address of every symbol a module
     * defines, before the entry runs, so the hook can call the module's own
     * code by name.
     */
    void (*defined)(void *user, const char *symbol, uint64_t addr);
    /**
     * @brief For a hook the loader adds by itself: called with the name of
     * each dynamic symbol a module defines or imports; a non-zero result
     * adds the hook to this run. NULL means the hook only runs when the
     * program adds it with rl_switch_add_hook.
     */
    int (*wants)(void *user, const char *symbol);
    /**
     * @brief For a hook the loader adds by itself: the consoles whose
     * programs it serves, a mask of 1u << rl_switch_console; 0 is every
     * console. A Switch program on the Switch 2 links the same symbol names
     * (nvnBootstrapLoader) to another API, so a console's API layer names it.
     */
    uint32_t consoles;
    /** @brief Passed to every function. */
    void *user;
} rl_switch_hook;

/**
 * @brief Registers a hook with a wants function for rl_switch_main to add on
 * its own (see "Automatic hooks"). The Vulkan forwarding code registers its
 * hook from a constructor, so a program that links it needs no call, and a
 * program that does not link it pays nothing. Returns 0, or -1 when the hook
 * has no wants function or the table is full.
 */
RL_RUNTIME_API int rl_switch_register_auto_hook(const rl_switch_hook *h);

/** @brief Modules rl_switch_hooked has a flag for. */
#define RL_SWITCH_HOOKED_MODULES 32

/**
 * @brief Per module, by its index in the program: 1 once a hook replaced
 * one of its functions. Lifted code takes a build-time guess of a computed
 * transfer into a module (a PLT stub's bound target) only while its flag is
 * 0, so a hook still sees every transfer dispatch gives it.
 */
RL_RUNTIME_API extern uint8_t rl_switch_hooked[RL_SWITCH_HOOKED_MODULES];

/** @brief Most hooks rl_switch_add_hook takes. */
#define RL_SWITCH_HOOKS 8

/** @brief Adds a hook for the next rl_switch_main; returns 0, or -1 when RL_SWITCH_HOOKS are already added. */
RL_RUNTIME_API int rl_switch_add_hook(const rl_switch_hook *h);

/**
 * @brief Starts the Switch guest: brings up the process with the program's
 * settings, registers the static units (p->units), maps every module
 * (text and rodata as CODE_STATIC, data and bss as CODE_MUTABLE) and copies
 * its image, links the hooks' symbols (below), registers fsp-srv on the
 * host directory named by RELIFT_SDMC ("./sdmc" when unset, created when
 * missing) with the data storage from RELIFT_ROMFS and the add-on content
 * from RELIFT_DLC (see hos_fs.h), attaches a thread as the main thread and
 * runs the entry on a main stack. The main thread is the calling thread in a
 * headless run and a second host thread when a window backend is up
 * (rl_window_main; only when a hook runs, so only for a Vulkan program), so the calling thread can run the window event loop.
 *
 * Automatic hooks: before anything starts, the loader reads the dynamic
 * symbols of every module and adds each hook registered with
 * rl_switch_register_auto_hook whose wants function accepts one. The Vulkan
 * forwarding hook (vk/vk.h) accepts vkGetInstanceProcAddr and
 * vkGetDeviceProcAddr, defined or imported. A program without those symbols
 * starts no hook and no window backend, so it reserves nothing for Vulkan. A
 * program may add a hook itself; it is never added twice.
 *
 * Linking: the loader reads each module's dynamic section (through MOD0).
 * A function the module defines whose name a hook replaces gets an
 * RL_FN_OVERRIDE entry at its address, so every call through a GOT or a
 * pointer reaches the host function; a GLOB_DAT, JUMP_SLOT or ABS64
 * relocation against an undefined symbol a hook resolves is written before
 * the entry runs. A guest dynamic linker (rtld) that runs later keeps its
 * own resolutions, which land on replaced definitions.
 *
 * The guest ends the process through svcExitProcess or a fatal error, which
 * flush stdout and stderr and exit the host process with the guest's status.
 * The function returns only when the entry returns or the main thread exits,
 * with 0 or the exit status, and returns 1 with a message on stderr when the
 * program cannot be loaded. argc and argv are not passed to the guest.
 */
RL_RUNTIME_API int rl_switch_main(const rl_switch_program *p, int argc, char **argv);

#endif
