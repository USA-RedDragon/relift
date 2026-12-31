/** @file pair.c
 * @brief Pair the real reader and ordinary PixelBinding from emit.rs. */
#include "fast_unit_pixel.h"
#include "runner.h"
#include <stdio.h>
#include <string.h>

typedef struct {
    rl_orbis_graphics pixel;
    rl_fast_words header, payload, reader;
    const uint32_t *key;
    uint32_t scratch, publication, config, inputs, flat;
} fixture;

#include "unitpixel.inc"

struct rl_fast_unit_event_token { unsigned ordinal; };
static const struct rl_fast_unit_event_token first = { 1 }, second = { 2 };

typedef struct {
    rl_fast_candidate candidate;
    rl_orbis_graphics row;
    rl_fast_ps_pin pin;
    rl_fast_unit_pixel_link link;
    rl_fast_unit_pixel_reads reads;
    rl_fast_pair_input draw;
    uint32_t original[128], header[48];
} sample;

static void prepare(sample *s, const fixture *f)
{
    uint32_t n = f->inputs;
    *s = (sample){
        .candidate = {
            .version = 1, .stage = 2, .wave_size = 64, .subgroup = 1, .idx_format = 1,
            .pos_format = 4, .out_config = f->config, .reader = f->reader,
            .publication_abi = n ? f->key[0] : 1, .publication_words = f->publication,
            .scratch_words = f->scratch,
        },
        .row = f->pixel,
        .pin = { &s->row, f->header, f->payload, { f->pixel.code, f->pixel.code_bytes / 4 } },
        .link = { .event = &first, .candidate = &s->candidate, .count = n },
        .reads = { .event = &first, .pin = &s->pin, .flat = f->flat },
        .draw = {
            .candidate = &s->candidate, .pixel = &s->row, .reader = f->reader,
            .fragment = { f->pixel.spv, f->pixel.spv_bytes / 4 }, .pins = &s->pin, .pin_count = 1,
            .header = { s->header, f->header.count }, .original = { s->original, f->payload.count },
            .version = RL_FAST_PAIR_VERSION, .complete = 1, .profile = RL_FAST_PS_CATALOG, .pixel_count = 1,
            .rsrc1 = 0xc0000, .input_addr = n ? 2u : 0u, .input_ena = n ? 2u : 0u,
            .input_count = n, .input_written = (1u << n) - 1, .topology = RL_ORBIS_PRIM_TRIANGLES,
            .samples = 1, .sample_mask = 1, .colors = 1, .color_format = 9, .target_mask = 15,
            .shader_mask = 15, .unorm8 = 1, .width = 16, .height = 16, .max_outputs = 4 + 4 * n,
            .max_inputs = 4 * n, .private_abi = 1, .fragment_atomics = 1, .int64 = 1,
            .raster = { .viewport_enabled = true, .w0_format = true, .dx_clip = true, .width = 16,
                        .height = 16, .max_depth = 1, .right = 16, .bottom = 16 },
        },
    };
    CHECK(f->header.count == sizeof s->header / 4 && f->payload.count <= sizeof s->original / 4);
    memcpy(s->header, f->header.data, sizeof s->header);
    memcpy(s->original, f->payload.data, f->payload.count * 4);
    memcpy(s->candidate.link_key, f->key, sizeof s->candidate.link_key);
    memcpy(s->candidate.link_extension, f->key + 9, sizeof s->candidate.link_extension);
    for (unsigned i = 0; i < n; ++i) {
        s->draw.controls[i] = s->link.controls[i] = i | (((f->flat >> i) & 1) << 10);
        s->reads.channels[i / 8] |= 1u << (4 * (i % 8) + i % 4);
    }
}

static bool result(const sample *s, const struct rl_fast_unit_event_token *event, const char *expected)
{
    const char *why = rl_fast_unit_pixel(s->link, s->reads, event, s->draw);
    if ((!why && !expected) || (why && expected && !strcmp(why, expected)))
        return true;
    fprintf(stderr, "UNITPIXEL expected=%s got=%s\n", expected ? expected : "match", why ? why : "match");
    return false;
}

