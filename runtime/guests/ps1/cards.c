/** @file cards.c
 * @brief File backing for the two PS1 memory card slots.
 */
#include "cards.h"
#include "core.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#include <io.h>
#include <wchar.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#include <strings.h>
#endif

#define CARD_PATH_MAX 4096u

typedef struct card_slot {
    char path[CARD_PATH_MAX];
    FILE *file;
    uint64_t saved_writes;
    uint8_t image[RL_PS1_CARD_SIZE];
} card_slot;

struct rl_ps1_cards {
    rl_ps1 *m;
    card_slot slot[2];
};

#if defined(_WIN32)
static HANDLE identity_handle(const wchar_t *path)
{
    return CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
}

static bool identity_missing(DWORD err)
{
    return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND;
}

static HANDLE lookup_identity(const wchar_t *path, DWORD *err)
{
    HANDLE h = identity_handle(path);
    *err = h == INVALID_HANDLE_VALUE ? GetLastError() : 0;
    return h;
}

static HANDLE ancestor_handle(wchar_t *path, const wchar_t **tail)
{
    wchar_t *slash = wcsrchr(path, L'\\');
    if (!slash || !slash[1])
        return INVALID_HANDLE_VALUE;
    for (; slash > path; slash--) {
        if (*slash != L'\\')
            continue;
        bool root = slash[-1] == L':';
        wchar_t *end = root ? slash + 1 : slash;
        wchar_t c = *end;
        *end = L'\0';
        DWORD err;
        HANDLE h = lookup_identity(path, &err);
        *end = c;
        if (h != INVALID_HANDLE_VALUE) {
            BY_HANDLE_FILE_INFORMATION info;
            if (GetFileInformationByHandle(h, &info) && (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                *tail = slash + 1;
                return h;
            }
            CloseHandle(h);
            break;
        }
        if (root || !identity_missing(err))
            break;
    }
    return INVALID_HANDLE_VALUE;
}

static bool same_handle(HANDLE a, HANDLE b, bool *same)
{
    FILE_ID_INFO x, y;
    if (GetFileInformationByHandleEx(a, FileIdInfo, &x, sizeof x) &&
        GetFileInformationByHandleEx(b, FileIdInfo, &y, sizeof y)) {
        *same = x.VolumeSerialNumber == y.VolumeSerialNumber &&
                memcmp(x.FileId.Identifier, y.FileId.Identifier, sizeof x.FileId.Identifier) == 0;
        return true;
    }
    BY_HANDLE_FILE_INFORMATION u, v;
    if (!GetFileInformationByHandle(a, &u) || !GetFileInformationByHandle(b, &v))
        return false;
    *same = u.dwVolumeSerialNumber == v.dwVolumeSerialNumber &&
            u.nFileIndexHigh == v.nFileIndexHigh && u.nFileIndexLow == v.nFileIndexLow;
    return true;
}

static bool distinct_missing(const char *a, const char *b)
{
    wchar_t *x = rl_file_save_wide_path(a), *y = rl_file_save_wide_path(b);
    const wchar_t *an, *bn;
    HANDLE u = x ? ancestor_handle(x, &an) : INVALID_HANDLE_VALUE;
    HANDLE v = y ? ancestor_handle(y, &bn) : INVALID_HANDLE_VALUE;
    bool same;
    bool ok = u != INVALID_HANDLE_VALUE && v != INVALID_HANDLE_VALUE && same_handle(u, v, &same);
    if (ok && same) {
        FILE_CASE_SENSITIVE_INFO info;
        bool sensitive = GetFileInformationByHandleEx(u, FileCaseSensitiveInfo, &info, sizeof info) &&
                         (info.Flags & FILE_CS_FLAG_CASE_SENSITIVE_DIR);
        int cmp = CompareStringOrdinal(an, -1, bn, -1, !sensitive);
        ok = cmp != 0 && cmp != CSTR_EQUAL;
    }
    if (u != INVALID_HANDLE_VALUE)
        CloseHandle(u);
    if (v != INVALID_HANDLE_VALUE)
        CloseHandle(v);
    free(x);
    free(y);
    return ok;
}

static bool same_file(FILE *a, FILE *b, bool *same)
{
    return same_handle((HANDLE)_get_osfhandle(_fileno(a)), (HANDLE)_get_osfhandle(_fileno(b)), same);
}
#else
static bool same_inode(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

typedef struct save_location {
    char *path;
    size_t ancestor_len;
    struct stat ancestor;
} save_location;

static bool locate_destination(const char *path, save_location *loc)
{
    size_t len = strlen(path);
    if (!len || path[len - 1] == '/')
        return false;
    char *out = loc->path = malloc(len + 3);
    if (!out)
        return false;
    bool absolute = *path == '/';
    size_t used = 1;
    out[0] = absolute ? '/' : '.';
    out[1] = '\0';
    loc->ancestor_len = 1;
    if (stat(out, &loc->ancestor) != 0)
        return false;
    for (const char *p = path; *p;) {
        if (*p == '/') {
            p++;
            continue;
        }
        size_t n = strcspn(p, "/");
        bool leaf = p[n] == '\0';
        bool resolved = used == loc->ancestor_len;
        if (!leaf && n == 1 && p[0] == '.') {
            p += n;
            continue;
        }
        if (!leaf && !resolved && n == 2 && p[0] == '.' && p[1] == '.') {
            while (used > loc->ancestor_len && out[used - 1] != '/')
                used--;
            if (used > loc->ancestor_len)
                used--;
            p += n;
            continue;
        }
        if (used != 1 || !absolute)
            out[used++] = '/';
        memcpy(out + used, p, n);
        used += n;
        out[used] = '\0';
        p += n;
        if (!leaf && resolved) {
            struct stat st;
            if (stat(out, &st) == 0) {
                if (!S_ISDIR(st.st_mode))
                    return false;
                loc->ancestor = st;
                loc->ancestor_len = used;
            } else if (errno != ENOENT) {
                return false;
            }
        }
    }
    return true;
}

static bool distinct_missing(const char *a, const char *b)
{
    save_location x = {0}, y = {0};
    bool ok = locate_destination(a, &x) && locate_destination(b, &y);
    if (ok && same_inode(&x.ancestor, &y.ancestor)) {
        const char *an = x.path + x.ancestor_len, *bn = y.path + y.ancestor_len;
        an += *an == '/';
        bn += *bn == '/';
        ok = strcmp(an, bn) != 0;
#if defined(_PC_CASE_SENSITIVE)
        x.path[x.ancestor_len] = 0;
        if (pathconf(x.path, _PC_CASE_SENSITIVE) == 0)
            ok = strcasecmp(an, bn) != 0;
#endif
    }
    free(x.path);
    free(y.path);
    return ok;
}

static bool same_file(FILE *a, FILE *b, bool *same)
{
    struct stat x, y;
    if (fstat(fileno(a), &x) || fstat(fileno(b), &y))
        return false;
    *same = same_inode(&x, &y);
    return true;
}
#endif

#if defined(_WIN32)
static FILE *open_shared(const wchar_t *path)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        errno = identity_missing(GetLastError()) ? ENOENT : EIO;
        return NULL;
    }
    int fd = _open_osfhandle((intptr_t)h, _O_RDONLY | _O_BINARY | _O_NOINHERIT);
    if (fd < 0) {
        CloseHandle(h);
        return NULL;
    }
    FILE *f = _fdopen(fd, "rb");
    if (!f)
        _close(fd);
    return f;
}

