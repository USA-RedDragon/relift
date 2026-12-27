# Raw Orbis gettimeofday (116)

The syscall uses the existing guest realtime source and writes the two optional results independently, timeval first. The legacy kernel timezone is UTC in the runtime; it does not expose the host timezone or change the SCE import interface. The PS4 and PS5 `raw_gettimeofday_uses_independent_bsd_outputs` fixtures cover both output widths, nulls, copyout ordering and BSD errors.

Sources: FreeBSD 11.0 (`8d2708de5d6112a492744d367cfdfb8fd219227a`, BSD), [`sys/kern/kern_time.c:568–583`](https://github.com/freebsd/freebsd-src/blob/8d2708de5d6112a492744d367cfdfb8fd219227a/sys/kern/kern_time.c#L568-L583), [`sys/sys/_timeval.h:47–50`](https://github.com/freebsd/freebsd-src/blob/8d2708de5d6112a492744d367cfdfb8fd219227a/sys/sys/_timeval.h#L47-L50), and [`sys/sys/time.h:40–43`](https://github.com/freebsd/freebsd-src/blob/8d2708de5d6112a492744d367cfdfb8fd219227a/sys/sys/time.h#L40-L43).
