/**
 * @file test_fs_romfs.c
 * @brief fsp-srv data storages through IPC: the program's RomFS and add-on
 * content as read-only IStorage objects. The test reads the image the way
 * libnn's romfs driver does (header, hash tables, metadata, file data) from a
 * synthetic tree and compares every file with its source. Plain image files,
 * images inside larger files and RomFS maps must serve the same bytes as the
 * tree they were made from, alone and under mod layers.
 */
#include "hos_fs.h"
#include "hos_mods.h"

#include <relift/datacheck.h>
#include <relift/input.h>
#include <relift/prompts.h>
#include <relift/settings.h>
#include "tc.h"

#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#define NONE 0xFFFFFFFFu
#define BIG_SIZE 1100000u
#define FS_TARGET_NOT_FOUND RL_MAKE_RESULT(2, 1002)
#define FS_OUT_OF_RANGE RL_MAKE_RESULT(2, 3005)
#define FS_INVALID_OFFSET RL_MAKE_RESULT(2, 6061)
#define FS_INVALID_SIZE RL_MAKE_RESULT(2, 6062)
#define FS_WRITE_NOT_PERMITTED RL_MAKE_RESULT(2, 6203)
#define BUF_OFF 0x10000u
#define BUF_SIZE 0x120000u

typedef struct env {
    rl_ctx *c;
    uint64_t heap;
    tc_obj proxy;
    char tree[512];
} env;

typedef struct image {
    env *e;
    tc_obj st;
    uint64_t size;
    uint64_t hdr[10];
    uint8_t *dh, *dm, *fh, *fm;
} image;

static uint32_t rc_of(tc_res r) { return r.svc_rc ? r.svc_rc : r.result; }

static int remove_one(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
    (void)st;
    (void)flag;
    (void)ftw;
    return remove(path);
}

static void tree_remove(const char *dir) { nftw(dir, remove_one, 16, FTW_DEPTH | FTW_PHYS); }

static void write_file(const char *dir, const char *rel, const void *data, size_t n)
{
    char path[1024];
    int fd;
    snprintf(path, sizeof path, "%s/%s", dir, rel);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0 || (n && write(fd, data, n) != (ssize_t)n)) {
        t_note("  cannot write %s\n", path);
        exit(2);
    }
    close(fd);
}

static void make_dir(const char *dir, const char *rel)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, rel);
    if (mkdir(path, 0777) != 0) {
        t_note("  cannot create %s\n", path);
        exit(2);
    }
}

static void make_root(char *out, size_t n)
{
    const char *tmp = getenv("TMPDIR");
    snprintf(out, n, "%s/relift-romfs-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(out)) {
        t_note("  mkdtemp %s failed\n", out);
        exit(2);
    }
}

static void fill(uint8_t *p, size_t n, uint32_t seed)
{
    for (size_t i = 0; i < n; i++)
        p[i] = (uint8_t)(i * 131u + (i >> 8) * 7u + seed);
}

static void make_tree(const char *dir)
{
    uint8_t *big = malloc(BIG_SIZE);
    char name[64];
    fill(big, BIG_SIZE, 3);
    write_file(dir, "a.txt", "hello, romfs\n", 13);
    write_file(dir, "empty.bin", "", 0);
    write_file(dir, "big.bin", big, BIG_SIZE);
    write_file(dir, "Zeta", "z", 1);
    make_dir(dir, "sub");
    make_dir(dir, "emptydir");
    make_dir(dir, "sub/deep");
    write_file(dir, "sub/deep/x.txt", "deep file", 9);
    for (int i = 0; i < 40; i++) {
        snprintf(name, sizeof name, "sub/n%02d", i);
        fill(big, 100 + (size_t)i * 37, (uint32_t)i);
        write_file(dir, name, big, 100 + (size_t)i * 37);
    }
    free(big);
}

static env boot(void)
{
    env e;
    memset(&e, 0, sizeof e);
    e.c = t_boot(NULL);
    e.heap = t_heap(e.c, 0x400000);
    e.proxy = tc_open_service(e.c, e.heap, "fsp-srv");
    return e;
}

static uint8_t *buf_ptr(const env *e) { return t_mem() + e->heap + BUF_OFF; }

static uint32_t st_read(const env *e, tc_obj st, int64_t off, uint64_t n)
{
    tc_req q = tc_new(0);
    tc_put64(&q, (uint64_t)off);
    tc_put64(&q, n);
    q.nb = 1;
    q.b_addr[0] = e->heap + BUF_OFF;
    q.b_size[0] = n;
    return rc_of(tc_send(e->c, st, q));
}

static uint32_t open_cmd(const env *e, uint32_t cmd, const void *in, uint32_t n, tc_obj *out)
{
    tc_req q = tc_new(cmd);
    if (n)
        tc_put(&q, in, n);
    memset(out, 0, sizeof *out);
    return tc_sub(e->c, e->proxy, q, out);
}

static uint32_t open_data_id(const env *e, uint64_t id, tc_obj *out)
{
    uint64_t in[2] = { 5, id };
    return open_cmd(e, 202, in, 16, out);
}

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }

static uint8_t *read_table(const env *e, tc_obj st, uint64_t off, uint64_t n)
{
    uint8_t *t = malloc(n ? n : 1);
    if (n && (st_read(e, st, (int64_t)off, n) != 0 || !t))
        return NULL;
    if (n)
        memcpy(t, buf_ptr(e), n);
    return t;
}

static bool image_open(image *im, env *e, tc_obj st)
{
    uint8_t h[0x50];
    memset(im, 0, sizeof *im);
    im->e = e;
    im->st = st;
    {
        tc_res r = tc_send(e->c, st, tc_new(4));
        if (rc_of(r) != 0)
            return false;
        im->size = tc_u64(&r, 0);
    }
    if (st_read(e, st, 0, 0x50) != 0)
        return false;
    memcpy(h, buf_ptr(e), sizeof h);
    for (int i = 0; i < 10; i++)
        im->hdr[i] = rd64(h + 8 * i);
    im->dh = read_table(e, st, im->hdr[1], im->hdr[2]);
    im->dm = read_table(e, st, im->hdr[3], im->hdr[4]);
    im->fh = read_table(e, st, im->hdr[5], im->hdr[6]);
    im->fm = read_table(e, st, im->hdr[7], im->hdr[8]);
    return im->dh && im->dm && im->fh && im->fm;
}

static void image_close(image *im)
{
    free(im->dh);
    free(im->dm);
    free(im->fh);
    free(im->fm);
}

static uint32_t name_hash(uint32_t parent, const uint8_t *name, size_t len, uint32_t count)
{
    uint32_t h = parent ^ 123456789u;
    for (size_t i = 0; i < len; i++)
        h = ((h >> 5) | (h << 27)) ^ name[i];
    return h % count;
}

static uint32_t find_dir(const image *im, uint32_t parent, const char *name, size_t len)
{
    uint32_t count = (uint32_t)(im->hdr[2] / 4);
    uint32_t s = rd32(im->dh + 4 * name_hash(parent, (const uint8_t *)name, len, count));
    while (s != NONE) {
        const uint8_t *rec = im->dm + s;
        if (rd32(rec) == parent && rd32(rec + 0x14) == len && memcmp(rec + 0x18, name, len) == 0)
            return s;
        s = rd32(rec + 0x10);
    }
    return NONE;
}

static uint32_t find_file(const image *im, uint32_t parent, const char *name, size_t len)
{
    uint32_t count = (uint32_t)(im->hdr[6] / 4);
    uint32_t s = rd32(im->fh + 4 * name_hash(parent, (const uint8_t *)name, len, count));
    while (s != NONE) {
        const uint8_t *rec = im->fm + s;
        if (rd32(rec) == parent && rd32(rec + 0x1C) == len && memcmp(rec + 0x20, name, len) == 0)
            return s;
        s = rd32(rec + 0x18);
    }
    return NONE;
}

static uint32_t lookup_file(const image *im, const char *path)
{
    uint32_t dir = 0;
    const char *p = path;
    while (*p == '/')
        p++;
    for (;;) {
        const char *e = strchr(p, '/');
        if (!e)
            return find_file(im, dir, p, strlen(p));
        dir = find_dir(im, dir, p, (size_t)(e - p));
        if (dir == NONE)
            return NONE;
        p = e + 1;
    }
}

