"""Compile ownership counterexamples in a disposable copy of the real runtime."""

from pathlib import Path
import shutil
import tempfile
import unittest

import ownership


ROOT = Path(__file__).resolve().parents[1]
S01, S02, S04, S08 = 'core/window.c', 'guests/gc/gxvk.c', 'guests/sms/sms.c', 'core/menu.c'
UNITS = {'01': S01, '02': S02, '04': S04, '08': S08}
WINDOW = '''int review_lifecycle(const rl_window_backend *backend, void *arg,
                     void *(*entry)(void *), bool (*done)(void *))
{
    pthread_t worker;
    if (pthread_create(&worker, NULL, entry, arg)) return 1;
    backend->run(done, arg);
    return pthread_join(worker, NULL);
}'''
XFB = '''void review_scanout(const uint8_t *src, uint8_t *frame, unsigned width,
                    uint64_t *sequence, uint64_t field)
{
    gx_scanline(src, frame, width);
    *sequence = field;
}'''
SMS = '''uint8_t review_sram(const sms *m, uint32_t addr)
{
    return m->cart_ram[addr & m->cart_ram_mask];
}'''
AUDIO = '''uint32_t review_outputs(char (*names)[128], uint32_t max)
{
    return rl_audio_outputs(names, max);
}'''
DIRECT = dict(zip(UNITS, (WINDOW, XFB, SMS, AUDIO)))
HEADERS = dict(zip(UNITS, (
    '#include <pthread.h>\n#include <relift/window.h>\n',
    '#include "gxcopy.h"\n', '#include "sms.h"\n',
    '#include <relift/audio.h>\n',
)))
POINTERS = {
    '01': WINDOW.replace('    pthread_t worker;', '''    pthread_t worker;
    int (*start)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *) = pthread_create;
    int (*wait)(pthread_t, void **) = pthread_join;
    void (*pump)(bool (*)(void *), void *) = backend->run;''').replace('pthread_create(', 'start(').replace('pthread_join(', 'wait(').replace('backend->run(', 'pump('),
    '02': XFB.replace('    gx_scanline(src, frame, width);', '    void (*decode)(const uint8_t *, uint8_t *, unsigned) = gx_scanline;\n    decode(src, frame, width);'),
    '04': '''uint8_t review_sram(const sms *m, uint32_t addr)
{
    cart_ram_view (*get_view)(const sms *) = cart_ram;
    cart_ram_view view = get_view(m);
    return view.bytes[addr & (view.len - 1u)];
}''',
    '08': AUDIO.replace('    return rl_audio_outputs(names, max);', '    uint32_t (*outputs)(char (*)[128], uint32_t) = rl_audio_outputs;\n    return outputs(names, max);'),
}
MACROS = {
    '01': ('#define REVIEW_START(t, e, a) pthread_create((t), NULL, (e), (a))\n'
           '#define REVIEW_PUMP(b, d, a) ((b)->run((d), (a)))\n'
           '#define REVIEW_WAIT(t) pthread_join((t), NULL)\n',
           WINDOW.replace('pthread_create(&worker, NULL, entry, arg)', 'REVIEW_START(&worker, entry, arg)').replace('backend->run(done, arg)', 'REVIEW_PUMP(backend, done, arg)').replace('pthread_join(worker, NULL)', 'REVIEW_WAIT(worker)')),
    '02': ('#define REVIEW_DECODE(s, f, w) gx_scanline((s), (f), (w))\n', XFB.replace('gx_scanline(', 'REVIEW_DECODE(')),
    '04': ('#define REVIEW_SRAM(m, a) ((m)->cart_ram[(a) & (m)->cart_ram_mask])\n', SMS.replace('m->cart_ram[addr & m->cart_ram_mask]', 'REVIEW_SRAM(m, addr)')),
    '08': ('#define REVIEW_QUERY(n, m) rl_audio_outputs((n), (m))\n', AUDIO.replace('rl_audio_outputs(', 'REVIEW_QUERY(')),
}


