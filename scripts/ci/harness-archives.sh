set -euo pipefail
root=${1:?artifact directory required}
for component in flipper rtcode-arm64 rtcode-x86; do
  (cd "$root/rustlib-$component-linux-x64" && sha256sum --check --strict SHA256SUMS)
done
export RELIFT_TEST_FLIPPER_ARCHIVE="$root/rustlib-flipper-linux-x64/librelift_gpu_flipperc.a"
export RELIFT_TEST_RTCODE_ARM64_ARCHIVE="$root/rustlib-rtcode-arm64-linux-x64/librelift_rtcode_ffi.a"
export RELIFT_TEST_RTCODE_X86_ARCHIVE="$root/rustlib-rtcode-x86-linux-x64/librelift_rtcode_ffi.a"
for archive in "$RELIFT_TEST_FLIPPER_ARCHIVE" "$RELIFT_TEST_RTCODE_ARM64_ARCHIVE" "$RELIFT_TEST_RTCODE_X86_ARCHIVE"; do
  test -s "$archive"
  ar t "$archive" >/dev/null
done
