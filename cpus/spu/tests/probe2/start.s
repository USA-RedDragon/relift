# The second probe's entry: as the first's, with the case set in r4.
    .section .text.start, "ax"
    .global _start
_start:
    ila     $1, 0x3fff0
    il      $2, 0
    brsl    $0, main
    il      $3, 0
    wrch    $ch28, $3
    stop    0x102
