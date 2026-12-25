/**
 * @file mach_vm.h
 * @brief The Mach VM layer (mach_vm.c) on relift's guest space: what mach_vm_allocate, mach_vm_map, mach_vm_remap and
 * their kin do to the task's map, the attributes the Mac keeps per map entry and relift's space does not (maximum
 * protection, inheritance, user tag, behavior, purgeable state, sharing), the memory objects named entries and shared
 * remaps stand for, and the region queries. The MIG routines (mig_vm.c) and the traps answer through it.
 */
#ifndef RL_MACOS_MACH_VM_H
#define RL_MACOS_MACH_VM_H

#include "mac_priv.h"

#include <stdbool.h>
#include <stdint.h>

/** @brief The kern_return_t values the VM routines answer. */
enum {
    VMK_INVALID_ADDRESS = 1,
    VMK_PROTECTION_FAILURE = 2,
    VMK_NO_SPACE = 3,
    VMK_INVALID_ARGUMENT = 4,
    VMK_FAILURE = 5,
    VMK_MEMORY_ERROR = 10,
    VMK_ABORTED = 14,
    VMK_INVALID_RIGHT = 17,
    VMK_INVALID_OBJECT = 29,
    VMK_NOT_SUPPORTED = 46,
};

/** @brief What mach_vm_region and mach_vm_region_recurse tell of one region (a map entry, or the shared region's
 * submap at depth 0). */
typedef struct mac_vm_info {
    uint64_t addr, size, offset;
    uint32_t prot, max, inh, tag, behavior, share_mode, ref_count, object_id, resident, dirtied, depth;
    bool shared, submap, external_pager;
} mac_vm_info;

/** @brief No memory object (anonymous memory) and an object port that names no memory entry, for mac_vm_map. */
#define MAC_VM_NO_OBJECT (-1)
#define MAC_VM_BAD_OBJECT (-2)

int32_t mac_vm_allocate(uint64_t *at, uint64_t size, int32_t flags);
int32_t mac_vm_deallocate(uint64_t at, uint64_t size);
int32_t mac_vm_protect(uint64_t at, uint64_t size, bool set_max, int32_t prot);
int32_t mac_vm_inherit(uint64_t at, uint64_t size, int32_t inheritance);
int32_t mac_vm_behavior_set(uint64_t at, uint64_t size, int32_t behavior);
int32_t mac_vm_msync(uint64_t at, uint64_t size, int32_t flags);
int32_t mac_vm_purgable(uint64_t at, int32_t control, int32_t *state);
int32_t mac_vm_machine_attribute(uint64_t at, uint64_t size, int32_t attribute, int32_t *value);

/** @brief mach_vm_map: anonymous memory (entry MAC_VM_NO_OBJECT) or the memory entry entry at offset off. */
int32_t mac_vm_map(uint64_t *at, uint64_t size, uint64_t mask, int32_t flags, int64_t entry, uint64_t off, bool copy,
                   int32_t cur, int32_t max, int32_t inheritance);

/** @brief mach_vm_remap (fresh false: *cur and *max come back) and mach_vm_remap_new (fresh true: they go in) within
 * the task. */
int32_t mac_vm_remap(uint64_t *target, uint64_t size, uint64_t mask, int32_t flags, uint64_t src, bool copy,
                     int32_t *cur, int32_t *max, int32_t inheritance, bool fresh);

/** @brief mach_vm_read: a fresh copy of the range mapped into the task at *copy. */
int32_t mac_vm_read(uint64_t at, uint64_t size, uint64_t *copy);
/** @brief mach_vm_copy, mach_vm_write and mach_vm_read_overwrite: size bytes from readable src to writable dst. */
int32_t mac_vm_copy(uint64_t src, uint64_t size, uint64_t dst);

int32_t mac_vm_region(uint64_t *at, uint32_t depth, mac_vm_info *out);
int32_t mac_vm_page_query(uint64_t at, int32_t *disposition, int32_t *ref_count);
/** @brief VM_PAGE_INFO_BASIC of the page at at: disposition, ref_count, object_id (2 words), offset (2), depth, 0. */
int32_t mac_vm_page_info(uint64_t at, uint32_t out[8]);
int32_t mac_vm_page_range_query(uint64_t at, uint64_t size, uint64_t out, uint64_t *count);

/** @brief mach_make_memory_entry_64: a named entry for the range at off (or within parent entry parent, -1 for none,
 * MAC_VM_BAD_OBJECT for a port that is no entry); *entry is its id for the port's kernel object. */
int32_t mac_vm_make_entry(uint64_t *size, uint64_t off, int32_t permission, int64_t parent, uint32_t *entry);
/** @brief The memory entry id lost its last send right: it goes, and its object with the last mapping. */
void mac_vm_entry_gone(uint64_t id);

int32_t mac_vm_reallocate(uint64_t src, uint64_t src_size, uint64_t *dst, uint64_t dst_size, uint64_t align_mask,
                          int32_t options, int32_t flags);

/**
 * @brief For a path that maps or unmaps [at, at + size) without this layer (the BSD mmap, munmap and the image
 * loaders): the Mach attributes and object links of the pages it replaced go, so the pages report as a fresh private
 * mapping (maximum protection VM_PROT_ALL, inheritance copy, no user tag). The BSD calls do not call it yet.
 */
void mac_vm_forget(uint64_t at, uint64_t size);
/** @brief Sets the user tag of every page of [at, at + size) mapped now, as mmap's VM_MAKE_TAG file descriptor does. */
void mac_vm_set_tag(uint64_t at, uint64_t size, uint32_t tag);

/** @brief Empties the layer's tables, as a new process starts with none. */
void mac_vm_reset(void);

/** @brief The VM traps, each as the trap table calls it. */
uint64_t mac_t_vm_allocate(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_vm_purgable_control(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_vm_deallocate(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_vm_protect(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_vm_map(rl_ctx *c, const uint64_t a[8]);

#endif