static bool read_image_file(const image *im, uint32_t meta, uint8_t *out, uint64_t size)
{
    uint64_t at = rd64(im->fm + meta + 8);
    uint64_t done = 0;
    while (done < size) {
        uint64_t n = size - done < 0x10000 ? size - done : 0x10000;
        if (st_read(im->e, im->st, (int64_t)(im->hdr[9] + at + done), n) != 0)
            return false;
        memcpy(out + done, buf_ptr(im->e), n);
        done += n;
    }
    return true;
}

static bool same_as_host(const image *im, const char *root, const char *rel)
{
    char path[1024];
    struct stat hs;
    uint32_t meta = lookup_file(im, rel);
    uint8_t *want, *got;
    bool ok;
    int fd;
    snprintf(path, sizeof path, "%s/%s", root, rel);
    if (meta == NONE || stat(path, &hs) != 0 || rd64(im->fm + meta + 0x10) != (uint64_t)hs.st_size)
        return false;
    want = malloc((size_t)hs.st_size + 1);
    got = malloc((size_t)hs.st_size + 1);
    fd = open(path, O_RDONLY);
    ok = fd >= 0 && want && got && read(fd, want, (size_t)hs.st_size) == hs.st_size &&
         read_image_file(im, meta, got, (uint64_t)hs.st_size) && memcmp(want, got, (size_t)hs.st_size) == 0;
    if (fd >= 0)
        close(fd);
    free(want);
    free(got);
    return ok;
}

typedef struct walk {
    const image *im;
    const char *root;
    uint32_t dirs, files, bad;
} walk;

static void walk_dir(walk *w, uint32_t dir, const char *rel)
{
    uint32_t f = rd32(w->im->dm + dir + 0x0C);
    uint32_t d = rd32(w->im->dm + dir + 0x08);
    w->dirs++;
    while (f != NONE) {
        char path[1024];
        const uint8_t *rec = w->im->fm + f;
        snprintf(path, sizeof path, "%s%.*s", rel, (int)rd32(rec + 0x1C), (const char *)rec + 0x20);
        w->files++;
        if (!same_as_host(w->im, w->root, path))
            w->bad++;
        f = rd32(rec + 4);
    }
    while (d != NONE) {
        char path[1024];
        const uint8_t *rec = w->im->dm + d;
        snprintf(path, sizeof path, "%s%.*s/", rel, (int)rd32(rec + 0x14), (const char *)rec + 0x18);
        walk_dir(w, d, path);
        d = rd32(rec + 4);
    }
}

TEST(romfs_current_process_image)
{
    env e = boot();
    tc_obj st;
    image im;
    walk w;
    char root[512];
    uint8_t *got;
    make_root(root, sizeof root);
    make_tree(root);
    rl_hos_fs_set_romfs(root);
    CHECK_EQ(open_cmd(&e, 200, NULL, 0, &st), 0);
    CHECK(image_open(&im, &e, st));
    CHECK_EQ(im.hdr[0], 0x50);
    CHECK_EQ(im.hdr[9] % 0x200, 0);
    CHECK(im.size > im.hdr[9] + BIG_SIZE);
    CHECK_EQ(im.hdr[1], 0x50);
    CHECK_EQ(im.hdr[3], im.hdr[1] + im.hdr[2]);
    CHECK_EQ(im.hdr[5], im.hdr[3] + im.hdr[4]);
    CHECK_EQ(im.hdr[7], im.hdr[5] + im.hdr[6]);
    CHECK(im.hdr[9] >= im.hdr[7] + im.hdr[8]);

    CHECK(same_as_host(&im, root, "a.txt"));
    CHECK(same_as_host(&im, root, "empty.bin"));
    CHECK(same_as_host(&im, root, "big.bin"));
    CHECK(same_as_host(&im, root, "Zeta"));
    CHECK(same_as_host(&im, root, "sub/deep/x.txt"));
    CHECK(same_as_host(&im, root, "sub/n00"));
    CHECK(same_as_host(&im, root, "sub/n39"));
    CHECK_EQ(lookup_file(&im, "missing.txt"), NONE);
    CHECK_EQ(lookup_file(&im, "sub/missing"), NONE);
    CHECK_EQ(lookup_file(&im, "nodir/a.txt"), NONE);
    CHECK_EQ(find_dir(&im, 0, "emptydir", 8) != NONE, 1);

    memset(&w, 0, sizeof w);
    w.im = &im;
    w.root = root;
    walk_dir(&w, 0, "");
    CHECK_EQ(w.dirs, 4);
    CHECK_EQ(w.files, 4 + 1 + 40);
    CHECK_EQ(w.bad, 0);

    got = malloc(BIG_SIZE);
    CHECK_EQ(st_read(&e, st, (int64_t)im.hdr[9], 0x100000), 0);
    CHECK_EQ(st_read(&e, st, (int64_t)im.size - 4, 4), 0);
    CHECK(read_image_file(&im, lookup_file(&im, "big.bin"), got, BIG_SIZE));
    {
        uint8_t *want = malloc(BIG_SIZE);
        fill(want, BIG_SIZE, 3);
        CHECK(memcmp(got, want, BIG_SIZE) == 0);
        free(want);
    }
    free(got);
    image_close(&im);
    tc_close(e.c, st.handle);
    tree_remove(root);
}

TEST(romfs_storage_bounds_and_writes)
{
    env e = boot();
    tc_obj st;
    char root[512];
    uint64_t size;
    make_root(root, sizeof root);
    make_tree(root);
    rl_hos_fs_set_romfs(root);
    CHECK_EQ(open_cmd(&e, 200, NULL, 0, &st), 0);
    {
        tc_res r = tc_send(e.c, st, tc_new(4));
        CHECK_EQ(rc_of(r), 0);
        size = tc_u64(&r, 0);
    }
    CHECK_EQ(st_read(&e, st, (int64_t)size - 16, 16), 0);
    CHECK_EQ(st_read(&e, st, (int64_t)size - 16, 17), FS_OUT_OF_RANGE);
    CHECK_EQ(st_read(&e, st, (int64_t)size, 1), FS_OUT_OF_RANGE);
    CHECK_EQ(st_read(&e, st, (int64_t)size, 0), 0);
    CHECK_EQ(st_read(&e, st, -1, 4), FS_INVALID_OFFSET);
    {
        tc_req q = tc_new(0);
        tc_put64(&q, 0);
        tc_put64(&q, 64);
        q.nb = 1;
        q.b_addr[0] = e.heap + BUF_OFF;
        q.b_size[0] = 32;
        CHECK_EQ(rc_of(tc_send(e.c, st, q)), FS_INVALID_SIZE);
    }
    {
        tc_req q = tc_new(1);
        tc_put64(&q, 0);
        tc_put64(&q, 4);
        q.na = 1;
        q.a_addr[0] = e.heap + BUF_OFF;
        q.a_size[0] = 4;
        CHECK_EQ(rc_of(tc_send(e.c, st, q)), FS_WRITE_NOT_PERMITTED);
    }
    {
        tc_req q = tc_new(3);
        tc_put64(&q, 0);
        CHECK_EQ(rc_of(tc_send(e.c, st, q)), FS_WRITE_NOT_PERMITTED);
    }
    CHECK_EQ(tc_cmd(e.c, st, 2), 0);
    tc_close(e.c, st.handle);
    tree_remove(root);
}

