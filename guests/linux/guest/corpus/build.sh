#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:?usage: build.sh OUT_DIR}
mkdir -p "$out"
target=${TARGET:-aarch64-linux-musl}
case $target in
x86-linux-*) arch=i386; goarch=386 ;;
x86_64-linux-*) arch=x86_64; goarch=amd64 ;;
powerpc-linux-*) arch=ppc; goarch= ;;
arm-linux-*) arch=arm; goarch= ;;
*) arch=aarch64; goarch=arm64 ;;
esac
has_main() { [ -f "$1/main.c" ] || [ -f "$1/main.cpp" ] || [ -f "$1/main.go" ]; }
extra=
[ "$arch" = i386 ] && extra="-mcpu=i686 -mno-sse -mno-sse2 -mno-mmx"
[ "$arch" = x86_64 ] && extra="-mcpu=x86_64"
[ "$arch" = arm ] && extra="-mcpu=mpcore -marm"
for dir in "$here"/*/; do
    has_main "$dir" || continue
    [ -n "${ONLY_DYNAMIC:-}" ] && break
    name=$(basename "$dir")
    case $arch in
    aarch64) [ -f "$dir/i386_only" ] && continue; [ -f "$dir/x86_64_only" ] && continue; [ -f "$dir/x86_only" ] && continue ;;
    i386) [ -f "$dir/aarch64_only" ] && continue; [ -f "$dir/x86_64_only" ] && continue ;;
    x86_64) [ -f "$dir/aarch64_only" ] && continue; [ -f "$dir/i386_only" ] && continue ;;
    ppc) [ -f "$dir/aarch64_only" ] && continue; [ -f "$dir/i386_only" ] && continue; [ -f "$dir/x86_64_only" ] && continue ;;
    arm) [ -f "$dir/aarch64_only" ] && continue; [ -f "$dir/i386_only" ] && continue; [ -f "$dir/x86_64_only" ] && continue; [ -f "$dir/x86_only" ] && continue ;;
    esac
    if [ -f "$dir/main.go" ]; then
        [ -n "$goarch" ] || continue
        command -v go >/dev/null || continue
        (cd "$dir" && GOOS=linux GOARCH=$goarch CGO_ENABLED=0 GO111MODULE=off go build -trimpath -o "$out/$name.static" main.go)
        continue
    fi
    [ -f "$dir/dynamic_only" ] && continue
    if [ -f "$dir/main.cpp" ]; then
        cc="zig c++"
        src="$dir/main.cpp"
    else
        cc="zig cc"
        src="$dir/main.c"
    fi
    variants=static
    [ -f "$dir/variants" ] && variants="static $(cat "$dir/variants")"
    for v in $variants; do
        case $v in
        static) flags="-static" ;;
        pie) flags="-static -pie -fPIE" ;;
        *) echo "unknown variant $v" >&2; exit 1 ;;
        esac
        $cc -target $target $flags $extra -O2 -fno-sanitize=undefined -o "$out/$name.$v" "$src" -lm
    done
done

gcc=${AARCH64_GCC:-}
if [ -n "$gcc" ] && [ "$arch" = aarch64 ]; then
    gxx="${gcc%gcc}g++"
    for dir in "$here"/*/; do
        has_main "$dir" || continue
        name=$(basename "$dir")
        [ -f "$dir/main.go" ] && continue
        [ -f "$dir/i386_only" ] && continue
        [ -f "$dir/x86_64_only" ] && continue
        [ -f "$dir/x86_only" ] && continue
        if [ -f "$dir/main.cpp" ]; then
            cc=$gxx
            src="$dir/main.cpp"
            libsrc="$dir/lib.cpp"
        else
            cc=$gcc
            src="$dir/main.c"
            libsrc="$dir/lib.c"
        fi
        flags="-O2 -I$dir"
        if [ -f "$libsrc" ]; then
            $cc $flags -shared -fPIC -o "$out/lib$name.so" "$libsrc"
            if [ -f "$dir/dlopen" ]; then
                link="-ldl"
            else
                link="-L$out -l$name"
            fi
            $cc $flags -o "$out/$name.dyn" "$src" $link "-Wl,-rpath,\$ORIGIN" -lm
        else
            $cc $flags -o "$out/$name.dyn" "$src" -lm
        fi
        [ -f "$dir/dynamic_only" ] && continue
        if [ -f "$dir/main.cpp" ]; then
            $gxx -static -O2 -o "$out/$name.gnu" "$dir/main.cpp"
        else
            $gcc -static -O2 -o "$out/$name.gnu" "$dir/main.c" -lm
        fi
    done
fi

if [ "$arch" = x86_64 ] && [ -z "${ONLY_STATIC:-}" ]; then
    glibc=${GLIBC_VERSION:-2.31}
    for dir in "$here"/*/; do
        has_main "$dir" || continue
        name=$(basename "$dir")
        [ -f "$dir/main.go" ] && continue
        [ -f "$dir/aarch64_only" ] && continue
        [ -f "$dir/i386_only" ] && continue
        [ -f "$dir/x86_64_no_dyn" ] && continue
        if [ -f "$dir/main.cpp" ]; then
            cc="zig c++"
            src="$dir/main.cpp"
            libsrc="$dir/lib.cpp"
        else
            cc="zig cc"
            src="$dir/main.c"
            libsrc="$dir/lib.c"
        fi
        t=x86_64-linux-gnu.$glibc
        flags="-O2 -fno-sanitize=undefined -I$dir"
        if [ -f "$libsrc" ]; then
            $cc -target $t $flags -shared -fPIC -o "$out/lib$name.so" "$libsrc"
            if [ -f "$dir/dlopen" ]; then
                link="-ldl"
            else
                link="-L$out -l$name"
            fi
            $cc -target $t $flags -o "$out/$name.dyn" "$src" $link "-Wl,-rpath,\$ORIGIN" -lm
        else
            $cc -target $t $flags -o "$out/$name.dyn" "$src" -lm
        fi
    done
fi

if [ "$arch" = ppc ] && [ -z "${ONLY_STATIC:-}" ]; then
    for dir in "$here"/*/; do
        has_main "$dir" || continue
        name=$(basename "$dir")
        [ -f "$dir/main.go" ] && continue
        [ -f "$dir/aarch64_only" ] && continue
        [ -f "$dir/i386_only" ] && continue
        [ -f "$dir/x86_64_only" ] && continue
        [ -f "$dir/ppc_no_dyn" ] && continue
        if [ -f "$dir/main.cpp" ]; then
            cc="zig c++"
            src="$dir/main.cpp"
            libsrc="$dir/lib.cpp"
        else
            cc="zig cc"
            src="$dir/main.c"
            libsrc="$dir/lib.c"
        fi
        flags="-target $target -O2 -fno-sanitize=undefined -I$dir"
        if [ -f "$libsrc" ]; then
            $cc $flags -shared -fPIC -o "$out/lib$name.so" "$libsrc"
            if [ -f "$dir/dlopen" ]; then
                link=
            else
                link="-L$out -l$name"
            fi
            $cc $flags -dynamic -o "$out/$name.dyn" "$src" $link "-Wl,-rpath,\$ORIGIN" -lm
        else
            $cc $flags -dynamic -o "$out/$name.dyn" "$src" -lm
        fi
    done
fi
