/** Boot a hand-written unit in the real GC machine. Only platform devices and the renderer are substitutes. */
#include "gcmain.h"
#include "ps4host.h"
#include "ppc.h"
#include <assert.h>
#include <orbis/libkernel.h>
#include <relift/audio.h>
#include <relift/ports.h>
#include <relift/pad_audio.h>
#include <sys/mman.h>
#include <string.h>

static int unmapped, released, freed, syncs, entered, mode;
static rlfl_sink sink;
static uint8_t *ram;
struct rlfl { int pe; };
static rlfl frontend;

int32_t sceKernelReserveVirtualRange(void **p, size_t size, int32_t flags, size_t align)
{
    assert(size == (1ull << 32) && !flags && align == 16384);
    if (mode == 2) {
        *p = MAP_FAILED;
        return -1;
    }
    *p = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return *p == MAP_FAILED ? -1 : 0;
}
int32_t sceKernelMapNamedFlexibleMemory(void **p, size_t n, int32_t prot, int32_t flags, const char *name)
{
    assert(n == RL_GC_MEM1_SIZE && prot == 3 && flags == 0x10 && name);
    return mprotect(*p, n, PROT_READ | PROT_WRITE);
}
int32_t sceKernelMunmap(void *p, size_t n) { ++unmapped; return munmap(p, n); }
void ps4_gx_set_mem1(uint8_t *p, size_t n) { assert(n == RL_GC_MEM1_SIZE); ram = p; }
void ps4_gx_draw(const rlfl_draw *d) { assert(d); }
void ps4_gx_copy(const rlfl_copy *c) { assert(c); }
void ps4_gx_sync(void) { ++syncs; }
void ps4_gx_release(void) { ++released; }
void ps4_gx_feedback(uint32_t r, uint32_t v) { assert(r == 55 && v == 42); }
uint16_t ps4_gx_pe_read(uint32_t off) { return off; }
uint32_t ps4_gx_efb(uint32_t z, const rl_gc_efb *op) { assert(op); return z; }
uint32_t rlfl_abi(void) { return RLFL_ABI; }
rlfl *rlfl_new(const uint8_t *p, size_t n, const rlfl_sink *s)
{
    assert(p == ram && n == RL_GC_MEM1_SIZE);
    sink = *s;
    return &frontend;
}
void rlfl_free(rlfl *f) { assert(f == &frontend); ++freed; }
int rlfl_set_pe(rlfl *f, uint32_t pe) { f->pe = pe; return 0; }
uint32_t rlfl_zcontrol(const rlfl *f) { return f->pe; }
int rlfl_write(rlfl *f, const uint8_t *p, size_t n)
{
    assert(f == &frontend && n == 4 && p[0] == 1 && p[3] == 4);
    rlfl_draw d = {0};
    rlfl_copy copy = {0};
    sink.draw(sink.user, &d);
    sink.copy(sink.user, &copy);
    sink.feedback(sink.user, 55, 42);
    sink.token(sink.user, 5, 1);
    sink.finish(sink.user);
    return 0;
}
const char *rlfl_error(const rlfl *f) { assert(f); return "test"; }
void ps4_input_close(void) {}
void ps4_video_close(void) {}
void ps4_scanout(void *p, uint64_t field, uint32_t a, uint32_t b, uint32_t w, uint32_t h, uint32_t s)
{
    assert(p && field && (a || b) && w && h && s);
}
void rl_input_sample(rl_input_snapshot *s) { memset(s, 0, sizeof *s); }
bool rl_ports_declare(const rl_port_decl *p, uint32_t n) { return p && n; }
bool rl_ports_valid_binding(const char *text) { return text && !*text; }
rl_control_ref rl_ports_find(const char *p, const char *c) { assert(p && c); return RL_PORT_NONE; }
float rl_ports_eval(rl_control_ref r, const rl_input_snapshot *s) { assert(s && r == RL_PORT_NONE); return 0; }
void rl_ports_script_frame(uint64_t n) { (void)n; }
void rl_pad_haptics(uint32_t p, uint32_t s, const rl_haptic *h) { (void)p; (void)s; (void)h; }

static uint64_t program(rl_ctx *c, uint8_t *mem)
{
    ++entered;
    assert(frontend.pe == RLFL_PE_ORDERED);
    assert(ram == mem + RL_GC_MEM1_CACHED && ram[0x3100] == 42);
    assert(rl_code_index(0xc00) == 0xc00 && rl_code_index(0x40000000) == UINT64_MAX);
    rl_gc *m = rl_gc_run_machine();
    assert(rl_gc_read(m, 0xc8000000, 4) == RLFL_PE_ORDERED);
    assert(rl_gc_read(m, 0xcc001010, 2) == 0x10);
    rl_gc_write(m, RL_GC_GATHER_PIPE, 4, 0x01020304);
    if (mode) ps4_stop(17);
    return rl_gc_halt(c, mem) == RL_OK ? 0 : RL_PENDING;
}

int main(void)
{
    static const uint8_t dol[260] = {[2] = 1, [0x48] = 0x80, [0x4a] = 0x31, [0x93] = 4,
                                     [0xe0] = 0x80, [0xe2] = 0x31, [256] = 42};
    static const rl_fn_entry fns[] = {{0xc00, 4, 0, program}, {0x80003100, 4, 0, program}};
    static const rl_unit unit = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 2, .fns = fns};
    const rl_unit *units[] = {&unit};
    rl_gc_program p = {.units = units, .unit_count = 1, .dol = dol, .dol_len = sizeof dol};
    char *args[] = {"app", "--disc"};
    assert(rl_gc_main(&p, 2, args) == 2 && !unmapped);
    assert(rl_gc_main(&p, 1, args) == 0);
    assert(entered == 1 && syncs == 2 && freed == 1 && released == 1 && unmapped == 1);
    mode = 1;
    assert(rl_gc_main(&p, 1, args) == 17);
    assert(entered == 2 && freed == 2 && released == 2 && unmapped == 2);
    p.dol_len = 1;
    assert(rl_gc_main(&p, 1, args) != 0 && unmapped == 3 && entered == 2);
    mode = 2;
    assert(rl_gc_main(&p, 1, args) != 0 && unmapped == 3);
    rl_audio_out *stream = rl_audio_open(32028, 2);
    assert(stream);
    int16_t samples[16] = {0};
    rl_audio_pause(stream, false);
    rl_audio_write(stream, samples, 8);
    rl_audio_close(stream);
}
