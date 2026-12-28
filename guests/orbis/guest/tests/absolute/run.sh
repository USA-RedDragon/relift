#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
cd "$here/../../../../.."
w=$(mktemp -d)
trap 'rm -rf -- "$w"' EXIT
export RELIFT_TEST_ABSOLUTE=1 RELIFT_REPORT_DIR="$w/reports"
cargo test --locked -p relift-orbis --test relative_register relocated_absolute_dispatch_keeps_its_runtime_load -- --exact --nocapture > "$w/fixture"
python3 - "$w" <<'PY'
import json, pathlib, sys
out = pathlib.Path(sys.argv[1])
for line in (out / "fixture").read_text().splitlines():
    key, _, value = line.partition("=")
    if key == "source":
        name, text = json.loads(value)
        assert pathlib.Path(name).name == name
        (out / name).write_text(text)
    elif key == "image":
        (out / "image.bin").write_bytes(bytes(json.loads(value)))
    elif key == "pointer_entries":
        print(line)
PY
cd runtime
make -s BUILD="$w/lib" "$w/lib/librelift_core.a" "$w/lib/librelift_x64.a"
clang -std=gnu11 -O2 -Icore/include -Icore -Icpus/x64/include -Icpus/x64 -I"$w" \
    "$here/dispatch.c" "$w"/*.c -Wl,--start-group "$w/lib/librelift_x64.a" \
    "$w/lib/librelift_core.a" -Wl,--end-group -lpthread -lm -ldl -o "$w/check"
"$w/check" "$w/image.bin" 2>&1 | tee "$w/result"
grep -Fxq 'kind: missed code' "$w/result"
grep -Fxq 'transfer: jump' "$w/result"
grep -q '^site: 0x800014 ' "$w/result"
grep -q '^target: 0x800018 ' "$w/result"