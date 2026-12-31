#!/usr/bin/env bash
set -euo pipefail

if [[ $# != 2 && ( $# != 3 || $1 != screenfx ) ]]; then
    printf 'usage: %s <xlate|flipper|rtcode-arm64|rtcode-x86|screenfx> <out-dir> [screenfx-host]\n' "$0" >&2
    exit 2
fi

component=$1
out=$(python3 -c 'import os,sys; print(os.path.realpath(sys.argv[1]))' "$2")
root=$(realpath -- "$(dirname -- "$0")/../..")
source "$root/scripts/ci/sha256.sh"
target=x86_64-unknown-linux-gnu
features=()
case "$component" in
    xlate)
        manifest=gpus/xlate/Cargo.toml
        archive=librelift_gpu_xlate.a
        ;;
    flipper)
        manifest=gpus/flipperc/Cargo.toml
        archive=librelift_gpu_flipperc.a
        features=(--no-default-features --features std)
        ;;
    rtcode-arm64|rtcode-x86)
        manifest=cpus/rtcode/Cargo.toml
        archive=librelift_rtcode_ffi.a
        features=(--no-default-features --features "${component#rtcode-}")
        ;;
    screenfx)
        manifest=gpus/screenfx/Cargo.toml
        archive=librelift_screenfx.a
        ;;
    *)
        printf 'unknown Rust library: %s\n' "$component" >&2
        exit 2
        ;;
esac

cd "$root"
build="${CARGO_TARGET_DIR:-$root/target}/rustlibs/$component"
if [[ $component == screenfx ]]; then
    source scripts/ci/screenfx-target.sh "${3:-linux-x64}"
    mkdir -p "$build"
    build=$(realpath -- "$build")
    wrappers="$build/zig-$target"
    mkdir -p "$wrappers"
    for driver in cc c++; do
        args=(${cc_args[@]+"${cc_args[@]}"})
        if [[ $driver == c++ ]]; then args+=("${cxx_args[@]}"); fi
        printf '#!/usr/bin/env bash\nexec %q %q -target %q ' "$zig_bin" "$driver" "$zig_target" > "$wrappers/$driver"
        if (( ${#args[@]} )); then printf '%q ' "${args[@]}" >> "$wrappers/$driver"; fi
        printf '"$@"\n' >> "$wrappers/$driver"
        chmod +x "$wrappers/$driver"
    done
    printf '#!/usr/bin/env bash\nexec %q ar "$@"\n' "$zig_bin" > "$wrappers/ar"
    chmod +x "$wrappers/ar"
    key=${target//-/_}
    export "CC_$key=$wrappers/cc" "CXX_$key=$wrappers/c++" "AR_$key=$wrappers/ar" "CXXSTDLIB_$key=$cpp_stdlib"
    export CC_SHELL_ESCAPED_FLAGS=1 CRATE_CC_NO_DEFAULTS=1
    export "CFLAGS_$key=-fPIC -O1 -g0 -fno-sanitize=all" "CXXFLAGS_$key=-fPIC -O1 -g0 -fno-sanitize=all"
else
    export CARGO_ENCODED_RUSTFLAGS="-Ctarget-cpu=x86-64"
    export CFLAGS_x86_64_unknown_linux_gnu="${CFLAGS_x86_64_unknown_linux_gnu:+$CFLAGS_x86_64_unknown_linux_gnu }-march=x86-64"
    export CXXFLAGS_x86_64_unknown_linux_gnu="${CXXFLAGS_x86_64_unknown_linux_gnu:+$CXXFLAGS_x86_64_unknown_linux_gnu }-march=x86-64"
fi
cargo build --locked --release --manifest-path "$manifest" --target "$target" --target-dir "$build" ${features[@]+"${features[@]}"}
mkdir -p "$out"
install -m 644 "$build/$target/release/$archive" "$out/$archive"
cd "$out"
test -s "$archive"
ar t "$archive" >/dev/null
members=("$archive")
if [[ $component == screenfx ]]; then
    install -m 644 "$root/gpus/screenfx/NOTICE" screenfx-NOTICES.txt
    members+=(screenfx-NOTICES.txt)
fi
ci_sha256 "${members[@]}" > SHA256SUMS
ci_sha256 --check --strict SHA256SUMS
