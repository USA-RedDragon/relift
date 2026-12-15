/**
 * @file test_nvn_streams.c
 * @brief The vertex input a draw sets up: every stream its pipeline reads, with gaps between them, and the attribute
 * that pads an odd attribute count (no host device
 * needed: only the pipeline key is read).
 */
#include "nvn/nvn_rec.h"
#include "nvn/nvn_pipe.h"
#include "tc.h"

#include <stdlib.h>
#include <string.h>

TEST(nvn_the_attribute_padding_an_odd_count_is_the_constant_default)
{
    uint32_t state = 0, constant = 0;
    CHECK_EQ(nvn_vertex_attrib_source(state, constant, 4), NVN_ATTRIB_UNKNOWN);
    nvn_vertex_attribs_bound(&state, &constant, 5);
    CHECK_EQ(nvn_vertex_attrib_source(state, constant, 4), NVN_ATTRIB_BOUND);
    CHECK_EQ(nvn_vertex_attrib_source(state, constant, 5), NVN_ATTRIB_CONSTANT);
    CHECK_EQ(nvn_vertex_attrib_source(state, constant, 6), NVN_ATTRIB_CONSTANT);
    state = constant = 0;
    nvn_vertex_attribs_bound(&state, &constant, 4);
    CHECK_EQ(nvn_vertex_attrib_source(state, constant, 4), NVN_ATTRIB_CONSTANT);
}

TEST(nvn_a_shorter_layout_disables_old_attributes)
{
    uint32_t state = 0, constant = 0;
    /* The old layout has a half pair at byte 28. A four-attribute layout
     * on a 24-byte stream must not read the next vertex as that pair. */
    nvn_vertex_attribs_bound(&state, &constant, 5);
    nvn_vertex_attribs_bound(&state, &constant, 4);
    CHECK_EQ(nvn_vertex_attrib_source(state, constant, 3), NVN_ATTRIB_BOUND);
    CHECK_EQ(nvn_vertex_attrib_source(state, constant, 4), NVN_ATTRIB_CONSTANT);
}

TEST(nvn_attributes_past_the_padding_are_disabled_too)
{
    uint32_t state = 0, constant = 0;
    nvn_vertex_attribs_bound(&state, &constant, 10);
    nvn_vertex_attribs_bound(&state, &constant, 5);
    CHECK_EQ(nvn_vertex_attrib_source(state, constant, 4), NVN_ATTRIB_BOUND);
    CHECK_EQ(nvn_vertex_attrib_source(state, constant, 5), NVN_ATTRIB_CONSTANT);
    CHECK_EQ(nvn_vertex_attrib_source(state, constant, 6), NVN_ATTRIB_CONSTANT);
    CHECK_EQ(nvn_vertex_attrib_source(state, constant, 9), NVN_ATTRIB_CONSTANT);
    CHECK_EQ(nvn_vertex_attrib_source(state, constant, 10), NVN_ATTRIB_CONSTANT);
    nvn_vertex_attribs_bound(&state, &constant, 6);
    CHECK_EQ(nvn_vertex_attrib_source(state, constant, 5), NVN_ATTRIB_BOUND);
}

TEST(nvn_a_draw_binds_vertex_streams_with_a_gap_between_them)
{
    nvn_pipe_key k = { 0 };
    k.bind[k.nbind++] = (VkVertexInputBindingDescription){ 0, 16, VK_VERTEX_INPUT_RATE_VERTEX };
    k.bind[k.nbind++] = (VkVertexInputBindingDescription){ 2, 8, VK_VERTEX_INPUT_RATE_VERTEX };
    k.bind[k.nbind++] = (VkVertexInputBindingDescription){ NVN_VERTEX_BUFFERS, 4, VK_VERTEX_INPUT_RATE_VERTEX };
    uint32_t s[NVN_VERTEX_BUFFERS];
    CHECK_EQ(nvn_draw_vertex_streams(&k, s), 2);
    CHECK_EQ(s[0], 0);
    CHECK_EQ(s[1], 2);
}

TEST(nvn_streams_past_a_bind_keep_what_an_earlier_bind_wrote)
{
    uint32_t state = 0;
    nvn_vertex_streams_bound(&state, 4);
    nvn_vertex_streams_bound(&state, 1);
    CHECK(nvn_vertex_stream_known(state, 0));
    CHECK(nvn_vertex_stream_known(state, 3));
    CHECK(!nvn_vertex_stream_known(state, 4));
    CHECK(!nvn_vertex_stream_known(state, 40));
    state = 0;
    nvn_vertex_streams_bound(&state, 1);
    CHECK(!nvn_vertex_stream_known(state, 3));
}

TEST(nvn_a_stream_whose_pool_is_gone_reads_zeros)
{
    CHECK_EQ(nvn_vertex_stream_bytes(0, false), NVN_STREAM_UNBOUND);
    CHECK_EQ(nvn_vertex_stream_bytes(0x900000000ull, true), NVN_STREAM_POOL);
    CHECK_EQ(nvn_vertex_stream_bytes(0x900000000ull, false), NVN_STREAM_ZEROS);
}

