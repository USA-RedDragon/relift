# The probe's entry: a stack at the top of local store, main with the
# output address the PPU passed (r3, as a 64-bit value in the preferred
# doubleword), then the lv2 SPU thread exit: the exit status into the
# outbound mailbox and stop 0x102, as PSL1GHT's spu_thread_exit does.
# sysSpuThreadGroupJoin returns only once the thread has exited this way; a
# stop with any other code leaves the thread stopped and the join waiting.
    .section .text.start, "ax"
    .global _start
_start:
    ila     $1, 0x3fff0
    il      $2, 0
    brsl    $0, main
    il      $3, 0
    wrch    $ch28, $3
    stop    0x102
