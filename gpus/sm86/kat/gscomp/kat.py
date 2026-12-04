"""Known answers for geometry programs run as compute shaders, from the device's own geometry shader.

    python3 -I kat/gscomp/kat.py <absolute work dir> [case ...]

For each case under cases/ (a geometry program c.geom, case.json: the draw mode, the vertex count, whether the draw
is indexed, the capture's stride and layout select bytes, the geometry input name for xlate, the invocations) and the
shared c.vert and draw.frag: compile the GLSL, draw it on the NVIDIA device with its geometry shader (grun.c real: the
image of the output and the transform feedback capture), carve the SASS the driver built from its pipeline cache with
relift-shaders, translate the vertex program with its outputs stashed, the geometry program as compute and the pass
vertex program for KAT_HOST, validate them with spirv-val, and run the compute back end (grun.c comp, as the runtime
does for a host without geometry shaders). The image must equal the reference word for word, and so must the capture,
the records packed as nvn_xfb_pack packs them.

    python3 -I kat/gscomp/kat.py <absolute work dir> --record tests/kat/gscomp.txt [case ...]

also writes, for each case that passes, its programs and the GLSL's SPIR-V to the record.

    python3 -I kat/gscomp/kat.py <absolute work dir> --replay tests/kat/gscomp.txt

with KAT_DEV and KAT_HOST translates the recorded programs for the host and runs both back ends on KAT_DEV, which
needs neither the NVIDIA device, glslangValidator nor zstd (CI: KAT_DEV=llvmpipe KAT_HOST=lavapipe).
Needs spirv-val, a C compiler with the Vulkan headers, and `cargo build --release -p relift-switch-shaders -p
relift-gpu-sm86 --example xlate` in CARGO_TARGET_DIR (default target/).
"""
import importlib.util, json, os, re, struct, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '../../../..'))
TARGET = os.environ.get('CARGO_TARGET_DIR', os.path.join(ROOT, 'target'))
XLATE = os.path.join(TARGET, 'release/examples/xlate')
SHADERS = os.path.join(TARGET, 'release/relift-shaders')
spec = importlib.util.spec_from_file_location('xfbkat', os.path.join(HERE, '../xfb/kat.py'))
xfb = importlib.util.module_from_spec(spec)
spec.loader.exec_module(xfb)
run = xfb.run
INPUTS = {'points', 'lines', 'lines-adjacency', 'triangles', 'triangles-adjacency'}
RECORD = None
LIBS = os.environ.get('XRUN_LIBS', '-lvulkan').split()


def build(work):
    inc = ['-I' + i for i in os.environ.get('KAT_VK_INCLUDE', '').split()]
    run(['cc', '-O1'] + inc + ['-o', os.path.join(work, 'grun'), os.path.join(HERE, 'grun.c')] + LIBS)


def glsl(work, name, d):
    out = {}
    for src, tag in ((os.path.join(HERE, 'c.vert'), 'vert'), (os.path.join(d, 'c.geom'), 'geom'),
                     (os.path.join(HERE, 'draw.frag'), 'frag')):
        spv = os.path.join(work, name + '-' + tag + '.spv')
        run(['glslangValidator', '-V', '--target-env', 'vulkan1.3', '-o', spv, src])
        out[tag] = spv
    return out


def xlate(prog, out, host, *flags):
    o = run([XLATE, prog, out, host] + list(flags))
    if not o.startswith('ok'):
        sys.exit('%s does not translate for %s: %s' % (prog, host, o[:400]))
    if os.path.getsize(out):
        r = subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', out], capture_output=True, text=True)
        if r.returncode:
            sys.exit('spirv-val %s: %s' % (out, r.stdout + r.stderr))
    return o


