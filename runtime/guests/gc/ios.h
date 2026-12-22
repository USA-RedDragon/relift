/** @file ios.h
 * @brief Broadway IPC boundary, scheduled entirely on the machine thread. */
#ifndef RELIFT_IOS_H
#define RELIFT_IOS_H
#include "gc.h"

typedef struct rl_wii_ios rl_wii_ios;
bool rl_wii_ios_init(rl_gc *m);
void rl_wii_ios_destroy(rl_gc *m);
typedef struct rl_ios_bus {
    void *ctx;
    const char *nand_root;
    bool widescreen;
    uint64_t (*milliseconds)(void *);
    /** @brief The time base (bus clock / 4), for reply times; NULL replies at once. */
    uint64_t (*ticks)(void *);
    bool (*ack)(void *);
    uint8_t *(*map)(void *, uint32_t, size_t);
    bool (*reply)(void *, uint32_t);
    bool (*read_disc)(void *, uint64_t, void *, uint32_t);
} rl_ios_bus;

rl_wii_ios *rl_ios_create(rl_ios_bus bus);
void rl_ios_free(rl_wii_ios *ios);
void rl_ios_request(void *user, uint32_t physical);
void rl_ios_poll(void *user);
/** @brief The time base tick the next queued reply is due at, or UINT64_MAX with none queued. */
uint64_t rl_ios_next(const rl_wii_ios *ios);
void rl_ios_event(rl_wii_ios *ios, uint32_t event);
uint32_t rl_ios_power_request(const rl_wii_ios *ios);
#endif
