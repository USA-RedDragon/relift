#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat <<'EOF'
Usage: scripts/vendor-ruffle.sh [--upstream-only | --no-playerglobal | --playerglobal-only | --write-patch] COMMIT

Vendors the sources of Ruffle at COMMIT (a full 40-digit commit id) into
runtime/third_party/ruffle and of the git crates its Cargo.lock pins
(flash-lso, h263-rs-yuv, regress) beside it, rewrites the upstream comment
lines listed in runtime/third_party/ruffle/SCRUB.tsv, writes their UPSTREAM files,
reapplies relift's changes from runtime/third_party/ruffle/RELIFT.patch,
keeps the committed prebuilt playerglobal (core/prebuilt/, not in the
patch), then regenerates it and reports whether each file changed.

Only the files a build reads are vendored, with licenses and READMEs:
no tests, benchmarks, examples, test data or build-only tools.

SCRUB.tsv holds one tab-separated record per line: a path relative to
runtime/third_party/ruffle, a line number, the SHA-256 of that upstream line
(without its newline) and the line that replaces it. Each line is checked
against its SHA-256 before it is replaced, so the original wording is kept
nowhere in the repository; a record that no longer matches stops the script.

  --upstream-only      only vendor the upstream files, apply SCRUB.tsv and
                       write UPSTREAM
  --no-playerglobal    skip the playerglobal step (it needs java)
  --playerglobal-only  only regenerate and compare the prebuilt playerglobal
  --write-patch        rewrite RELIFT.patch from the current folders against
                       COMMIT, after fixing a patch that no longer applies

Regenerating the playerglobal needs java on PATH and network access for
crates.io: it extracts the whole of Ruffle at COMMIT (with tools/asc/asc.jar
and core/build_playerglobal, which are not vendored) and runs Ruffle's
build_playerglobal on it, the way Ruffle's core/build.rs does.

Environment: RUFFLE_GIT (default https://github.com/ruffle-rs/ruffle),
RUFFLE_WORK (scratch folder, default <repo>/target/vendor-ruffle).
EOF
}

mode=vendor
case ${1:-} in
  -h|--help) usage; exit 0 ;;
  --upstream-only) mode=upstream; shift ;;
  --no-playerglobal) mode=no-pg; shift ;;
  --playerglobal-only) mode=pg; shift ;;
  --write-patch) mode=patch; shift ;;
esac
[ $# -eq 1 ] && [[ $1 =~ ^[0-9a-f]{40}$ ]] || { usage >&2; exit 2; }
rev=$1

root=$(cd "$(dirname "$0")/.." && pwd)
third=$root/runtime/third_party
dest=$third/ruffle
rel=runtime/third_party/ruffle
work=${RUFFLE_WORK:-$root/target/vendor-ruffle}
repo=${RUFFLE_GIT:-https://github.com/ruffle-rs/ruffle}
paths=(Cargo.toml Cargo.lock LICENSE.md clippy.toml rustfmt.toml
  core/Cargo.toml core/build.rs core/assets/notosans.subset.ttf.gz core/assets/texts
  core/common core/macros core/src flv
  render/Cargo.toml render/src render/naga-agal/Cargo.toml render/naga-agal/src
  render/pixel_bender/Cargo.toml render/pixel_bender/src
  swf/Cargo.toml swf/LICENSE-APACHE swf/LICENSE-MIT swf/README.md swf/src
  video/Cargo.toml video/src wstr)
prebuilt=(playerglobal_avm1.swf playerglobal_avm2.swf native_table.rs playerglobal_import.abc)
git_crates=(flash-lso h263-rs-yuv regress)

tree_hash() {
  (cd "$1" && find . -type f ! -name UPSTREAM ! -path ./SCRUB.tsv | LC_ALL=C sort | xargs sha256sum | sha256sum | cut -d' ' -f1)
}

scrub() {
  local dir=$1 path n sum repl f got
  scrubbed=()
  while IFS=$'\t' read -r path n sum repl; do
    f=$dir/$path
    [ -f "$f" ] || { echo "vendor-ruffle: SCRUB.tsv names $path, which is not vendored" >&2; exit 1; }
    got=$(sed -n "${n}p" "$f" | tr -d '\n' | sha256sum | cut -d' ' -f1)
    [ "$got" = "$sum" ] || { echo "vendor-ruffle: SCRUB record $path:$n no longer matches upstream; update SCRUB.tsv" >&2; exit 1; }
    R=$repl awk -v n="$n" 'NR == n {print ENVIRON["R"]; next} {print}' "$f" > "$work/scrub.tmp"
    cat "$work/scrub.tmp" > "$f"
    rm -f "$work/scrub.tmp"
    case " ${scrubbed[*]-} " in *" $path "*) ;; *) scrubbed+=("$path") ;; esac
  done < "$work/SCRUB.tsv"
}

