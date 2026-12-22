#!/usr/bin/env bash
# Package four programs at once with the pinned AppImage runtime.
. "$(dirname "$0")/lib.sh"

tag=$(python3 -IB -c 'import json; print(json.load(open("relift/licenses/appimage-runtime/manifest.json"))["release_tag"])')
arch=$(uname -m)
python3 -IB scripts/ci/appimage_runtime_files.py --fetch-runtime "$arch" \
  "${XDG_CACHE_HOME:-$HOME/.cache}/relift/sdk/appimage-runtime/$tag/$arch"

dir="$CI_WORK/appimagetool-$APPIMAGETOOL_VERSION"
fetch "https://github.com/AppImage/appimagetool/releases/download/$APPIMAGETOOL_VERSION/appimagetool-x86_64.AppImage" \
  "$APPIMAGETOOL_SHA256" "$dir/appimagetool.AppImage"
if [ ! -x "$dir/bin/appimagetool" ]; then
  chmod +x "$dir/appimagetool.AppImage"
  (cd "$dir" && ./appimagetool.AppImage --appimage-extract >/dev/null)
  mkdir -p "$dir/bin"
  ln -sf "$dir/squashfs-root/AppRun" "$dir/bin/appimagetool"
fi
PATH="$dir/bin:$PATH" cargo test --locked -p relift --test appimage_parallel -- --nocapture
