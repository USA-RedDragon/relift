#!/usr/bin/env bash
CI_TREE_FRESH=1 . "$(dirname "$0")/lib.sh"

if [[ $# != 3 || ( $1 != --offline && $1 != --fetch ) ]]; then
  echo 'usage: video-sources.sh --offline|--fetch ARCHIVE-DIR SOURCE-DIR' >&2
  exit 2
fi
mode=$1
archives=$2
mkdir -p "$3"
sources=$(mktemp -d "$3/codecs.XXXXXXXX")
trap 'rm -rf -- "$sources"' EXIT

prepare() {
  local name=$1 check=$2 version sum url top extra archive
  read -r version sum url top extra <"$ROOT/relift/src/video-pins/$name.pin"
  if [[ ! $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ || ! $sum =~ ^[a-f0-9]{64}$ ||
        -z $url || $top != "$name-$version" || -n $extra ]]; then
    echo "video-sources: invalid $name pin" >&2
    exit 1
  fi
  archive="$archives/$top.tar"
  if ! ci_sha256_matches "$sum" "$archive"; then
    if [[ $mode == --offline ]]; then
      echo "video-sources: $archive is missing or does not match SHA-256 $sum" >&2
      exit 1
    fi
    if [[ -z ${CI_MIRROR_BASE:-} ]] ||
       ! CI_MIRROR_BASE= fetch "${CI_MIRROR_BASE%/}/$sum" "$sum" "$archive" 15 0; then
      CI_MIRROR_BASE= fetch "$url" "$sum" "$archive" 45 1
    fi
  fi
  tar -xf "$archive" -C "$sources"
  if [[ ! -f "$sources/$top/$check" ]]; then
    echo "video-sources: $archive is missing $top/$check" >&2
    exit 1
  fi
  source_dir="$sources/$top"
}

prepare libvpx vp9/decoder/vp9_decodeframe.c
libvpx=$source_dir
prepare dav1d src/lib.c
printf 'RELIFT_LIBVPX_DIR=%s\nRELIFT_DAV1D_DIR=%s\n' "$libvpx" "$source_dir"
trap - EXIT
