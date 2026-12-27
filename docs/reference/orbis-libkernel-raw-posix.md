# Orbis PS5 libkernel POSIX aliases

`_open`, `_read`, `_close`, `_nanosleep`, and `_sigprocmask` are restricted to PS5 libkernel. [FreeBSD's amd64 syscall veneer at `5ed7eb0d`](https://github.com/freebsd/freebsd-src/blob/5ed7eb0d97ba4436218e810f61bd059acba984c2/lib/libc/amd64/SYS.h) and [its symbol map](https://github.com/freebsd/freebsd-src/blob/5ed7eb0d97ba4436218e810f61bd059acba984c2/lib/libc/sys/Symbol.map) establish the underscored syscall forms and POSIX errno convention. The [Orbis export inventory](https://www.psdevwiki.com/ps4/Libkernel) names these same imports. No upstream implementation is copied, and cancellation behavior is not emulated.

The I/O aliases share the existing guest descriptor table and pinned read-only app0 resolver. Reads return a signed byte count independently of the SCE error namespace. Sleep and signal-mask aliases share the existing guest implementations.
