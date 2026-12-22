#!/bin/sh
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
cd "$here/../../../.."
out=$(mktemp -d "${TMPDIR:?set TMPDIR to a private scratch directory}/frame-stats.XXXXXXXX")
trap 'rm -rf -- "$out"' EXIT
print=${1-}
case $("${CC:-clang}" -dumpmachine) in x86_64*) set -- -mcx16 ;; *) set -- ;; esac
"${CC:-clang}" -std=c11 -D_GNU_SOURCE -DRL_BUILDING_RUNTIME -ffunction-sections -fdata-sections \
    -Wall -Wextra -Werror -Wshadow -Wstrict-prototypes -Wmissing-prototypes "$@" ${CFLAGS-} \
    -Icore/include -Icore -Icpus/arm64/include -Icpus/arm64 -Iguests/switch -Igpuapi/vk \
    "$here/test.c" guests/switch/srv_vi_bq.c core/frame_stats.c -Wl,--gc-sections,--wrap=clock_gettime -pthread -o "$out/test"
export LC_ALL=C
for mode in regular capacity disabled; do
    "$out/test" "$mode"
done > "$out/actual.txt"
diff -u "$here/expected.txt" "$out/actual.txt"
"$out/test" ranks > "$out/ranks.txt"
diff -u "$here/expected-ranks.txt" "$out/ranks.txt"
if [ "$print" = --print ]; then
    cp "$out/actual.txt" /dev/stdout
fi
