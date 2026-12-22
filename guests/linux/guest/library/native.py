import json
import os
import re
import struct
import subprocess
import sys
from pathlib import Path

src = Path(__file__).resolve().parent
project = Path(sys.argv[1])
project.mkdir(parents=True, exist_ok=True)
cli = os.environ['RELIFT']
expected = sorted('demo_' + name for name in (
    'open', 'close', 'thread_detach', 'call_add', 'call_bump', 'call_peek',
    'call_poke', 'call_first', 'call_reenter'))


def run(*args):
    return subprocess.check_output(args, cwd=project, text=True)


run('aarch64-linux-gnu-gcc', '-shared', '-nostdlib', '-O2', '-fPIC', '-Wl,-z,now',
    '-o', 'counter.so', src / 'counter.c')
run(cli, 'import', '--as', 'library', '--abi', src / 'api.toml', 'counter.so')
out = project / 'build/library/demo'
if sys.argv[2:] == ['foreign']:
    zig = os.environ.get('RELIFT_ZIG', 'zig')
    foreign = project / 'libforeign.dylib'
    (project / 'foreign.c').write_text('int foreign(void) { return 1; }\n')
    run(zig, 'cc', '-target', 'aarch64-macos', '-shared',
        '-Wl,-install_name,@rpath/libforeign.dylib', 'foreign.c', '-o', foreign)
    shim = project / 'zig-shim'
    shim.write_text('#!/bin/sh\nfor arg do\n  if [ "$arg" = -shared ]; then\n'
                    '    exec "$RELIFT_TEST_ZIG" "$@" "$RELIFT_TEST_FOREIGN"\n'
                    '  fi\ndone\nexec "$RELIFT_TEST_ZIG" "$@"\n')
    shim.chmod(0o755)
    result = subprocess.run([cli, 'build', '--target', 'macos-arm64'], cwd=project,
                            env=os.environ | {'RELIFT_ZIG': str(shim), 'RELIFT_TEST_ZIG': zig,
                                              'RELIFT_TEST_FOREIGN': str(foreign)},
                            capture_output=True, text=True)
    assert result.returncode and 'non-OS dependency @rpath/libforeign.dylib' in result.stderr, result
    assert not (out / 'macos-arm64/libdemo.dylib').exists()
    sys.exit(0)

if sys.argv[2:] == ['reject']:
    for args, error in [
        (['--target', 'android-arm64'], 'unsupported library target android-arm64'),
        (['--target', 'macos-x64'], 'unsupported library target macos-x64'),
        (['--target', 'windows-arm64'], 'unsupported library target windows-arm64'),
        (['--target', 'windows-x64', '--target', 'macos-arm64'], 'select one target'),
        (['--target', 'windows-x64', '--crate-type', 'static'], 'supports only --crate-type shared'),
        (['--target', 'macos-arm64', '--crate-type', 'static,shared'], 'supports only --crate-type shared'),
    ]:
        result = subprocess.run([cli, 'build', *args], cwd=project, capture_output=True, text=True)
        assert result.returncode and error in result.stderr, result
    assert not out.exists()
    sys.exit(0)

