/* This program has only the gate's public numeric API and no file inputs. */
#include <relift/ppc/abi.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>

uint32_t rl_ppc_excl_gen[RL_PPC_EXCL_GENS];
enum { ONE = 1u << 23, MASK = ONE - 1 };
static FILE *rust, *c;

static uint32_t ask(unsigned op, uint32_t bits)
{
    rl_u128 y = rl_ppc_fcore(13, op, bits, 0, 0);
    assert(y <= UINT32_MAX);
    return (uint32_t)y;
}

/* Every boundary between distinct runs must start an aligned bucket.
 * OR keeps the least aligned boundary, including single-word changes. */
static unsigned precision(unsigned op, unsigned origin)
{
    unsigned edges = 0, last = ask(op, origin);
    for (unsigned i = 1; i < ONE; ++i) {
        unsigned y = ask(op, origin + i);
        if (last != y) edges |= i;
        last = y;
    }
    assert(edges);
    unsigned width = 23;
    while (!(edges & 1)) { --width; edges >>= 1; }
    printf("selector %u origin %08x: %u fraction bits\n", op, origin, width);
    return width;
}

static void constant(const char *name, const char *suffix, unsigned x)
{
    fprintf(rust, "const %s_%s: u32 = %u;\n", name, suffix, x);
    fprintf(c, "enum { %s_%s = %u };\n", name, suffix, x);
}

static void array(const char *name, const char *suffix, unsigned *data, unsigned n, unsigned bits)
{
    fprintf(rust, "static %s%s: [u%u; %u] = [\n", name, suffix, bits, n);
    fprintf(c, "static const uint%u_t %s%s[%u] = {\n", bits, name, suffix, n);
    for (unsigned i = 0; i < n; ++i) {
        assert(bits == 32 || data[i] < (1u << bits));
        const char *fmt = i % 8 == 0 ? "    %u," : " %u,";
        fprintf(rust, fmt, data[i]);
        fprintf(c, fmt, data[i]);
        if (i % 8 == 7) { fputc('\n', rust); fputc('\n', c); }
    }
    fputs("];\n", rust);
    fputs("};\n", c);
    printf("%s%s: %u entries, %u bytes\n", name, suffix, n, n * bits / 8);
}

/* Generic frame-of-reference compression. Every sample gets a separate
 * literal offset. No input-dependent slope or interpolation. */
static void compact(const char *name, unsigned *data, unsigned n)
{
    unsigned *anchors = calloc(n, sizeof *anchors);
    assert(anchors);
    for (unsigned shift = 0; ; ++shift) {
        unsigned span = 1u << shift;
        bool fits = true;
        for (unsigned i = 0; i < n; i += span) {
            unsigned lo = data[i], hi = data[i];
            for (unsigned j = i + 1; j < i + span; ++j) {
                if (lo > data[j]) lo = data[j];
                if (hi < data[j]) hi = data[j];
            }
            if (hi - lo > UINT16_MAX) { fits = false; break; }
        }
        if (fits && span < n) continue;
        if (!fits) { --shift; span /= 2; }
        constant(name, "BLOCK", shift);
        for (unsigned i = 0; i < n; i += span) {
            unsigned lo = data[i];
            for (unsigned j = i + 1; j < i + span; ++j)
                if (lo > data[j]) lo = data[j];
            anchors[i / span] = lo;
            for (unsigned j = i; j < i + span; ++j) data[j] -= lo;
        }
        array(name, "_MIN", anchors, n / span, 32);
        array(name, "", data, n, 16);
        break;
    }
    free(anchors);
}

static void emit(unsigned op, const char *name)
{
    unsigned unit = 127 * ONE, width = precision(op, unit);
    if (op == 1) {
        unsigned other = precision(op, unit + ONE);
        if (other > width) width = other;
    }
    if (op == 3) {
        unsigned phase_bits = precision(op, unit | (1u << 31));
        assert(phase_bits >= width);
        constant(name, "PHASE", phase_bits);
        /* Measure in signed input order, then fold by positive phase. Check
         * every finer-grid entry before merging adjacent identical words. */
        for (unsigned i = 0; i < (1u << phase_bits); ++i) {
            unsigned phase = i << (23 - phase_bits);
            unsigned nx = (1u << 31) | (unit + ONE - phase);
            unsigned bucket = (phase >> (23 - width)) << (23 - width);
            assert(ask(op, nx) + 3 * ONE == ask(op, unit + bucket));
        }
    }
    unsigned count = 1u << width, rows = count * (op == 1 ? 2 : 1);
    constant(name, "BITS", width);
    unsigned *data = calloc(rows, sizeof *data);
    assert(data);
    unsigned varying = 0;
    for (unsigned i = 0; i < rows; ++i) {
        unsigned y = ask(op, unit + i * (ONE / count)), value = y & MASK;
        if (op == 2 && y) {
            unsigned shift = 127 - (y >> 23);
            assert(shift <= 23 && !((ONE + value) & ((1u << shift) - 1)));
            value = (ONE + value) >> shift;
        }
        data[i] = value;
        varying |= value;
    }
    if (op < 2) {
        compact(name, data, rows);
    } else {
        unsigned zeros = 0;
        while (!(varying & 1)) { ++zeros; varying >>= 1; }
        for (unsigned i = 0; i < rows; ++i) data[i] >>= zeros;
        constant(name, "ZEROS", zeros);
        array(name, "", data, rows, 16);
    }
    free(data);
}

int main(int argc, char **argv)
{
    if (argc != 3 || !(rust = fopen(argv[1], "w")) || !(c = fopen(argv[2], "w"))) return 1;
    const char *notice = "// Generated by tools/ppc-recip-proof/generate.sh from gate 52de43859.\n";
    fputs(notice, rust);
    fputs(notice, c);
    emit(0, "VMX_INV");
    emit(1, "VMX_ROOT");
    emit(2, "VMX_LOG");
    emit(3, "VMX_EXP");
    return ferror(rust) || ferror(c) || fclose(rust) || fclose(c);
}