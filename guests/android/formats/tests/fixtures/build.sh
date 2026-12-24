#!/bin/sh
set -eu
<<<<<<< HEAD

here=$(cd "$(dirname "$0")" && pwd)
bt=${ANDROID_BUILD_TOOLS:-/opt/android-sdk/build-tools/36.0.0}
lib=${ANDROID_JAR:-/opt/android-sdk/platforms/android-36/android.jar}
work=${TMPDIR:-$here}/dexfx.$$
mkdir -p "$work/classes"
trap 'rm -rf "$work"' EXIT

javac --release 11 -g -d "$work/classes" "$here"/java/fx/*.java
find "$work/classes" -name '*.class' | sort > "$work/list"

for api in 26 21; do
    out="$work/out$api"
    mkdir -p "$out"
    "$bt/d8" --lib "$lib" --min-api "$api" --output "$out" $(cat "$work/list")
    cp "$out/classes.dex" "$here/fx-api$api.dex"
done
out="$work/custom"
mkdir -p "$out"
"$bt/d8" --lib "$lib" --min-api 26 --no-desugaring --output "$out" "$work"/classes/fx/Lambdas*.class
cp "$out/classes.dex" "$here/fx-custom.dex"
ls -l "$here"/fx-api*.dex
=======
here=$(cd "$(dirname "$0")" && pwd)
sdk=${ANDROID_SDK:-/opt/android-sdk}
bt=$sdk/build-tools/36.0.0
ndk=$sdk/ndk/27.3.13750724/toolchains/llvm/prebuilt/linux-x86_64/bin
jar=$sdk/platforms/android-36/android.jar
out=${1:-$here/fixture.apk}
work=$(mktemp -d "${TMPDIR:-.}/apkfix.XXXXXX")
trap 'rm -rf "$work"' EXIT
app=$here/app
mkdir -p "$work/compiled" "$work/classes" "$work/dex" "$work/stage/lib/arm64-v8a" "$work/stage/lib/x86_64"
"$bt/aapt2" compile --dir "$app/res" -o "$work/compiled"
"$bt/aapt2" link -o "$work/base.apk" -I "$jar" --manifest "$app/AndroidManifest.xml" \
    --min-sdk-version 26 --target-sdk-version 34 "$work"/compiled/*.flat
javac --release 11 -d "$work/classes" "$app"/java/dev/relift/fixture/*.java
"$bt/d8" --release --min-api 26 --lib "$jar" --output "$work/dex" "$work"/classes/dev/relift/fixture/*.class
"$ndk/clang" --target=aarch64-linux-android26 -shared -fPIC -Wl,-z,max-page-size=16384 \
    -o "$work/stage/lib/arm64-v8a/libfixture.so" "$app/jni/fixture.c"
"$ndk/clang" --target=x86_64-linux-android26 -shared -fPIC -Wl,-z,max-page-size=16384 \
    -o "$work/stage/lib/x86_64/libfixture.so" "$app/jni/fixture.c"
cp "$work/dex/classes.dex" "$work/stage/classes.dex"
cp "$work/base.apk" "$work/unaligned.apk"
(cd "$work/stage" && zip -q -X -0 "$work/unaligned.apk" lib/arm64-v8a/libfixture.so lib/x86_64/libfixture.so && zip -q -X "$work/unaligned.apk" classes.dex)
"$bt/zipalign" -f -P 16 4 "$work/unaligned.apk" "$work/aligned.apk"
keytool -genkeypair -keystore "$work/key.jks" -storepass fixture -keypass fixture -alias k \
    -keyalg RSA -keysize 2048 -validity 3650 -dname "CN=fixture" >/dev/null 2>&1
"$bt/apksigner" sign --ks "$work/key.jks" --ks-pass pass:fixture --key-pass pass:fixture \
    --out "$out" "$work/aligned.apk"
"$bt/apksigner" verify "$out"
>>>>>>> adc54a4 (android: APK, manifest, resources and native library readers)
