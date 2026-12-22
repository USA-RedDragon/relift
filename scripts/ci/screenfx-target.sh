case "${1:?ScreenFX host required}" in
    linux-x64) target=x86_64-unknown-linux-gnu; zig_target=x86_64-linux-gnu.2.28 ;;
    linux-arm64) target=aarch64-unknown-linux-gnu; zig_target=aarch64-linux-gnu.2.28 ;;
    windows-x64) target=x86_64-pc-windows-gnullvm; zig_target=x86_64-windows-gnu ;;
    windows-arm64) target=aarch64-pc-windows-gnullvm; zig_target=aarch64-windows-gnu ;;
    macos-x64) target=x86_64-apple-darwin; zig_target=x86_64-macos.12.0 ;;
    macos-arm64) target=aarch64-apple-darwin; zig_target=aarch64-macos.12.0 ;;
    android-arm64) target=aarch64-linux-android; zig_target=aarch64-linux-android.26 ;;
    ios-arm64) target=aarch64-apple-ios; zig_target=aarch64-ios.15.0 ;;
    *) printf 'unsupported ScreenFX host: %s\n' "$1" >&2; exit 2 ;;
esac

zig_bin=$(command -v "${ZIG:-zig}")
cc_args=()
cxx_args=()
link_args=()
cpp_stdlib=c++
case "$1" in
    macos-*|ios-*)
        sdk=macosx
        if [[ $1 == ios-* ]]; then sdk=iphoneos; fi
        sdkroot=$(xcrun --sdk "$sdk" --show-sdk-path)
        cxxroot=$sdkroot/usr/include/c++/v1
        if [[ ! -d $cxxroot ]]; then
            cxxroot=$(dirname "$(xcrun --sdk "$sdk" --find clang++)")/../include/c++/v1
        fi
        test -d "$cxxroot"
        cc_args=(-isysroot "$sdkroot" -F"$sdkroot/System/Library/Frameworks")
        if [[ $sdk == iphoneos ]]; then cc_args+=(-isystem "$sdkroot/usr/include"); fi
        cxx_args=(-nostdinc++ -I "$cxxroot")
        link_args=(-lSystem -lc++ -framework Security -framework CoreFoundation)
        ;;
    android-arm64)
        ndk=${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:?Android NDK required}}
        ndk_bins=("$ndk"/toolchains/llvm/prebuilt/*/bin)
        [[ ${#ndk_bins[@]} == 1 && -d ${ndk_bins[0]} ]]
        ndk_bin=${ndk_bins[0]}
        sdkroot=$ndk_bin/../sysroot
        cc_args=(--sysroot="$sdkroot" -isystem "$sdkroot/usr/include" -isystem "$sdkroot/usr/include/aarch64-linux-android")
        cxx_args=(-nostdinc++ -I "$sdkroot/usr/include/c++/v1")
        cpp_stdlib=c++_static
        link_args=(-lc++_static -lc++abi -lunwind -lm -ldl -llog)
        ;;
    windows-*)
        link_args=(-lws2_32 -luserenv -lbcrypt -lntdll -lole32 -lapi-ms-win-core-synch-l1-2-0)
        ;;
    linux-*)
        link_args=(-lm -ldl -lpthread)
        ;;
esac
