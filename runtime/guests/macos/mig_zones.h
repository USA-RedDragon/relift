/**
 * @file mig_zones.h
 * @brief The Mac's kernel zone, lock group and memory-info lists (mig_zones.c) that mach_host's info routines hand
 * back (mig_host.c).
 */
#ifndef RL_MACOS_MIG_ZONES_H
#define RL_MACOS_MIG_ZONES_H

#include <stdint.h>

enum {
    MAC_ZONES = 291,
    MAC_LOCKGROUPS = 378,
    MAC_MEMROWS = 380,
    MAC_MEMSITES = 256,
};

/** @brief One zone: its name, element size and whether it is exhaustible. */
typedef struct mac_zone {
    const char *name;
    uint32_t elem_size;
    uint8_t exhaustible;
} mac_zone;

/** @brief One memory-info row the Mac fills (the others are all 0): its index, flags, site, tag, zone and name. */
typedef struct mac_memsite {
    uint16_t index;
    uint16_t flags;
    uint16_t site;
    uint16_t tag;
    uint16_t zone;
    const char *name;
} mac_memsite;

extern const mac_zone g_mac_zones[MAC_ZONES];
extern const char *const g_mac_lockgroups[MAC_LOCKGROUPS];
extern const mac_memsite g_mac_memsites[MAC_MEMSITES];

#endif
