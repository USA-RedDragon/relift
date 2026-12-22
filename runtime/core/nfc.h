#ifndef RL_NFC_H
#define RL_NFC_H

#include <relift/abi_core.h>
#include <stdbool.h>

#define RL_NFC_AREA_SIZE 216

typedef struct rl_nfc_tag {
    uint8_t uid[7];
    uint8_t model[7];
    char name[32];
} rl_nfc_tag;

/** @brief Reads a relift-authored fixture, never a hardware tag dump. */
RL_RUNTIME_API bool rl_nfc_load(const char *path, rl_nfc_tag *tag);
/** @brief Presents the specified synthetic fixture to the virtual reader. */
RL_RUNTIME_API bool rl_nfc_tap(const char *path);
RL_RUNTIME_API void rl_nfc_remove(void);

/** @brief Installs the guest reader callback; it receives the current tag, then each change, and must not reenter NFC. */
void rl_nfc_watch(void (*changed)(const rl_nfc_tag *tag));

bool rl_nfc_area_load(const char *dir, const uint8_t uid[7], uint32_t *id, uint8_t data[RL_NFC_AREA_SIZE]);
bool rl_nfc_area_save(const char *dir, const uint8_t uid[7], uint32_t id, const uint8_t data[RL_NFC_AREA_SIZE]);

#endif