TEST(romfs_program_id_and_data_id)
{
    env e = boot();
    tc_obj st, a, b;
    image im, ia;
    char root[512], dlc[512], dir0[640], dir1[640];
    const uint64_t id0 = 0x0100000000001001ull, id1 = 0x0100000000001002ull;
    uint64_t pid;
    make_root(root, sizeof root);
    make_tree(root);
    make_root(dlc, sizeof dlc);
    snprintf(dir0, sizeof dir0, "%s/%016llx", dlc, (unsigned long long)id0);
    snprintf(dir1, sizeof dir1, "%s/%016llx", dlc, (unsigned long long)id1);
    mkdir(dir0, 0777);
    mkdir(dir1, 0777);
    strcat(dir0, "/0");
    strcat(dir1, "/0");
    mkdir(dir0, 0777);
    mkdir(dir1, 0777);
    strcat(dir0, "/romfs");
    strcat(dir1, "/romfs");
    mkdir(dir0, 0777);
    mkdir(dir1, 0777);
    write_file(dir0, "pack.dat", "first add-on", 12);
    write_file(dir1, "pack.dat", "second add-on content", 21);
    rl_hos_fs_set_romfs(root);
    rl_hos_fs_set_addons(dlc);

    pid = hos.cfg.program_id;
    CHECK_EQ(open_cmd(&e, 201, &pid, 8, &st), 0);
    CHECK(image_open(&im, &e, st));
    CHECK(same_as_host(&im, root, "a.txt"));
    CHECK_EQ(lookup_file(&im, "pack.dat"), NONE);

    CHECK_EQ(open_data_id(&e, id0, &a), 0);
    CHECK_EQ(open_data_id(&e, id1, &b), 0);
    CHECK(image_open(&ia, &e, a));
    CHECK(lookup_file(&ia, "pack.dat") != NONE);
    {
        uint8_t got[32];
        uint32_t meta = lookup_file(&ia, "pack.dat");
        CHECK(read_image_file(&ia, meta, got, 12));
        CHECK(memcmp(got, "first add-on", 12) == 0);
    }
    {
        image ib;
        uint8_t got[32];
        uint32_t meta;
        CHECK(image_open(&ib, &e, b));
        meta = lookup_file(&ib, "pack.dat");
        CHECK_EQ(rd64(ib.fm + meta + 0x10), 21);
        CHECK(read_image_file(&ib, meta, got, 21));
        CHECK(memcmp(got, "second add-on content", 21) == 0);
        image_close(&ib);
    }
    CHECK_EQ(open_cmd(&e, 201, &id1, 8, &a), 0);
    CHECK_EQ(open_data_id(&e, 0x0100000000009999ull, &a), FS_TARGET_NOT_FOUND);
    {
        uint64_t other = 0x0100000000007777ull;
        CHECK_EQ(open_cmd(&e, 201, &other, 8, &a), FS_TARGET_NOT_FOUND);
    }
    image_close(&im);
    image_close(&ia);
    tree_remove(root);
    tree_remove(dlc);
}

TEST(romfs_absent)
{
    env e = boot();
    tc_obj st;
    char root[512];
    uint64_t id = 0x0100000000001001ull;
    CHECK_EQ(open_cmd(&e, 200, NULL, 0, &st), FS_TARGET_NOT_FOUND);
    CHECK_EQ(open_cmd(&e, 203, NULL, 0, &st), FS_TARGET_NOT_FOUND);
    CHECK_EQ(open_data_id(&e, id, &st), FS_TARGET_NOT_FOUND);
    CHECK_EQ(open_cmd(&e, 201, &id, 8, &st), FS_TARGET_NOT_FOUND);
    rl_hos_fs_set_romfs("/nonexistent-relift-romfs-dir");
    CHECK_EQ(open_cmd(&e, 200, NULL, 0, &st), FS_TARGET_NOT_FOUND);
    make_root(root, sizeof root);
    rl_hos_fs_set_romfs(root);
    CHECK_EQ(open_cmd(&e, 200, NULL, 0, &st), 0);
    {
        image im;
        CHECK(image_open(&im, &e, st));
        CHECK_EQ(lookup_file(&im, "anything"), NONE);
        CHECK_EQ(rd32(im.dm + 8), NONE);
        CHECK_EQ(rd32(im.dm + 12), NONE);
        image_close(&im);
    }
    tree_remove(root);
}

TEST(romfs_data_file_system_sends_the_sdk_to_the_storage)
{
    env e = boot();
    tc_obj st;
    char root[512];
    make_root(root, sizeof root);
    make_tree(root);
    rl_hos_fs_set_romfs(root);
    CHECK_EQ(open_cmd(&e, 2, NULL, 0, &st), FS_TARGET_NOT_FOUND);
    CHECK_EQ(open_cmd(&e, 200, NULL, 0, &st), 0);
    tree_remove(root);
}

typedef struct warns {
    int n;
    char path[4][128];
    char winner[4][64];
    char loser[4][64];
} warns;

static void on_conflict(void *user, const char *path, const char *winner, const char *loser)
{
    warns *w = user;
    if (w->n < 4) {
        snprintf(w->path[w->n], sizeof w->path[0], "%s", path);
        snprintf(w->winner[w->n], sizeof w->winner[0], "%s", winner);
        snprintf(w->loser[w->n], sizeof w->loser[0], "%s", loser);
    }
    w->n++;
}

static void layer_tree(const char *dir, const char *const *files)
{
    for (; *files; files += 2) {
        char path[1024], *slash;
        snprintf(path, sizeof path, "%s/%s", dir, files[0]);
        slash = strrchr(path, '/');
        for (char *p = path + strlen(dir) + 1; p < slash; p++)
            if (*p == '/') {
                *p = 0;
                mkdir(path, 0777);
                *p = '/';
            }
        *slash = 0;
        mkdir(path, 0777);
        write_file(dir, files[0], files[1], strlen(files[1]));
    }
}

static bool image_has(const image *im, const char *rel, const char *want)
{
    uint32_t meta = lookup_file(im, rel);
    uint64_t n = strlen(want);
    uint8_t got[256];
    return meta != NONE && rd64(im->fm + meta + 0x10) == n && read_image_file(im, meta, got, n) &&
           memcmp(got, want, n) == 0;
}

TEST(romfs_layers_overlay_in_order)
{
    env e = boot();
    tc_obj st;
    image im;
    warns w;
    char base[512], m1[512], m2[512];
    const char *const bf[] = { "a.txt", "base a", "keep.txt", "base keep", "d/x", "base x", "d/y", "base y", NULL };
    const char *const f1[] = { "a.txt", "mod1 a", "d/x", "mod1 x", "new/n", "mod1 n", NULL };
    const char *const f2[] = { "d/x", "mod2 x", "new/n", "mod2 n", "new/o", "mod2 o", NULL };
    rl_romfs_layer layers[3];
    memset(&w, 0, sizeof w);
    make_root(base, sizeof base);
    make_root(m1, sizeof m1);
    make_root(m2, sizeof m2);
    layer_tree(base, bf);
    layer_tree(m1, f1);
    layer_tree(m2, f2);
    layers[0] = (rl_romfs_layer) { "base", base, true };
    layers[1] = (rl_romfs_layer) { "mod1", m1, false };
    layers[2] = (rl_romfs_layer) { "mod2", m2, false };
    rl_hos_fs_set_romfs_layers(layers, 3, on_conflict, &w);
    CHECK_EQ(open_cmd(&e, 200, NULL, 0, &st), 0);
    CHECK(image_open(&im, &e, st));
    CHECK(image_has(&im, "a.txt", "mod1 a"));
    CHECK(image_has(&im, "keep.txt", "base keep"));
    CHECK(image_has(&im, "d/x", "mod2 x"));
    CHECK(image_has(&im, "d/y", "base y"));
    CHECK(image_has(&im, "new/n", "mod2 n"));
    CHECK(image_has(&im, "new/o", "mod2 o"));
    CHECK_EQ(w.n, 2);
    CHECK_EQ(strcmp(w.path[0], "/d/x"), 0);
    CHECK_EQ(strcmp(w.winner[0], "mod2"), 0);
    CHECK_EQ(strcmp(w.loser[0], "mod1"), 0);
    CHECK_EQ(strcmp(w.path[1], "/new/n"), 0);
    image_close(&im);
    tc_close(e.c, st.handle);
    rl_hos_fs_set_romfs(NULL);
    tree_remove(base);
    tree_remove(m1);
    tree_remove(m2);
}

static void mkdirs(const char *root, const char *rel)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", root, rel);
    for (char *p = path + strlen(root) + 1; *p; p++)
        if (*p == '/') {
            *p = 0;
            mkdir(path, 0777);
            *p = '/';
        }
    mkdir(path, 0777);
}

