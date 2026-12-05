# The probe's entry: a stack at the top of local store, main with the
# output address the PPU passed (r3, as a 64-bit value in the preferred
# doubleword), and stop with 0x2001 when done.
    .section .text.start, "ax"
    .global _start
_start:
    ila     $1, 0x3fff0
    il      $2, 0
    brsl    $0, main
    stop    0x2001
