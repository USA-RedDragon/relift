# Orbis PS5 pthread attribute additions

The PS5 libkernel entry points `scePthreadAttrGetstacksize`, `scePthreadAttrSetdetachstate`, and `scePthreadEqual` use the existing guest attribute and thread-handle owners. A detached attribute (`1`, versus joinable `0`) takes effect before the worker is published. These bindings do not allow reusing a running thread's stack.

The interface and detach values are recorded in [Kyty's MIT-licensed pthread ABI at `4733b7e1`](https://github.com/InoriRus/Kyty/blob/4733b7e1c91b10554a52007903d74dc76c39a230/source/emulator/src/Kernel/Pthread.cpp). The independent [FreeBSD 11.4 attribute](https://man.freebsd.org/cgi/man.cgi?query=pthread_attr&sektion=3&manpath=FreeBSD+11.4-RELEASE) and [thread equality](https://man.freebsd.org/cgi/man.cgi?query=pthread_equal&sektion=3&manpath=FreeBSD+11.4-RELEASE) manuals document the interface behavior. No upstream implementation code is included; exact PS5 hardware error precedence is unverified.
