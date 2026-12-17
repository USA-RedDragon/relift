# x86-TSO litmus tests and ordering cost kernels

`litmus.c` is one Linux program, built for i386 or x86-64, holding the
x86-TSO litmus tests SB, SB with fences, MP, LB, IRIW and 2+2W (Owens,
Sarkar, Sewell 2009) and three kernels (a word copy, REP MOVSD, xxHash32,
and an XCHG spin lock). Each test runs 100000 rounds on fresh words; a round
starts at a LOCK XADD barrier. Run natively it prints the outcome counts this
CPU gives, which are the allowed set; the fences are `LOCK OR [ESP], 0`.

    zig cc -target x86-linux-musl -static -mcpu=i686 -mno-sse -mno-sse2 -mno-mmx -O2 -fno-builtin -o litmus.i386 litmus.c
    zig cc -target x86_64-linux-musl -static -O2 -fno-builtin -o litmus.x64 litmus.c

The lifted run: import `litmus.i386` into a relift project and build it with
`RELIFT_X86_TSO_POC=1` (the x64-tso proof of concept: plain guest loads
become acquire, stores release, except ESP- and EBP-relative ones), then

    sh bundle.sh litmus.i386 <project>/build/host/c bundle
    CC=clang CFLAGS="-mcpu=apple-m2" sh bundle/matrix.sh bundle    # or the NDK clang, LIBS=, -static
    bundle/run-rcpc litmus      # outcome counts; FORBIDDEN lines are non-TSO outcomes
    bundle/run-rcpc bench 9     # kernel times, best of 9

`bundle.sh` requires a new or empty output directory and does not overwrite an
existing bundle. Use a new directory to rebuild. With `TMPDIR` set to writable
scratch, run `python3 -B test_bundle.py` to check packaging on x86 Linux.

`loopver.py` versions call-free loops on an `rl_guest_mt` flag (`version kernels.c kernels-v.c`, then build run.c with kernels-v.c; `RL_MT=0` runs the plain bodies) and counts how many ordered accesses sit in such loops (`stats`).

These are recovered experiment assets. The lifted recipe above requires the
historical `RELIFT_X86_TSO_POC` lowering, not provided by the current emitter.
With `TMPDIR` set to a writable scratch directory, run `python3 -B test_native.py`
on x86 Linux and `python3 -B test_loopver.py` on any host with a C compiler.

`run.c` runs the lifted functions on host threads over one 4 GiB guest
window, with no Linux guest layer. `matrix.sh` builds one harness per
lowering (`relift/x86/abi.h`, `RL_X86_MO`). `unaligned.c` checks whether an
arm64 host's LDAPR, LDAR and STLR take a misaligned address.

The design and the measured results are in `.work/design/020-x86-memory-order.md`.
