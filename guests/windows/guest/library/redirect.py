"""Pin the sample DLL's exported function from the unmodified build."""
import hashlib
import json
import struct
from pathlib import Path

image = Path("sample.dll").read_bytes()
abi = json.loads(Path("build/library/winprobe/abi.json").read_text())
rva = abi["inventory"]["ask"] - 0x10000
pe = struct.unpack_from("<I", image, 60)[0]
count = struct.unpack_from("<H", image, pe + 6)[0]
sections = pe + 24 + struct.unpack_from("<H", image, pe + 20)[0]
for index in range(count):
    start, size, offset = struct.unpack_from("<III", image, sections + index * 40 + 12)
    if start + 16 <= rva and rva + 20 <= start + size:
        pos = rva - start + offset
        break
else:
    raise AssertionError("no section contains ask")
site = hashlib.sha256(image[pos - 16 : pos + 20]).hexdigest()
Path("redirect.toml").write_text(f'''name = "probe"
module = "sample"
[[redirect]]
rva = {rva:#x}
import = "late.dll!later"
''')
Path("mods.lock").write_text(f'''version = 1
[modules]
sample = "{hashlib.sha256(image).hexdigest()}"
[[site]]
mod = "probe"
kind = "entry"
at = "sample+{rva:#x}"
sha256 = "{site}"
''')
