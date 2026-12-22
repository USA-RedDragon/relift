#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
[ "$(uname -s)" = Linux ]
: "${WINEPREFIX:?set a private Wine prefix}"
: "${RELIFT:?set the relift binary}"
export LIFT_FLAGS=${LIFT_FLAGS-}
work=$(mktemp -d "${1%/}/wx.XXXXXXXX")
cd "$work"
work=$(pwd)
mkdir native
zig cc -target x86_64-windows-gnu -O1 -nostdlib -shared -Wl,--entry=entry -x c "$here/wx/fixture.src" -o fixture.dll
for src in "$here"/wx/*.c; do
    name=$(basename "$src" .c)
    case " ${WX_PROGRAMS:-$name} " in *" $name "*) ;; *) continue ;; esac
    zig cc -target x86_64-windows-gnu -O1 -c "$src" -o "$name.o"
    zig cc -target x86_64-windows-gnu -nostdlib -Wl,--entry=entry "$name.o" -lkernel32 -o "native/$name.exe"
done
set -- native/*.exe
[ -f "$1" ] || { echo 'no Windows W^X probes selected' >&2; exit 1; }
"$here/lift.sh" "$work/native" "$work/lifted"
fail=0
for source in native/*.exe; do
    name=$(basename "$source" .exe)
    status=0
    WINEDEBUG=-all python3 "$here/scan-wx.py" wine "$work/lifted/bin/$name.exe" >"$name.out" 2>"$name.err" || status=$?
    if [ "$status" = 70 ] && printf '%s: ready\n' "$name" | cmp -s - "$name.out" &&
        grep -Fq 'refusing to execute unlifted code' "$name.err"; then
        printf 'ok   %s: host mapping checked; dispatch refused (70)\n' "$name"
    else
        printf 'FAIL %s (exit %s)\n' "$name" "$status" >&2
        cat "$name.err" >&2
        fail=1
    fi
done
exit "$fail"