static void put_le(uint8_t *p, uint64_t v, int n)
{
    for (int i = 0; i < n; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static size_t splice_bytes(uint8_t *out, const char *own, const uint64_t (*pieces)[3], int n)
{
    size_t table = 24 + 24u * (size_t)n, at = table, own_at = 0;
    uint64_t total = 0;
    memcpy(out, "RLSPLICE", 8);
    put_le(out + 8, 1, 4);
    put_le(out + 12, (uint64_t)n, 4);
    for (int i = 0; i < n; i++) {
        uint8_t *r = out + 24 + 24u * (size_t)i;
        put_le(r, pieces[i][0], 4);
        put_le(r + 4, 0, 4);
        put_le(r + 8, pieces[i][0] ? own_at : pieces[i][1], 8);
        put_le(r + 16, pieces[i][2], 8);
        if (pieces[i][0]) {
            memcpy(out + at, own + own_at, pieces[i][2]);
            at += pieces[i][2];
            own_at += pieces[i][2];
        }
        total += pieces[i][2];
    }
    put_le(out + 16, total, 8);
    return at;
}

TEST(romfs_splice_file_rejects_ranges_outside_the_underlying_file)
{
    char base[512], mod[512];
    const char *const files[] = { "data", "abcd", NULL };
    const uint64_t pieces[][3] = { { 0, 2, 3 } };
    uint8_t sp[64];
    size_t n = splice_bytes(sp, "", pieces, 1);
    make_root(base, sizeof base);
    make_root(mod, sizeof mod);
    layer_tree(base, files);
    rl_romfs_layer layers[] = { { "base", base, true }, { "mod", mod, false } };
    write_file(mod, "data.rlsplice", sp, n);
    CHECK(rl_romfs_image_open_layers(layers, 2, NULL, NULL) == NULL);
    put_le(sp + 32, 1, 8);
    put_le(sp + 16, 4, 8);
    write_file(mod, "data.rlsplice", sp, n);
    CHECK(rl_romfs_image_open_layers(layers, 2, NULL, NULL) == NULL);
    put_le(sp + 16, 3, 8);
    write_file(mod, "data.rlsplice", sp, n - 1);
    CHECK(rl_romfs_image_open_layers(layers, 2, NULL, NULL) == NULL);
    tree_remove(base);
    tree_remove(mod);
}

TEST(romfs_competing_splices_read_the_winner_against_the_plain_file)
{
    env e = boot();
    tc_obj st;
    image im;
    warns w = { 0 };
    char base[512], low[512], high[512];
    const char *const files[] = { "data", "abcd", NULL };
    const uint64_t lower[][3] = { { 1, 0, 1 }, { 0, 0, 4 } };
    const uint64_t upper[][3] = { { 0, 0, 2 }, { 1, 0, 1 }, { 0, 3, 1 } };
    uint8_t sp[128];
    make_root(base, sizeof base);
    make_root(low, sizeof low);
    make_root(high, sizeof high);
    layer_tree(base, files);
    size_t n = splice_bytes(sp, "X", lower, 2);
    write_file(low, "data.rlsplice", sp, n);
    n = splice_bytes(sp, "Y", upper, 3);
    write_file(high, "data.rlsplice", sp, n);
    rl_romfs_layer layers[] = { { "base", base, true }, { "low", low, false }, { "high", high, false } };
    rl_hos_fs_set_romfs_layers(layers, 3, on_conflict, &w);
    CHECK_EQ(open_cmd(&e, 200, NULL, 0, &st), 0);
    CHECK(image_open(&im, &e, st));
    CHECK(image_has(&im, "data", "abYd"));
    CHECK_EQ(w.n, 1);
    CHECK_EQ(strcmp(w.winner[0], "high"), 0);
    CHECK_EQ(strcmp(w.loser[0], "low"), 0);
    image_close(&im);
    tc_close(e.c, st.handle);
    rl_hos_fs_set_romfs(NULL);
    tree_remove(base);
    tree_remove(low);
    tree_remove(high);
}

TEST(romfs_splice_file_reads_as_pieces_of_the_file_below_and_own_bytes)
{
    env e = boot();
    tc_obj st;
    image im;
    char base[512], mod[512];
    const char *const bf[] = { "p/big.bin", "0123456789ABCDEF", "p/other", "o", NULL };
    const uint64_t pieces[][3] = { { 0, 0, 4 }, { 1, 0, 2 }, { 0, 8, 4 }, { 1, 0, 3 }, { 0, 14, 2 } };
    uint8_t sp[512];
    size_t n;
    rl_romfs_layer layers[2];
    make_root(base, sizeof base);
    make_root(mod, sizeof mod);
    layer_tree(base, bf);
    mkdirs(mod, "p");
    n = splice_bytes(sp, "XYzzz", pieces, 5);
    write_file(mod, "p/big.bin.rlsplice", sp, n);
    layers[0] = (rl_romfs_layer) { "base", base, true };
    layers[1] = (rl_romfs_layer) { "mod", mod, false };
    rl_hos_fs_set_romfs_layers(layers, 2, NULL, NULL);
    CHECK_EQ(open_cmd(&e, 200, NULL, 0, &st), 0);
    CHECK(image_open(&im, &e, st));
    CHECK(image_has(&im, "p/big.bin", "0123XY89ABzzzEF"));
    CHECK(image_has(&im, "p/other", "o"));
    CHECK_EQ(lookup_file(&im, "p/big.bin.rlsplice"), NONE);
    image_close(&im);
    tc_close(e.c, st.handle);
    rl_hos_fs_set_romfs(NULL);
    tree_remove(base);
    tree_remove(mod);
}


static void put(const char *root, const char *rel, const char *text)
{
    char dir[1024], *slash;
    snprintf(dir, sizeof dir, "%s", rel);
    slash = strrchr(dir, '/');
    if (slash) {
        *slash = 0;
        mkdirs(root, dir);
    }
    write_file(root, rel, text, strlen(text));
}

TEST(mods_both_layouts_overlay_and_read_through_fsp)
{
    env e = boot();
    tc_obj st;
    image im;
    char base[512], at[512], ry[512], tid[17], rel[128], list[2200];
    size_t n;
    make_root(base, sizeof base);
    make_root(at, sizeof at);
    make_root(ry, sizeof ry);
    snprintf(tid, sizeof tid, "%016llx", (unsigned long long)hos.cfg.program_id);
    put(base, "a.txt", "base a");
    put(base, "dir/b.txt", "base b");
    snprintf(rel, sizeof rel, "contents/%s/romfs/a.txt", tid);
    put(at, rel, "atmosphere a");
    snprintf(rel, sizeof rel, "contents/%s/romfs/dir/c.txt", tid);
    put(at, rel, "atmosphere c");
    snprintf(rel, sizeof rel, "contents/%s/exefs/main", tid);
    put(at, rel, "ignored");
    put(ry, "zeta/romfs/dir/b.txt", "ryujinx zeta b");
    put(ry, "alpha/romfs/a.txt", "ryujinx alpha a");
    put(ry, "empty/readme.txt", "no content");
    snprintf(list, sizeof list, "%s:%s", at, ry);
    n = rl_hos_mods_set(list, hos.cfg.program_id);
    CHECK_EQ(n, 3);
    CHECK_EQ(rl_hos_mods_info(0)->layout, RL_MOD_ATMOSPHERE);
    CHECK_EQ(strcmp(rl_hos_mods_info(0)->name, tid), 0);
    CHECK_EQ(rl_hos_mods_info(1)->layout, RL_MOD_RYUJINX);
    CHECK_EQ(strcmp(rl_hos_mods_info(1)->name, "alpha"), 0);
    CHECK_EQ(strcmp(rl_hos_mods_info(2)->name, "zeta"), 0);
    rl_hos_mods_apply_romfs(base);
    CHECK_EQ(open_cmd(&e, 200, NULL, 0, &st), 0);
    CHECK(image_open(&im, &e, st));
    CHECK(image_has(&im, "a.txt", "ryujinx alpha a"));
    CHECK(image_has(&im, "dir/b.txt", "ryujinx zeta b"));
    CHECK(image_has(&im, "dir/c.txt", "atmosphere c"));
    CHECK_EQ(lookup_file(&im, "main"), NONE);
    CHECK_EQ(rl_hos_mods_conflict_count(), 1);
    CHECK(strstr(rl_hos_mods_conflict(0), "/a.txt") != NULL);
    CHECK(strstr(rl_hos_mods_conflict(0), "alpha wins over") != NULL);
    {
        char json[1024];
        size_t need = rl_hos_mods_json(json, sizeof json);
        CHECK(need < sizeof json);
        CHECK(strncmp(json, "{\"active\":[{\"name\":", 19) == 0);
        CHECK(strstr(json, "\"conflicts\":[\"") != NULL);
        CHECK(strstr(json, "\"layout\":\"atmosphere\"") != NULL);
        CHECK(strstr(json, "\"layout\":\"ryujinx\"") != NULL);
        CHECK(strstr(json, "alpha wins over") != NULL);
    }
    image_close(&im);
    tc_close(e.c, st.handle);
    rl_hos_mods_clear();
    rl_hos_fs_set_romfs(NULL);
    tree_remove(base);
    tree_remove(at);
    tree_remove(ry);
}

/** @brief An overlay (relift/prompts.h) of one file: `path` in the game's file system served from `made`, no slots. */
static size_t one_file_overlay(uint8_t *out, const char *path, const char *made, uint32_t size)
{
    size_t n = 0;
    memcpy(out, "RLPROMPT", 8);
    n = 8;
    const uint32_t head[2] = { 5, 1 };
    memcpy(out + n, head, sizeof head);
    n += sizeof head;
    const char *strs[2] = { path, made };
    for (int i = 0; i < 2; i++) {
        uint16_t l = (uint16_t)strlen(strs[i]);
        memcpy(out + n, &l, 2);
        memcpy(out + n + 2, strs[i], l);
        n += 2u + l;
    }
    /* size low and high words, not seekable, no anchors, no samples, no slots */
    const uint32_t sz[2] = { size, 0 };
    memcpy(out + n, sz, sizeof sz);
    n += sizeof sz;
    out[n++] = 0; /* not seekable */
    out[n++] = 1; /* base file, not a packed member */
    const uint32_t tail[3] = { 0, 0, 0 };
    memcpy(out + n, tail, sizeof tail);
    return n + sizeof tail;
}

TEST(button_prompts_layer_in_front_of_the_base_with_no_data_mods)
{
    env e = boot();
    tc_obj st;
    image im;
    char base[512], made[512], user[512];
    make_root(base, sizeof base);
    make_root(made, sizeof made);
    make_root(user, sizeof user);
    put(base, "a.txt", "base a");
    put(base, "Font/icons.bin", "base font");
    put(made, "0.bin", "made font");
    uint8_t overlay[256];
    size_t len = one_file_overlay(overlay, "Font/icons.bin", "0.bin", 9);
    CHECK(rl_prompts_load(overlay, len, made));
    setenv("XDG_DATA_HOME", user, 1);
    setenv("RELIFT_ROMFS", base, 1);
    unsetenv("RELIFT_MODS");
    rl_hos_mods_clear();
    rl_hos_mods_install();
    CHECK_EQ(rl_hos_mods_count(), 0);
    CHECK_EQ(open_cmd(&e, 200, NULL, 0, &st), 0);
    CHECK(image_open(&im, &e, st));
    CHECK(image_has(&im, "a.txt", "base a"));
    CHECK(image_has(&im, "Font/icons.bin", "made font"));
    CHECK_EQ(rl_hos_mods_conflict_count(), 0);
    image_close(&im);
    tc_close(e.c, st.handle);
    CHECK(!rl_prompts_load("", 0, NULL));
    unsetenv("RELIFT_ROMFS");
    unsetenv("XDG_DATA_HOME");
    rl_hos_fs_set_romfs(NULL);
    tree_remove(base);
    tree_remove(made);
    tree_remove(user);
}

TEST(mods_folder_forms_and_wrong_title)
{
    char root[512], one[512], rel[128], tid[17];
    char absolute[sizeof root + sizeof "/contents/0100000000000999"];
    make_root(root, sizeof root);
    make_root(one, sizeof one);
    snprintf(tid, sizeof tid, "%016llx", (unsigned long long)hos.cfg.program_id);
    snprintf(rel, sizeof rel, "contents/%s/romfs/x", tid);
    put(root, rel, "x");
    put(root, "contents/0100000000000999/romfs/y", "y");
    CHECK_EQ(rl_hos_mods_set(root, hos.cfg.program_id), 1);
    CHECK_EQ(rl_hos_mods_info(0)->layout, RL_MOD_ATMOSPHERE);
    snprintf(absolute, sizeof absolute, "%s/contents", root);
    CHECK_EQ(rl_hos_mods_set(absolute, hos.cfg.program_id), 1);
    snprintf(absolute, sizeof absolute, "%s/contents/0100000000000999", root);
    CHECK_EQ(rl_hos_mods_set(absolute, hos.cfg.program_id), 0);
    CHECK_EQ(rl_hos_mods_set("/nonexistent-relift-mod", hos.cfg.program_id), 0);
    put(one, "romfs/z", "z");
    CHECK_EQ(rl_hos_mods_set(one, hos.cfg.program_id), 1);
    CHECK_EQ(rl_hos_mods_info(0)->layout, RL_MOD_RYUJINX);
    rl_hos_mods_clear();
    tree_remove(root);
    tree_remove(one);
}

static uint64_t keys_held;

static uint64_t held_keys(void *u)
{
    (void)u;
    return keys_held;
}

TEST(mods_set_paths_takes_paths_with_separators_and_keeps_order)
{
    char a[512], b[512];
    const char *paths[2];
    make_root(a, sizeof a);
    make_root(b, sizeof b);
    put(a, "romfs/x", "a");
    put(b, "romfs/x", "b");
    paths[0] = a;
    paths[1] = b;
    rl_hos_mods_set_paths(paths, 2, hos.cfg.program_id);
    CHECK_EQ(rl_hos_mods_count(), 2);
    CHECK(strcmp(rl_hos_mods_info(0)->path, a) == 0);
    CHECK(strcmp(rl_hos_mods_info(1)->path, b) == 0);
    rl_hos_mods_clear();
    tree_remove(a);
    tree_remove(b);
}

TEST(mods_install_uses_sibling_folder_only_without_an_override)
{
    T_WRITABLE_EXE_DIR();
    char dir[4096], mods[4112];
    env e = boot();
    (void)e;
    CHECK(rl_exe_dir(dir, sizeof dir));
    snprintf(mods, sizeof mods, "%s/mods", dir);
    /* Never write into or remove an existing folder. */
    if (mkdir(mods, 0700) != 0) {
        CHECK(0);
        return;
    }
    put(mods, "pack/romfs/x", "x");
    unsetenv("RELIFT_MODS");
    rl_hos_mods_install();
    size_t defaults = rl_hos_mods_count();
    rl_hos_mods_clear();
    setenv("RELIFT_MODS", "", 1);
    rl_hos_mods_install();
    size_t disabled = rl_hos_mods_count();
    unsetenv("RELIFT_MODS");
    rl_hos_mods_clear();
    tree_remove(mods);
    CHECK_EQ(defaults, 1);
    CHECK_EQ(disabled, 0);
}

TEST(mods_install_takes_the_launcher_flags_in_order)
{
    char a[512], b[512];
    char *argv[5] = { "x", "--relift-mods", a, "--relift-mods", b };
    env e = boot();
    (void)e;
    make_root(a, sizeof a);
    make_root(b, sizeof b);
    put(a, "romfs/x", "a");
    put(b, "romfs/x", "b");
    rl_settings_args(5, argv);
    rl_hos_mods_install();
    CHECK_EQ(rl_hos_mods_count(), 2);
    CHECK(strcmp(rl_hos_mods_info(1)->path, b) == 0);
    rl_hos_mods_clear();
    tree_remove(a);
    tree_remove(b);
}

TEST(mods_cheat_writes_ram_every_frame)
{
    env e = boot();
    char mod[512];
    uint32_t v;
    uint8_t *heap = t_mem() + e.heap;
    make_root(mod, sizeof mod);
    put(mod, "cheats/0123456789ABCDEF.txt",
        "[Always]\n04100000 00000040 DEADBEEF\n\n{Gated}\n80000001\n04100000 00000044 00000007\n20000000\n"
        "[Code]\n04000000 00000000 11111111\n");
    put(mod, "cheats/FFFFFFFFFFFFFFFF.txt", "[Other build]\n04100000 00000048 00000001\n");
    CHECK_EQ(rl_hos_mods_set(mod, hos.cfg.program_id), 1);
    rl_hos_mods_set_keys(held_keys, NULL);
    keys_held = 0;
    rl_hos_mods_attach(hos.lay.code_start, "0123456789abcdef0000000000000000");
    CHECK_EQ(rl_hos_mods_info(0)->cheats, 3);
    CHECK_EQ(hos.lay.heap_start, e.heap);
    rl_hos_mods_frame();
    memcpy(&v, heap + 0x40, 4);
    CHECK_EQ(v, 0xDEADBEEF);
    memcpy(&v, heap + 0x44, 4);
    CHECK_EQ(v, 0);
    memcpy(&v, heap + 0x48, 4);
    CHECK_EQ(v, 0);
    memset(heap + 0x40, 0, 8);
    keys_held = 1;
    rl_hos_mods_frame();
    memcpy(&v, heap + 0x40, 4);
    CHECK_EQ(v, 0xDEADBEEF);
    memcpy(&v, heap + 0x44, 4);
    CHECK_EQ(v, 7);
    rl_hos_mods_set_keys(NULL, NULL);
    memset(heap + 0x40, 0, 8);
    {
        rl_input_snapshot snap;
        memset(&snap, 0, sizeof snap);
        snap.pads[0].connected = true;
        rl_input_publish(&snap);
        rl_hos_mods_frame();
        memcpy(&v, heap + 0x44, 4);
        CHECK_EQ(v, 0);
        snap.pads[0].buttons = 1u << RL_BTN_EAST;
        rl_input_publish(&snap);
        rl_hos_mods_frame();
        memcpy(&v, heap + 0x44, 4);
        CHECK_EQ(v, 7);
        snap.pads[0].buttons = 0;
        rl_input_publish(&snap);
    }
    rl_hos_mods_clear();
    tree_remove(mod);
}

TEST(mods_cheat_start_state_description_and_switch)
{
    env e = boot();
    char mod[512], json[4096];
    uint32_t v;
    uint8_t *heap = t_mem() + e.heap;
    make_root(mod, sizeof mod);
    put(mod, "cheats/0123456789ABCDEF.txt",
        "[Health]\n# Hearts stay full.\n04100000 00000040 00000001\n"
        "[Speed]\n#!off\n# Run faster.\n04100000 00000044 00000002\n"
        "{Master}\n#!off\n04100000 00000048 00000003\n");
    CHECK_EQ(rl_hos_mods_set(mod, hos.cfg.program_id), 1);
    rl_hos_mods_set_keys(held_keys, NULL);
    rl_hos_mods_attach(hos.lay.code_start, "0123456789abcdef0000000000000000");
    CHECK_EQ(rl_hos_mods_cheat_count(0), 3);
    rl_hos_mods_frame();
    memcpy(&v, heap + 0x40, 4);
    CHECK_EQ(v, 1);
    memcpy(&v, heap + 0x44, 4);
    CHECK_EQ(v, 0);
    memcpy(&v, heap + 0x48, 4);
    CHECK_EQ(v, 3);
    rl_hos_mods_json(json, sizeof json);
    CHECK(strstr(json, "\"description\":\"Hearts stay full.\"") != NULL);
    CHECK(strstr(json, "\"name\":\"Speed\",\"description\":\"Run faster.\",\"enabled\":false") != NULL);
    CHECK(rl_hos_mods_cheat_set(0, 1, true));
    CHECK(rl_hos_mods_cheat_set(0, 0, false));
    CHECK(!rl_hos_mods_cheat_set(0, 2, false));
    CHECK(!rl_hos_mods_cheat_set(0, 3, true));
    memset(heap + 0x40, 0, 12);
    rl_hos_mods_frame();
    memcpy(&v, heap + 0x40, 4);
    CHECK_EQ(v, 0);
    memcpy(&v, heap + 0x44, 4);
    CHECK_EQ(v, 2);
    memcpy(&v, heap + 0x48, 4);
    CHECK_EQ(v, 3);
    setenv("RELIFT_CHEATS", "health, SPEED", 1);
    rl_hos_mods_attach(hos.lay.code_start, "0123456789abcdef0000000000000000");
    unsetenv("RELIFT_CHEATS");
    memset(heap + 0x40, 0, 12);
    rl_hos_mods_frame();
    memcpy(&v, heap + 0x40, 4);
    CHECK_EQ(v, 1);
    memcpy(&v, heap + 0x44, 4);
    CHECK_EQ(v, 2);
    rl_hos_mods_set_keys(NULL, NULL);
    rl_hos_mods_clear();
    tree_remove(mod);
}

/**
 * @brief SHA-256 of the image make_tree's tree makes. relift's Rust image
 * builder (guests/switch/formats/tests/romfs_image.rs) checks the same value
 * for the same tree, so both build the same bytes.
 */
#define TREE_IMAGE_SHA256 "aab39cbfc9b47d2af177964bdf0b8fd65ee678b118ee12e4404354277699829c"

static uint8_t *image_bytes(rl_romfs_image *img)
{
    uint64_t n = rl_romfs_image_size(img);
    uint8_t *b = malloc((size_t)n);
    if (b && rl_romfs_image_read(img, 0, b, n) != 0) {
        free(b);
        return NULL;
    }
    return b;
}

static void write_at(const char *path, const void *data, size_t n, bool append)
{
    FILE *f = fopen(path, append ? "ab" : "wb");
    if (!f || (n && fwrite(data, 1, n, f) != n)) {
        t_note("  cannot write %s\n", path);
        exit(2);
    }
    fclose(f);
}

static bool same_image(rl_romfs_image *a, rl_romfs_image *b)
{
    uint8_t *x, *y;
    bool ok;
    if (!a || !b || rl_romfs_image_size(a) != rl_romfs_image_size(b) ||
        rl_romfs_image_file_count(a) != rl_romfs_image_file_count(b))
        return false;
    x = image_bytes(a);
    y = image_bytes(b);
    ok = x && y && memcmp(x, y, (size_t)rl_romfs_image_size(a)) == 0;
    free(x);
    free(y);
    return ok;
}

static void put_u32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static void put_u64(uint8_t *p, uint64_t v)
{
    put_u32(p, (uint32_t)v);
    put_u32(p + 4, (uint32_t)(v >> 32));
}

/**
 * @brief Writes dir/data.bin (a 0x100 byte header, then every file's data
 * in reverse table order) and dir/romfs.map serving img from it. Returns the
 * map's path.
 */
static void make_map(const char *dir, const uint8_t *img, uint64_t size, char *map_path, size_t n)
{
    char data_path[1024];
    uint64_t data_off = rd64(img + 0x48), fm = rd64(img + 0x38), fsz = rd64(img + 0x40);
    uint64_t at = 0x100, nfiles = 0, k = 0;
    uint8_t head[0x100], *map, *pieces;
    size_t map_size;
    static const char src[] = "data.bin";
    snprintf(data_path, sizeof data_path, "%s/data.bin", dir);
    snprintf(map_path, n, "%s/romfs.map", dir);
    for (int i = 0; i < 0x100; i++)
        head[i] = (uint8_t)(i * 7 + 1);
    write_at(data_path, head, sizeof head, false);
    for (uint64_t r = 0; r < fsz; r += 0x20 + ((rd32(img + fm + r + 0x1C) + 3) & ~3u))
        if (rd64(img + fm + r + 0x10))
            nfiles++;
    map_size = 0x40 + 0x40 + 8 + (size_t)nfiles * 0x20 + (size_t)data_off;
    map = calloc(1, map_size);
    pieces = map + 0x88;
    memcpy(map, "RLRFMAP1", 8);
    put_u32(map + 8, 1);
    put_u64(map + 0x10, size);
    put_u64(map + 0x18, data_off);
    put_u64(map + 0x20, nfiles);
    put_u64(map + 0x28, 0x40);
    put_u64(map + 0x30, 0x88);
    put_u64(map + 0x38, 0x88 + nfiles * 0x20);
    put_u64(map + 0x48, 0);
    memcpy(map + 0x50, head, 32);
    put_u32(map + 0x70, (uint32_t)strlen(src));
    memcpy(map + 0x80, src, strlen(src));
    for (uint64_t r = 0; r < fsz; r += 0x20 + ((rd32(img + fm + r + 0x1C) + 3) & ~3u)) {
        uint64_t off = data_off + rd64(img + fm + r + 8), len = rd64(img + fm + r + 0x10);
        if (!len)
            continue;
        put_u64(pieces + k * 0x20, off);
        put_u64(pieces + k * 0x20 + 8, len);
        k++;
    }
    for (uint64_t i = 0; i < nfiles; i++) {
        uint8_t *p = pieces + (nfiles - 1 - i) * 0x20;
        put_u64(p + 0x18, at);
        write_at(data_path, img + rd64(p), (size_t)rd64(p + 8), true);
        at += rd64(p + 8);
    }
    put_u64(map + 0x40, at);
    {
        uint64_t prev = 0;
        for (uint64_t i = 0; i < nfiles; i++) {
            uint8_t *p = pieces + i * 0x20;
            if (rd64(p) < prev) {
                t_note("  pieces out of order\n");
                exit(2);
            }
            prev = rd64(p);
        }
    }
    memcpy(map + 0x88 + nfiles * 0x20, img, (size_t)data_off);
    write_at(map_path, map, map_size, false);
    free(map);
}

TEST(romfs_image_file_and_map_serve_the_tree_bytes)
{
    char root[512], out[512], path[1024], map[1024];
    rl_romfs_image *tree, *file, *packed, *mapped;
    uint8_t *bytes;
    uint64_t size;
    char hex[65];
    make_root(root, sizeof root);
    make_root(out, sizeof out);
    make_tree(root);
    tree = rl_romfs_image_open(root);
    CHECK(tree != NULL);
    size = rl_romfs_image_size(tree);
    bytes = image_bytes(tree);
    CHECK(bytes != NULL);
    rl_data_sha256(bytes, (size_t)size, hex);
    if (strcmp(hex, TREE_IMAGE_SHA256) != 0)
        t_note("  tree image sha256 %s\n", hex);
    CHECK_EQ(strcmp(hex, TREE_IMAGE_SHA256), 0);
    CHECK_EQ(rl_romfs_image_file_count(tree), 45);

    snprintf(path, sizeof path, "%s/romfs.img", out);
    write_at(path, bytes, (size_t)size, false);
    file = rl_romfs_image_open(path);
    CHECK(same_image(tree, file));

    snprintf(path, sizeof path, "%s/pack.bin", out);
    {
        uint8_t junk[0x1234];
        memset(junk, 0xA5, sizeof junk);
        write_at(path, junk, sizeof junk, false);
        write_at(path, bytes, (size_t)size, true);
        write_at(path, junk, 77, true);
    }
    packed = rl_romfs_image_open_file(path, 0x1234, size);
    CHECK(same_image(tree, packed));
    CHECK(rl_romfs_image_open_file(path, 0x1234, rl_romfs_image_size(packed) + 78) == NULL);
    CHECK_EQ(errno, EINVAL);
    CHECK(rl_romfs_image_open_file(path, 0, 0) == NULL);
    CHECK_EQ(errno, EINVAL);

    make_map(out, bytes, size, map, sizeof map);
    mapped = rl_romfs_image_open(map);
    CHECK(same_image(tree, mapped));
    {
        uint8_t b[16];
        CHECK_EQ(rl_romfs_image_read(mapped, size - 8, b, 16), RL_ROMFS_RANGE);
    }
    rl_romfs_image_close(mapped);
    snprintf(path, sizeof path, "%s/data.bin", out);
    {
        int fd = open(path, O_WRONLY);
        CHECK(fd >= 0);
        CHECK_EQ(pwrite(fd, "x", 1, 3), 1);
        close(fd);
    }
    CHECK(rl_romfs_image_open(map) == NULL);
    CHECK_EQ(errno, ESTALE);

    rl_romfs_image_close(tree);
    rl_romfs_image_close(file);
    rl_romfs_image_close(packed);
    free(bytes);
    tree_remove(root);
    tree_remove(out);
}

TEST(romfs_map_with_a_missing_source_is_named_and_unservable)
{
    char root[512], out[512], path[1024], map[1024];
    rl_romfs_image *tree;
    uint8_t *bytes;
    make_root(root, sizeof root);
    make_root(out, sizeof out);
    make_tree(root);
    tree = rl_romfs_image_open(root);
    CHECK(tree != NULL);
    bytes = image_bytes(tree);
    CHECK(bytes != NULL);
    make_map(out, bytes, rl_romfs_image_size(tree), map, sizeof map);
    snprintf(path, sizeof path, "%s/data.bin", out);

    rl_hos_fs_set_romfs(map);
    CHECK(!rl_hos_fs_romfs_unservable());
    rl_hos_fs_set_romfs(NULL);

    CHECK_EQ(unlink(path), 0);
    CHECK(rl_romfs_image_open(map) == NULL);
    CHECK_EQ(errno, ENOLINK);
    CHECK_EQ(strcmp(rl_romfs_image_missing_source(), path), 0);

    rl_hos_fs_set_romfs(map);
    CHECK(rl_hos_fs_romfs_unservable());
    rl_hos_fs_set_romfs(root);
    CHECK(!rl_hos_fs_romfs_unservable());
    rl_hos_fs_set_romfs(NULL);

    rl_romfs_image_close(tree);
    free(bytes);
    tree_remove(root);
    tree_remove(out);
}

TEST(romfs_mods_layer_over_an_image_as_over_its_tree)
{
    char base[512], out[512], mod[512], img_path[1024];
    const char *const mf[] = { "a.txt", "mod a", "sub/deep/new.txt", "mod new", "added/z", "mod z", NULL };
    rl_romfs_layer layers[2];
    rl_romfs_image *tree, *img;
    warns wt, wi;
    uint8_t *bytes;
    make_root(base, sizeof base);
    make_root(out, sizeof out);
    make_root(mod, sizeof mod);
    make_tree(base);
    layer_tree(mod, mf);
    tree = rl_romfs_image_open(base);
    bytes = image_bytes(tree);
    snprintf(img_path, sizeof img_path, "%s/romfs.img", out);
    write_at(img_path, bytes, (size_t)rl_romfs_image_size(tree), false);
    rl_romfs_image_close(tree);
    free(bytes);
    memset(&wt, 0, sizeof wt);
    memset(&wi, 0, sizeof wi);
    layers[0] = (rl_romfs_layer) { "base", base, true };
    layers[1] = (rl_romfs_layer) { "mod", mod, false };
    tree = rl_romfs_image_open_layers(layers, 2, on_conflict, &wt);
    layers[0].root = img_path;
    img = rl_romfs_image_open_layers(layers, 2, on_conflict, &wi);
    CHECK(img != NULL);
    CHECK(same_image(tree, img));
    CHECK_EQ(rl_romfs_image_file_count(img), 47);
    CHECK_EQ(wt.n, wi.n);
    rl_romfs_image_close(tree);
    rl_romfs_image_close(img);
    tree_remove(base);
    tree_remove(out);
    tree_remove(mod);
}

TEST(romfs_addon_from_an_image_file)
{
    env e = boot();
    tc_obj a;
    image ia;
    char src[512], dlc[512], dir[700], img_path[800];
    const uint64_t id = 0x0100000000001003ull;
    rl_romfs_image *tree;
    uint8_t *bytes;
    uint64_t ids[4];
    make_root(src, sizeof src);
    make_root(dlc, sizeof dlc);
    write_file(src, "pack.dat", "image add-on", 12);
    tree = rl_romfs_image_open(src);
    bytes = image_bytes(tree);
    snprintf(dir, sizeof dir, "%s/%016llx", dlc, (unsigned long long)id);
    mkdir(dir, 0777);
    strcat(dir, "/0");
    mkdir(dir, 0777);
    snprintf(img_path, sizeof img_path, "%s/romfs.img", dir);
    write_at(img_path, bytes, (size_t)rl_romfs_image_size(tree), false);
    rl_romfs_image_close(tree);
    free(bytes);
    rl_hos_fs_set_addons(dlc);
    CHECK_EQ(rl_hos_fs_addon_ids(ids, 4), 1);
    CHECK_EQ(ids[0], id);
    CHECK_EQ(open_data_id(&e, id, &a), 0);
    CHECK(image_open(&ia, &e, a));
    CHECK(image_has(&ia, "pack.dat", "image add-on"));
    image_close(&ia);
    rl_hos_fs_set_addons(NULL);
    tree_remove(src);
    tree_remove(dlc);
}

TEST(romfs_of_another_program_by_index_and_id)
{
    env e = boot();
    tc_obj st;
    image im;
    char root[512], programs[512], dir[700];
    const uint64_t other = (hos.cfg.program_id & ~0xfffull) + 2;
    uint64_t id = other;
    make_root(root, sizeof root);
    make_tree(root);
    make_root(programs, sizeof programs);
    snprintf(dir, sizeof dir, "%s/%016llx", programs, (unsigned long long)other);
    mkdir(dir, 0777);
    strcat(dir, "/romfs");
    mkdir(dir, 0777);
    write_file(dir, "data.bin", "the other program", 17);
    rl_hos_fs_set_romfs(root);
    rl_hos_fs_set_programs(programs);

    uint8_t index = 2;
    CHECK_EQ(open_cmd(&e, 205, &index, 1, &st), 0);
    CHECK(image_open(&im, &e, st));
    CHECK(image_has(&im, "data.bin", "the other program"));
    image_close(&im);
    CHECK_EQ(open_cmd(&e, 201, &id, 8, &st), 0);
    CHECK(image_open(&im, &e, st));
    CHECK(image_has(&im, "data.bin", "the other program"));
    image_close(&im);
    index = (uint8_t)(hos.cfg.program_id & 0xfff);
    CHECK_EQ(open_cmd(&e, 205, &index, 1, &st), 0);
    CHECK(image_open(&im, &e, st));
    CHECK(same_as_host(&im, root, "a.txt"));
    image_close(&im);
    index = 3;
    CHECK(open_cmd(&e, 205, &index, 1, &st) != 0);
    CHECK_EQ(e.c->pend.kind, RL_PEND_EXIT_PROCESS);

    rl_hos_fs_set_programs(NULL);
    tree_remove(root);
    tree_remove(programs);
}

static const char ZSTD_GOOD[] = "\x28\xb5\x2f\xfd stand-in texture data";
#define GOOD_LEN (sizeof ZSTD_GOOD - 1)

static void make_damaged_tree(const char *root)
{
    uint8_t zeros[4096] = { 0 };
    static const char whole[] = "\x28\xb5\x2f\xfd a texture that is fine";
    mkdirs(root, "Tex");
    write_file(root, "Tex/zeros.bntx.zs", zeros, sizeof zeros);
    write_file(root, "Tex/stray.bntx.zs", "junk that is not zstd at all.....", 33);
    write_file(root, "Tex/whole.bntx.zs", whole, sizeof whole - 1);
    write_file(root, "Tex/like.bntx.zs", ZSTD_GOOD, GOOD_LEN);
    write_file(root, "Tex/big.bntx.zs", zeros, 16);
    write_file(root, "Tex/huge.bntx.zs", ZSTD_GOOD, GOOD_LEN);
}

static void check_stand_ins(rl_romfs_image *img)
{
    CHECK_EQ(rl_romfs_image_stand_in(img, "Tex/whole.bntx.zs", "Tex/like.bntx.zs", RL_ROMFS_NOT_ZSTD),
             RL_ROMFS_STAND_IN_WHOLE);
    CHECK_EQ(rl_romfs_image_stand_in(img, "Tex/absent.bntx.zs", "Tex/like.bntx.zs", RL_ROMFS_NOT_ZSTD),
             RL_ROMFS_STAND_IN_NO_FILE);
    CHECK_EQ(rl_romfs_image_stand_in(img, "Tex/zeros.bntx.zs", "Tex/absent.bntx.zs", RL_ROMFS_NOT_ZSTD),
             RL_ROMFS_STAND_IN_NO_STAND_IN);
    CHECK_EQ(rl_romfs_image_stand_in(img, "Tex/zeros.bntx.zs", "Tex/stray.bntx.zs", RL_ROMFS_NOT_ZSTD),
             RL_ROMFS_STAND_IN_DAMAGED);
    CHECK_EQ(rl_romfs_image_stand_in(img, "Tex/stray.bntx.zs", "Tex/like.bntx.zs", RL_ROMFS_ZERO_START),
             RL_ROMFS_STAND_IN_WHOLE);
    CHECK_EQ(rl_romfs_image_stand_in(img, "Tex/zeros.bntx.zs", "Tex/like.bntx.zs", RL_ROMFS_NOT_ZSTD),
             RL_ROMFS_STAND_IN_USED);
    CHECK_EQ(rl_romfs_image_stand_in(img, "Tex/stray.bntx.zs", "Tex/like.bntx.zs", RL_ROMFS_NOT_ZSTD),
             RL_ROMFS_STAND_IN_USED);
    CHECK_EQ(rl_romfs_image_stand_in(img, "Tex/big.bntx.zs", "Tex/like.bntx.zs", RL_ROMFS_ZERO_START),
             RL_ROMFS_STAND_IN_USED);
    {
        uint64_t size = rl_romfs_image_size(img);
        uint8_t *all = malloc((size_t)size);
        unsigned copies = 0;
        CHECK(all && rl_romfs_image_read(img, 0, all, size) == 0);
        for (uint64_t i = 0; i + GOOD_LEN <= size; i++)
            copies += memcmp(all + i, ZSTD_GOOD, GOOD_LEN) == 0;
        CHECK_EQ(copies, 5);
        free(all);
    }
}

TEST(romfs_stand_ins_replace_damaged_files_in_trees_and_image_files)
{
    char root[512], out[512], path[1024];
    rl_romfs_image *tree, *file;
    uint8_t *bytes;
    make_root(root, sizeof root);
    make_root(out, sizeof out);
    make_damaged_tree(root);
    tree = rl_romfs_image_open(root);
    CHECK(tree != NULL);
    bytes = image_bytes(tree);
    snprintf(path, sizeof path, "%s/romfs.img", out);
    write_at(path, bytes, (size_t)rl_romfs_image_size(tree), false);
    file = rl_romfs_image_open(path);
    CHECK(file != NULL);
    check_stand_ins(tree);
    check_stand_ins(file);
    CHECK(same_image(tree, file));
    free(bytes);
    rl_romfs_image_close(tree);
    rl_romfs_image_close(file);
    tree_remove(root);
    tree_remove(out);
}

TEST(romfs_stand_ins_declared_by_mods_apply_when_the_image_opens)
{
    env e = boot();
    tc_obj st;
    image im;
    char root[512];
    make_root(root, sizeof root);
    make_damaged_tree(root);
    rl_romfs_stand_ins_reset();
    CHECK_EQ(rl_romfs_stand_in_add("Tex/zeros.bntx.zs", "Tex/like.bntx.zs", RL_ROMFS_NOT_ZSTD, -1), 0);
    CHECK_EQ(rl_romfs_stand_in_add("Tex/whole.bntx.zs", "Tex/like.bntx.zs", RL_ROMFS_NOT_ZSTD, -1), 0);
    CHECK_EQ(rl_romfs_stand_in_add("Tex/stray.bntx.zs", "Tex/like.bntx.zs", RL_ROMFS_ALWAYS, 5), 0);
    CHECK_EQ(rl_romfs_stand_in_count(), 3);
    rl_hos_fs_set_romfs(root);
    CHECK_EQ(open_cmd(&e, 200, NULL, 0, &st), 0);
    CHECK(image_open(&im, &e, st));
    CHECK(image_has(&im, "Tex/zeros.bntx.zs", ZSTD_GOOD));
    CHECK(image_has(&im, "Tex/whole.bntx.zs", "\x28\xb5\x2f\xfd a texture that is fine"));
    CHECK(!image_has(&im, "Tex/stray.bntx.zs", ZSTD_GOOD));
    image_close(&im);
    tc_close(e.c, st.handle);
    rl_romfs_stand_ins_reset();
    rl_hos_fs_set_romfs(NULL);
    tree_remove(root);
}

TEST(romfs_system_data_by_data_id_from_the_imported_archive_or_a_stop)
{
    env e = boot();
    tc_obj a;
    image ia;
    char sys[512], dir[700];
    const uint64_t id = 0x0100000000000823ull; /* NgWord2, the system name-filter archive */
    CHECK(rl_fs_is_system_data(id));
    CHECK(!rl_fs_is_system_data(0x0100000000001003ull));
    CHECK(!strcmp(rl_fs_system_data_name(id), "NgWord2"));
    make_root(sys, sizeof sys);
    snprintf(dir, sizeof dir, "%s/%016llx", sys, (unsigned long long)id);
    mkdir(dir, 0777);
    strcat(dir, "/romfs");
    mkdir(dir, 0777);
    write_file(dir, "words.txt", "synthetic", 9);
    rl_hos_fs_set_addons(NULL);
    rl_hos_fs_set_sysdata(sys);
    uint64_t in[2] = { 3, id }; /* NAND system storage */
    CHECK_EQ(open_cmd(&e, 202, in, 16, &a), 0);
    CHECK(image_open(&ia, &e, a));
    CHECK(image_has(&ia, "words.txt", "synthetic"));
    image_close(&ia);
    CHECK(e.c->pend.kind != RL_PEND_EXIT_PROCESS);
    /* missing: the run stops at the request, naming the archive */
    in[1] = 0x0100000000000806ull;
    CHECK(open_cmd(&e, 202, in, 16, &a) != 0);
    CHECK_EQ(e.c->pend.kind, RL_PEND_EXIT_PROCESS);
    rl_hos_fs_set_sysdata(NULL);
    tree_remove(sys);
}
