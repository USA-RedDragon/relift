import sys
from pathlib import Path


def check(path):
    data = Path(path).read_bytes()
    for prefix in (b'/tmp/', b'/home/'):
        if prefix in data:
            raise ValueError(f'{path}: forbidden path prefix {prefix.decode()} at byte {data.index(prefix)}')


if __name__ == '__main__':
    for name in sys.argv[1:]:
        check(name)
