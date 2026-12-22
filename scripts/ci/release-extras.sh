#!/usr/bin/env bash
# Steps shared by the component release workflows.
#   release-extras.sh notes TAG PATH...   release notes: commit subjects since the previous tag of
#                                         the same component that touched PATH, newest first
#   release-extras.sh upload TAG DIR      copy DIR to the R2 mirror; skips when secrets are missing
#   release-extras.sh sign DIR            sign DIR/manifest.json (ed25519); skips without a key
#   release-extras.sh verify-tag TAG       require a verified annotated tag on HEAD
#   release-extras.sh stage-mirror TAG DIR  require mirror and matching signer, sign then copy
# Secrets are read from the environment and never printed.
set -euo pipefail
usage='usage: release-extras.sh notes|upload|readback|readback-file|sign|sign-file|verify-tag|stage-mirror ...'
mode=${1:?$usage}
shift
scan_release() (
  unset MANIFEST_SIGNING_KEY R2_ACCOUNT_ID R2_BUCKET R2_ACCESS_KEY_ID R2_SECRET_ACCESS_KEY GH_TOKEN GITHUB_TOKEN
  unset AWS_ACCESS_KEY_ID AWS_SECRET_ACCESS_KEY AWS_SESSION_TOKEN AWS_SECURITY_TOKEN
  bash "$(dirname "$0")/keyguard.sh" "$1"
)
readback() (
  unset MANIFEST_SIGNING_KEY R2_ACCOUNT_ID R2_BUCKET R2_ACCESS_KEY_ID R2_SECRET_ACCESS_KEY GH_TOKEN GITHUB_TOKEN
  unset AWS_ACCESS_KEY_ID AWS_SECRET_ACCESS_KEY AWS_SESSION_TOKEN AWS_SECURITY_TOKEN
  python3 -I "$(dirname "$0")/release_readback.py" "$@"
)
case $mode in
  readback|readback-file)
    source=${1:?}
    if [[ $mode == readback ]]; then test -d "$source"; else test -f "$source"; fi
    readback "$source" "${2:-}"
    ;;
  verify-tag)
    tag=${1:?}
    [[ $tag =~ ^(cli|cli-wasi|launcher|launcher-web|runtime-[a-z0-9]+|toolchain-llvm-wasm|toolchain-nasm|toolchain-zig|toolchain-ninja|toolchain-appimagetool|toolchain-profdata|toolchain-appimage-runtime|toolchain-rustlib-(xlate|flipper|rtcode-arm64|rtcode-x86|screenfx))-v[0-9]+\.[0-9]+\.[0-9]+(-[A-Za-z0-9.-]+)?$ ]] || { echo "invalid component tag" >&2; exit 1; }
    ref=$(gh api "repos/${GITHUB_REPOSITORY:?}/git/ref/tags/$tag" --jq '.object | select(.type == "tag") | .sha')
    [ -n "$ref" ] || { echo "component release requires an annotated tag" >&2; exit 1; }
    target=$(gh api "repos/$GITHUB_REPOSITORY/git/tags/$ref" --jq 'select(.verification.verified and .object.type == "commit") | .object.sha')
    [ "$target" = "$(git rev-parse HEAD)" ] || { echo "component tag is unverified or names another commit" >&2; exit 1; }
    ;;
  stage-mirror)
    tag=${1:?}; dir=${2:?}
    if [[ $# != 2 && ( $# != 3 || $3 != --create-only ) ]]; then exit 2; fi
    create=()
    if [[ $# == 3 ]]; then create=("$3"); fi
    for v in MANIFEST_SIGNING_KEY MANIFEST_PUBLIC_KEY_HEX MIRROR_BASE R2_ACCOUNT_ID R2_ACCESS_KEY_ID R2_SECRET_ACCESS_KEY R2_BUCKET; do
      [ -n "${!v:-}" ] || { echo "component release requires $v" >&2; exit 1; }
    done
    python3 -I - "$dir/manifest.json" "$tag" "$MIRROR_BASE" "${GITHUB_REPOSITORY:?}" <<'PY'
import json, sys
from pathlib import Path
file, tag, base, repo = sys.argv[1:]
manifest = json.loads(Path(file).read_bytes())
if manifest.get('tag') != tag or not manifest.get('assets') or not base.startswith('https://'):
    sys.exit('release manifest does not describe this mirrored tag')
for asset in manifest['assets'] + manifest.get('sidecars', []):
    tail = f"{tag}/{asset['name']}"
    if asset.get('urls', [])[:2] != [f'https://github.com/{repo}/releases/download/{tail}', f"{base.rstrip('/')}/{tail}"]:
        sys.exit('release manifest is missing the expected GitHub and mirror addresses')
PY
    "$0" sign "$dir"
    "$0" upload "$tag" "$dir" "${create[@]}"
    ;;
  notes)
    tag=${1:?}; shift
    case $tag in
      cli-v*) prefix='cli-v*' ;;
      runtime-*-v*) prefix="${tag%%-v*}-v*" ;;
      toolchain-llvm-wasm-v*) prefix='toolchain-llvm-wasm-v*' ;;
      toolchain-appimage-runtime-v*) prefix='toolchain-appimage-runtime-v*' ;;
      toolchain-rustlib-screenfx-v*) prefix='toolchain-rustlib-screenfx-v*' ;;
      *) echo "no component in tag $tag" >&2; exit 2 ;;
    esac
    prev=$(git tag --list "$prefix" --sort=-v:refname | grep -vxF "$tag" | head -n 1 || true)
    range=HEAD; if [ -n "$prev" ]; then range="$prev..HEAD"; fi
    echo "Changes since ${prev:-the start of the project}:"
    echo
    git log --no-merges --format='- %s' "$range" -- "$@" | grep -v -e '\[skip ci\]' -e '\[skip actions\]' || true
    ;;
  upload)
    tag=${1:?}; dir=${2:?}
    if [[ $# != 2 && ( $# != 3 || $3 != --create-only ) ]]; then exit 2; fi
    missing=()
    for v in R2_ACCOUNT_ID R2_ACCESS_KEY_ID R2_SECRET_ACCESS_KEY R2_BUCKET; do
      [ -n "${!v:-}" ] || missing+=("$v")
    done
    if [ ${#missing[@]} -gt 0 ]; then
      echo "mirror upload skipped: not set: ${missing[*]}"
      exit 0
    fi
    if [[ ! $R2_ACCOUNT_ID =~ ^[a-z0-9]+$ || ! $R2_BUCKET =~ ^[a-z0-9][a-z0-9.-]*$ ]]; then
      echo 'invalid R2 account or bucket name' >&2
      exit 1
    fi
    readback --validate "$dir" "$tag"
    scan_release "$dir"
    export AWS_ACCESS_KEY_ID=$R2_ACCESS_KEY_ID AWS_SECRET_ACCESS_KEY=$R2_SECRET_ACCESS_KEY AWS_DEFAULT_REGION=auto
    export AWS_EC2_METADATA_DISABLED=true AWS_PAGER=''
    unset AWS_SESSION_TOKEN AWS_SECURITY_TOKEN
    if [[ ${3:-} == --create-only ]]; then
      python3 -IB "$(dirname "$0")/mirror_create.py" "$tag" "$dir"
    else
      endpoint=https://$R2_ACCOUNT_ID.r2.cloudflarestorage.com
      dest=s3://$R2_BUCKET/$tag/
      count=$(aws s3api list-objects-v2 --bucket "$R2_BUCKET" --prefix "$tag/" --max-keys 1 --no-paginate \
        --query KeyCount --output text --endpoint-url "$endpoint")
      if [ "$count" != 0 ]; then
        echo "cannot establish an empty mirror prefix for $tag; a published path is never overwritten" >&2
        exit 1
      fi
      aws s3 cp "$dir" "$dest" --recursive --no-follow-symlinks --endpoint-url "$endpoint" --only-show-errors
    fi
    readback "$dir" "$tag"
    echo "mirror upload done: $tag"
    ;;
  sign|sign-file)
    if [[ $mode == sign-file ]]; then
      file=${1:?}
      : "${MANIFEST_SIGNING_KEY:?}" "${MANIFEST_PUBLIC_KEY_HEX:?}"
    else
      file=${1:?}/manifest.json
    fi
    if [ -z "${MANIFEST_SIGNING_KEY:-}" ]; then
      echo "manifest signing skipped: MANIFEST_SIGNING_KEY is not set"
      exit 0
    fi
    umask 077
    key=$(mktemp "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/key.XXXXXX")
    trap 'rm -f "$key"' EXIT
    printf '%s\n' "$MANIFEST_SIGNING_KEY" > "$key"
    if [ -n "${MANIFEST_PUBLIC_KEY_HEX:-}" ]; then
      want=$(printf %s "$MANIFEST_PUBLIC_KEY_HEX" | tr A-F a-f)
      public=$(openssl pkey -in "$key" -pubout -outform DER | od -An -v -tx1 | tr -d ' \n')
      if [[ ! $want =~ ^[0-9a-f]{64}$ || $public != 302a300506032b6570032100"$want" ]]; then
        echo "manifest signing key does not match the pinned Ed25519 public key" >&2
        exit 1
      fi
    fi
    openssl pkeyutl -sign -inkey "$key" -rawin -in "$file" -out "$file.sig"
    rm -f "$key"
    scan_release "$file.sig"
    printf 'release metadata signed: %s\n' "${file##*/}"
    ;;
  *) echo "$usage" >&2; exit 2 ;;
esac