def mutations(read):
    """Yield step, case, affected translation unit, replacements, should reject."""
    for step, unit in UNITS.items():
        src = read(unit)
        parent = Path(unit).parent
        sibling = f'{parent}/sibling.c'
        body = DIRECT[step]
        if step == '02':
            start = src.index('static bool deliver_xfb_frame(')
            end = src.index('\n}', start) + 2
            body = src[start:end].replace('deliver_xfb_frame', 'review_renamed_scanout', 1)
        yield step, 'renamed', unit, {unit: src + '\n' + body}, True
        yield step, 'sibling', sibling, {sibling: HEADERS[step] + DIRECT[step]}, True
        yield step, 'nested-private-include', unit, {
            unit: src + '\n#include "private.inc"\n',
            f'{parent}/private.inc': '#include "nested/op.inc"\n',
            f'{parent}/nested/op.inc': DIRECT[step],
        }, True
        yield step, 'static-inline-header', unit, {
            unit: src + '\n#include "duplicate.h"\n',
            f'{parent}/duplicate.h': 'static inline ' + DIRECT[step],
        }, True
        yield step, 'local-function-pointer', unit, {unit: src + '\n' + POINTERS[step]}, True
        yield step, 'wrapper-macro', unit, {unit: src + '\n' + '\n'.join(MACROS[step])}, True

    src = read(S08)
    marker = 'static uint32_t host_choices('
    needle = '        const output_caps caps = output_capabilities(max - 1);'
    assert marker in src and needle in src
    for label, wrapper in [('pointer', POINTERS['08']), ('macro', '\n'.join(MACROS['08']))]:
        modified = src.replace(marker, wrapper + '\n\n' + marker, 1).replace(
            needle, """        output_caps caps;
        if (max == 3) caps.count = review_outputs(caps.names, max - 1);
        else caps = output_capabilities(max - 1);""", 1)
        yield '08', 'live-menu-' + label, S08, {S08: modified}, True
    yield '08', 'unrelated-struct-field', S08, {S08: src + '\nstruct unrelated_names { unsigned rl_audio_outputs; };'}, False
    src = read(S02)
    marker = '        dump_frame(g, field);'
    assert marker in src
    yield '02', 'unrelated-noop', S02, {S02: src.replace(marker, '        (void)0;\n' + marker, 1)}, False

    yield '01', 'split-lifecycle', S01, {S01: read(S01) + '''
int review_spawn(pthread_t *worker, void *(*entry)(void *), void *arg)
{ return pthread_create(worker, NULL, entry, arg); }
void review_pump(const rl_window_backend *backend, bool (*done)(void *), void *arg)
{ backend->run(done, arg); }
int review_join(pthread_t worker) { return pthread_join(worker, NULL); }
int review_split(const rl_window_backend *backend, void *(*entry)(void *),
                 bool (*done)(void *), void *arg)
{
    pthread_t worker;
    if (review_spawn(&worker, entry, arg)) return 1;
    review_pump(backend, done, arg);
    return review_join(worker);
}
'''}, True
    yield '01', 'unrelated-worker-and-event-loop', 'core/review_ownership_unrelated.c', {'core/review_ownership_unrelated.c': '''
#include <pthread.h>
struct review_event_loop { void (*run)(void); };
void review_log_demo(struct review_event_loop *loop, void *(*flush)(void *))
{
    pthread_t background;
    if (pthread_create(&background, NULL, flush, NULL)) return;
    loop->run();
    pthread_join(background, NULL);
}
'''}, False
    yield '02', 'independent-gx-line-consumer', 'guests/gc/review_ownership_unrelated.c', {'guests/gc/review_ownership_unrelated.c': '''
#include "gxcopy.h"
void review_compare_reference(const uint8_t *src, uint8_t *out, unsigned width)
{ gx_scanline(src, out, width); }
'''}, False
    src = read(S04)
    needle = '    return view.bytes[cart_ram_offset(view, addr)];'
    assert needle in src
    yield '04', 'unbounded-accessor-alternate-path', S04, {S04: src.replace(needle, '    if (addr < 256u) return *(view.bytes + addr);\n' + needle, 1)}, True
    yield '04', 'unrelated-cart-ram-member', 'guests/gb/review_ownership_unrelated.c', {'guests/gb/review_ownership_unrelated.c': '''
struct review_other_cart { unsigned cart_ram; };
unsigned review_dump_non_sms(struct review_other_cart *c) { return c->cart_ram; }
'''}, False
    yield '08', 'parenthesized-direct-call', S08, {S08: read(S08) + AUDIO.replace('rl_audio_outputs(', '(rl_audio_outputs)(')}, True
    yield '08', 'mutually-exclusive-function-openers', S08, {S08: read(S08) + '''
#if defined(_WIN32)
uint32_t review_output_dispatch(char (*names)[128], uint32_t max) {
#else
uint32_t review_output_dispatch(char (*names)[128], uint32_t max) {
#endif
    return rl_audio_outputs(names, max);
}
'''}, True
    src = read(S01)
    yield '01', 'wrong-callback', S01, {S01: src.replace('b->run(session_done, &r);', 'b->run(NULL, &r);')}, True
    src = read(S04)
    store = 'm->cart_ram[offset]'
    assert store in src
    yield '04', 'unchecked-pointer-after-offset', S04, {S04: src.replace(
        store, f'*(&{store} + addr)')}, True
    yield '02', 'split-publish', S02, {S02: read(S02) + """
static void publish_again(rl_gxvk *g, uint64_t n) { g->fno = n; }
static void split_delivery(rl_gxvk *g, uint64_t n, const uint8_t *src)
{
    gx_scanline(src, g->frame, g->fw);
    publish_again(g, n);
}
"""}, True
    yield '02', 'split-line-converter', S02, {S02: read(S02) + """
static void line(const uint8_t *src, uint8_t *out, unsigned w) { gx_scanline(src, out, w); }
static void copy_field(const uint8_t *src, uint8_t *out, unsigned w, uint64_t *seq, uint64_t n)
{ line(src, out, w); *seq = n; }
"""}, True
    yield '02', 'global-line-alias', S02, {S02: read(S02) + """
static void (*const convert)(const uint8_t *, uint8_t *, unsigned) = gx_scanline;
static void copy_field(const uint8_t *src, uint8_t *out, unsigned w, uint64_t *seq, uint64_t n)
{ convert(src, out, w); *seq = n; }
"""}, True
    yield '04', 'unchecked-battery-read', 'guests/sms/run/run.c', {
        'guests/sms/run/run.c': read('guests/sms/run/run.c').replace(
            '    FILE *f = rl_file_save_open(path);',
            '    if (m->cart_ram[len]) return BATTERY_REJECTED;\n    FILE *f = rl_file_save_open(path);', 1),
    }, True
    yield '04', 'offset-not-applied', S04, {S04: read(S04).replace(
        'return addr & (view.len - 1u);', 'return addr;')}, True
    yield '08', 'backend-bypass', S08, {S08: read(S08) + """
uint32_t bypass(const rl_audio_backend *b, char (*names)[128], uint32_t max)
{ return b->outputs(names, max); }
"""}, True
    yield '08', 'escape-through-global', S08, {S08: read(S08) + """
static uint32_t (*const leaked)(char (*)[128], uint32_t) = rl_audio_outputs;
"""}, True
    sibling = 'guests/gb/local_audio.c'
    yield '08', 'guest-local-function', sibling, {sibling: """
#include <relift/audio.h>
static int rl_audio_outputs(int n) { return n + 1; }
int guest_query(int n) { return rl_audio_outputs(n); }
"""}, False
    run = 'guests/sms/run/run.c'
    for case, args in [('one-byte', 'm->cart_ram, image, 1'),
                       ('wrong-source', 'm->cart_ram, m->ram, len'),
                       ('wrong-destination', 'm->ram, image, len'),
                       ('reversed-copy', 'image, m->cart_ram, len')]:
        yield '04', case, run, {run: read(run).replace('memcpy(m->cart_ram, image, len);', f'memcpy({args});')}, True
    yield '04', 'shortened-length', run, {run: read(run).replace(
        'const size_t len)', 'size_t len)').replace('    uint8_t image[sizeof m->cart_ram];',
                                                    '    len = 1;\n    uint8_t image[sizeof m->cart_ram];')}, True
    yield '04', 'one-byte-mapper-image', run, {run: read(run).replace(
        'return m->cart_ram_mask + 1u;', 'return 1u;')}, True
    yield '04', 'one-byte-load-length', run, {run: read(run).replace(
        'battery_mount(&G.m, save, save_len)', 'battery_mount(&G.m, save, 1)')}, True
    yield '04', 'one-byte-image', run, {run: read(run).replace(
        'save_len = battery_size(&G.m);', 'save_len = 1;')}, True
    yield '04', 'wrong-input-count', run, {run: read(run).replace(
        'fread(image, 1, len, f)', 'fread(image, 1, 1, f)')}, True
    yield '04', 'one-byte-save', run, {run: read(run).replace(
        'rl_file_save_write(save, G.m.cart_ram, save_len)', 'rl_file_save_write(save, G.m.cart_ram, 1)')}, True
    decoder = 'guests/gc/inspect_decode.c'
    publisher = 'guests/gc/inspect_publish.c'
    decode = """
#include "gxcopy.h"
void inspect_publish(uint64_t *, uint64_t);
void inspect_decode(const uint8_t *a, uint8_t *b, unsigned w, uint64_t *out, uint64_t n)
{
    gx_scanline(a, b, w);
    inspect_publish(out, n);
}
"""
    publish = '#include <stdint.h>\nvoid inspect_publish(uint64_t *out, uint64_t n) { *out = n; }'
    yield '02', 'sibling-publisher', decoder, {decoder: decode, publisher: publish}, True
    yield '02', 'sibling-alias', decoder, {
        decoder: decode.replace('inspect_publish(out, n);', 'void (*send)(uint64_t *, uint64_t) = inspect_publish; send(out, n);'),
        publisher: publish,
    }, True
    yield '02', 'unrelated-static-publisher', decoder, {
        decoder: decode.replace('void inspect_publish(uint64_t *, uint64_t);',
                                'static void inspect_publish(uint64_t *p, uint64_t n) { (void)p; (void)n; }'),
        publisher: publish,
    }, False
    for step, name in [('01', 'window_session_run'), ('02', 'deliver_xfb_frame'),
                       ('04', 'cart_ram_offset'), ('08', 'output_capabilities')]:
        unit = UNITS[step]
        src = read(unit)
        start = src.rindex('static ', 0, src.index(name + '('))
        yield step, 'external-linkage', unit, {unit: src[:start] + src[start + len('static '):]}, True


class OwnershipTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        scratch = tempfile.TemporaryDirectory()
        cls.addClassCleanup(scratch.cleanup)
        cls.root = Path(scratch.name) / 'runtime'
        shutil.copytree(ROOT, cls.root, ignore=shutil.ignore_patterns('build', '__pycache__', 'third_party'))
        shutil.copytree(ROOT.parent / 'gpus/flipperc/include', cls.root.parent / 'gpus/flipperc/include')
        shutil.copytree(ROOT / 'third_party/emu2149', cls.root / 'third_party/emu2149')

    def test_unmodified_owners(self):
        for unit in UNITS.values():
            self.assertEqual(ownership.check_unit(self.root, unit), [], unit)

    def exercise(self, step, label, unit, changes, reject):
        for path, text in changes.items():
            target = self.root / path
            target.parent.mkdir(parents=True, exist_ok=True)
            if (ROOT / path).exists():
                self.assertNotEqual(text, (ROOT / path).read_text(), 'mutation did not apply')
                self.addCleanup(shutil.copyfile, ROOT / path, target)
            else:
                self.addCleanup(target.unlink, missing_ok=True)
            target.write_text(text + '\n')
        self.assertIn(unit, ownership.units(self.root))
        sources = {p for p in changes if p.endswith('.c')}
        problems = ownership.check_units(self.root, sources)
        self.assertEqual(bool(problems), reject, problems)
        if reject:
            expected = {'04': "'cart_ram' is unavailable", '08': "undeclared function 'rl_audio_outputs'"}
            reason = expected[step] if label == 'sibling' and step in expected else 'S' + step
            self.assertIn(reason, '\n'.join(problems))


for case in mutations(lambda p: (ROOT / p).read_text()):
    name = f"test_S{case[0]}_{case[1].replace('-', '_')}"
    setattr(OwnershipTest, name, lambda self, args=case: self.exercise(*args))


if __name__ == '__main__':
    unittest.main()
