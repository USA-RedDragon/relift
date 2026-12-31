set -euo pipefail
archive=${RUNNER_TEMP:?}/dev-stage.tar.zst
identity() {
  git diff --quiet -- || return 1
  printf '%s\n' "${GITHUB_SHA:?}" "$PWD"
  git write-tree || return 1
  rustc -vV || return 1
  cargo -vV || return 1
  python3 - <<'PY'
import json, os
keys = ('CARGO_PROFILE_', 'CARGO_TARGET_', 'CARGO_BUILD_', 'CARGO_ENCODED_RUSTFLAGS',
        'CARGO_INCREMENTAL', 'RUSTFLAGS', 'RUSTC', 'RUSTDOCFLAGS', 'CFLAGS', 'CXXFLAGS', 'LDFLAGS')
print(json.dumps({k: v for k, v in os.environ.items() if k.startswith(keys)}, sort_keys=True))
PY
}
case $1 in
  identity) identity ;;
  pack)
    test -d target/debug/build
    identity > target/dev-stage-id
    tar -cf - target/dev-stage-id target/debug | zstd -T2 -1 -o "$archive"
    ;;
  restore)
    work=$(mktemp -d "${RUNNER_TEMP}/restore.XXXXXX")
    trap 'rm -rf "$work"' EXIT
    if [[ -f $archive && ! -e target/debug ]] &&
      zstd -dc "$archive" | tar -C "$work" -xf - &&
      identity | cmp - "$work/target/dev-stage-id" &&
      test -d "$work/target/debug/build"; then
      mkdir -p target
      git ls-files -z | xargs -0 touch -h -t 200001010000
      mv "$work/target/debug" target/debug
      echo 'Reusing the verified Cargo development build'
    else
      echo 'No matching Cargo development build; building normally'
    fi
    ;;
  *) exit 2 ;;
esac
