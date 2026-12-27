# PS5 libkernel SCE filesystem imports

The [orbdata PS5 13.60 libkernel measurements](https://github.com/orbkit-dev/orbdata/blob/4d899a8687592a2d0a50ca5fd6f002dfd1677b67/measured/ps5/libkernel/core.json) (Unlicense) record the following export-to-syscall paths. The [FreeBSD 9 syscall table](https://github.com/freebsd/freebsd-src/blob/0d9d75b124880ee5a3aeb5c2af92a04340c02bef/sys/kern/syscalls.master) supplies the matching prototypes. The measurements show callers consuming 64-bit seek and write results, and the chmod and truncate rows record the SCE errno conversion. The measurements do not establish PS5 kernel arity or probe the write error paths.

| Export | NID | Observed syscall | Relift support |
| --- | --- | ---: | --- |
| `sceKernelLseek` | `oib76F-12fk` | 478 | Signed 64-bit offsets, standard seek origins, shared file cursor. SCE directory streams have no seek support. |
| `sceKernelWrite` | `4wSze92BhLI` | 4 | Sequential writes to guest stdout and stderr only. Read-only and invalid descriptors return `EBADF`. |
| `sceKernelPwrite` | `nKWi-N2HBV4` | 476 | No writable seekable guest descriptor exists; stdout and stderr return `ESPIPE` without touching their backing stream. |
| `sceKernelChmod` | `fgIsQ10xYVA` | 15 | Refuses changes to `/app0`. |
| `sceKernelTruncate` | `WlyEA-sLDf0` | 479 | Rejects negative lengths and refuses changes to `/app0`. |

These entries bind only to PS5 `libkernel`. They use the existing SCE error encoding and do not add a writable mount or change the raw POSIX imports.
