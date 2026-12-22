#!/bin/sh
set -eu
if [ "$1" = get-serialno ]; then echo selected; exit 0; fi
[ "$1" = -s ]
if [ "$2" = fixture ]; then
    [ "$3" = get-serialno ]
    echo selected
    exit 0
fi
[ "$2" = selected ]
shift 2
case "$1:$2" in
  push:*)
    [ "$3" = /sdcard/Android/data/dev.test.game/files/romfs.img ]
    cp "$2" "$MOCK_ADB_FILE"
    if [ -n "${MOCK_COPIES:-}" ]; then printf 'copy\n' >> "$MOCK_COPIES"; fi ;;
  shell:'sha256sum < '*romfs.img*) sha256sum < "$MOCK_ADB_FILE" ;;
  shell:*"stat -c '%s %n'"*)
    printf '%s /sdcard/Android/data/dev.test.game/files/romfs.img\n' "$(wc -c < "$MOCK_ADB_FILE")" ;;
  shell:"mkdir -p '/sdcard/Android/data/dev.test.game/files'"|shell:u=*) ;;
  *) exit 1 ;;
esac
