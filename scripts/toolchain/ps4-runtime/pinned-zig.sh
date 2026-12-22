source "$here/pins.env"

absolutize_path() {
  local remaining=${PATH-} entry
  export PATH=
  while :; do
    entry=${remaining%%:*}
    [[ $entry == /* ]] || entry=$PWD/${entry:-.}
    PATH=${PATH:+$PATH:}$entry
    [[ $remaining == *:* ]] || break
    remaining=${remaining#*:}
  done
}

prepare_zig() {
  local cache=${PS4_ZIG_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/relift/ps4-zig}
  local archive=$cache/$ZIG_SHA256.tar.xz incoming on_path
  if [[ $(uname -s)-$(uname -m) != Linux-x86_64 ]]; then
    echo "PS4 runtime requires the official Linux x86-64 Zig archive (SHA-256 $ZIG_SHA256)" >&2
    return 1
  fi
  (umask 077; mkdir -p "$cache")
  if [[ ! -f $archive ]]; then
    (
      incoming=$(mktemp -d "$cache/download.XXXXXXXX")
      trap 'rm -rf -- "$incoming"' EXIT
      curl --proto '=https' --proto-redir '=https' -fsSL --retry 2 --max-time 120 \
        "$ZIG_URL" -o "$incoming/zig.tar.xz"
      if ! printf '%s  %s\n' "$ZIG_SHA256" "$incoming/zig.tar.xz" | sha256sum -c --status; then
        echo "Official Zig download did not match expected SHA-256 $ZIG_SHA256" >&2
        exit 1
      fi
      mv -T -- "$incoming/zig.tar.xz" "$archive"
    )
  fi
  (umask 077; mkdir .zig)
  cp -- "$archive" .zig/toolchain.tar.xz
  if ! printf '%s  %s\n' "$ZIG_SHA256" .zig/toolchain.tar.xz | sha256sum -c --status; then
    echo "Invalid Zig cache archive $archive; expected SHA-256 $ZIG_SHA256 (remove it to retry)" >&2
    return 1
  fi
  tar -xf .zig/toolchain.tar.xz --strip-components=1 -C .zig
  rm -- .zig/toolchain.tar.xz
  if on_path=$(type -P zig) && ! cmp -s -- "$on_path" .zig/zig; then
    printf 'Refusing Zig first on PATH: %s\nRemove it from PATH or use the official Zig archive with SHA-256 %s.\n' \
      "$on_path" "$ZIG_SHA256" >&2
    return 1
  fi
  unset -f zig
  unset ZIG_LIB_DIR
  export PATH="$PWD/.zig:$PATH"
  hash -r
}