static FILE *open_card(const char *path)
{
    wchar_t *wide = rl_file_save_wide_path(path);
    if (!wide)
        return NULL;
    FILE *f = open_shared(wide);
    int error = errno;
    free(wide);
    errno = error;
    return f;
}

static FILE *hold_stage(const rl_file_save *save)
{
    FILE *f = open_shared(save->tmp);
    bool same;
    if (f && (!same_file(f, save->file, &same) || !same)) {
        fclose(f);
        return NULL;
    }
    return f;
}

static bool matches(FILE *file, const wchar_t *path)
{
    DWORD err;
    HANDLE h = lookup_identity(path, &err);
    if (h == INVALID_HANDLE_VALUE)
        return !file && identity_missing(err);
    bool same;
    bool ok = file && same_handle(h, (HANDLE)_get_osfhandle(_fileno(file)), &same) && same;
    CloseHandle(h);
    return ok;
}

static bool matches_path(FILE *file, const char *path)
{
    wchar_t *wide = rl_file_save_wide_path(path);
    bool ok = wide && matches(file, wide);
    free(wide);
    return ok;
}
#else
static FILE *open_card(const char *path) { return rl_file_save_open(path); }

static FILE *hold_stage(const rl_file_save *save)
{
#if defined(F_DUPFD_CLOEXEC)
    int fd = fcntl(fileno(save->file), F_DUPFD_CLOEXEC, 0);
#else
    int fd = dup(fileno(save->file));
#endif
    if (fd < 0)
        return NULL;
    FILE *f = fdopen(fd, "wb");
    if (!f)
        close(fd);
    return f;
}

