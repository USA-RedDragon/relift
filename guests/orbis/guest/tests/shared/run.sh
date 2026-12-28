#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
cd "$here/../../../../.."
w=$(mktemp -d)
trap 'rm -rf -- "$w"' EXIT
export RELIFT_TEST_CONTINUATIONS=1 RELIFT_REPORT_DIR="$w/reports"
cargo test --locked -p relift-orbis --test relative_register shared::continuation_sharing_preserves_dispatch -- --exact --nocapture > "$w/fixture"
python3 - "$w" <<'PY'
import json, pathlib, sys
out = pathlib.Path(sys.argv[1])
for line in (out / "fixture").read_text().splitlines():
    if line.startswith("source="):
        mode, name, text = json.loads(line[7:])
        assert mode in ("full", "shared") and pathlib.Path(name).name == name
        (out / mode).mkdir(exist_ok=True)
        (out / mode / name).write_text(text)
PY
cd runtime
make -s BUILD="$w/lib" "$w/lib/librelift_core.a" "$w/lib/librelift_x64.a"
for mode in full shared; do
    clang -std=gnu11 -O1 -Icore/include -Icore -Icpus/x64/include -Icpus/x64 -I"$w/$mode" \
        "$here/dispatch.c" "$w/$mode"/*.c -Wl,--start-group "$w/lib/librelift_x64.a" \
        "$w/lib/librelift_core.a" -Wl,--end-group -lpthread -lm -ldl -o "$w/$mode/check"
    (cd "$w/$mode"
    for i in {0..17}; do
        for u in 0 1; do
            ./check "$i" "$u" 2>diag
            if ((i >= 16)); then
                grep -Fxq 'kind: missed code' diag
                grep -Fxq 'transfer: jump' diag
            fi
        done
    done) > "$w/$mode/result"
done
cmp "$w/full/result" "$w/shared/result"
