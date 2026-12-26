#include "xbox_int.h"

#include <mbedtls/sha1.h>
#include <string.h>

enum { XB_SHA_CONTEXT_SIZE = 116, XB_SHA_DIGEST_SIZE = 20 };

_Static_assert(sizeof(mbedtls_sha1_context) <= XB_SHA_CONTEXT_SIZE, "mbedTLS SHA-1 context must fit the guest buffer");

static int sha_init(xb_call *k)
{
    const uint32_t addr = xb_arg(k, 0);
    if (!rl_xbox_is_ram(addr, XB_SHA_CONTEXT_SIZE))
        return xb_stop(k, "XcSHAInit requires a context in RAM");
    mbedtls_sha1_context ctx;
    mbedtls_sha1_init(&ctx);
    const int rc = mbedtls_sha1_starts(&ctx);
    if (!rc)
        memcpy(k->mem + addr, &ctx, sizeof ctx);
    mbedtls_sha1_free(&ctx);
    return rc ? xb_stop(k, "XcSHAInit failed (%d)", rc) : RL_OK;
}

static int sha_update(xb_call *k)
{
    const uint32_t addr = xb_arg(k, 0), input = xb_arg(k, 1), len = xb_arg(k, 2);
    if (!rl_xbox_is_ram(addr, XB_SHA_CONTEXT_SIZE))
        return xb_stop(k, "XcSHAUpdate requires a context in RAM");
    if (!len)
        return RL_OK;
    if (!rl_xbox_is_ram(input, len) &&
        !(input >= RL_XBOX_KERNEL && input - RL_XBOX_KERNEL < RL_XBOX_KERNEL_SIZE &&
          len <= RL_XBOX_KERNEL_SIZE - (input - RL_XBOX_KERNEL)))
        return xb_stop(k, "XcSHAUpdate input is not mapped guest memory");
    mbedtls_sha1_context ctx;
    memcpy(&ctx, k->mem + addr, sizeof ctx);
    const int rc = mbedtls_sha1_update(&ctx, k->mem + input, len);
    if (!rc)
        memcpy(k->mem + addr, &ctx, sizeof ctx);
    mbedtls_sha1_free(&ctx);
    return rc ? xb_stop(k, "XcSHAUpdate failed (%d)", rc) : RL_OK;
}

static int sha_final(xb_call *k)
{
    const uint32_t addr = xb_arg(k, 0), output = xb_arg(k, 1);
    if (!rl_xbox_is_ram(addr, XB_SHA_CONTEXT_SIZE) || !rl_xbox_is_ram(output, XB_SHA_DIGEST_SIZE))
        return xb_stop(k, "XcSHAFinal requires a context and digest buffer in RAM");
    mbedtls_sha1_context ctx;
    uint8_t digest[XB_SHA_DIGEST_SIZE];
    memcpy(&ctx, k->mem + addr, sizeof ctx);
    const int rc = mbedtls_sha1_finish(&ctx, digest);
    if (!rc)
        memcpy(k->mem + output, digest, sizeof digest);
    mbedtls_sha1_free(&ctx);
    return rc ? xb_stop(k, "XcSHAFinal failed (%d)", rc) : RL_OK;
}

const xb_impl_row xb_xc_impls[] = {
    {335, sha_init}, {336, sha_update}, {337, sha_final}, {0, NULL},
};
