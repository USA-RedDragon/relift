F="-marm -O1 -ffreestanding -fno-builtin -nostdlib -fno-pic -fno-pie -mcpu=arm946e-s"
for v in EE FL ED; do D=""; G=RLSV; [ $v = FL ] && D=-DFLASH && G=YSRD; [ $v = ED ] && D=-DEDGE
 arm-none-eabi-gcc $F $D -c a9.c -o a9$v.o && arm-none-eabi-ld -T l9.ld a9$v.o -o a9$v.elf 2>/dev/null && arm-none-eabi-objcopy -O binary a9$v.elf a9$v.bin
 ndstool -c t.nds -9 a9$v.bin -7 a7.bin -r9 0x02000000 -e9 0x02000800 -r7 0x03800000 -e7 0x03800000 -g $G >/dev/null 2>&1
 python3 -I mk.py t.nds a9$v.bin a7.bin sv$v.nds
done
