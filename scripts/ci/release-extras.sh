#!/usr/bin/env bash
# Steps shared by the component release workflows.
#   release-extras.sh notes TAG PATH...   release notes: commit subjects since the previous tag of
#                                         the same component that touched PATH, newest first
#   release-extras.sh upload TAG DIR      copy DIR to the R2 mirror; skips when secrets are missing
#   release-extras.sh sign DIR            sign DIR/manifest.json (ed25519); skips without a key
# Secrets are read from the environment and never printed.
set -euo pipefail
mode=${1:?usage: release-extras.sh notes|upload|sign ...}
shift
case $mode in
  notes)
    tag=${1:?}; shift
    case $tag in
      cli-v*) prefix='cli-v*' ;;
      runtime-*-v*) prefix="${tag%%-v*}-v*" ;;
      toolchain-*) prefix='toolchain-llvm-wasm-*' ;;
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
    missing=()
    for v in R2_ACCOUNT_ID R2_ACCESS_KEY_ID R2_SECRET_ACCESS_KEY R2_BUCKET; do
      [ -n "${!v:-}" ] || missing+=("$v")
    done
    if [ ${#missing[@]} -gt 0 ]; then
      echo "mirror upload skipped: not set: ${missing[*]}"
      exit 0
    fi
    export AWS_ACCESS_KEY_ID=$R2_ACCESS_KEY_ID AWS_SECRET_ACCESS_KEY=$R2_SECRET_ACCESS_KEY AWS_DEFAULT_REGION=auto
    endpoint=https://$R2_ACCOUNT_ID.r2.cloudflarestorage.com
    dest=s3://$R2_BUCKET/$tag/
    if aws s3 ls "$dest" --endpoint-url "$endpoint" | grep -q .; then
      echo "the mirror already holds $tag; a published path is never overwritten" >&2
      exit 1
    fi
    aws s3 cp "$dir" "$dest" --recursive --endpoint-url "$endpoint" --only-show-errors
    echo "mirror upload done: $tag"
    ;;
  sign)
    dir=${1:?}
    if [ -z "${MANIFEST_SIGNING_KEY:-}" ]; then
      echo "manifest signing skipped: MANIFEST_SIGNING_KEY is not set"
      exit 0
    fi
    umask 077
    key=$(mktemp "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/key.XXXXXX")
    trap 'rm -f "$key"' EXIT
    printf '%s\n' "$MANIFEST_SIGNING_KEY" > "$key"
    openssl pkeyutl -sign -inkey "$key" -rawin -in "$dir/manifest.json" -out "$dir/manifest.json.sig"
    echo "manifest signed"
    ;;
  *) echo "usage: release-extras.sh notes|upload|sign ..." >&2; exit 2 ;;
esac
