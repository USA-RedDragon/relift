#!/bin/sh
set -eu
[ "$1:$2" = devicectl:device ]
action="$3:$4"
shift 4
src= dst= list= sub= dev= domain=
while [ "$#" -gt 0 ]; do
    case "$1" in
      --source) src=$2 ;;
      --destination) dst=$2 ;;
      --json-output) list=$2 ;;
      --subdirectory) sub=$2 ;;
      --device) dev=$2 ;;
      --domain-type) domain=$2 ;;
      --domain-identifier) [ -n "$2" ] ;;
      *) exit 1 ;;
    esac
    shift 2
done
[ "$dev:$domain" = fixture:appDataContainer ]
case "$action" in
  info:files)
    if [ "$sub" = Documents ]; then
        printf '{"relativePath":"romfs.img","resources":{"isDirectory":false},"metadata":{"size":%s}}\n' "$(wc -c < "$MOCK_ADB_FILE")" > "$list"
    else
        printf '{}\n' > "$list"
    fi ;;
  copy:to)
    [ "$dst" = Documents/romfs.img ]
    cp "$src" "$MOCK_ADB_FILE"
    printf 'copy\n' >> "$MOCK_COPIES" ;;
  copy:from)
    [ "$src" = Documents/romfs.img ]
    cp "$MOCK_ADB_FILE" "$dst" ;;
  *) exit 1 ;;
esac