TEST(nvn_pipe_stats_names_the_fragment_programs_it_wants_by_key_prefix)
{
    unsetenv("RELIFT_PIPE_STATS");
    CHECK(!nvn_pipe_stats_on());
    CHECK(!nvn_pipe_stats_wants("ce0e9053aa"));
    setenv("RELIFT_PIPE_STATS", "1", 1);
    CHECK(nvn_pipe_stats_wants("ce0e9053aa"));
    setenv("RELIFT_PIPE_STATS", "ce0e9053,0f0330a8", 1);
    CHECK(nvn_pipe_stats_wants("ce0e9053aa"));
    CHECK(nvn_pipe_stats_wants("0f0330a8bb"));
    CHECK(!nvn_pipe_stats_wants("861aa3b1cc"));
    CHECK(!nvn_pipe_stats_wants(NULL));
    setenv("RELIFT_PIPE_STATS", "0", 1);
    CHECK(!nvn_pipe_stats_on());
    unsetenv("RELIFT_PIPE_STATS");
}

/**
 * The record a draw hands the recorder holds its pipeline key packed: for a key with two attributes, two bindings and
 * a few specialization constants, as many bytes as nvn_pipe_pack gives, a small part of the whole key.
 */
TEST(nvn_a_draw_hands_the_recorder_its_pipeline_key_packed)
{
    nvn_pipe_key *k = calloc(1, sizeof *k);
    uint8_t *pk = malloc(sizeof *k);
    CHECK(k && pk);
    k->mods[0] = (nvn_shader_id)7;
    k->mods[1] = (nvn_shader_id)9;
    k->nattr = 2;
    k->attr[0] = (VkVertexInputAttributeDescription){ 0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0 };
    k->attr[1] = (VkVertexInputAttributeDescription){ 1, 0, VK_FORMAT_R32G32_SFLOAT, 12 };
    k->nbind = 1;
    k->bind[0] = (VkVertexInputBindingDescription){ 0, 20, VK_VERTEX_INPUT_RATE_VERTEX };
    k->ncolor = 1;
    k->color[0] = VK_FORMAT_B8G8R8A8_UNORM;
    k->nspec[1] = 2;
    for (uint32_t i = 0; i < 2; i++) {
        k->spec_map[1][i] = (VkSpecializationMapEntry){ i, 4 * i, 4 };
        k->spec[1][i] = 40 + i;
    }
    uint32_t len = nvn_pipe_pack(k, pk);
    CHECK(len < sizeof *k / 4);
    CHECK_EQ(nvn_rec_pipe_key_bytes(k), len);
    free(pk);
    free(k);
}

TEST(nvn_a_packed_pipeline_key_unpacks_to_the_key_it_was_packed_from)
{
    nvn_pipe_key *k = calloc(1, sizeof *k), *back = malloc(sizeof *back);
    uint8_t *pk = malloc(sizeof *k);
    CHECK(k && back && pk);
    k->mods[0] = (nvn_shader_id)7;
    k->mods[1] = (nvn_shader_id)9;
    k->topology = 3;
    k->nattr = 2;
    k->attr[0] = (VkVertexInputAttributeDescription){ 0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0 };
    k->attr[1] = (VkVertexInputAttributeDescription){ 1, 1, VK_FORMAT_R8G8B8A8_UNORM, 12 };
    k->nbind = 2;
    k->bind[1] = (VkVertexInputBindingDescription){ 1, 16, VK_VERTEX_INPUT_RATE_INSTANCE };
    k->nint = 1;
    k->ints[0].stream = 2;
    k->ints[0].format = VK_FORMAT_R32_UINT;
    k->ncolor = 1;
    k->color[0] = VK_FORMAT_B8G8R8A8_UNORM;
    k->depth_test = 1;
    k->nspec[1] = 3;
    for (uint32_t i = 0; i < 3; i++) {
        k->spec_map[1][i] = (VkSpecializationMapEntry){ i, 4 * i, 4 };
        k->spec[1][i] = 100 + i;
    }
    k->nspec[5] = 1;
    k->spec_map[5][0] = (VkSpecializationMapEntry){ 9, 0, 4 };
    k->spec[5][0] = 0xdeadbeef;
    memset(back, 0xa5, sizeof *back);
    uint32_t len = nvn_pipe_pack(k, pk);
    CHECK(len < sizeof *k / 4);
    nvn_pipe_unpack(pk, back);
    CHECK(!memcmp(k, back, sizeof *k));
    k->spec[1][2] = 7;
    uint8_t *pk2 = malloc(sizeof *k);
    CHECK(pk2);
    CHECK_EQ(nvn_pipe_pack(k, pk2), len);
    CHECK(memcmp(pk, pk2, len) != 0);
    free(pk2);
    free(pk);
    free(back);
    free(k);
}
