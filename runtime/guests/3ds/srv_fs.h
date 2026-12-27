/**
 * @file srv_fs.h
 * @brief fs:USER's archives on host directories (srv_fs.c).
 */
#ifndef RELIFT_3DS_SRV_FS_H
#define RELIFT_3DS_SRV_FS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * @brief Configure RomFS and the legacy display title. New archives live below 3ds-<program identity>
 * in the selected save directory. Never import an old title-based archive automatically.
 */
void ctr_fs_configure(const char *romfs, const char *name);

/** @brief The host directory of an archive kind (0x9 SD card, 0x4 save data) into out; false when it has none. */
bool ctr_fs_host_dir(uint32_t archive, char *out, size_t size);

#endif
