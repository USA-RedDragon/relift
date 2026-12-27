/**
 * @file srv_fs.h
 * @brief fs:USER's archives on host directories (srv_fs.c).
 */
#ifndef RELIFT_3DS_SRV_FS_H
#define RELIFT_3DS_SRV_FS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Configures RomFS. Archives live below 3ds-<program identity> in the save directory. */
void ctr_fs_configure(const char *romfs);

/** @brief The host directory of an archive kind (0x9 SD card, 0x4 save data) into out; false when it has none. */
bool ctr_fs_host_dir(uint32_t archive, char *out, size_t size);

#endif
