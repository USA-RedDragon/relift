#!/usr/bin/env bash
# Run from launcher/. Pass the arm64 cdylib, an empty staging folder and an output APK.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")/.." && pwd)
so=$(realpath "$1")
stage=$(realpath -m "$2")
out=$(realpath -m "$3")
: "${ANDROID_HOME:?}" "${KEYSTORE:?}" "${STORE_PASSWORD:?}" "${KEY_ALIAS:?}"
tools=$ANDROID_HOME/build-tools/${BUILD_TOOLS:-36.0.0}
jar=$ANDROID_HOME/platforms/android-36/android.jar
mkdir "$stage"
# BEGIN launcher font notices
mkdir -p "$stage/assets"
cp -R "$here/licenses" "$stage/assets/licenses"
# END launcher font notices
mkdir -p "$stage/classes" "$stage/lib/arm64-v8a"
cp "$so" "$stage/lib/arm64-v8a/librelift_launcher.so"
python3 - "$stage" <<'PY'
import os, pathlib, sys
manifest = pathlib.Path('android/AndroidManifest.xml').read_text()
if os.getenv('LAUNCHER_DEBUG') == '1':
    manifest = manifest.replace('package="dev.relift.launcher"','package="dev.relift.launcher.test"').replace('dev.relift.launcher.update','dev.relift.launcher.test.update').replace('<application ', '<application android:debuggable="true" ')
(pathlib.Path(sys.argv[1])/'AndroidManifest.xml').write_text(manifest)
PY
"$tools/aapt2" compile --dir android/res -o "$stage/resources.zip"
"$tools/aapt2" link -A "$stage/assets" -I "$jar" "$stage/resources.zip" --manifest "$stage/AndroidManifest.xml" --min-sdk-version 28 \
    --target-sdk-version 36 --version-code "${VERSION_CODE:?}" --version-name "${RELIFT_LAUNCHER_VERSION:?}" -o "$stage/base.apk"
javac --release 11 -cp "$jar" -d "$stage/classes" android/*.java
"$tools/d8" --min-api 28 --lib "$jar" --output "$stage" "$stage"/classes/dev/relift/launcher/*.class
(cd "$stage" && zip -q base.apk classes.dex lib/arm64-v8a/librelift_launcher.so)
"$tools/zipalign" -f -P 16 4 "$stage/base.apk" "$stage/aligned.apk"
"$tools/apksigner" sign --ks "$KEYSTORE" --ks-key-alias "$KEY_ALIAS" --ks-pass env:STORE_PASSWORD \
    --out "$out" "$stage/aligned.apk"
"$tools/apksigner" verify "$out"
