#!/usr/bin/env bash
# Release preflight fixtures: no refs are created and no network is used.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
w=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-$HOME/.cache}}/release-preflight.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
fail() { printf 'FAIL: %s\n' "$*" >&2; exit 1; }
export GITHUB_REPOSITORY=USA-RedDragon/relift
export FIXTURE_LOG=$w/calls FIXTURE_HEAD=$(git rev-parse HEAD)
mkdir "$w/bin" "$w/dist"
cat > "$w/bin/gh" <<'GH'
#!/usr/bin/env bash
set -eu
printf 'gh %s\n' "$2" >> "$FIXTURE_LOG"
case "$2" in
  repos/USA-RedDragon/relift/git/ref/tags/cli-v0.0.0) [[ $3 == --jq && $4 == *'.type == "tag"'* ]]; [[ ${REF_KIND:-tag} != tag ]] || printf '%040d\n' 1 ;;
  repos/USA-RedDragon/relift/git/tags/0000000000000000000000000000000000000001)
    [[ $3 == --jq && $4 == *'.verification.verified'* && $4 == *'.object.type == "commit"'* ]]
    [[ ${SIGNATURE:-verified} == verified ]] || exit 0
    printf '%s\n' "${TARGET:-$FIXTURE_HEAD}" ;;
  *) exit 1 ;;
esac
GH
cat > "$w/bin/aws" <<'AWS'
#!/usr/bin/env bash
set -eu
printf 'aws %s %s\n' "$1" "$2" >> "$FIXTURE_LOG"
case "$1 $2" in
  's3api put-object')
    if [[ ${3:-} == --generate-cli-skeleton ]]; then
      [[ $4 == input && $# == 4 ]]
      if [[ ${OLD_MODEL:-0} == 1 ]]; then printf '{}\n'; else printf '{"IfNoneMatch":null}\n'; fi
      exit 0
    fi
    key='' body='' condition=''
    shift 2
    while (( $# )); do
      case $1 in
        --key) key=$2 ;;
        --body) body=$2 ;;
        --if-none-match) condition=$2 ;;
        --bucket) [[ $2 == fixture ]] ;;
        --endpoint-url) [[ $2 == https://fixture.r2.cloudflarestorage.com ]] ;;
        *) exit 1 ;;
      esac
      shift 2
    done
    [[ $condition == '*' && $key == "cli-v0.0.0/${body##*/}" && $body == "$RUNNER_TEMP/dist/"* ]]
    name=${key#*/}
    printf 'create %s\n' "$name" >> "$FIXTURE_LOG"
    if [[ ${PUT_ERROR:-} == "$name" ]]; then
      printf 'An error occurred (AccessDenied) when calling the PutObject operation: mentions PreconditionFailed\n' >&2
      exit 254
    fi
    if [[ -e $RUNNER_TEMP/remote/$name ]]; then
      printf 'An error occurred (PreconditionFailed) when calling the PutObject operation: already present\n' >&2
      exit "${AWS_CONFLICT_CODE:-254}"
    fi
    cp "$body" "$RUNNER_TEMP/remote/$name"
    ;;
  's3api list-objects-v2')
    [[ ${LIST_FAIL:-0} == 0 ]] || exit 2
    if [[ " $* " == *' --output json '* ]]; then
      [[ " $* " == *' --prefix cli-v0.0.0/ '* ]]
      python3 -I -c 'import json, os; from pathlib import Path; print(json.dumps({"Contents": [{"Key": "cli-v0.0.0/" + p.name} for p in Path(os.environ["RUNNER_TEMP"], "remote").iterdir()]}))'
    else
      printf '%s\n' "${LIST_COUNT:-0}"
    fi
    ;;
  's3 cp')
    [[ $3 == "$RUNNER_TEMP/dist" && " $* " == *' --recursive '* && " $* " == *' --no-follow-symlinks '* ]] || exit 1
    mkdir -p "$RUNNER_TEMP/remote"
    cp -R "$3/." "$RUNNER_TEMP/remote/"
    if [[ -n ${MUTATE_FILE:-} ]]; then
      printf 'mutated bytes\n' >> "$RUNNER_TEMP/remote/$MUTATE_FILE"
    fi
    ;;
  *) exit 1 ;;
esac
AWS
cat > "$w/bin/curl" <<'CURL'
#!/usr/bin/env bash
set -eu
[[ ! -v MANIFEST_SIGNING_KEY && ! -v R2_SECRET_ACCESS_KEY && ! -v R2_ACCESS_KEY_ID && ! -v GH_TOKEN ]]
[[ ! -v AWS_ACCESS_KEY_ID && ! -v AWS_SECRET_ACCESS_KEY && ! -v AWS_SESSION_TOKEN ]]
url=${!#}
case $url in
  https://mirror.invalid/cli-v0.0.0/*\?*) ;;
  *) exit 1 ;;
