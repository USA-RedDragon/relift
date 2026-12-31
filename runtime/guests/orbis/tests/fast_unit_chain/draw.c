/** @file draw.c
 * @brief Move the checked buffer once, through the real raster operations. */
#include "../../fast_draw.c"
#include "chain.h"

const char *chain_consume(chain_receipt *receipt, const rl_fast_inputs *in,
                          const rl_fast_target *target, rl_fast_pixels *out)
{
    if (!receipt->geometry.buffer.buffer)
        return "chain consumed";
    const rl_fast_pair *pair = &receipt->pair;
    rl_fast_token token = receipt->token;
    rl_fast_geometry geometry = receipt->geometry;
    receipt->geometry = (rl_fast_geometry){ 0 };
    receipt->token = (rl_fast_token){ 0 };
    const rlvk_dev *v = geometry.device;
    fast_raster *j = calloc(1, sizeof *j);
    if (!j) {
        rl_vkdev_buf_free(v, &geometry.buffer);
        free(token.data);
        return "chain allocation";
    }
    j->geometry = geometry;
    rl_fast_words record = { token.data, token.words };
    const char *why = rl_orbis_fast_pair_record(pair, record);
    if (!why && (token.candidate != pair->candidate || token.variant != pair->variant ||
                 geometry.buffer.size != record.count * 4 || geometry.vertices != 3 || geometry.triangles != 1 ||
                 memcmp(record.data + 512, (uint32_t[]){ 0, 1, 2 }, 3 * sizeof(uint32_t))))
        why = "chain geometry";
    if (!why)
        why = rl_fast_check_command(record, 3, 1, 64);
    if (!why && (!target->authored_group || !target->authored_vectors || !target->seed ||
                 target->bytes != (size_t)pair->width * pair->height * 4))
        why = "chain seed";
    if (!why)
        why = rl_fast_unit_picture(pair, target, &j->picture);
    if (!why)
        why = support(j, pair);
    if (!why)
        why = attachment(j, target);
    if (!why)
        why = descriptors(j);
    if (!why)
        why = graphics(j, pair);
    if (!why)
        why = submit(j, in, &token);
    if (!why && rl_vkdev_result(v->checked_WaitForFences(v->device, 1, &j->fence, 1, UINT64_MAX))) {
        rl_vkdev_retire(&j->retired, release_raster);
        free(token.data);
        return "FAST draw fence";
    }
    if (!why)
        why = read_pixels(j, in, &token, out);
    free(token.data);
    release_raster(&j->retired);
    return why;
}
