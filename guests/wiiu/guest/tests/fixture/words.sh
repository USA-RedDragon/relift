#!/bin/sh
# Rebuilds espresso-words.txt: 400000 seeded random words disassembled by binutils for the 750CL (devkitPPC),
# thinned to at most 12 words per mnemonic and 600 refused words, plus the words of the known gaps in full.
# Lines: `word mnemonic`; a refused word has mnemonic `.long`.
set -e
od=${DEVKITPRO:-/opt/devkitpro}/devkitPPC/bin/powerpc-eabi-objdump
t=$(mktemp -d)
awk 'BEGIN { srand(750); for (i = 0; i < 400000; i++) printf "%c%c%c%c", int(rand()*256), int(rand()*256), int(rand()*256), int(rand()*256) }' > "$t/w.bin"
$od -D -b binary -m powerpc:common -M 750cl -EB "$t/w.bin" | awk -F'\t' '
  NF >= 3 && $1 ~ /:$/ { n = split($3, p, " "); m = (n ? p[1] : ".long"); w = $2; gsub(/ /, "", w); print w, m }' > "$t/all.txt"
awk '{ c[$2]++; keep = ($2 == ".long") ? (c[$2] <= 600) : (c[$2] <= 12); if (keep) print }' "$t/all.txt" > "$(dirname "$0")/espresso-words.txt"
rm -rf "$t"
