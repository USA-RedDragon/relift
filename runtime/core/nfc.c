#include "core.h"
#include "nfc.h"

#include <pthread.h>
#include <string.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static rl_nfc_tag held;
static bool present;
static void (*watcher)(const rl_nfc_tag *);

static bool read_exact(const char *path, void *out, size_t size)
{
    FILE *f = rl_file_save_open(path);
    if (!f)
        return false;
    bool ok = fread(out, 1, size, f) == size && fgetc(f) == EOF && !ferror(f);
    return fclose(f) == 0 && ok;
}

bool rl_nfc_load(const char *path, rl_nfc_tag *tag)
{
    uint8_t data[54];
    if (!path || !tag || !read_exact(path, data, sizeof data) || memcmp(data, "RLNFC01", 8))
        return false;
    const uint8_t *name = data + 22;
    size_t n = 0;
    while (n < sizeof tag->name && name[n] >= 32 && name[n] <= 126)
        n++;
    if (!n || n == sizeof tag->name)
        return false;
    for (size_t i = n; i < sizeof tag->name; i++)
        if (name[i])
            return false;
    memset(tag, 0, sizeof *tag);
    memcpy(tag->uid, data + 8, sizeof tag->uid);
    memcpy(tag->model, data + 15, sizeof tag->model);
    memcpy(tag->name, name, n);
    return true;
}

bool rl_nfc_tap(const char *path)
{
    rl_nfc_tag next;
    if (!rl_nfc_load(path, &next))
        return false;
    pthread_mutex_lock(&lock);
    if (present && watcher)
        watcher(NULL);
    held = next;
    present = true;
    if (watcher)
        watcher(&held);
    pthread_mutex_unlock(&lock);
    return true;
}

void rl_nfc_remove(void)
{
    pthread_mutex_lock(&lock);
    if (present && watcher)
        watcher(NULL);
    present = false;
    pthread_mutex_unlock(&lock);
}

void rl_nfc_watch(void (*changed)(const rl_nfc_tag *))
{
    pthread_mutex_lock(&lock);
    watcher = changed;
    if (watcher)
        watcher(present ? &held : NULL);
    pthread_mutex_unlock(&lock);
}

static bool area_path(char *path, size_t size, const char *dir, const uint8_t uid[7])
{
    if (!dir || !*dir)
        return false;
    char base[24];
    snprintf(base, sizeof base, "nfc-%02x%02x%02x%02x%02x%02x%02x.area", uid[0], uid[1], uid[2], uid[3], uid[4],
             uid[5], uid[6]);
    return rl_file_save_path_in(path, size, dir, base);
}

bool rl_nfc_area_load(const char *dir, const uint8_t uid[7], uint32_t *id, uint8_t data[RL_NFC_AREA_SIZE])
{
    char path[RL_FILE_SAVE_PATH_CAP];
    uint8_t buf[4 + RL_NFC_AREA_SIZE];
    if (!area_path(path, sizeof path, dir, uid) || !read_exact(path, buf, sizeof buf))
        return false;
    *id = (uint32_t)buf[0] | (uint32_t)buf[1] << 8 | (uint32_t)buf[2] << 16 | (uint32_t)buf[3] << 24;
    memcpy(data, buf + 4, RL_NFC_AREA_SIZE);
    return true;
}

bool rl_nfc_area_save(const char *dir, const uint8_t uid[7], uint32_t id, const uint8_t data[RL_NFC_AREA_SIZE])
{
    char path[RL_FILE_SAVE_PATH_CAP];
    uint8_t buf[4 + RL_NFC_AREA_SIZE] = { (uint8_t)id, (uint8_t)(id >> 8), (uint8_t)(id >> 16), (uint8_t)(id >> 24) };
    memcpy(buf + 4, data, RL_NFC_AREA_SIZE);
    return area_path(path, sizeof path, dir, uid) && rl_file_save_complete(rl_file_save_write(path, buf, sizeof buf));
}
