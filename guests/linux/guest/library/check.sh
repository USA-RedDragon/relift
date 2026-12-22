#!/bin/sh
# Run in a fresh work directory. RELIFT must be an absolute path.
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
cd "$1"
"${AARCH64_GCC:-aarch64-linux-gnu-gcc}" -shared -nostdlib -O2 -fPIC -Wl,-z,now -o counter.so "$src/counter.c"
readelf -h counter.so | grep 'Entry point.*0x0$'
readelf -Wr counter.so | grep R_AARCH64_RELATIVE
readelf -WS counter.so | grep '\.bss '
sed '/^notify =/d' "$src/api.toml" > denied.toml
if "$RELIFT" import --as library --abi denied.toml counter.so 2>denied.err; then exit 1; fi
grep 'unsupported import notify' denied.err
"$RELIFT" import --as library --abi "$src/api.toml" counter.so
"$RELIFT" info
if "$RELIFT" run 2>run.err; then exit 1; fi
grep 'header' run.err
"$RELIFT" build --crate-type shared,static --progress json 2>progress.log || { cat progress.log >&2; exit 1; }
grep -q 'discovering code' progress.log
python3 - <<'PY'
import json
events = [json.loads(line) for line in open('progress.log') if line.startswith('{')]
rows = [e for e in events if e['stage'] == 'discover']
assert rows and rows[0]['done'] == 0 and rows[-1]['done'] is None, events
assert any(e['done'] for e in rows) and all(e['total'] is None for e in rows), events
PY
cd build/library/demo
nm -D --defined-only libdemo.so
readelf -d libdemo.so | grep NEEDED
if nm -D --defined-only libdemo.so | awk '{print $3}' | grep -v '^demo_'; then exit 1; fi
if readelf -d libdemo.so | grep NEEDED | grep -Ev '\[(libc|libm|ld-linux)[.-]'; then exit 1; fi
cc -Wall -Werror -I. "$src/host.c" -DDYNAMIC -ldl -o dynamic
./dynamic
cc -Wall -Werror -I. "$src/host.c" libdemo.a -lm -pthread -o direct
./direct
c++ -std=c++11 -Wall -Werror -fsyntax-only -x c++ demo.h
if nm -g libdemo.a | grep -E '(__start_relift|__stop_relift| rl_| linux_)'; then exit 1; fi
first=$PWD
cd ../../..
mkdir second
cd second
sed 's/namespace = "demo"/namespace = "second"/' "$src/api.toml" > second.toml
"$RELIFT" import --as library --abi second.toml ../counter.so
"$RELIFT" build --crate-type static
test ! -e build/library/second/libsecond.so
python3 - <<'PY'
import json
r = json.load(open('build/library/second/abi.json'))
assert set(r['artifacts']) == {'libsecond.a'}
c = r['capabilities']
assert c['guest_abi'] == 'AAPCS64' and c['parameters'] == ['u64']
assert c['vulkan'] is None and c['import_signature'] == 'u64(u64)'
assert r['abi']['imports'] == {'notify': 'u64(u64)'}
PY
cc -Wall -Werror -I"$first" -Ibuild/library/second "$src/isolation.c" -Wl,--whole-archive "$first/libdemo.a" build/library/second/libsecond.a -Wl,--no-whole-archive -lm -pthread -o isolation
./isolation
mkdir ../tls
cd ../tls
"${AARCH64_GCC:-aarch64-linux-gnu-gcc}" -shared -nostdlib -O2 -fPIC -ftls-model=initial-exec -o thread.so "$src/thread.c"
readelf -Wr thread.so | grep TLS_TPREL
"$RELIFT" import --as library --abi "$src/thread.toml" thread.so
"$RELIFT" build
cc -Wall -Werror -Ibuild/library/probe "$src/thread_host.c" build/library/probe/libprobe.a -lm -pthread -o thread_host
./thread_host
if [ "$(uname -m)" = x86_64 ]; then
    sh "$src/sysv.sh" ../sysv
    sh "$src/version.sh" ../version
    sh "$src/streams.sh" ../streams
    sh "$src/lookup.sh" ../lookup
    sh "$src/widefmt.sh" ../widefmt
    sh "$src/scalar.sh" ../scalar
    sh "$src/bytes.sh" ../bytes
    sh "$src/once.sh" ../once
    sh "$src/locale.sh" ../locale
fi
