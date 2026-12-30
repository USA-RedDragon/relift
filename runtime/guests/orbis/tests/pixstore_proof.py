import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile


def catalog(log, build):
    sources = re.findall(r'^PIXSTORE_BEGIN\n(.*?)^PIXSTORE_END$', log, re.M | re.S)
    if len(sources) != 1:
        raise ValueError('expected one PIXSTORE_BEGIN/END catalog')
    source = sources[0]
    match = re.search(r'ps_spv0\[\]\s*=\s*\{([^}]*)\};', source)
    if not match:
        raise ValueError('missing emitted PS module')
    words = [int(word, 16) for word in re.findall(r'0x[0-9a-fA-F]{8}', match[1])]
    module = build / 'pixstore.spv'
    module.write_bytes(struct.pack(f'<{len(words)}I', *words))
    subprocess.run(['spirv-val', '--target-env', 'vulkan1.2', module], check=True)
    source = re.sub(r'\b(ps_code|ps_spv)([0-9]+)\b', r'pixstore_\1\2', source)
    (build / 'pixstore_catalog.inc').write_text(source)
    return 'rl_orbis_indirect indirect[]' in source


def lavapipe():
    dirs = [Path(d) / 'vulkan/icd.d' for d in ('/usr/share', '/etc', '/run/opengl-driver/share', '/usr/local/share')]
    dirs.extend((Path.home() / 'relift-remote').glob('vk-*/icd'))
    for directory in dirs:
        for name in ('lvp_icd.x86_64.json', 'lvp_icd.json'):
            path = directory / name
            if path.is_file():
                return str(path)
    raise FileNotFoundError('lavapipe ICD required')


def proof(log, build):
    flags = f'-DRL_ORBIS_TEST_PIXEL_STORE -I{build}'
    output = log.read_text()
    if 'PIXSTORE_PARTITION' in output:
        flags += ' -DRL_ORBIS_TEST_STORE_PARTITION'
    if catalog(output, build):
        flags += ' -DRL_ORBIS_TEST_STORE_INDIRECT'
    binary = build / 'orbis_tests'
    runtime = Path(__file__).resolve().parents[3]
    subprocess.run(['make', '-s', '-C', runtime, '-j4', 'ATRAC9=1', f'BUILD={build}', f'CFLAGS={flags}', binary], check=True)
    icd = lavapipe()
    env = dict(os.environ, RELIFT_VK_REQUIRE='1', VK_DRIVER_FILES=icd, VK_ICD_FILENAMES=icd, MESA_SHADER_CACHE_DISABLE='true')
    env.pop('RELIFT_VK_DEVICE', None)
    lock = Path.home() / 'relift-remote/gpu.lock'
    run = subprocess.run(['flock', '-w', '75', lock, binary, 'pixstore_coverage'], env=env,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    print(run.stdout, end='')
    run.check_returncode()
    if not re.search(r'pixstore: exact RGBA8, .* on llvmpipe', run.stdout, re.I):
        raise RuntimeError('missing llvmpipe pixel proof')
    if 'pixstore: malformed descriptor refused; unchanged image, guards and fence' not in run.stdout:
        raise RuntimeError('missing descriptor refusal proof')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='pixstore-', dir=Path(sys.argv[1]).resolve().parent) as tmp:
        proof(Path(sys.argv[1]), Path(tmp))
