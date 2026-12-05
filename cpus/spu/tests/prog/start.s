# The SPU program's entry: a stack at the top of local store, main, and
# stop with the signal 0x2000 (relift's KAT convention for "done").
    .section .text.start, "ax"
    .global _start
_start:
    ila     $1, 0x3fff0
    il      $2, 0
    brsl    $0, main
    stop    0x2000