fetch() {
  local dir=$1 url=$2 commit=$3
  if [ ! -d "$dir/.git" ]; then
    rm -rf "$dir"
    git init -q "$dir"
    git -C "$dir" remote add origin "$url"
  fi
  git -C "$dir" cat-file -e "$commit^{commit}" 2>/dev/null || git -C "$dir" fetch -q --depth 1 origin "$commit"
  [ "$(git -C "$dir" rev-parse "$commit^{commit}")" = "$commit" ]
}

extract_ruffle() {
  rm -rf "$2"
  mkdir -p "$2"
  git -C "$work/ruffle" archive "$1" "${paths[@]}" | tar -x -C "$2"
}

vendor_ruffle() {
  local archive date upstream_tree
  fetch "$work/ruffle" "$repo" "$rev"
  extract_ruffle "$rev" "$dest"
  upstream_tree=$(tree_hash "$dest")
  scrub "$dest"
  cp "$work/SCRUB.tsv" "$dest/SCRUB.tsv"
  archive=$(git -C "$work/ruffle" archive --format=tar "$rev" | sha256sum | cut -d' ' -f1)
  date=$(git -C "$work/ruffle" log -1 --format=%cs "$rev")
  printf 'repository: %s\ncommit: %s\ndate: %s\nlicense: MIT OR Apache-2.0 (LICENSE.md)\narchive: `git archive --format=tar %s` sha256 %s (the whole repository)\npaths: %s\nupstream tree: sha256 over `sha256sum` of every file but UPSTREAM and SCRUB.tsv, with the upstream bytes, sorted by path: %s\nscrub: SCRUB.tsv (sha256 %s) rewrites upstream comment lines that named published games, in: %s\nkept tree: sha256 over `sha256sum` of every file but UPSTREAM and SCRUB.tsv, after the scrub, sorted by path: %s\ngit dependencies: flash-lso, h263-rs-yuv and regress are vendored beside this folder at the revisions Cargo.lock pins, each with its own UPSTREAM\n' \
    https://github.com/ruffle-rs/ruffle "$rev" "$date" "$rev" "$archive" "${paths[*]}" "$upstream_tree" "$(sha256sum < "$work/SCRUB.tsv" | cut -d' ' -f1)" "${scrubbed[*]}" "$(tree_hash "$dest")" > "$dest/UPSTREAM"
}

crate_paths() {
  local dir=$1 commit=$2 sub=$3 prefix tree
  if [ "$sub" = . ]; then prefix="" tree=$commit; else prefix="$sub/" tree=$commit:$sub; fi
  git -C "$dir" ls-tree "$tree" | while read -r _ type _ name; do
    path=$prefix$name
    case ${path#"$prefix"} in
      Cargo.toml|build.rs) [ "$type" = blob ] && echo "$path" ;;
      src) [ "$type" = tree ] && echo "$path" ;;
      README*|LICENSE*|LICENCE*|COPYING*|NOTICE*) [ "$type" = blob ] && echo "$path" ;;
    esac
  done
}

