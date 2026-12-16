#!/bin/sh
# Pass a new output directory. Keep the binaries and readback for inspection.
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir "${1:?expected a new output directory}"
cd "$1"
cache=$PWD/cache
cli() { "${RELIFT:-relift}" --cache-dir "$cache" "$@"; }
compile() { emcc -Os -sSTANDALONE_WASM -sPURE_WASI "$@"; }
expect_exit() {
    expected=$1
    shift
    status=0
    cli run -- "$@" || status=$?
    if [ "$status" != "$expected" ]; then
        echo "expected exit $expected, got $status" >&2
        exit 1
    fi
}

mkdir files data threads
printf 'one\ntwo\nthree\nlast' > 'data/input file'
compile "$src/emcc_files.c" -o files.wasm
(
    cd files
    cli import ../files.wasm
    cli build -j 4
    expect_exit 12 'input file'
    expect_exit 37 --wasi-dir=/work=../data --wasi-env=OUTPUT=count -- 'input file'
    printf '3 input file\n' | cmp - ../data/count
)

compile -pthread "$src/emcc_pthreads.c" -o threads.wasm
wasm-objdump -x threads.wasm > threads.txt
grep -F 'shared <- env.memory' threads.txt
grep -F '<- env.__pthread_create_js' threads.txt
if grep -F '<- wasi.thread-spawn' threads.txt; then
    echo 'emcc now imports WASI thread-spawn; revisit this test' >&2
    exit 1
fi
(
    cd threads
    if cli import ../threads.wasm 2> import.log; then
        echo 'unexpectedly accepted JS pthread imports' >&2
        exit 1
    fi
    grep -F 'unsupported WebAssembly import env.' import.log
)

if [ -z "${RELIFT_WGPU_NATIVE:-}" ]; then
    echo 'Skipping WebGPU: set RELIFT_WGPU_NATIVE to enable it.'
    exit 0
fi
mkdir triangle
emcc -Os --use-port=emdawnwebgpu -c "$src/triangle.c" -o triangle.o
compile triangle.o -o triangle.wasm
cd triangle
cli import ../triangle.wasm
cli build -j 4
cli run -- --wasi-dir=/out=.
python3 - <<'PY'
from collections import Counter
from pathlib import Path

pixels = Path('triangle.rgba').read_bytes()
colors = Counter(zip(*[iter(pixels)] * 4))
print(colors)
if (len(pixels) != 16384 or colors[0, 0, 64, 255] != 2744 or
        colors[255, 127, 0, 255] + colors[255, 128, 0, 255] != 1352):
    raise SystemExit('unexpected triangle coverage or colors')
PY
