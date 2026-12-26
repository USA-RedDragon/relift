/**
 * @file mig_kexts.h
 * @brief The Mac's kext list (mig_kexts.c) that kext_request hands back (mig_kext.c).
 */
#ifndef RL_MACOS_MIG_KEXTS_H
#define RL_MACOS_MIG_KEXTS_H

#include <stdint.h>

enum {
    MAC_KEXTS = 400,
    MAC_KEXT_KEYS = 29,
    MAC_KEXT_OBJS = 12,
    MAC_KEXT_REQUESTS = 197,
};

/**
 * @brief One kext: its identifier, load tag, flags and its info dictionary as tokens, in OSKext::copyInfo's order:
 * ^ and a key (g_mac_kext_keys from '0') before each entry; s, d, i or l and the text up to | for a string, base64
 * data, or a 32 or 64-bit integer in hex; t and f for the booleans; [ ] an array; { } a dictionary whose keys are =
 * and the text up to |; M name|superclass|count| one OSBundleClasses row (no superclass when empty); R and a number
 * up to | the shared object g_mac_kext_objs[n], which OSSerialize writes once and then as a reference.
 */
typedef struct mac_kext {
    const char *id;
    uint16_t tag;
    uint8_t flags;
    const char *info;
} mac_kext;

/** @brief mac_kext.flags: in OSKext's loaded kexts; a running driver extension. */
enum { MAC_KEXT_LOADED = 1, MAC_KEXT_DEXT_LOADED = 2 };

/** @brief The info keys, by token. */
extern const char *const g_mac_kext_keys[MAC_KEXT_KEYS];
/** @brief The objects more than one entry holds (the kernel's UUID, shared bundle types), as tokens. */
extern const char *const g_mac_kext_objs[MAC_KEXT_OBJS];
/** @brief The kexts in the order OSKext keeps them by identifier. */
extern const mac_kext g_mac_kexts[MAC_KEXTS];
/** @brief The identifiers Get All Load Requests answers, in the Mac's order. */
extern const char *const g_mac_kext_requests[MAC_KEXT_REQUESTS];

/**
 * @brief OSKext's answer to the kext request text s (nul-terminated, parsed in place) that names a predicate: its
 * result, the serialized response (malloc'd, nul-terminated, *size bytes with the nul; NULL for none) and the log
 * message (NULL for none).
 */
int32_t mac_kext_answer(char *s, char **resp, uint32_t *size, const char **msg);

#endif
