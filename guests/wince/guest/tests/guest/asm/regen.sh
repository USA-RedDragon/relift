set -eu
here=$(cd "$(dirname "$0")" && pwd)
work=${1:?directory for the build}
for v in v4 v5 sys undef vfp; do
    clang --target=armv6k-none-eabi -mfloat-abi=hard -mfpu=vfpv2 -c "$here/$v.s" -o "$work/$v.o"
    ld.lld -Ttext=0x11000 -e start --no-rosegment "$work/$v.o" -o "$work/$v.elf"
    llvm-objcopy -O binary -j .text "$work/$v.elf" "$work/$v.bin"
done