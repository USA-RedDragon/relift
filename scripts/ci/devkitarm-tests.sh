set -euo pipefail
. "$(dirname "$0")/devkitarm-image.sh"
root=${1:?private SDK directory required}
mkdir "$root"
docker image inspect "$DEVKITARM_IMAGE" >/dev/null 2>&1 || docker pull -q "$DEVKITARM_IMAGE"
docker run --rm --pull never --network none "$DEVKITARM_IMAGE" \
  tar -C /opt/devkitpro -cf - devkitARM libctru tools/bin/3dsxtool | tar -C "$root" --no-same-owner -xf -
cd "$root"
printf '%s\n' \
  'dee8474bfc30687103ad530f4fd76af13169446dd45a3ca6b87af0ad87e2c20c  tools/bin/3dsxtool' \
  '5e72cd24512b57908545e928cf0a1c1affbb8535f97773d7007be8f10f0e02bc  libctru/lib/libctru.a' \
  'b5b42377907a7dd28dd1a13b1c3df709f2dce69a900a3f7669c269cc120ddf17  devkitARM/bin/arm-none-eabi-gcc' | sha256sum --check --strict
for exe in tools/bin/3dsxtool devkitARM/bin/arm-none-eabi-{as,ld,gcc}; do test -x "$exe"; done
