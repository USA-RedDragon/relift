#!/usr/bin/env bash
. "$(dirname "$0")/lib.sh"

pin=f727802fead11f1daa7549285548392ef87749cb
out="$CI_WORK/ps1-gpu-references-$pin"
url="https://raw.githubusercontent.com/JaCzekanski/ps1-tests/$pin"
while read -r name sha; do
  file="gpu/$name/vram.png"
  fetch "$url/$file" "$sha" "$out/$file" 20 1
done <<'PINS'
triangle d5a03568f66ee69efed3cc8516d7b79d32a2733e879ba6c543d55612ee9c9144
quad b65ecd560b78e1486481887ccdbdbd557f5e1b1df21292e6914dfc2230dd6121
transparency 622bc43fe783a1fc77833c79685793704f70c656128f8e1319fc1534cddfd75c
PINS
printf '%s\n' "$out"
