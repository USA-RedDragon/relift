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
 * @brief The program's RomFS (a file holding its level 3 image, NULL for none; RELIFT_ROMFS overrides it) and the name
 * its host directories are kept under (the title; NULL keeps "program"): the SD card in <save folder>/<name>-sdmc, the
 * save data in <name>-save and the extra data in <name>-extdata-<id>.
 */
void ctr_fs_configure(const char *romfs, const char *name);

/** @brief The host directory of an archive kind (0x9 SD card, 0x4 save data) into out; false when it has none. */
bool ctr_fs_host_dir(uint32_t archive, char *out, size_t size);

#endif
