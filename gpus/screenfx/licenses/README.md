# ScreenFX static link notices

The Linux and Windows game link uses libc++, libc++abi and libunwind from Zig 0.17.1. The original texts here are from `lib/libcxx/LICENSE.TXT`, `lib/libcxxabi/LICENSE.TXT` and `lib/libunwind/LICENSE.TXT` in that distribution. The Android NDK 27.3.13750724 uses [Android LLVM revision d8003a456d14a3deb8054cdaa529ffbf02d9b262](https://android.googlesource.com/toolchain/llvm-project/+/d8003a456d14a3deb8054cdaa529ffbf02d9b262/); the corresponding three original texts were verified byte for byte against Zig’s copies.

These notices accompany the game when its ScreenFX link adds the static LLVM libraries. The ScreenFX component archive links no copy of those implementations, and the Apple game link uses the system C++ runtime.
