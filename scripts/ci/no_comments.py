"""Check C-family and Python comments and standalone shell/build comments."""

import argparse
from bisect import bisect_right
from io import BytesIO
import os
from pathlib import Path
import re
import subprocess
import sys
import tokenize

C_STYLE = set(""".c .h .cc .hh .cpp .hpp .cxx .hxx .m .mm .rs .go .zig .java .kt .kts
.swift .js .mjs .cjs .ts .tsx .jsx .css .glsl .comp .frag .vert .geom .mesh .task .sail
.webidl .ld .s .S""".split())
HASH_STYLE = {".sh", ".bash", ".cmake"}
HASH_NAMES = {"Makefile", "GNUmakefile", "Dockerfile", "CMakeLists.txt"}
TOKEN = re.compile(r"(?P<number>(?<!\w)[0-9][\w.]*(?:'[\w]+)+)|//|/\*|\*/|r(?P<hashes>\#*)\"|R\"(?P<raw>[^\s()\\]{0,16})\(|\"|`|'")
CHAR = re.compile(r"'(?:[^'\\\n]|\\(?:x[0-9a-fA-F]{2}|u\{[0-9a-fA-F_]+\}|.))'")
LEGACY_RAW = re.compile(rb"(?i)\bur(?=['\"])")
HUNK = re.compile(rb"^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@", re.MULTILINE)


def git(*args, input=None):
    return subprocess.run(["git", *args], input=input, stdout=subprocess.PIPE, check=True).stdout


def nul_fields(data):
    return data.split(b"\0")[:-1]


def language(path):
    if path.suffix in C_STYLE:
        return "c"
    if path.suffix == ".py":
        return "python"
    if path.suffix in HASH_STYLE or path.name in HASH_NAMES:
        return "hash"
    return None


def quoted_end(text, start, delimiter):
    while (end := text.find(delimiter, start)) != -1:
        escape = end
        while escape and text[escape - 1] == "\\":
            escape -= 1
        if (end - escape) % 2 == 0:
            return end + 1
        start = end + 1
    return len(text)


def block_end(text, start, nested):
    depth = 1
    pattern = re.compile(r"/\*|\*/" if nested else r"\*/")
    for match in pattern.finditer(text, start):
        depth += 1 if match[0] == "/*" else -1
        if depth == 0:
            return match.end()
    return len(text)


def c_comments(text, suffix):
    newlines = [match.start() for match in re.finditer("\n", text)]
    cursor = 0
    while match := TOKEN.search(text, cursor):
        start = match.start()
        cursor = match.end()
        value = match[0]
        if value == "//" and suffix != ".css":
            cursor = text.find("\n", cursor)
            if cursor < 0:
                cursor = len(text)
            doc = text.startswith("//!", start) or (
                text.startswith("///", start) and not text.startswith("////", start)
            )
            if not doc:
                yield 1 + bisect_right(newlines, start)
        elif value == "/*":
            cursor = block_end(text, cursor, suffix in {".rs", ".swift", ".sail"})
            doc = text.startswith("/*!", start) or (
                text.startswith("/**", start) and not text.startswith(("/***", "/**/"), start)
            )
            if not doc:
                yield from range(1 + bisect_right(newlines, start), 2 + bisect_right(newlines, cursor - 1))
        elif match["hashes"] is not None:
            hashes = match["hashes"]
            if suffix == ".rs":
                end = text.find('"' + hashes, cursor)
                cursor = len(text) if end < 0 else end + 1 + len(hashes)
            else:
                cursor = quoted_end(text, cursor, '"')
        elif match["raw"] is not None:
            delimiter = ")" + match["raw"] + '"'
            end = text.find(delimiter, cursor)
            cursor = len(text) if end < 0 else end + len(delimiter)
        elif value == "'" and suffix == ".rs":
            if literal := CHAR.match(text, start):
                cursor = literal.end()
        elif value in {'"', "'", "`"}:
            cursor = quoted_end(text, cursor, value)


def python_comment_lines(data):
    """Treat the Python 2 Unicode-raw prefix as raw for comment tokenization."""
    compatible = LEGACY_RAW.sub(b"r", data)
    for token in tokenize.tokenize(BytesIO(compatible).readline):
        if token.type == tokenize.COMMENT and not (token.start[0] == 1 and token.string.startswith("#!")):
            yield token.start[0]


