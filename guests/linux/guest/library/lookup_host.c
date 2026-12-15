#include "alpha.h"
#include "beta.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int dispatch(void *user, const char *name, beta_frame *frame, uint64_t *result)
{
    assert(!strcmp(name, "dladdr@GLIBC_2.34"));
    if (frame->args[0] != 0xff0)
        return beta_frame_dladdr(frame, result);
    uint64_t info[] = {*(uint64_t *)user, 0, 0, 0};
    void *dst = frame->map(frame, frame->args[1], sizeof info, 1);
    assert(dst);
    memcpy(dst, info, sizeof info);
    *result = 1;
    return BETA_OK;
}

int main(void)
{
    alpha_config ac = {.size = sizeof ac, .version = ALPHA_ABI};
    uint64_t caller;
    beta_config bc = {.size = sizeof bc, .version = BETA_ABI, .dispatch = dispatch, .user = &caller};
    alpha_instance *a;
    beta_instance *b;
    uint64_t p, q, result;
    assert(!alpha_open(&ac, &a) && !beta_open(&bc, &b));
    assert(!alpha_guest_alloc(a, 32, &p) && !beta_guest_alloc(b, 32, &q));
    uint64_t *info = alpha_guest_ptr(a, p, 32);
    assert(!alpha_call_locate(a, 1, p, &result) && result);
    assert(!strcmp(alpha_guest_ptr(a, info[0], 11), "./alpha.so"));
    assert(info[1] == 0x10000 && info[2] && info[3]);
    assert(!strcmp(alpha_guest_ptr(a, info[2], 7), "locate"));
    uint64_t pc = info[3];
    assert(!alpha_call_locate(a, pc, p, &result) && result && info[3] == pc);
    assert(!beta_guest_alloc(b, 11, &caller));
    memcpy(beta_guest_ptr(b, caller, 11), alpha_guest_ptr(a, info[0], 11), 11);
    uint64_t *data = beta_guest_ptr(b, q, 32);
    assert(!beta_call_locate(b, 3, q, &result) && result && data[0] == caller);
    assert(!beta_call_locate(b, 2, q, &result) && result);
    assert(data[2] && data[3] && !strcmp(beta_guest_ptr(b, data[2], 8), "payload"));
    assert(!strcmp(beta_guest_ptr(b, data[0], 10), "./beta.so"));
    assert(!beta_call_locate(b, data[3] + 16, q, &result) && !result);
    assert(!alpha_call_locate(a, p, p, &result) && !result && info[3] == pc);
    assert(!alpha_call_locate(a, 0x10000, p, &result) && result && !info[2] && !info[3]);
    assert(alpha_call_locate(a, 1, 0, &result) == ALPHA_MEMORY);
    assert(!alpha_close(a) && !beta_close(b));
    puts("SysV: isolated code and data address lookup OK");
}
