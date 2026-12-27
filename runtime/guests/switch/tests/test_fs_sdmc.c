#include "tc.h"

#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static uint32_t create_sdmc_directory(rl_ctx *c, uint64_t heap, tc_obj fs, const char *path)
{
    size_t len = strlen(path) + 1;
    memcpy(t_mem() + heap, path, len);
    tc_req q = tc_new(2);
    q.na = 1;
    q.a_addr[0] = heap;
    q.a_size[0] = len;
    tc_res r = tc_send(c, fs, q);
    return r.svc_rc ? r.svc_rc : r.result;
}

TEST(fs_sdmc_follows_configured_directory_alias)
{
    T_SCOPED_DIR(scratch);
    CHECK(t_scoped_dir_make(&scratch, "rl-sw-sdmc-XXXXXX"));
    CHECK_EQ(mkdirat(scratch.fd, "target", 0700), 0);
    CHECK_EQ(mkdirat(scratch.fd, "other", 0700), 0);
    CHECK_EQ(symlinkat("target", scratch.fd, "alias"), 0);
    CHECK_EQ(symlinkat("../other", scratch.fd, "target/link"), 0);
    char alias[PATH_MAX + sizeof "/alias"];
    snprintf(alias, sizeof alias, "%s/alias", scratch.path);
    CHECK_EQ(setenv("RELIFT_SDMC", alias, 1), 0);
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    CHECK(heap != 0);
    tc_obj proxy = tc_open_service(c, heap, "fsp-srv");
    tc_obj fs;
    CHECK_EQ(tc_sub(c, proxy, tc_new(18), &fs), KR_SUCCESS);
    CHECK_EQ(unlinkat(scratch.fd, "alias", 0), 0);
    CHECK_EQ(symlinkat("other", scratch.fd, "alias"), 0);
    CHECK_EQ(create_sdmc_directory(c, heap, fs, "/created"), KR_SUCCESS);
    struct stat st;
    CHECK_EQ(fstatat(scratch.fd, "target/created", &st, AT_SYMLINK_NOFOLLOW), 0);
    CHECK(S_ISDIR(st.st_mode));
    CHECK_EQ(create_sdmc_directory(c, heap, fs, "/link/escaped"), RL_MAKE_RESULT(2, 1));
    CHECK(fstatat(scratch.fd, "other/escaped", &st, AT_SYMLINK_NOFOLLOW) != 0);
    CHECK(fstatat(scratch.fd, "other/created", &st, AT_SYMLINK_NOFOLLOW) != 0);
    tc_close(c, fs.handle);
    tc_close(c, proxy.handle);
}
