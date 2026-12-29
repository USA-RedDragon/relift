import argparse
import os
from pathlib import Path
import re


FOLD = bytes(range(256)).lower().replace(b'\\', b'/')
WEB_URL = re.compile(
    rb'https?://(?:[a-z0-9](?:[a-z0-9.-]*[a-z0-9])?\.?|\[[0-9a-f:.]+\])'
    rb'(?::[0-9]+)?(?:/[-a-z0-9._~!$&()*+,;=:@%/]*)?',
    re.IGNORECASE,
)


def main():
    parser = argparse.ArgumentParser(description='Reject host paths in a native CLI binary.')
    parser.add_argument('binary', type=Path)
    parser.add_argument('--host-root', action='append', default=[])
    args = parser.parse_args()
    prefixes = [b'/home/', b'/users/', b'/root/']
    for root in args.host_root:
        prefix = os.fsencode(root).translate(FOLD).rstrip(b'/')
        if not prefix or not Path(root).is_absolute():
            parser.error('host roots must be absolute non-root paths')
        prefixes.append(prefix + b'/')
    raw = args.binary.read_bytes()
    artifact = raw.translate(FOLD)
    hits = sum(artifact.count(prefix) for prefix in prefixes)
    for match in WEB_URL.finditer(raw):
        url = match[0].lower()
        hits -= sum(url.count(prefix) for prefix in prefixes)
    print(f'Native CLI host-path matches: {hits}')
    return int(hits != 0)


if __name__ == '__main__':
    raise SystemExit(main())
