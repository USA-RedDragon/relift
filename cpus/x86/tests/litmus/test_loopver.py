#!/usr/bin/env python3
"""Compile and run both paths of a versioned lifted-C CPU fixture."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
TOOL = HERE / "loopver.py"

def run(*args):
    return subprocess.check_output(args, text=True, timeout=30)

assert TOOL.is_file(), "missing lifted-C loop versioner"
with tempfile.TemporaryDirectory(dir=os.environ["TMPDIR"]) as d:
    root = Path(d)
    (root / "relift_prelude.h").write_text("")
    src, out, exe = (root / name for name in ("loop.c", "versioned.c", "loop"))
    src.write_text('''#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "relift_prelude.h"
#define RL_TEXT
#define RL_LIFTED(name) unsigned name(unsigned count, uint8_t *mem)
int rl_guest_mt;
static unsigned ordered, plain;
static uint64_t rl_ldar(uint8_t *mem, unsigned index, unsigned bytes) {
    assert(bytes == 1);
    ++ordered;
    return mem[index];
}
static uint8_t rl_ld8(uint8_t *mem, unsigned index) {
    ++plain;
    return mem[index];
}
RL_TEXT RL_LIFTED(loop)
{
    unsigned i = 0, sum = 0;
    goto L_10;
L_10: {
    sum += rl_ldar(mem, i, 1);
    if (++i < count) goto L_10;
}
L_20: {
    return sum;
}
}
RL_TEXT RL_LIFTED(adjacent)
{
    unsigned i = 0, j = 0, sum = 0;
    goto L_10;
L_10: {
    sum += rl_ldar(mem, i, 1);
    if (++i < count) goto L_10;
#ifdef EXPLICIT_EXIT
    goto L_20;
#endif
}
L_20: {
    sum += rl_ldar(mem, j, 1);
    if (++j < count) goto L_20;
}
L_30: {
    return sum;
}
}
int main(void) {
    uint8_t input[] = {3, 5, 9};
    rl_guest_mt = atoi(getenv("RL_MT"));
    assert(loop(3, input) == 17);
    assert(ordered == (rl_guest_mt ? 3u : 0u));
    assert(plain == (rl_guest_mt ? 0u : 3u));
    ordered = plain = 0;
    unsigned sum = adjacent(3, input);
    fprintf(stderr, "adjacent: mt=%d sum=%u ordered=%u plain=%u\\n",
            rl_guest_mt, sum, ordered, plain);
    assert(sum == 34);
    assert(ordered == (rl_guest_mt ? 6u : 0u));
    assert(plain == (rl_guest_mt ? 0u : 6u));
    return 0;
}
''')
    fixture = src.read_text()
    for explicit in (False, True):
        edge = '\n    goto L_20;' if explicit else ''
        src.write_text(fixture.replace('\n#ifdef EXPLICIT_EXIT\n    goto L_20;\n#endif', edge))
        assert "loops 3 functions 2" in run(sys.executable, TOOL, "stats", src)
        assert run(sys.executable, TOOL, "version", src, out).strip() == "versioned 3 loops"
        run(*shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-O2", out, "-o", exe)
        for mt in ("0", "1"):
            subprocess.run([exe], env={**os.environ, "RL_MT": mt}, check=True, timeout=5)
print("loop versioning: plain and ordered paths both preserve result/counts")
