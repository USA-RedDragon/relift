#!/usr/bin/env bash
# Desktop Cargo releases: stripping debug symbols still leaves source locations
# in panic messages. Leave explicit runtime lookup strings to the application.
set -euo pipefail

# Match Cargo's precedence, including an explicitly empty encoded value. Do
# not split encoded arguments or ask the shell to expand globs in RUSTFLAGS.
sep=$'\x1f'
flags=${CARGO_ENCODED_RUSTFLAGS-}
if [[ ! ${CARGO_ENCODED_RUSTFLAGS+x} && -n ${RUSTFLAGS-} ]]; then
  # Cargo splits only on ASCII spaces (not quotes, tabs or newlines).
  IFS=' ' read -r -d '' -a plain < <(printf '%s\0' "$RUSTFLAGS")
  IFS=$sep
  flags="${plain[*]-}"
fi

root=$(cd "$(dirname "$0")/../.." && pwd -P)
cache=${CARGO_HOME:-$HOME/.cargo}
if [[ $OSTYPE == msys* ]]; then
  # Git Bash runs native Windows Cargo. Give rustc drive-letter paths, not
  # MSYS mounts, and don't let MSYS rewrite the encoded argument list.
  cache=${CARGO_HOME:-$USERPROFILE/.cargo}
  export MSYS2_ENV_CONV_EXCL="${MSYS2_ENV_CONV_EXCL:+$MSYS2_ENV_CONV_EXCL;}CARGO_ENCODED_RUSTFLAGS"
fi

c_maps=()
remap() {
  local path=$1
  if [[ $OSTYPE == msys* ]]; then
    path=$(cygpath -aw "$path")
  elif [[ $path != /* ]]; then
    path="$PWD/$path"
  fi
  if [[ $path == *"$sep"* ]]; then
    echo 'release paths cannot contain the Cargo flag separator' >&2
    exit 1
  fi
  flags="${flags:+$flags$sep}--remap-path-prefix=$path=$2"
  c_maps+=("-ffile-prefix-map=$path=$2")
}

remap_with_real() {
  local real path=$1
  remap "$path" "$2"
  if real=$(cd -- "$path" 2>/dev/null && pwd -P) && [[ $real != "$path" ]]; then
    remap "$real" "$2"
  fi
}

append_c_maps() {
  local value=$1 map
  for map in "${c_maps[@]}"; do
    if [[ ${CC_SHELL_ESCAPED_FLAGS:-0} == 1 ]]; then
      map=${map//\'/\'\\\'\'}
      value="${value:+$value }'$map'"
    elif [[ $map == *[[:space:]]* ]]; then
      echo 'C remap paths with spaces require CC_SHELL_ESCAPED_FLAGS=1' >&2
      return 1
    else
      value="${value:+$value }$map"
    fi
  done
  printf '%s' "$value"
}

rust_sysroot=$("${RUSTC:-rustc}" --print sysroot)
remap_with_real "$HOME" /builder-home
remap_with_real "${RUSTUP_HOME:-$HOME/.rustup}" /rustup
remap_with_real "$rust_sysroot" /rust-toolchain
remap_with_real "$cache" /cargo
for part in registry registry/src git git/checkouts; do
  remap_with_real "$cache/$part" "/cargo/$part"
done
remap_with_real "$root" /src
remap_with_real "${CARGO_TARGET_DIR:-${CARGO_BUILD_TARGET_DIR:-target}}" /target
if [[ -n ${CARGO_BUILD_BUILD_DIR-} ]]; then
  remap_with_real "$CARGO_BUILD_BUILD_DIR" /target
fi
if [[ ${RELIFT_RELEASE_C_PREFIX_MAPS:-0} == 1 ]]; then
  [[ -z ${SDKROOT-} ]] || remap_with_real "$SDKROOT" /sdk
  [[ -z ${ZIG_GLOBAL_CACHE_DIR-} ]] || remap_with_real "$ZIG_GLOBAL_CACHE_DIR" /zig-cache
  [[ -z ${ZIG_LOCAL_CACHE_DIR-} ]] || remap_with_real "$ZIG_LOCAL_CACHE_DIR" /zig-local
  CFLAGS=$(append_c_maps "${CFLAGS-}")
  CXXFLAGS=$(append_c_maps "${CXXFLAGS-}")
  export CFLAGS CXXFLAGS
fi
target=
previous=
for arg in "$@"; do
  if [[ $previous == --target ]]; then target=$arg; fi
  if [[ $arg == --target=* ]]; then target=${arg#--target=}; fi
  previous=$arg
done
case $target in
  x86_64-*) cpu=x86-64; c_cpu=-march=x86-64 ;;
  aarch64-apple-darwin) cpu=apple-m1; c_cpu=-mcpu=apple-m1 ;;
  aarch64-*) cpu=generic; c_cpu=-mcpu=generic ;;
  *) cpu= ;;
esac
if [[ -n $cpu ]]; then
  flags+="${flags:+$sep}-Ctarget-cpu=$cpu"
  if [[ $target == *-msvc ]]; then
    if [[ $target == x86_64-* ]]; then c_cpu=/arch:SSE2; else c_cpu=; fi
  else
    flags+="${sep}-Clink-arg=$c_cpu"
  fi
  if [[ -n $c_cpu ]]; then
    target_env=${target//-/_}
    for lang in CFLAGS CXXFLAGS; do
      key=${lang}_$target_env
      prior=${!key-}
      export "$key=${prior:+$prior }$c_cpu"
    done
  fi
fi
export CARGO_ENCODED_RUSTFLAGS=$flags
exec cargo "$@"
