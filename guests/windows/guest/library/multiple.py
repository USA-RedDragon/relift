"""Two PE images, independent mods and one project-level lock."""
import hashlib
import os
from pathlib import Path
import subprocess
import sys

src = Path(sys.argv[1])


def run(*args, error=None):
    result = subprocess.run([os.environ['RELIFT'], *args], capture_output=True, text=True)
    if error is None:
        assert result.returncode == 0, result.stderr
    else:
        assert result.returncode and error in result.stderr, result.stderr
    return result.stdout


other = Path('sample.dll').read_bytes() + b'overlay'
Path('other.dll').write_bytes(other)
Path('other.toml').write_text((src / 'api.toml').read_text().replace('winprobe', 'second'))
Path('other-mod.toml').write_text(Path('redirect.toml').read_text().replace('sample', 'other'))
lock = Path('mods.lock')
modules, site = lock.read_text().split('[[site]]')
both = modules + f'other = "{hashlib.sha256(other).hexdigest()}"\n' + '[[site]]' + site
both += '[[site]]' + site.replace('sample', 'other')
lock.write_text(both)
project = Path('relift.toml')
config = f'''[[library]]
namespace = "winprobe"
guest = "windows"
root = "sample.dll"
abi = "{src / 'api.toml'}"
mods = "redirect.toml"

[[library]]
namespace = "second"
guest = "windows"
root = "other.dll"
abi = "other.toml"
mods = "other-mod.toml"
'''
project.write_text(config)
run('build', '--library', 'second', '--crate-type', 'static')
assert Path('build/library/second/libsecond.a').is_file()
assert not Path('build/library/second/libsecond.so').exists()
info = run('info')
assert 'library winprobe' in info and 'library second' in info
run('build', '--library', 'missing', error='unknown library')
run('build', error='--library')
project.write_text(config.replace('"second"', '"winprobe"'))
run('build', '--library', 'winprobe', error='duplicate library')
project.write_text(config)
lock.write_text(both.replace('other = "', 'other = "0'))
run('build', '--library', 'second', error='unpinned library')
lock.write_text(both.replace('other+', 'wrong+'))
run('build', '--library', 'second', error='matching entry')
Path('other.dll').unlink()
run('build', '--library', 'winprobe', '--crate-type', 'static')
print('PE: selected independent libraries and verified their own entry locks')
