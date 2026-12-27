# Orbis guest signal waits (PS4 and PS5)

The raw syscall rosters record thread-directed signal ingress (`thr_kill`, 433). The first runtime slice supports the `id == -1` form targeting live peer guest threads, with existing HLE `sigaction` to install a simple handler. This does not inject a host signal. A deliverable guest signal wakes raw nanosleep (240), writes the requested remaining duration, and runs its handler on the interrupted guest thread before returning BSD `EINTR` (including with `SA_RESTART`). The synthetic two-thread test checks both profiles, guest carry and errno, the handler argument, and the exact remainder write width.

FreeBSD 11.0 behavioral references, BSD-licensed pin `8d2708de5d6112a492744d367cfdfb8fd219227a` (no upstream source copied):

- [`sys/kern/syscalls.master`:775–776](https://github.com/freebsd/freebsd-src/blob/8d2708de5d6112a492744d367cfdfb8fd219227a/sys/kern/syscalls.master#L775-L776) and [`sys/kern/kern_thr.c`:379–423](https://github.com/freebsd/freebsd-src/blob/8d2708de5d6112a492744d367cfdfb8fd219227a/sys/kern/kern_thr.c#L379-L423): the `-1` thread selector, peer exclusion, signal zero and raw argument widths.
- [`sys/sys/signal.h`:120–126, 321–353](https://github.com/freebsd/freebsd-src/blob/8d2708de5d6112a492744d367cfdfb8fd219227a/sys/sys/signal.h#L321-L353): `SIGUSR1` is 30, handler and mask representation, and action flags.
- [`sys/kern/kern_time.c`:486–557](https://github.com/freebsd/freebsd-src/blob/8d2708de5d6112a492744d367cfdfb8fd219227a/sys/kern/kern_time.c#L486-L557): interruptible sleep, restart normalization, and interruption-only remainder copyout.

No row is promoted: numeric thread selectors, process-directed and external ingress, raw `sigaction`/`sigprocmask`, alternate stacks, per-origin `siginfo`, native guest signal frames and `sigreturn`, and interrupting raw `poll`/`select` still need independent work. The BSD reference does not establish full console behavior.
