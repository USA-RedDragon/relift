#!/usr/bin/env bash
# Tests for release-extras.sh: notes from commit subjects, and the mirror upload and the
# manifest signature skipping cleanly while their secrets are missing.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work_parent=${TMPDIR:-$HOME/.cache}
mkdir -p "$work_parent"
w=$(mktemp -d "$work_parent/extras.XXXXXX")
trap 'rm -rf "$w"' EXIT
fail() { echo "FAIL: $*" >&2; exit 1; }
git init -q "$w/r"; cd "$w/r"
git config user.name t; git config user.email t@t; git config tag.gpgSign false; git config commit.gpgSign false
mkdir -p runtime/guests/gb runtime/guests/gba relift
commit() { echo "$RANDOM" > "$1"; git add -A; git commit -qm "$2"; }
commit relift/a "cli: first"
git tag cli-v0.0.0
commit runtime/guests/gb/a "gb: first"
git tag runtime-gb-v0.0.0
commit relift/b "cli: second"
commit runtime/guests/gb/b "gb: second"
commit runtime/guests/gba/b "gba: unrelated"
commit relift/c "Merge noise [skip ci]"

notes=$("$here/release-extras.sh" notes cli-v0.1.0 relift)
grep -q "cli: second" <<<"$notes" || fail "cli notes miss a cli commit"
grep -q "cli: first" <<<"$notes" && fail "cli notes repeat a commit before the last tag"
grep -q "gb: second" <<<"$notes" && fail "cli notes include a path outside the filter"
notes=$("$here/release-extras.sh" notes runtime-gb-v0.1.0 runtime/guests/gb)
grep -q "gb: second" <<<"$notes" || fail "gb notes miss its commit"
grep -q "gba: unrelated" <<<"$notes" && fail "gb notes include another guest"
notes=$("$here/release-extras.sh" notes runtime-gba-v0.0.0 runtime/guests/gba)
grep -q "gba: unrelated" <<<"$notes" || fail "first release of a component lists its history"

mkdir "$w/dist"; echo '{}' > "$w/dist/manifest.json"; echo x > "$w/dist/a"
log=$(env -u R2_ACCOUNT_ID -u R2_ACCESS_KEY_ID -u R2_SECRET_ACCESS_KEY -u R2_BUCKET "$here/release-extras.sh" upload cli-v0.1.0 "$w/dist")
grep -q "mirror upload skipped" <<<"$log" || fail "missing secrets must skip with a log line"
grep -q "R2_BUCKET" <<<"$log" || fail "the skip line names the missing secret"
log=$(R2_ACCOUNT_ID=secretacct R2_ACCESS_KEY_ID=secretid R2_SECRET_ACCESS_KEY=secretkey R2_BUCKET= "$here/release-extras.sh" upload cli-v0.1.0 "$w/dist")
grep -q "R2_BUCKET" <<<"$log" || fail "a partly set mirror names what is missing"
grep -qE "secretacct|secretid|secretkey" <<<"$log" && fail "a secret was printed"

log=$(env -u MANIFEST_SIGNING_KEY "$here/release-extras.sh" sign "$w/dist")
grep -q "signing skipped" <<<"$log" || fail "no key must skip"
[ ! -e "$w/dist/manifest.json.sig" ] || fail "no signature without a key"
openssl genpkey -algorithm ed25519 -out "$w/k.pem" 2>/dev/null
openssl pkey -in "$w/k.pem" -pubout -out "$w/k.pub"

# Exercise the real keyguard wrapper without building Rust on a fresh HOME.
mkdir "$w/bin"
cat > "$w/bin/cargo" <<'CARGO'
#!/usr/bin/env bash
set -eu
[[ $1 == run && $* == *' -p relift-keyguard -- '* ]]
[[ ${!#} == "$RUNNER_TEMP/dist/manifest.json.sig" && -s ${!#} ]]
[[ ! -v MANIFEST_SIGNING_KEY ]]
: > "$RUNNER_TEMP/scanned"
CARGO
chmod +x "$w/bin/cargo"
PATH="$w/bin:$PATH" RUNNER_TEMP="$w" MANIFEST_SIGNING_KEY=$(cat "$w/k.pem") \
  "$here/release-extras.sh" sign "$w/dist" >/dev/null
[ -f "$w/scanned" ] || fail "signature was not scanned"
openssl pkeyutl -verify -pubin -inkey "$w/k.pub" -rawin -in "$w/dist/manifest.json" -sigfile "$w/dist/manifest.json.sig" >/dev/null || fail "signature does not verify"
echo "test_release_extras: ok"
