import subprocess
import sys
from pathlib import Path


TARGET = '--target=x86_64-pc-freebsd12-elf'
KERNEL = {'open', 'write', 'close'}
SOURCE = Path(__file__).resolve().parent


def run(*cmd):
    print('+', *cmd, flush=True)
    subprocess.run(cmd, check=True)


def capture(*cmd):
    print('+', *cmd, flush=True)
    return subprocess.check_output(cmd, text=True)


def main():
    sdk, out = [Path(s).resolve() for s in sys.argv[1:3]]
    name = sys.argv[3] if len(sys.argv) == 4 else 'zero-smoke'
    assert name in {'zero-smoke', 'zero-control', 'zero-groups', 'scale', 'vectors', 'lighting', 'unordered', 'audio-state', 'audio-ajm'}
    kernel = set(KERNEL)
    gnm = set()
    audio = {}
    if name == 'audio-state':
        audio['libSceAudioOut'] = {'sceAudioOut' + x for x in ('Init', 'Open', 'Output', 'GetPortState',
                                                               'GetSystemState', 'GetLastOutputTime', 'Close')}
    if name == 'audio-ajm':
        audio['libSceAjm'] = {'sceAjm' + x for x in ('Initialize', 'ModuleRegister', 'InstanceCreate',
                                                     'BatchJobControlBufferRa', 'BatchStartBuffer', 'BatchWait',
                                                     'InstanceDestroy', 'Finalize')}
    if audio:
        kernel.update({'pthread_create', 'pthread_join', 'sceKernelUsleep', '_exit'})
    elif name != 'zero-smoke':
        kernel.update({'clock_gettime', 'sceKernelAllocateDirectMemory', 'sceKernelGetDirectMemorySize',
                       'sceKernelMapDirectMemory', 'sceKernelMunmap', 'sceKernelReleaseDirectMemory', 'sceKernelUsleep'})
        gnm.update({'sceGnmDrawInitDefaultHardwareState350', 'sceGnmSubmitCommandBuffers', 'sceGnmSubmitDone'})
    out.mkdir()
    names = set()
    for path in [sdk / 'imports.txt', sdk.parent / 'tests/console/imports-extra.txt']:
        for line in path.read_text().splitlines():
            raw = line.split('#', 1)[0].split()
            if len(raw) == 2 and raw[0] == 'libkernel' and raw[1] in kernel:
                names.add(raw[1])
    assert names == kernel, names
    graphics = ''.join(f'libSceGnmDriver {sym}\n' for sym in sorted(gnm))
    manifest = out / 'imports.txt'
    manifest.write_text(''.join(f'libkernel {name}\n' for name in sorted(kernel)) + graphics)
    allowed = kernel | gnm
    for lib, symbols in audio.items():
        allowed.update(symbols)
        manifest.write_text(manifest.read_text() + ''.join(f'{lib} {sym}\n' for sym in sorted(symbols)))
    run(sys.executable, '-IB', sdk / 'gen_stubs.py', manifest, out / 'stubs')
    headers = Path(capture('clang', '-print-resource-dir').strip()) / 'include'
    run('clang', TARGET, '-ffreestanding', '-fno-builtin', '-fno-unwind-tables', '-fno-asynchronous-unwind-tables',
        '-nostdinc', '-isystem', headers, '-I', sdk / 'include', '-fPIC', '-fvisibility=hidden', '-march=btver2',
        '-fshort-wchar', '-O1', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-c', SOURCE / (name + '.c'), '-o', out / 'body.o')
    run('clang', TARGET, '-c', sdk / 'crtlib.S', '-o', out / 'crtlib.o')
    module = out / (name + '.elf')
    run('ld.lld', '--threads=1', '--no-undefined', '-shared', '-Bsymbolic', '--eh-frame-hdr', '--gc-sections', '-z',
        'max-page-size=0x4000', '-T', sdk / 'link.ld', '--export-dynamic-symbol=relift_test_main',
        '-o', module, out / 'body.o', out / 'crtlib.o', *sorted((out / 'stubs').glob('lib*.so')))
    undefined = capture('llvm-nm', '-Du', module)
    defined = capture('llvm-nm', '-D', '--defined-only', module)
    metadata = capture('llvm-readelf', '-hWlSdr', module)
    (out / 'undefined.txt').write_text(undefined)
    (out / 'elf-audit.txt').write_text(defined + metadata)
    assert {line.split()[-1] for line in undefined.splitlines()} == allowed, undefined
    assert any(line.endswith(' T relift_test_main') for line in defined.splitlines()), defined
    assert 'Type:                              DYN' in metadata, metadata
    assert not any(s in metadata for s in ['.tdata', '.tbss', 'DTPMOD', 'INTERP', 'GNU_EH_FRAME']), metadata
    for line in metadata.splitlines():
        if 'PROGBITS' in line and any(s in line for s in ['.eh_frame', '.gcc_except_table']):
            assert int(line.split('PROGBITS', 1)[1].split()[2], 16) == 0, line
    needed = {line.split('[')[1].split(']')[0] for line in metadata.splitlines() if '(NEEDED)' in line}
    assert needed == {'libkernel.so'} | {lib + '.so' for lib in audio} | ({'libSceGnmDriver.so'} if gnm else set()), needed
    print('ELF audit: unsigned ET_DYN; exact named imports; no TLS, unwinder or interpreter')
    run('sha256sum', SOURCE / (name + '.c'), module)


if __name__ == '__main__':
    main()