def comment_lines(path, kind, data=None):
    if data is None:
        data = path.read_bytes()
    if kind == "python":
        yield from python_comment_lines(data)
    else:
        text = data.decode("utf-8", errors="surrogateescape")
        if kind == "c":
            yield from c_comments(text, path.suffix)
        else:
            for number, line in enumerate(text.split("\n"), 1):
                if line.lstrip().startswith("#") and not line.lstrip().startswith("#!"):
                    yield number


def tracked_paths():
    for entry in nul_fields(git("ls-files", "--stage", "-z")):
        info, name = entry.split(b"\t", 1)
        if info.startswith((b"100644 ", b"100755 ")):
            yield name


def added_paths(base):
    fields = iter(nul_fields(git("diff", "--name-status", "-z", "--find-renames", "--diff-filter=ACMR", base, "--")))
    for status in fields:
        old = next(fields)
        if status.startswith((b"R", b"C")):
            yield next(fields), old
        else:
            yield old, old


def added_lines(base, name, old):
    paths = [os.fsdecode(name)]
    if old != name:
        paths.append(os.fsdecode(old))
    diff = git("--literal-pathspecs", "diff", "--no-ext-diff", "--no-textconv", "--text", "--no-color",
               "--unified=0", "--find-renames", base, "--", *paths)
    for old_start, old_length, start, length in HUNK.findall(diff):
        first = int(start)
        previous = int(old_start)
        yield (range(first, first + (int(length) if length else 1)),
               range(previous, previous + (int(old_length) if old_length else 1)))


def exempt_paths(names):
    if not names:
        return set()
    values = nul_fields(git("check-attr", "--cached", "--stdin", "-z",
                            "linguist-generated", "linguist-vendored",
                            input=b"\0".join(names) + b"\0"))
    return {name for name, value in zip(values[::3], values[2::3]) if value in (b"set", b"true")}


def main():
    parser = argparse.ArgumentParser(description="Find ordinary code comments in tracked source.")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--all", action="store_true", help="inventory every tracked source file")
    mode.add_argument("--base", help="report only comment lines added relative to this tree")
    args = parser.parse_args()
    os.chdir(os.fsdecode(git("rev-parse", "--show-toplevel").removesuffix(b"\n")))
    paths = {name: (Path(os.fsdecode(name)), None) for name in tracked_paths()}
    if args.base:
        base = os.fsdecode(git("rev-parse", "--verify", "--end-of-options", args.base + "^{tree}").strip())
        paths = {name: (paths[name][0], old) for name, old in added_paths(base) if name in paths}
    sources = {name: (path, old, kind) for name, (path, old) in paths.items() if (kind := language(path))}
    exempt = exempt_paths(sources)
    found = 0
    unreadable = 0
    for name, (path, old, kind) in sorted(sources.items()):
        if name in exempt or path.is_symlink():
            continue
        ranges = list(added_lines(base, name, old)) if old is not None else None
        if ranges == []:
            continue
        try:
            lines = set(comment_lines(path, kind))
            if ranges is not None:
                previous_lines = set()
                if any(previous for _, previous in ranges):
                    old_data = git("show", base + ":" + os.fsdecode(old))
                    previous_lines = set(comment_lines(Path(os.fsdecode(old)), kind, old_data))
                allowed = {new for added, previous in ranges
                           for new, prior in zip(added, previous) if prior in previous_lines}
        except (OSError, SyntaxError, tokenize.TokenError) as error:
            print(f"{path}: cannot scan source: {error}", file=sys.stderr)
            unreadable += 1
            continue
        for line in sorted(lines):
            if ranges is None or (line not in allowed and any(line in added for added, _ in ranges)):
                print(f"{path}:{line}: ordinary code comment")
                found += 1
    print(f"{found} ordinary comment line(s) from {len(sources) - len(exempt)} tracked source files.", file=sys.stderr)
    print(f"{len(exempt)} marked generated or vendored; {unreadable} scan error(s).", file=sys.stderr)
    if found and not args.all:
        print("Remove the comment or ask a maintainer to review whether it is necessary.", file=sys.stderr)
    return 2 if unreadable else int(found != 0)


if __name__ == "__main__":
    sys.exit(main())