vendor_git_crate() {
  local crate=$1 source url commit name dir sub out lic extra f strip archive license kept rels
  source=$(awk -v n="$crate" '$0 == "name = \"" n "\"" {p = 1; next} p && /^source = "git\+/ {print; exit} /^\[\[package\]\]/ {p = 0}' "$dest/Cargo.lock")
  [ -n "$source" ] || { echo "vendor-ruffle: Cargo.lock pins no git source for $crate" >&2; exit 1; }
  source=${source#source = \"git+}
  source=${source%\"}
  url=${source%%\?*}
  commit=${source##*#}
  name=${url##*/}
  dir=$work/$name
  fetch "$dir" "$url" "$commit"
  sub=$(for m in $(git -C "$dir" ls-tree -r --name-only "$commit" | grep -E '(^|/)Cargo\.toml$'); do
    git -C "$dir" show "$commit:$m" | grep -q "^name = \"$crate\"" && dirname "$m"; done | head -1 || true)
  [ -n "$sub" ] || { echo "vendor-ruffle: $crate not found in $url at $commit" >&2; exit 1; }
  out=$third/$crate
  rm -rf "$out"
  mkdir -p "$out"
  mapfile -t kept < <(crate_paths "$dir" "$commit" "$sub")
  [ "${#kept[@]}" -gt 0 ] || { echo "vendor-ruffle: no files to vendor for $crate" >&2; exit 1; }
  if [ "$sub" = . ]; then strip=0; else strip=$(( $(printf '%s' "$sub" | tr -cd / | wc -c) + 1 )); fi
  git -C "$dir" archive "$commit" "${kept[@]}" | tar -x -C "$out" --strip-components="$strip"
  rels=()
  for f in "${kept[@]}"; do
    if [ "$sub" = . ]; then rels+=("$f"); else rels+=("${f#"$sub"/}"); fi
  done
  lic=$(git -C "$dir" ls-tree "$commit" | awk '$2 == "blob" {print $4}' | grep -i -E '^(LICENSE|LICENCE|COPYING)' || true)
  extra=""
  for f in $lic; do
    [ -e "$out/$f" ] || { git -C "$dir" show "$commit:$f" > "$out/$f"; extra="$extra $f"; }
  done
  archive=$(git -C "$dir" archive --format=tar "$commit" | sha256sum | cut -d' ' -f1)
  license=$(grep -m1 '^license' "$out/Cargo.toml" | cut -d'"' -f2)
  printf 'repository: %s\ncommit: %s\nlicense: %s\narchive: `git archive --format=tar %s` sha256 %s (the whole repository)\npaths: from %s: %s%s\ntree: sha256 over `sha256sum` of every file but this one, sorted by path: %s\nused by: Ruffle %s (runtime/third_party/ruffle/Cargo.lock pins this rev)\n' \
    "$url" "$commit" "$license" "$commit" "$archive" "$sub" "${rels[*]}" "${extra:+; from the repository root:$extra}" "$(tree_hash "$out")" "${rev:0:8}" > "$out/UPSTREAM"
}

playerglobal() {
  local target=$work/target full=$work/full gen=$work/pggen out=$work/pgout f changed=0
  command -v java >/dev/null || { echo "vendor-ruffle: java is needed to build the playerglobal" >&2; exit 1; }
  fetch "$work/ruffle" "$repo" "$rev"
  rm -rf "$full" "$gen" "$out" "$target"
  mkdir -p "$full" "$gen/src" "$out"
  git -C "$work/ruffle" archive "$rev" | tar -x -C "$full"
  printf '[package]\nname = "relift-playerglobal-gen"\nversion = "0.0.0"\nedition = "2024"\npublish = false\n\n[workspace]\n\n[dependencies]\nbuild_playerglobal = { path = "%s" }\n' \
    "$full/core/build_playerglobal" > "$gen/Cargo.toml"
  printf 'use std::path::Path;\n\nfn main() {\n    let args: Vec<_> = std::env::args_os().collect();\n    let (root, out) = (Path::new(&args[1]), Path::new(&args[2]));\n    build_playerglobal::build_avm1_playerglobal(root, out).expect("Failed to build playerglobal_avm1");\n    build_playerglobal::build_avm2_playerglobal(root, out, false).expect("Failed to build playerglobal_avm2");\n}\n' \
    > "$gen/src/main.rs"
  cp "$full/Cargo.lock" "$gen/Cargo.lock"
  CARGO_TARGET_DIR=$target cargo run -q --manifest-path "$gen/Cargo.toml" -- "$full" "$out"
  mkdir -p "$dest/core/prebuilt"
  for f in "${prebuilt[@]}"; do
    if cmp -s "$out/$f" "$dest/core/prebuilt/$f"; then
      echo "prebuilt $f: identical ($(wc -c < "$out/$f") bytes)"
    else
      cp "$out/$f" "$dest/core/prebuilt/$f"
      echo "prebuilt $f: CHANGED, now $(wc -c < "$out/$f") bytes"
      changed=1
    fi
  done
  rm -rf "$full" "$gen" "$out" "$target"
  [ "$changed" = 0 ] || echo "vendor-ruffle: the prebuilt playerglobal changed; commit core/prebuilt/"
}

write_patch() {
  local p=$work/patch d saved_third=$third saved_dest=$dest
  rm -rf "$p"
  git init -q "$p"
  third=$p/runtime/third_party
  dest=$third/ruffle
  vendor_upstream
  third=$saved_third
  dest=$saved_dest
  git -C "$p" add -A
  git -C "$p" -c user.name=vendor -c user.email=vendor@localhost commit -q -m upstream
  for d in ruffle "${git_crates[@]}"; do
    rm -rf "${p:?}/runtime/third_party/$d"
    mkdir -p "$p/runtime/third_party/$d"
    cp -a "$third/$d/." "$p/runtime/third_party/$d/"
  done
  rm -f "$p/$rel/RELIFT.patch"
  git -C "$p" add -A
  git -C "$p" diff --cached --binary --full-index -- . "${prebuilt[@]/#/:(exclude)$rel/core/prebuilt/}" > "$dest/RELIFT.patch"
  rm -rf "$p"
  echo "wrote $rel/RELIFT.patch ($(wc -c < "$dest/RELIFT.patch") bytes)"
}

vendor_upstream() {
  vendor_ruffle
  for crate in "${git_crates[@]}"; do
    vendor_git_crate "$crate"
  done
}

mkdir -p "$work"
case $mode in
  upstream|no-pg|vendor|patch)
    [ -f "$dest/SCRUB.tsv" ] || { echo "vendor-ruffle: $rel/SCRUB.tsv is missing" >&2; exit 1; }
    cp "$dest/SCRUB.tsv" "$work/SCRUB.tsv" ;;
esac
case $mode in
  pg) playerglobal; exit 0 ;;
  patch) write_patch; exit 0 ;;
  upstream) vendor_upstream; echo "vendored upstream Ruffle $rev"; exit 0 ;;