static bool matches(FILE *file, const char *path)
{
    struct stat x, y;
    if (!file)
        return lstat(path, &y) != 0 && errno == ENOENT;
    return !fstat(fileno(file), &x) && !stat(path, &y) && same_inode(&x, &y);
}

static bool matches_path(FILE *file, const char *path) { return matches(file, path); }
#endif

static bool mounted(const card_slot *card) { return matches_path(card->file, card->path); }

static bool distinct(const card_slot *a, const card_slot *b)
{
    if (!*a->path || !*b->path)
        return true;
    if (!mounted(a) || !mounted(b))
        return false;
    if (!a->file && !b->file)
        return distinct_missing(a->path, b->path);
    bool same;
    return !a->file || !b->file || (same_file(a->file, b->file, &same) && !same);
}

static bool load(card_slot *card, const char *path)
{
    rl_ps1_card_format(card->image);
    if (!path)
        return true;
    size_t n = strlen(path);
    if (!n || n >= sizeof card->path)
        return false;
    memcpy(card->path, path, n + 1);
    FILE *f = card->file = open_card(path);
    if (!f)
        return errno == ENOENT;
    bool ok = fread(card->image, 1, sizeof card->image, f) == sizeof card->image &&
              fgetc(f) == EOF && feof(f) && !ferror(f);
    return ok;
}

static bool card_can_write(void *user) { return mounted(user); }

rl_ps1_cards *rl_ps1_cards_open(rl_ps1 *m, const char *slot1, const char *slot2)
{
    rl_ps1_cards *cards = calloc(1, sizeof *cards);
    if (!cards)
        return NULL;
    if (!load(&cards->slot[0], slot1) || !load(&cards->slot[1], slot2) ||
        !distinct(&cards->slot[0], &cards->slot[1])) {
        rl_ps1_cards_close(cards);
        return NULL;
    }
    cards->m = m;
    for (unsigned i = 0; i < 2; i++) {
        card_slot *card = &cards->slot[i];
        rl_ps1_set_card_backed(m, i, card->image, *card->path ? card_can_write : NULL, card);
    }
    return cards;
}

typedef struct card_update {
    const card_slot *card, *other;
    FILE *next;
} card_update;

static bool owns_stage(const rl_file_save *save, void *user)
{
    const card_update *update = user;
    return matches(update->next, save->tmp);
}

static bool check_update(void *user)
{
    const card_update *update = user;
    const card_slot *card = update->card;
    const char *other = update->other->path;
    if (*other && (card->file ? matches_path(card->file, other) : !distinct_missing(card->path, other)))
        return false;
    return mounted(card);
}

static bool save_card(card_slot *card, const card_slot *other)
{
    rl_file_save save;
    FILE *f = rl_file_save_begin_mkdirs(&save, card->path);
    if (!f)
        return false;
    card_update update = {card, other, hold_stage(&save)};
    if (!update.next) {
        rl_file_save_end(&save, false);
        return false;
    }
    rl_file_save_guard guard = {owns_stage, check_update, &update, !card->file};
    bool ok = true;
#if !defined(_WIN32) && !defined(__wasi__)
    if (card->file) {
        struct stat st;
        ok = !fstat(fileno(card->file), &st) && !fchmod(fileno(f), st.st_mode & 0777);
    }
#endif
    ok = ok && fwrite(card->image, 1, sizeof card->image, f) == sizeof card->image;
    if (!rl_file_save_complete(rl_file_save_end_checked(&save, ok, &guard))) {
        fclose(update.next);
        return false;
    }
    if (card->file)
        fclose(card->file);
    card->file = update.next;
    return true;
}

bool rl_ps1_cards_flush(rl_ps1_cards *cards)
{
    bool ok = true;
    for (unsigned i = 0; i < 2; i++) {
        card_slot *card = &cards->slot[i];
        uint64_t writes = rl_ps1_card_writes(cards->m, i);
        if (!card->path[0] || writes == card->saved_writes)
            continue;
        if (!save_card(card, &cards->slot[1 - i])) {
            rl_log(RL_LOG_WARN, "ps1", "could not save memory card %s", card->path);
            ok = false;
            continue;
        }
        card->saved_writes = writes;
    }
    return ok;
}

void rl_ps1_cards_close(rl_ps1_cards *cards)
{
    if (!cards)
        return;
    for (unsigned i = 0; i < 2; i++) {
        if (cards->m)
            rl_ps1_set_card(cards->m, i, NULL);
        if (cards->slot[i].file)
            fclose(cards->slot[i].file);
    }
    free(cards);
}
