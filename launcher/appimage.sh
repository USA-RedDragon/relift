#!/usr/bin/env bash
# Pack a native Linux launcher offline with the same runtime as the CLI.
set -euo pipefail
if [[ $# != 3 ]]; then
    echo 'usage: appimage.sh <relift-launcher> <type-2-runtime> <output.AppImage>' >&2
    exit 2
fi
here=$(cd -- "$(dirname -- "$0")" && pwd)
export ARCH=${ARCH:-$(uname -m)}
digest=$(python3 -IB "$here/../scripts/ci/appimage_runtime_files.py" --runtime-digest "$ARCH")
sidecar=$3.NOTICES.txt
[[ -x $1 && -f $1 && $3 == *.AppImage && ! -e $3 && ! -L $3 && ! -e $sidecar && ! -L $sidecar ]] || {
    echo 'Expected an executable launcher and unused AppImage and notice destinations' >&2
    exit 2
}
work=$(mktemp -d -- "$(dirname -- "$3")/.launcher.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
cp -- "$2" "$work/runtime"
(cd "$work" && printf '%s  runtime\n' "$digest" | sha256sum --check --strict -)
mkdir "$work/AppDir"
# BEGIN launcher font notices
cp -R "$here/licenses" "$work/AppDir/licenses"
# END launcher font notices
# BEGIN AppImage runtime notices
notice="$here/../relift/licenses/appimage-runtime/appimage-runtime-NOTICES.txt"
install -D -m 644 "$notice" "$work/AppDir/usr/share/licenses/relift-launcher/appimage-runtime-NOTICES.txt"
# Keep the notice discoverable next to AppRun after extraction as well.
ln -- "$work/AppDir/usr/share/licenses/relift-launcher/appimage-runtime-NOTICES.txt" \
    "$work/AppDir/appimage-runtime-NOTICES.txt"
# END AppImage runtime notices
install -m 755 "$1" "$work/AppDir/AppRun"
# ARCH selects the stub, but appimagetool will also pack a foreign AppRun.
# Compare ELF magic/class/byte order and e_machine against the verified stub.
if ! cmp -s -n 6 "$work/runtime" "$work/AppDir/AppRun" ||
   ! cmp -s -i 18 -n 2 "$work/runtime" "$work/AppDir/AppRun"; then
    echo "Launcher architecture does not match the $ARCH AppImage runtime" >&2
    exit 2
fi
# Both launcher release runners use Ubuntu 24.04. Inspect the staged ELF's
# imports (including libm), not the static runtime or the packager's libc.
baseline=GLIBC_2.39
required=$(LC_ALL=C readelf -W --version-info -- "$work/AppDir/AppRun" |
    awk '/^Version needs section/ { needs = 1; next }
         /^Version / { needs = 0 }
         needs && $2 == "Name:" && $3 ~ /^GLIBC_[0-9]/ { print $3 }' |
    sort -V | tail -n 1)
if [[ -z $required ]]; then
    echo 'Cannot determine the launcher glibc requirement' >&2
    exit 2
fi
if ! printf '%s\n' "$required" "$baseline" | sort -VC; then
    echo "$required exceeds the launcher baseline $baseline; rebuild on Ubuntu 24.04 or older" >&2
    exit 2
fi
install -m 644 "$here/assets/dev.relift.Launcher.svg" "$here/assets/dev.relift.Launcher.desktop" \
    "$here/../relift/licenses/type2-runtime-LICENSE" "$here/NOTICE" "$here/COPYING" "$work/AppDir/"
magick -background none "$here/assets/dev.relift.Launcher.svg" "$work/AppDir/dev.relift.Launcher.png"
# The scratch parent stays private; the packaged files must be readable by recipients.
chmod -R a+rX "$work/AppDir"
TMPDIR="$work" appimagetool --no-appstream --comp zstd --runtime-file "$work/runtime" \
    --mksquashfs-opt -processors --mksquashfs-opt 1 "$work/AppDir" "$work/launcher.AppImage"
ln -T -- "$work/AppDir/appimage-runtime-NOTICES.txt" "$sidecar"
if ! ln -T -- "$work/launcher.AppImage" "$3"; then
    rm -- "$sidecar"
    exit 1
fi
