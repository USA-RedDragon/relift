#!/usr/bin/env bash
set -euo pipefail
bundle=${1:?usage: mirror-index-publish.sh BUNDLE}
: "${MANIFEST_PUBLIC_KEY_HEX:?}" "${MIRROR_BASE:?}" "${R2_ACCOUNT_ID:?}" "${R2_BUCKET:?}" \
  "${R2_ACCESS_KEY_ID:?}" "${R2_SECRET_ACCESS_KEY:?}"
if [[ ! $R2_ACCOUNT_ID =~ ^[a-z0-9]+$ || ! $R2_BUCKET =~ ^[a-z0-9][a-z0-9.-]*$ ]]; then
  echo 'invalid R2 account or bucket name' >&2
  exit 1
fi
unset MANIFEST_SIGNING_KEY GH_TOKEN GITHUB_TOKEN AWS_ACCESS_KEY_ID AWS_SECRET_ACCESS_KEY AWS_SESSION_TOKEN
export -n R2_ACCOUNT_ID R2_BUCKET R2_ACCESS_KEY_ID R2_SECRET_ACCESS_KEY
ci=$(dirname "$0")
python3 -EB "$ci/mirror_index.py" verify "$bundle" --mirror-base "$MIRROR_BASE"
bash "$ci/keyguard.sh" "$bundle"

upload() {
  local file=$1 type=$2
  AWS_ACCESS_KEY_ID=$R2_ACCESS_KEY_ID AWS_SECRET_ACCESS_KEY=$R2_SECRET_ACCESS_KEY \
    AWS_DEFAULT_REGION=auto AWS_EC2_METADATA_DISABLED=true \
    aws s3 cp "$bundle/$file" "s3://$R2_BUCKET/$file" --no-follow-symlinks \
      --endpoint-url "https://$R2_ACCOUNT_ID.r2.cloudflarestorage.com" \
      --content-type "$type" --cache-control 'no-store' --only-show-errors
}

upload index.json.sig application/octet-stream
upload index.json.sha256 text/plain
bash "$ci/release-extras.sh" readback-file "$bundle/index.json.sig"
bash "$ci/release-extras.sh" readback-file "$bundle/index.json.sha256"
upload index.json application/json
bash "$ci/release-extras.sh" readback "$bundle"
echo 'Published and read back the root mirror index bundle'