TEST(orbis_fast_unit_pixel_identity)
{
    sample s;
    prepare(&s, &plain);
    CHECK(result(&s, &first, NULL));
    CHECK(result(&s, NULL, "unit pixel event"));
    s.reads.event = &second;
    CHECK(result(&s, &first, "unit pixel event"));
    CHECK(result(&s, &second, "unit pixel event"));
    s.reads.event = &first;
    CHECK(result(&s, &second, "unit pixel event"));
    s.link.event = s.reads.event = NULL;
    CHECK(result(&s, NULL, "unit pixel event"));
}

#define MISS(f, change, reason) do { prepare(&s, &(f)); change; CHECK(result(&s, &first, reason)); } while (0)

TEST(orbis_fast_unit_pixel_inputs)
{
    sample s;
    prepare(&s, &flat);
    CHECK(result(&s, &first, NULL));
    prepare(&s, &smooth);
    CHECK(result(&s, &first, NULL));
    MISS(flat, s.draw.controls[0] |= 32, "DEFAULT_VAL");
    MISS(smooth, s.draw.controls[0] = 256, "DEFAULT_VAL");
    MISS(smooth, s.draw.controls[0] = 1u << 19, "input mode");
    MISS(smooth, s.draw.controls[0] = 1, "OFFSET");
    MISS(smooth, s.draw.input_written = 0, "input count");
    MISS(smooth, s.draw.controls[1] = 1, "undeclared control");
    MISS(flat, s.draw.controls[0] = 0, "FLAT_SHADE");
    MISS(flat, s.reads.flat = 0, "FLAT_SHADE");
    MISS(smooth, s.link.controls[0] = 1, "unit pixel controls");
    MISS(smooth, s.link.packed = true, "unit pixel packing");
    MISS(smooth, s.link.provoking_last = true, "provoking vertex");
    MISS(smooth, s.draw.raster.provoking_last = true, "provoking vertex");
    MISS(smooth, s.candidate.link_key[3] = 14, "channels");
    MISS(smooth, s.reads.channels[0] = 2, "channels");
    MISS(plain, s.reads.channels[0] = 1, "channels");
    MISS(flat, s.candidate.link_key[2] = 2, "unit pixel extra outputs");
    MISS(flat, s.candidate.link_extension[1] = 1, "channels");
    MISS(smooth, s.candidate.link_key[1] = 1, "unit pixel geometry");
    MISS(smooth, s.draw.reader = flat.reader, "unit pixel reader");
    MISS(flat, s.draw.fragment.data = smooth.pixel.spv, "unit pixel fragment");
    MISS(plain, s.original[s.draw.original.count - 1] ^= 1, "PS original");
    prepare(&s, &smooth);
    s.reads.channels[0] = s.candidate.link_key[7] = 2;
    CHECK(result(&s, &first, "unit pixel smooth reads"));
    prepare(&s, &flat);
    s.reads.channels[0] = s.candidate.link_key[7] = 2;
    CHECK(result(&s, &first, "FAST unit channel mask"));
}

TEST(orbis_fast_unit_pixel_extended)
{
    sample s;
    prepare(&s, &triple);
    CHECK(s.draw.input_count == 3 && result(&s, &first, NULL));
    prepare(&s, &wide);
    CHECK(s.draw.input_count == 31 && result(&s, &first, NULL));
    s.draw.input_count = s.link.count = s.candidate.link_key[2] = s.candidate.link_key[5] = 32;
    s.draw.input_written = UINT32_MAX;
    CHECK(result(&s, &first, "input count"));
    MISS(wide, s.candidate.link_extension[0] ^= 1, "channels");
    MISS(wide, s.candidate.link_extension[2] ^= 2, "channels");
    MISS(wide, s.reads.channels[2] = 2, "channels");
    MISS(wide, s.draw.controls[16] = 15, "OFFSET");
    MISS(wide, s.draw.input_written ^= 1u << 16, "input count");
    MISS(wide, s.draw.max_outputs--, "FAST maxVertexOutputComponents");
    MISS(wide, s.draw.max_inputs--, "device");
    MISS(wide, s.candidate.publication_words--, "ABI");
}

