# A self-contained REL v3. Regenerate in this directory with devkitPPC:
# powerpc-eabi-as -mgekko module.s -o module.o
# powerpc-eabi-objcopy -O binary -j .text module.o module.rel
.text
base:
.long 7,0,0,4,sections-base,0,0,3,4,records-base,imports-base,8
.byte 1,0,0,0
.long 0,0,0,4,4,records-base
sections:
.long 0,0,code-base+1,datum-code,datum-base,4,0,4
code:
    lis 4,0
    lwz 3,0(4)
    addi 3,3,1
    blr
datum:
.long 41
imports:
.long 7,records-base
records:
.short 0
.byte 202,1
.long 0
.short 2
.byte 6,2
.long 0
.short 4
.byte 4,2
.long 0
.short 0
.byte 203,0
.long 0
