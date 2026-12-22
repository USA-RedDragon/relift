#!/usr/bin/env bash
set -euo pipefail
mode=${1:?expected elf, pe or appimage}
artifact=$(realpath "${2:?expected an artifact}")
shift 2
work=$(mktemp -d)
cleanup() {
  if [[ $mode == pe && ${WINEPREFIX-} == "$work/wine" && -d $WINEPREFIX ]]; then
    timeout 5 "$wineserver" -k || true
  fi
  rm -rf -- "$work"
}
trap cleanup EXIT
qemu=(timeout -k 5 90 qemu-x86_64 -cpu qemu64)
unset QEMU_CPU QEMU_SET_ENV QEMU_UNSET_ENV
cd "$work"
case $mode in
  elf)
    "${qemu[@]}" "$artifact" "$@"
    ;;
  appimage)
    offset=$("${qemu[@]}" "$artifact" --appimage-offset)
    [[ $offset =~ ^[1-9][0-9]*$ ]]
    "${qemu[@]}" "$artifact" --appimage-extract AppRun >/dev/null
    "${qemu[@]}" "$work/squashfs-root/AppRun" "$@"
    ;;
  pe)
    unset WINEARCH
    export WINEPREFIX=$work/wine WINEDEBUG=-all
    export WINEDLLOVERRIDES='mscoree,mshtml=d'
    wine64=${RELIFT_WINE64:-/usr/lib/wine/wine64}
    wineserver=${RELIFT_WINESERVER:-/usr/lib/wine/wineserver64}
    if [[ ! -x $wineserver ]]; then wineserver=$(command -v wineserver); fi
    for kind in good avx2; do
      code='int entry(void) { return 0; }'
      if [[ $kind == avx2 ]]; then
        code='int entry(void) { __asm__ volatile("vpxor %ymm0, %ymm0, %ymm0"); return 0; }'
      fi
      printf '%s\n' "$code" | clang --target=x86_64-pc-windows-msvc -march=x86-64 -x c -c - -o "$kind.obj"
      lld-link /machine:x64 /nodefaultlib /entry:entry /subsystem:console /out:"$kind.exe" "$kind.obj"
    done
    timeout 90 "$wine64" "$work/good.exe" >&2
    timeout 10 "$wineserver" -k || true
    timeout 10 "$wineserver" -w
    export WINELOADERNOEXEC=1
    "${qemu[@]}" "$wine64" "$work/good.exe"
    if "${qemu[@]}" "$wine64" "$work/avx2.exe" >probe.log 2>&1; then
      printf 'Wine executed the AVX2 probe: QEMU CPU enforcement did not reach PE code\n' >&2
      exit 1
    fi
    grep -Fi 'illegal instruction' probe.log >&2 || { cat probe.log >&2; exit 1; }
    "${qemu[@]}" "$wine64" "$artifact" "$@"
    ;;
  *) printf 'unknown artifact mode: %s\n' "$mode" >&2; exit 2 ;;
esac