def pack(scratch, record, stride, select, size, topo, slots):
    """The records packed into a zeroed buffer of size bytes as nvn_xfb_pack packs them; and the count."""
    out, pos = bytearray(size), 0
    corners = {6: 2, 7: 3}.get(topo, 1)
    for s in range(slots):
        rec = scratch[s * record:(s + 1) * record]
        valid = struct.unpack_from('<I', rec, stride)[0]
        if not valid:
            continue
        if corners == 1:
            order = [s]
        else:
            p = valid - 1
            if p + 1 < corners:
                continue
            if corners == 2:
                order = [s - 1, s]
            else:
                odd = (p - 2) & 1
                order = [s - 2, s, s - 1] if odd else [s - 2, s - 1, s]
        for v in order:
            r = scratch[v * record:(v + 1) * record]
            if pos + stride > size:
                continue
            for w in range(stride // 4):
                if w >= len(select) or select[w] != 0xff:
                    out[pos + 4 * w:pos + 4 * w + 4] = r[4 * w:4 * w + 4]
            pos += stride
    return bytes(out), pos


def compare(work, name, case, spv, vs_sass, gs_sass, host):
    """Translates the SASS for host and runs both back ends; whether they agree."""
    o = os.path.join(work, name)
    sel = '%d:%s' % (case['stride'], ','.join(str(b) for b in case['select']))
    gin = case['input']
    vsp, gsp, pp = (os.path.join(o, n) for n in ('vs-stash.spv', 'gs-comp.spv', 'pass.spv'))
    xlate(vs_sass, vsp, host, '--vs-stash')
    out = xlate(gs_sass, gsp, host, '--gs-compute', '--gs-input', gin, '--xfb', sel)
    xlate(gs_sass, pp, host, '--gs-pass')
    m = re.search(r'record_bytes: (\d+), slots_per_primitive: (\d+)', out)
    g = re.search(r'row_words: (\d+), max_vertices: (\d+), invocations: (\d+), topology: (\d+)', out)
    if not m or not g:
        sys.exit('%s: the translation has no memory path or compute form: %s' % (name, out[:400]))
    record, per_prim = int(m.group(1)), int(m.group(2))
    rows, maxv, inv, topo = (int(g.group(i)) for i in (1, 2, 3, 4))
    mode, count, indexed = case['mode'], case['count'], case.get('indexed', 0)
    nprims = {0: count, 1: count // 2, 3: max(count - 1, 0), 4: count // 3, 5: max(count - 2, 0),
              6: max(count - 2, 0), 10: count // 4, 11: max(count - 3, 0), 12: count // 6,
              13: (count - 4) // 2 if count > 5 else 0}[mode]
    slots = nprims * per_prim
    env = dict(os.environ)
    if os.environ.get('KAT_DEV'):
        env['XRUN_DEV'] = os.environ['KAT_DEV']
    ref_env = dict(env)
    if os.environ.get('KAT_REF_DEV'):
        ref_env['XRUN_DEV'] = os.environ['KAT_REF_DEV']
    grun = os.path.join(work, 'grun')
    rd, cd = os.path.join(o, 'real'), os.path.join(o, 'comp')
    os.makedirs(rd, exist_ok=True)
    os.makedirs(cd, exist_ok=True)
    common = [str(mode), str(count), str(indexed), str(case['stride'])]
    refs = []
    tv, tg = os.path.join(o, 'vs-plain.spv'), os.path.join(o, 'gs-plain.spv')
    xlate(vs_sass, tv, host)
    xlate(gs_sass, tg, host, '--gs-input', gin, '--xfb', sel)
    td = os.path.join(o, 'real-sass')
    os.makedirs(td, exist_ok=True)
    run([grun, 'real', tv, tg, spv['frag']] + common + [td], env=ref_env)
    refs.append(('the translated geometry shader', td))
    if 'vert' in spv:
        run([grun, 'real', spv['vert'], spv['geom'], spv['frag']] + common + [rd], env=ref_env)
        refs.append(("the device's GLSL geometry shader", rd))
    run([grun, 'comp', vsp, gsp, pp, spv['frag']] + common +
        [str(record), str(slots), str(rows), str(topo), str(inv), str(maxv), cd], env=env)
    words = lambda b: struct.unpack('<%dI' % (len(b) // 4), b)
    scratch = open(os.path.join(cd, 'scratch.bin'), 'rb').read()
    ci = open(os.path.join(cd, 'image.raw'), 'rb').read()
    ok = True
    for tag, rdir in refs:
        real_cap = open(os.path.join(rdir, 'capture.bin'), 'rb').read()
        real_n = int(open(os.path.join(rdir, 'count.txt')).read())
        got, n = pack(scratch, record, case['stride'], case['select'], len(real_cap) + 4096, topo, slots)
        ri = open(os.path.join(rdir, 'image.raw'), 'rb').read()
        di = sum(1 for x, y in zip(words(ri), words(ci)) if x != y)
        lit = sum(1 for i in range(0, len(ri), 16) if any(ri[i:i + 16]))
        dc = sum(1 for x, y in zip(words(real_cap), words(got[:len(real_cap)])) if x != y)
        good = di == 0 and dc == 0 and n == real_n and real_n > 0
        ok &= good
        print('%s: against %s: %d bytes captured (reference %d), %d capture words and %d image words differ, %d '
              'pixels lit%s' % (name, tag, n, real_n, dc, di, lit, '' if good else '  <-- DIFFERS'))
    return ok


def one(work, name):
    d = os.path.join(HERE, 'cases', name)
    case = json.load(open(os.path.join(d, 'case.json')))
    o = os.path.join(work, name)
    subprocess.run(['rm', '-rf', o])
    os.makedirs(os.path.join(o, 'tree/romfs/Lib'))
    spv = glsl(work, name, d)
    common = [str(case['mode']), str(case['count']), str(case.get('indexed', 0)), str(case['stride'])]
    env = dict(os.environ, GRUN_CARVE='1', XRUN_CACHE=os.path.join(o, 'c.bin'))
    run([os.path.join(work, 'grun'), 'real', spv['vert'], spv['geom'], spv['frag']] + common + [o], env=env)
    xfb.frames(os.path.join(o, 'cache.bin'), os.path.join(o, 'tree/romfs/Lib/c.bin'))
    run([SHADERS, 'scan', os.path.join(o, 'tree'), '--out', os.path.join(o, 'scan'), '-j', '2'])
    progs = {}
    for sha in json.load(open(os.path.join(o, 'scan/manifest.json'))):
        path = os.path.join(o, 'scan', sha + '.bin')
        stage = (struct.unpack('<I', open(path, 'rb').read(4))[0] >> 10) & 0xf
        progs.setdefault({1: 'vert', 4: 'geom'}.get(stage, 'other'), []).append(path)
    if any(len(progs.get(k, [])) != 1 for k in ('vert', 'geom')):
        sys.exit('%s: the carve found %s' % (name, {k: len(v) for k, v in progs.items()}))
    host = os.environ.get('KAT_HOST', 'nvidia')
    ok = compare(work, name, case, spv, progs['vert'][0], progs['geom'][0], host)
    if ok and RECORD is not None:
        RECORD.append('case %s %s' % (name, json.dumps(case, separators=(',', ':'))))
        for k in ('vert', 'geom'):
            RECORD.append('sass %s %s' % (k, open(progs[k][0], 'rb').read().hex()))
        RECORD.append('spv frag %s' % open(spv['frag'], 'rb').read().hex())
    subprocess.run(['rm', '-rf', os.path.join(o, 'tree'), os.path.join(o, 'c.bin')])
    return ok


def replay(work, path):
    cases, cur = [], None
    for line in open(path):
        kind, rest = line.rstrip('\n').split(' ', 1)
        if kind == 'case':
            name, js = rest.split(' ', 1)
            cur = {'name': name, 'case': json.loads(js), 'sass': {}, 'spv': {}}
            cases.append(cur)
        else:
            k, hx = rest.split(' ')
            cur['sass' if kind == 'sass' else 'spv'][k] = bytes.fromhex(hx)
    if not cases:
        sys.exit('no cases in %s' % path)
    host = os.environ['KAT_HOST']
    bad = []
    for c in cases:
        o = os.path.join(work, c['name'])
        os.makedirs(o, exist_ok=True)
        spv, sass = {}, {}
        for k, b in c['spv'].items():
            spv[k] = os.path.join(o, 'real-%s.spv' % k)
            open(spv[k], 'wb').write(b)
        for k, b in c['sass'].items():
            sass[k] = os.path.join(o, '%s.bin' % k)
            open(sass[k], 'wb').write(b)
        if not compare(work, c['name'], c['case'], spv, sass['vert'], sass['geom'], host):
            bad.append(c['name'])
    if bad:
        sys.exit('differ: %s' % ' '.join(bad))


def main():
    if os.environ.get('KAT_DEV') and not os.environ.get('KAT_HOST'):
        sys.exit('KAT_DEV needs KAT_HOST=<preset of that device>')
    work = sys.argv[1]
    os.makedirs(work, exist_ok=True)
    args = sys.argv[2:]
    build(work)
    if args[:1] == ['--replay']:
        if not os.environ.get('KAT_HOST'):
            sys.exit('--replay needs KAT_HOST=<preset of the device>')
        return replay(work, args[1])
    global RECORD
    record = None
    if args[:1] == ['--record']:
        record, args = args[1], args[2:]
        RECORD = []
    names = args or sorted(os.listdir(os.path.join(HERE, 'cases')))
    bad = [n for n in names if not one(work, n)]
    if bad:
        sys.exit('differ: %s' % ' '.join(bad))
    if record:
        open(record, 'w').write('\n'.join(RECORD) + '\n')


if __name__ == '__main__':
    main()
