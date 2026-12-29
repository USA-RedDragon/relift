#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."

command -v clang llvm-profdata ld64.lld file >/dev/null
scratch=$(mktemp -d)
trap 'rm -rf -- "$scratch"' EXIT
export SDK_PROBE=$scratch SDK_CLANG
SDK_CLANG=$(command -v clang)
mkdir -p "$scratch/bin" "$scratch/sdk/usr/lib"
ln -s "$(command -v llvm-profdata)" "$scratch/bin/llvm-profdata"
printf '%s\n' 'int main(void) { return 0; }' > "$scratch/link.c"
cat > "$scratch/bin/uname" <<'SH'
#!/bin/sh
if [ "$*" = -s ]; then printf '%s\n' Darwin; else exec /usr/bin/uname "$@"; fi
SH
cat > "$scratch/bin/xcrun" <<'SH'
#!/bin/sh
case "$*" in
  '--find clang') printf '%s\n' "$SDK_PROBE/bin/clang" ;;
  '--find llvm-profdata') printf '%s\n' "$SDK_PROBE/bin/llvm-profdata" ;;
  '--sdk macosx --show-sdk-path') printf '%s\n' "$SDK_PROBE/sdk" ;;
  *) exit 2 ;;
esac
SH
cat > "$scratch/bin/clang" <<'SH'
#!/usr/bin/env bash
set -euo pipefail
sysroot=() native=()
while (($#)); do
  if [[ $1 == -isysroot ]]; then
    sysroot=(-isysroot "$2")
    shift 2
  else
    native+=("$1")
    shift
  fi
done
"$SDK_CLANG" --target=arm64-apple-macos13 -fuse-ld=lld "${sysroot[@]}" "$SDK_PROBE/link.c" -o "$SDK_PROBE/macho"
exec "$SDK_CLANG" "${native[@]}"
SH
chmod +x "$scratch/bin/"{uname,xcrun,clang}
export PATH="$scratch/bin:$PATH"
unset SDKROOT GITHUB_PATH
if bash scripts/ci/clang-profile-preflight.sh > "$scratch/missing" 2>&1; then
  printf '%s\n' 'Clang PGO preflight unexpectedly accepted an SDK without libSystem.tbd' >&2
  exit 1
fi
grep -F 'has no libSystem.tbd' "$scratch/missing"
cat > "$scratch/sdk/usr/lib/libSystem.tbd" <<'TBD'
--- !tapi-tbd
tbd-version: 4
targets: [ arm64-macos ]
install-name: '/usr/lib/libSystem.B.dylib'
exports:
  - targets: [ arm64-macos ]
    symbols: [ _sdk_fixture_symbol ]
...
TBD
bash scripts/ci/clang-profile-preflight.sh
file "$scratch/macho" | grep -E 'Mach-O 64-bit (executable arm64|arm64 executable)'
printf '%s\n' 'Clang profile preflight SDK link and profile merge passed'
