/** @file wii_nand.h
 * Host-backed Wii internal storage. All results use IOS FS error numbers. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct rl_wii_nand rl_wii_nand;
typedef struct rl_wii_attr {
    uint32_t uid;
    uint16_t gid;
    uint8_t attr, owner, group, other;
} rl_wii_attr;

/** NULL root selects RELIFT_SAVE (default save) plus /wii. Game ID in guest
 * numeric order. */
rl_wii_nand *rl_wii_nand_mount(const char *root, uint32_t game_id, bool wide);
void rl_wii_nand_free(rl_wii_nand *n);
int rl_wii_nand_create(rl_wii_nand *n, const char *path, bool dir, const rl_wii_attr *a);
int rl_wii_nand_getattr(rl_wii_nand *n, const char *path, rl_wii_attr *a);
int rl_wii_nand_setattr(rl_wii_nand *n, const char *path, const rl_wii_attr *a);
int rl_wii_nand_rename(rl_wii_nand *n, const char *from, const char *to);
int rl_wii_nand_delete(rl_wii_nand *n, const char *path);
int rl_wii_nand_usage(rl_wii_nand *n, const char *path, uint32_t *blocks, uint32_t *inodes);
/** Packed NUL-terminated names, max *count on entry; NULL names counts all. */
int rl_wii_nand_list(rl_wii_nand *n, const char *path, char *names, uint32_t *count);
int rl_wii_nand_open(rl_wii_nand *n, const char *path, int mode);
int rl_wii_nand_close(rl_wii_nand *n, int fd);
int rl_wii_nand_read(rl_wii_nand *n, int fd, void *buf, uint32_t size);
int rl_wii_nand_write(rl_wii_nand *n, int fd, const void *buf, uint32_t size);
int rl_wii_nand_seek(rl_wii_nand *n, int fd, int32_t offset, int whence);
int rl_wii_nand_stat(rl_wii_nand *n, int fd, uint32_t *size, uint32_t *pos);
