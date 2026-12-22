/**
 * @file test_nvn_pipe_log.c
 * @brief A rejected mesh compute pipeline leaves the diagnostic to serial replay.
 */
#include "nvn_pipe.h"
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "runner.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

TEST(nvn_pipe_mesh_subgroup_rejection_logs_only_on_owner)
{
    nvn_rctx *rc = nvn_vk_rctx_new();
    CHECK(rc);
    FILE *log = tmpfile();
    CHECK(log);
    fflush(stderr);
    int saved = dup(STDERR_FILENO);
    CHECK(saved >= 0);
    CHECK_EQ(dup2(fileno(log), STDERR_FILENO), STDERR_FILENO);

    VkShaderStageFlags rejected = g.subgroup_rejected;
    uint32_t width = g.subgroup.width;
    g.subgroup_rejected |= VK_SHADER_STAGE_COMPUTE_BIT;
    g.subgroup.width = 64;
    nvn_vk_rctx_use(rc);
    VkPipeline worker = nvn_pipe_mesh_compute(1, 0, NULL, NULL);
    nvn_vk_rctx_use(NULL);
    fflush(stderr);
    off_t worker_bytes = lseek(STDERR_FILENO, 0, SEEK_CUR);
    VkPipeline owner = nvn_pipe_mesh_compute(1, 0, NULL, NULL);
    g.subgroup.width = width;
    g.subgroup_rejected = rejected;
    fflush(stderr);
    CHECK_EQ(dup2(saved, STDERR_FILENO), STDERR_FILENO);
    close(saved);
    bool failed = nvn_vk_rctx_failed(rc, NULL);
    nvn_vk_rctx_free(rc);

    CHECK_EQ(fseek(log, worker_bytes, SEEK_SET), 0);
    char line[256] = { 0 };
    size_t n = fread(line, 1, sizeof line - 1, log);
    fclose(log);
    CHECK(!worker && !owner);
    CHECK(n && !strcmp(line, "[relift error nvn] required compute subgroup 64 exceeds the invocation budget\n"));
    CHECK_EQ(worker_bytes, 0);
    CHECK(failed);
}