TEST(orbis_fast_unit_pixel_raster)
{
    sample s;
    MISS(plain, s.draw.complete = 0, "unit pixel schema");
    MISS(plain, s.draw.unknown = 1, "unit pixel schema");
    MISS(plain, s.draw.colors = 2, "color");
    MISS(smooth, s.draw.blend = 1, "color");
    MISS(smooth, s.draw.depth = 1, "depth");
    MISS(smooth, s.draw.input_ena = 0, "pixel launch");
    MISS(smooth, s.row.packed_inputs = 1, "unit pixel packing");
    MISS(smooth, s.row.pixel_load_count = 1, "PS side effects");
    MISS(smooth, s.row.writes[1].binding = 3, "PS side effects");
    MISS(smooth, s.row.requirements |= RL_ORBIS_PS_TEXTURE, "PS flags");
    MISS(plain, s.draw.profile = RL_FAST_PS_AUTHORED, "unit pixel schema");
    MISS(plain, s.draw.samples = 4, "samples");
}

TEST(orbis_fast_unit_pixel_rewrite)
{
    sample s;
    prepare(&s, &rewrite);
    CHECK(s.draw.input_count == 2 && s.reads.channels[0] == 0x21);
    CHECK(((s.original[1] >> 18) & 255) == 2 && ((s.original[3] >> 18) & 255) == 2);
    CHECK(s.original[6] == 0x02020202 && result(&s, &first, NULL));
    uint32_t code[sizeof rewrite_payload / 4];
    memcpy(code, rewrite_payload, sizeof code);
    s.row.code = s.pin.payload.data = s.pin.reachable.data = code;
    code[6] = s.original[6] = 0x02020203;
    CHECK(result(&s, &first, "PS undefined source"));
    code[6] = s.original[6] = 0x02020202;
    s.original[4] = (code[4] ^= 1u << 8);
    CHECK(result(&s, &first, "unit pixel smooth pair"));
}

TEST(orbis_fast_unit_pixel_interface)
{
    sample s;
    uint32_t words[sizeof smooth_fragment / 4];
    prepare(&s, &smooth);
    s.row.spv = s.draw.fragment.data = words;
    memcpy(words, smooth_fragment, sizeof words);
    CHECK(result(&s, &first, NULL));
    unsigned found = 0;
    for (size_t at = 5; at < s.draw.fragment.count; at += words[at] >> 16) {
        uint32_t *a = words + at;
        if (a[0] == (4u << 16 | 71u) && a[2] == 33 && a[3] == 1) {
            a[3] = 3;
            CHECK(result(&s, &first, "PS descriptor"));
            a[3] = 1;
            ++found;
        } else if (a[0] == (3u << 16 | 71u) && a[2] == 5285) {
            a[2] = 14;
            CHECK(result(&s, &first, "PS per-vertex input"));
            a[2] = 5285;
            ++found;
        } else if (a[0] == (4u << 16 | 16u) && a[2] == 4462) {
            a[3] = 16;
            CHECK(result(&s, &first, "PS center float mode"));
            a[3] = 32;
            ++found;
        }
    }
    CHECK_EQ(found, 3);
    CHECK(result(&s, &first, NULL));
}

typedef struct {
    uint32_t abi, publication, scratch;
    rl_fast_unit_pixel_store store;
    uint32_t key[13];
} logged;

#include "unitpixel_store.inc"

