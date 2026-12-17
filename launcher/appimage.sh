#!/usr/bin/env bash
# Pack a native Linux launcher offline with the same runtime as the CLI.
set -euo pipefail
if [[ $# != 3 ]]; then
    echo 'usage: appimage.sh <relift-launcher> <type-2-runtime> <output.AppImage>' >&2
    exit 2
fi
here=$(cd -- "$(dirname -- "$0")" && pwd)
export ARCH=${ARCH:-$(uname -m)}
case "$ARCH" in
    x86_64) digest=2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d ;;
    aarch64) digest=00cbdfcf917cc6c0ff6d3347d59e0ca1f7f45a6df1a428a0d6d8a78664d87444 ;;
    *) echo "No pinned runtime for $ARCH" >&2; exit 2 ;;
esac
printf '%s  %s\n' "$digest" "$2" | sha256sum --check --strict -
[[ -x $1 && -f $1 && $3 == *.AppImage && ! -e $3 && ! -L $3 ]] || {
    echo 'Expected an executable launcher and an unused .AppImage destination' >&2
    exit 2
}
work=$(mktemp -d -- "$(dirname -- "$3")/.launcher.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
mkdir "$work/AppDir"
# BEGIN launcher font notices
cp -R "$here/licenses" "$work/AppDir/licenses"
# END launcher font notices
install -m 755 "$1" "$work/AppDir/AppRun"
install -m 644 "$here/assets/dev.relift.Launcher.svg" "$here/assets/dev.relift.Launcher.desktop" \
    "$here/../relift/licenses/type2-runtime-LICENSE" "$work/AppDir/"
magick -background none "$here/assets/dev.relift.Launcher.svg" "$work/AppDir/dev.relift.Launcher.png"
appimagetool --no-appstream --comp zstd --runtime-file "$2" "$work/AppDir" "$work/launcher.AppImage"
ln -- "$work/launcher.AppImage" "$3"
