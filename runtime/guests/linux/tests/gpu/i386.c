#include "linux_priv.h"
#include "x86.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

extern const struct tg_lib tg_lib_egl, tg_lib_gl, tg_lib_vulkan;

enum { IMG = 0x08048000, VDSO = 0x0804c000, THUNKS = 0x0804d000, SLOTS = 4096 };
static const uint8_t image[2 * L_PAGE];
static const uint8_t image_id[32];
static const rl_linux_segment segments[] = {
    { IMG, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { IMG + L_PAGE, L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
};
static const rl_linux_module module = {
    .name = "gpu-test", .role = RL_LINUX_MAIN, .file = image, .file_size = sizeof image,
    .segments = segments, .segment_count = 2, .base = IMG, .span = sizeof image,
    .entry = IMG + 0x100, .phdr = IMG + 0x34, .phent = 32, .phnum = 2,
};
static const void *const libs[] = { &tg_lib_egl, &tg_lib_gl, &tg_lib_vulkan };
static const rl_linux_program program = {
    .name = "gpu-test", .exec_path = "/gpu-test", .modules = &module, .module_count = 1,
    .code_lo = IMG, .code_hi = THUNKS + 16 * SLOTS, .stack_size = 0x800000,
    .image_id = image_id, .vdso_base = VDSO, .thunk_base = THUNKS, .thunk_slots = SLOTS,
    .thunk_libs = libs, .thunk_lib_count = sizeof libs / sizeof libs[0],
};

static uint32_t invoke(rl_ctx *ctx, uint64_t slot, uint32_t arg)
{
    assert(slot);
    rl_fn fn = rl_dispatch_find(slot);
    assert(fn);
    rl_x86_regs regs;
    rl_x86_regs_get(ctx, &regs);
    uint32_t stack[] = { IMG + 0x100, arg };
    regs.esp -= 16;
    uint32_t expect_sp = regs.esp + 4;
    memcpy(rl_mem_base() + regs.esp, stack, sizeof stack);
    rl_x86_regs_set(ctx, &regs);
    uint64_t next = fn(ctx, rl_mem_base());
    rl_x86_regs_get(ctx, &regs);
    assert(next == stack[0] && regs.esp == expect_sp);
    return regs.eax;
}

int main(void)
{
    rl_x86_set_trampoline(1);
    rl_ctx *ctx = NULL;
    int started = lx_start(&program, 0, NULL, &ctx);
    assert(started == 0 && ctx);
    uint64_t egl = lx_thunk_lookup("libEGL.so.1", "eglGetError");
    uint64_t glx = lx_thunk_lookup("libGL.so.1", "glXGetProcAddress");
    uint64_t gl = lx_thunk_lookup("libGL.so.1", "glGetError");
    uint64_t vk = lx_thunk_lookup("libvulkan.so.1", "vkEnumerateInstanceVersion");
    assert(egl < glx && glx < vk);
    uint32_t name = IMG + L_PAGE;
    memcpy(rl_mem_base() + name, "glGetError", sizeof "glGetError");
    uint32_t egl_error = invoke(ctx, egl, 0);
    uint32_t gl_proc = invoke(ctx, glx, name);
    uint32_t version_at = name + 32;
    uint32_t vk_result = invoke(ctx, vk, version_at);
    uint32_t version;
    memcpy(&version, rl_mem_base() + version_at, sizeof version);
    assert(egl_error == 0x3000 && gl_proc == gl && gl_proc != 0);
    assert(vk_result == 0 && (version >> 22) == 1);
    puts("i386 GPU slots: EGL error, GLX guest proc address, Vulkan version");
    return 0;
}
