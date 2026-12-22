"""Stage the pinned wasi-libc notices before generating the toolchain manifest."""
import hashlib
import io
from pathlib import Path
import re
import sys
import tarfile


# LICENSE refers to both standalone documents and notices in the sources.
# Keep the original subtrees, except for a dot the notice reader treats as
# an unknown extension. The POSIX test suite isn't built or distributed.
DOCUMENTS = (
    'LICENSE', 'LICENSE-APACHE', 'LICENSE-APACHE-LLVM', 'LICENSE-MIT',
    'libc-bottom-half/cloudlibc/LICENSE', 'libc-top-half/musl/COPYRIGHT',
    'fts/musl-fts/COPYING', 'fts/musl-fts/NOTICE.wasi-libc.md',
    'tools/wasi-headers/LICENSE',
)
PACK_DOCUMENTS = {name: name.replace('NOTICE.wasi-libc.md', 'NOTICE-wasi-libc.md')
                  for name in DOCUMENTS}
SOURCE_NOTICE = 'NOTICE-source.txt'
PACK_NOTICES = (*PACK_DOCUMENTS.values(), SOURCE_NOTICE)
COMMENTS = re.compile(rb'/\*.*?\*/|(?://[^\n]*\n)+', re.S)
TERMS = re.compile(rb'copyright|permission is|redistribution and|public domain|licen[cs]e', re.I)
# musl keeps conversion and optimization credits separate from the Sun grant.
MATH_CREDITS = (b'Conversion to float by ', b'Converted to long double by ')


def stage(archive, digest, commit, destination):
    raw = Path(archive).read_bytes()
    if hashlib.sha256(raw).hexdigest() != digest:
        raise ValueError('wasi-libc archive checksum mismatch')
    root = 'wasi-libc-' + commit + '/'
    dest = Path(destination)
    dest.mkdir(parents=True)
    with tarfile.open(fileobj=io.BytesIO(raw), mode='r:gz') as source:
        for name, output in PACK_DOCUMENTS.items():
            target = dest / output
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(source.extractfile(root + name).read())

        # Include allocator headers and musl's file-specific grants (TRE,
        # qsort, math, etc.). Group identical comments, not similar grants.
        # This inventory covers the pinned library sources, not just objects
        # pulled into a particular link. Review the comments on a pin change.
        notices = {}
        for member in source:
            name = member.name[len(root):]
            if (not member.isfile() or not member.name.startswith(root)
                    or name.startswith('test/') or not name.endswith(('.c', '.h', '.S', '.inc'))):
                continue
            for comment in COMMENTS.findall(source.extractfile(member).read()):
                if TERMS.search(comment) or (name.startswith('libc-top-half/musl/src/math/')
                                             and any(text in comment for text in MATH_CREDITS)):
                    notices.setdefault(comment, []).append(name)
        with (dest / SOURCE_NOTICE).open('wb') as out:
            out.write(f'wasi-libc {commit} — source notices\n'.encode())
            for comment, names in notices.items():
                out.write(b'\n' + '\n'.join(names).encode() + b'\n' + comment + b'\n')


if __name__ == '__main__':
    stage(*sys.argv[1:])
