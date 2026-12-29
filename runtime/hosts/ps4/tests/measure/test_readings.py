import resource
import shutil
import subprocess
import sys
from pathlib import Path

SRC = Path(__file__).resolve().parent


def main(prefix):
    from check_readings import vectors
    assert vectors(1, 5)[2] == 0x80000000
    if prefix == 'lighting':
        from check_readings import same, lighting
        assert same(0x7f800001, 0xffc12345) and not same(0x7f800000, 0xffc12345)
        assert not same(0x80000000, 0)
        assert all(lighting(g, 0)[2] == 0x40000000 for g in range(30))
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    for fault, file, old, new, needle in [
        ('shared', 'readings.h', 'dispatch(fd, base, programs + g * 128', 'dispatch(fd, base, programs', 'mem[8]'),
        ('changed', 'readings.h', 'int rc = dispatch(', 'if (g == 1) programs[3] ^= 1;\n        int rc = dispatch(', 'memcmp(snapshot'),
        ('wait', 'dispatch.h', '*p++=0xc0004600; *p++=0x407;', '', 'mem[30]'),
        ('marker', 'dispatch.h', 'if (marker && out[words - 2] != marker) return 6;', '', 'want[mode]'),
    ]:
        root = Path(fault + '-mutation').resolve()
        root.mkdir()
        for n in ('good', 'wrong', 'failed', 'timeout', 'done', 'guard', 'unwritten', 'marker'):
            (root / n).mkdir()
        for name in ('dispatch.h', 'readings.h', prefix + '.c'):
            shutil.copyfile(SRC / name, root / name)
        data = (root / file).read_text()
        assert data.count(old) == 1
        (root / file).write_text(data.replace(old, new))
        flags = ['clang', '-Wall', '-Wextra', '-Werror', '-I', SRC / '../../sdk/include']
        subprocess.run(flags + ['-Dopen=ps_open', '-Dclock_gettime=ps_clock', '-c', prefix + '.c', '-o', 'body.o'], cwd=root, check=True)
        subprocess.run(flags + ['-no-pie', SRC / 'test_readings.c', 'body.o', '-o', 'test'], cwd=root, check=True)
        result = subprocess.run(['./test', prefix], cwd=root, capture_output=True, text=True)
        assert result.returncode == -6 and needle in result.stderr, result
        print(fault, result.returncode, needle)
    root = Path('changed-record')
    shutil.copytree('good', root)
    target = root / (prefix + '-results.txt')
    lines = target.read_bytes().splitlines(keepends=True)
    parts = lines[1].split(b' ')
    parts[10] = b'01020304'
    cmd = [sys.executable, '-B', SRC / 'check_readings.py', prefix, root]
    for expect in [1, 0]:
        if not expect:
            parts[11] = b'fefdfcfb'
        lines[1] = b' '.join(parts)
        target.write_bytes(b''.join(lines))
        run = subprocess.run(cmd, capture_output=True, text=True)
        assert run.returncode == expect
        assert 'altered record' in run.stderr if expect else '01020304' in run.stdout and 'other' in run.stdout
        print('altered record' if expect else 'unexpected intact result', run.returncode)


if __name__ == '__main__':
    main(sys.argv[1])