esac
name=${url#https://mirror.invalid/cli-v0.0.0/}
name=${name%%\?*}
printf 'readback %s\n' "$name" >> "$FIXTURE_LOG"
[[ $name != "${MISSING_FILE:-}" ]] || exit 22
cat "$RUNNER_TEMP/remote/$name"
CURL
cat > "$w/bin/cargo" <<'CARGO'
#!/usr/bin/env bash
set -eu
[[ $* == *' -p relift-keyguard -- '* ]]
[[ ! -v MANIFEST_SIGNING_KEY && ! -v R2_SECRET_ACCESS_KEY && ! -v R2_ACCESS_KEY_ID && ! -v GH_TOKEN ]]
[[ ! -v R2_ACCOUNT_ID && ! -v R2_BUCKET && ! -v AWS_ACCESS_KEY_ID && ! -v AWS_SECRET_ACCESS_KEY && ! -v AWS_SESSION_TOKEN ]]
! compgen -G "$RUNNER_TEMP/key.??????" >/dev/null || exit 1
if [[ ${!#} == "$RUNNER_TEMP/dist" ]]; then
  printf 'scan directory\n' >> "$FIXTURE_LOG"
  exit "${DIR_SCAN_EXIT:-0}"
fi
[[ ${!#} == "$RUNNER_TEMP/dist/manifest.json.sig" && -s ${!#} ]]
printf 'scan signature\n' >> "$FIXTURE_LOG"
exit "${SCAN_EXIT:-0}"
CARGO
chmod +x "$w/bin/gh" "$w/bin/aws" "$w/bin/cargo" "$w/bin/curl"
export PATH=$w/bin:$PATH
script=scripts/ci/release-extras.sh
"$script" verify-tag cli-v0.0.0 || fail 'the matching verified annotated tag should pass'
if REF_KIND=commit "$script" verify-tag cli-v0.0.0; then fail 'lightweight tag passed'; fi
if SIGNATURE=unverified "$script" verify-tag cli-v0.0.0; then fail 'unverified tag passed'; fi
if TARGET=wrong "$script" verify-tag cli-v0.0.0; then fail 'wrong commit passed'; fi

printf 'asset fixture\n' > "$w/dist/relift-linux-x64"
openssl genpkey -algorithm ED25519 -out "$w/key.pem"
openssl pkey -in "$w/key.pem" -pubout -out "$w/public.pem"
export MANIFEST_SIGNING_KEY=$(<"$w/key.pem") RUNNER_TEMP=$w
export MANIFEST_PUBLIC_KEY_HEX=$(openssl pkey -in "$w/key.pem" -pubout -outform DER | od -An -v -tx1 | tr -d ' \n' | cut -c25-88)
export GH_TOKEN=fixture AWS_ACCESS_KEY_ID=fixture AWS_SECRET_ACCESS_KEY=fixture AWS_SESSION_TOKEN=fixture
export MIRROR_BASE=https://mirror.invalid R2_ACCOUNT_ID=fixture R2_ACCESS_KEY_ID=fixture R2_SECRET_ACCESS_KEY=fixture R2_BUCKET=fixture
python3 -I scripts/ci/release_manifest.py --tag cli-v0.0.0 --dir "$w/dist" \
  --abi-header runtime/core/include/relift/abi_core.h --mirror-base "$MIRROR_BASE" \
  --github-base "https://github.com/$GITHUB_REPOSITORY/releases/download"
: > "$FIXTURE_LOG"
if MANIFEST_SIGNING_KEY= "$script" stage-mirror cli-v0.0.0 "$w/dist"; then fail 'unsigned release can proceed'; fi
if MANIFEST_PUBLIC_KEY_HEX=$(printf '%064d' 1) "$script" stage-mirror cli-v0.0.0 "$w/dist"; then fail 'signer mismatch can proceed'; fi
if R2_BUCKET= "$script" stage-mirror cli-v0.0.0 "$w/dist"; then fail 'unmirrored release can proceed'; fi
[[ ! -e $w/dist/manifest.json.sig && ! -s $FIXTURE_LOG ]] || fail 'rejected input staged or uploaded a file'
if SCAN_EXIT=1 "$script" stage-mirror cli-v0.0.0 "$w/dist"; then fail 'a rejected signature reached the mirror'; fi
[[ $(<"$FIXTURE_LOG") == 'scan signature' ]] || fail 'scan failure must stop before mirror access'
: > "$FIXTURE_LOG"
if DIR_SCAN_EXIT=1 "$script" upload cli-v0.0.0 "$w/dist"; then fail 'a rejected directory reached the mirror'; fi
[[ $(<"$FIXTURE_LOG") == 'scan directory' ]] || fail 'directory scan failure must stop before mirror access'
: > "$FIXTURE_LOG"
"$script" stage-mirror cli-v0.0.0 "$w/dist" || fail 'matching signer and configured mirror should pass'
openssl pkeyutl -verify -pubin -inkey "$w/public.pem" -rawin -in "$w/dist/manifest.json" -sigfile "$w/dist/manifest.json.sig"
[[ $(<"$FIXTURE_LOG") == $'scan signature\nscan directory\naws s3api list-objects-v2\naws s3 cp\nreadback SHA256SUMS\nreadback manifest.json\nreadback manifest.json.sig\nreadback relift-linux-x64' ]] || fail 'wrong mirror command sequence, missing anonymous post-copy byte readback'
for name in SHA256SUMS manifest.json manifest.json.sig relift-linux-x64; do
  if MUTATE_FILE=$name "$script" upload cli-v0.0.0 "$w/dist"; then fail "mutated mirror object passed: $name"; fi
done
if MISSING_FILE=manifest.json.sig "$script" upload cli-v0.0.0 "$w/dist"; then fail 'missing mirror signature passed'; fi
for control in LIST_FAIL=1 LIST_COUNT=1; do
  : > "$FIXTURE_LOG"
  if env "$control" "$script" upload cli-v0.0.0 "$w/dist"; then fail "unsafe mirror retry passed: $control"; fi
  [[ $(<"$FIXTURE_LOG") == $'scan directory\naws s3api list-objects-v2' ]] || fail "copied without an empty prefix: $control"
done
cp "$w/dist/manifest.json" "$w/unswapped.json"
rm "$w/dist/manifest.json.sig"
: > "$FIXTURE_LOG"
if MIRROR_BASE=https://wrong.invalid "$script" stage-mirror cli-v0.0.0 "$w/dist"; then fail 'assembly configured for another mirror can proceed'; fi
[[ ! -e $w/dist/manifest.json.sig && ! -s $FIXTURE_LOG ]] || fail 'bad manifest mirror staged or uploaded a file'
cmp "$w/unswapped.json" "$w/dist/manifest.json"

mkdir "$w/partial"
cp "$w/dist/relift-linux-x64" "$w/partial/"
mv "$w/remote" "$w/previous"
mv "$w/partial" "$w/remote"
printf 'signed root generation sentinel\n' > "$w/index.json"
: > "$FIXTURE_LOG"
AWS_CONFLICT_CODE=255 LIST_COUNT=1 "$script" stage-mirror cli-v0.0.0 "$w/dist" --create-only || fail 'create-only mirror must resume a partial upload with an identical existing payload'
[[ $(grep '^create ' "$FIXTURE_LOG") == $'create SHA256SUMS\ncreate manifest.json\ncreate manifest.json.sig\ncreate relift-linux-x64' ]] || fail 'did not use a conditional put for every tag file'
[[ $(grep '^readback ' "$FIXTURE_LOG") == $'readback SHA256SUMS\nreadback manifest.json\nreadback manifest.json.sig\nreadback relift-linux-x64' ]] || fail 'partial retry did not read every object back'
: > "$FIXTURE_LOG"
LIST_COUNT=1 "$script" stage-mirror cli-v0.0.0 "$w/dist" --create-only || fail 'create-only mirror must accept an identical complete retry'
cmp "$w/dist/manifest.json.sig" "$w/remote/manifest.json.sig"
tr '[:lower:]' '[:upper:]' < "$w/dist/relift-linux-x64" > "$w/remote/relift-linux-x64"
cp "$w/remote/relift-linux-x64" "$w/contender"
if "$script" stage-mirror cli-v0.0.0 "$w/dist" --create-only; then fail 'create-only mirror accepted a differing existing payload'; fi
cmp "$w/contender" "$w/remote/relift-linux-x64"
cp "$w/dist/relift-linux-x64" "$w/remote/relift-linux-x64"
: > "$FIXTURE_LOG"
if DIR_SCAN_EXIT=1 "$script" stage-mirror cli-v0.0.0 "$w/dist" --create-only; then fail 'create-only mirror ignored a failed scan'; fi
[[ $(<"$FIXTURE_LOG") == $'scan signature\nscan directory' ]] || fail 'create-only mirror accessed storage before a passing scan'
for control in OLD_MODEL=1 LIST_FAIL=1; do
  : > "$FIXTURE_LOG"
  if env "$control" "$script" stage-mirror cli-v0.0.0 "$w/dist" --create-only; then fail "unsafe create-only upload passed: $control"; fi
  if grep -qE '^create |^aws s3 cp' "$FIXTURE_LOG"; then fail "unsafe create-only write attempted: $control"; fi
done
: > "$FIXTURE_LOG"
if PUT_ERROR=SHA256SUMS "$script" stage-mirror cli-v0.0.0 "$w/dist" --create-only; then fail 'create-only mirror ignored an unrelated service error'; fi
if grep -q '^readback ' "$FIXTURE_LOG"; then fail 'unexpected service error reached readback'; fi
printf 'unexpected\n' > "$w/remote/unlisted"
: > "$FIXTURE_LOG"
if "$script" stage-mirror cli-v0.0.0 "$w/dist" --create-only; then fail 'create-only mirror accepted an unlisted existing object'; fi
if grep -qE '^create |^aws s3 cp' "$FIXTURE_LOG"; then fail 'create-only writes proceeded with an unlisted object'; fi
[[ $(<"$w/index.json") == 'signed root generation sentinel' ]] || fail 'component upload changed the root index'
printf 'release preflight: ok\n'