if sys.argv[2:] == ['macos-arm64']:
    run(cli, 'build', '--target', 'macos-arm64', '--crate-type', 'shared')
    out /= 'macos-arm64'
    dylib = out / 'libdemo.dylib'
    info = run('llvm-objdump', '--macho', '--private-headers', dylib)
    assert re.search(r'(?m)^MH_MAGIC_64\s+ARM64\s+\S+\s+\S+\s+DYLIB\b.*\bTWOLEVEL\b', info), info
    assert re.search(r'cmd LC_ID_DYLIB\s+cmdsize \d+\s+name @rpath/libdemo\.dylib\s', info), info
    signature = re.search(r'cmd LC_CODE_SIGNATURE\s+cmdsize \d+\s+dataoff ([1-9]\d*)\s+datasize ([1-9]\d*)', info)
    assert signature, info
    offset, size = map(int, signature.groups())
    blob = dylib.read_bytes()[offset:offset + size]
    magic, length, count = struct.unpack_from('>III', blob)
    assert magic == 0xfade0cc0 and length <= size
    directory, = [where for kind, where in (struct.unpack_from('>II', blob, 12 + 8 * n)
                                           for n in range(count)) if kind == 0]
    magic, _, _, flags = struct.unpack_from('>IIII', blob, directory)
    assert magic == 0xfade0c02 and flags & 2, flags
    loads = re.findall(r'cmd LC_(?:LOAD|LOAD_WEAK|REEXPORT|LOAD_UPWARD)_DYLIB\s+cmdsize \d+\s+name (\S+)', info)
    assert loads == ['/usr/lib/libSystem.B.dylib'], loads
    trie = run('llvm-objdump', '--macho', '--exports-trie', dylib)
    exports = set(re.findall(r'(?m)^0x[0-9a-fA-F]+\s+(\w+)', trie))
    linker = {'__mh_dylib_header', '___dso_handle'}
    assert set('_' + name for name in expected) <= exports <= set('_' + name for name in expected) | linker, exports
    report = json.loads((out / 'abi.json').read_text())
    assert report['target'] == 'macos-arm64' and report['host'] == 'aarch64', report
    assert report['products'] == {'shared': True, 'static': False}, report
    assert {name: row['kind'] for name, row in report['artifacts'].items()} == {dylib.name: 'shared'}, report
    assert not (out.parent / 'abi.json').exists()
    sys.exit(0)

if sys.argv[2:] == ['windows-x64']:
    run(cli, 'build', '--target', 'windows-x64')
    out /= 'windows-x64'
    dll = out / 'demo.dll'
    implib = out / 'libdemo.dll.a'
    info = run('llvm-readobj', '--file-headers', '--coff-exports', '--coff-imports', dll)
    assert 'IMAGE_FILE_MACHINE_AMD64' in info and 'IMAGE_FILE_DLL' in info, info
    exports = sorted(re.findall(r'Export \{\s+Ordinal: \d+\s+Name: (\w+)', info))
    assert exports == expected, exports
    libs = [lib.lower() for lib in re.findall(r'Import \{\s+Name: (\S+)', info)]
    assert 'kernel32.dll' in libs, libs
    assert all(re.fullmatch(r'(kernel32|ucrtbase|api-ms-win-crt-[a-z]+-l1-1-0)\.dll', lib) for lib in libs), libs
    (project / 'client.c').write_text('#include "demo.h"\nint main(void) { return demo_close(0); }\n')
    run(os.environ.get('RELIFT_ZIG', 'zig'), 'cc', '-target', 'x86_64-windows-gnu',
        '-I', out, 'client.c', implib, '-o', 'client.exe')
    client = run('llvm-readobj', '--coff-imports', 'client.exe')
    assert re.search(r'Name: demo\.dll\s+[^}]*Symbol: demo_close', client), client
    report = json.loads((out / 'abi.json').read_text())
    assert report['target'] == 'windows-x64' and report['host'] == 'x86_64', report
    assert report['products'] == {'shared': True, 'static': False}, report
    assert {name: row['kind'] for name, row in report['artifacts'].items()} == {
        dll.name: 'shared', implib.name: 'import'}, report
    assert not (out.parent / 'abi.json').exists()
    sys.exit(0)

run(cli, 'build', '--crate-type', 'shared')
so = out / 'libdemo.so'
exports = sorted(line.split()[0] for line in run('llvm-nm', '-DgP', '--defined-only', so).splitlines())
assert exports == expected, exports
dynamic = run('llvm-readobj', '--dynamic-table', so)
assert re.search(r'SONAME.*\[libdemo.so\]', dynamic), dynamic
libs = re.findall(r'NEEDED.*\[(.*?)\]', dynamic)
assert libs and set(libs) <= {'libc.so.6', 'libm.so.6', 'ld-linux-x86-64.so.2'}, libs