static void logged_pair(sample *s, const fixture *f, const logged *record)
{
    prepare(s, f);
    CHECK(!memcmp(record->key, f->key, sizeof record->key));
    CHECK_EQ(record->store.log_start, f->publication);
    s->link.store = &record->store;
    s->candidate.publication_abi = record->abi;
    s->candidate.publication_words = record->publication;
    s->candidate.scratch_words = record->scratch;
}

TEST(orbis_fast_unit_pixel_log)
{
    sample s;
    logged_pair(&s, &rewrite, &log2_record);
    CHECK(result(&s, &first, NULL));
    logged_pair(&s, &nine, &log9_record);
    CHECK(result(&s, &first, NULL));
    logged_pair(&s, &ten, &log10_record);
    CHECK(result(&s, &first, NULL));
    logged_pair(&s, &wide, &log31_record);
    CHECK(result(&s, &first, NULL));
    s.candidate.link_extension[2] ^= 1;
    CHECK(result(&s, &first, "channels"));
    memcpy(s.candidate.link_key, log32_record.key, sizeof s.candidate.link_key);
    memcpy(s.candidate.link_extension, log32_record.key + 9, sizeof s.candidate.link_extension);
    s.candidate.publication_words = log32_record.publication;
    s.candidate.scratch_words = log32_record.scratch;
    s.link.store = &log32_record.store;
    s.draw.input_count = s.link.count = 32;
    s.draw.input_written = UINT32_MAX;
    CHECK(result(&s, &first, "input count"));
    MISS(plain, s.link.store = &log9_record.store, "FAST store link");
    MISS(smooth, s.link.store = &log9_record.store, "FAST store link");
}

TEST(orbis_fast_unit_pixel_extents)
{
    sample s;
    logged_pair(&s, &ten, &log10_record);
    s.link.store = NULL;
    CHECK(result(&s, &first, "ABI"));
    prepare(&s, &ten);
    CHECK(result(&s, &first, NULL));
    s.link.store = &log10_record.store;
    CHECK(result(&s, &first, "ABI"));
    logged_pair(&s, &ten, &log10_record);
    s.candidate.publication_abi = 2;
    CHECK(result(&s, &first, "ABI"));
    s.candidate.publication_abi = 3;
    s.candidate.publication_words--;
    CHECK(result(&s, &first, "ABI"));
    s.candidate.publication_words = ten.publication + 12;
    CHECK(result(&s, &first, "ABI"));
    logged_pair(&s, &nine, &log9_record);
    s.candidate.scratch_words++;
    CHECK(result(&s, &first, "ABI"));
    s.candidate.scratch_words--;
    rl_fast_unit_pixel_store changed = log9_record.store;
    s.link.store = &changed;
    changed.log_start--;
    CHECK(result(&s, &first, "ABI"));
    changed = log9_record.store;
    changed.scratch_words[0]++;
    CHECK(result(&s, &first, "ABI"));
    changed = log9_record.store;
    changed.scratch_words[1]--;
    CHECK(result(&s, &first, "ABI"));
    changed = log9_record.store;
    CHECK(result(&s, &first, NULL));
}

TEST(orbis_fast_unit_pixel_substitution)
{
    sample a, b;
    logged_pair(&a, &nine, &log9_record);
    logged_pair(&b, &alternate, &log9_record);
    CHECK(result(&a, &first, NULL));
    CHECK(result(&b, &first, NULL));
    CHECK(a.draw.original.count == b.draw.original.count);
    CHECK(memcmp(a.original, b.original, 4 * a.draw.original.count));
    a.reads = b.reads;
    a.draw.pixel = b.draw.pixel;
    a.draw.fragment = b.draw.fragment;
    a.draw.pins = b.draw.pins;
    CHECK(result(&a, &first, "PS original"));
    a.draw.original = b.draw.original;
    CHECK(result(&a, &first, NULL));
    a.reads.event = &second;
    CHECK(result(&a, &first, "unit pixel event"));
}