esac

[ -f "$dest/RELIFT.patch" ] || { echo "vendor-ruffle: $rel/RELIFT.patch is missing" >&2; exit 1; }
cp "$dest/RELIFT.patch" "$work/RELIFT.patch"
rm -rf "$work/prebuilt"
mkdir -p "$work/prebuilt"
for f in "${prebuilt[@]}"; do
  [ ! -f "$dest/core/prebuilt/$f" ] || cp "$dest/core/prebuilt/$f" "$work/prebuilt/$f"
done
vendor_upstream
(cd "$root" && git apply --binary "$work/RELIFT.patch") || {
  echo "vendor-ruffle: RELIFT.patch does not apply to $rev; apply it by hand (git apply --reject), regenerate Cargo.lock with cargo update --workspace, then run --write-patch $rev" >&2
  cp "$work/RELIFT.patch" "$dest/RELIFT.patch"
  exit 1
}
cp "$work/RELIFT.patch" "$dest/RELIFT.patch"
mkdir -p "$dest/core/prebuilt"
cp -r "$work/prebuilt/." "$dest/core/prebuilt/"
if grep -q '^source = "git' "$dest/Cargo.lock"; then
  echo "vendor-ruffle: Cargo.lock still has git sources:" >&2
  grep '^source = "git' "$dest/Cargo.lock" | sort -u >&2
  exit 1
fi
[ "$mode" = no-pg ] || playerglobal
echo "vendored Ruffle $rev"
