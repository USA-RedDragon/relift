# Orbis flexible memory HLE

The PS5 firmware 13.60 (`0x13600007`) observations cover writable anonymous flexible maps, flag `0x80`, rejection of `0x8000`, fixed replacement, and fixed/no-overwrite collision. The protection query reports the new read-only protection after `sceKernelMprotect`; mode-zero virtual and protection queries return `0x8002000d` after unmapping. Only the public observation logs inform these behaviors.[1][2]

Relift uses its guest virtual arena and 16 KiB guest pages. Nonfixed addresses are hints, not promises of console addresses. Fixed replacement is limited to free space and flexible mappings; mappings have separate identities even when adjacent and equally protected. The implemented protection subset is CPU none, read and read/write. `sceKernelVirtualQuery` accepts mode zero and a 72-byte output; it reports the flexible span and CPU protection, with a synthetic `anon:` identifier and no physical offset. Unsupported backing, protection, flags and query modes stop with the API name. BSD `mmap` cannot replace flexible mappings; both unmap wrappers can retire them.

There is no direct-memory pool or flexible-memory accounting model. `sceKernelGetDirectMemorySize`, `sceKernelAllocateMainDirectMemory`, `sceKernelMapDirectMemory`, `sceKernelMapDirectMemory2`, `sceKernelDirectMemoryQuery` and `sceKernelReleaseDirectMemory` remain unimplemented. Direct memory would require a justified guest-visible pool and persistent backing across views, not an anonymous allocation per mapping. Flexible release and availability calls are also unimplemented: the public release observations show bytes and mapped spans retained, not a basis for claiming that relift releases backing or updates a budget.[2]

## Sources

[1] [PS5 FW 13.60 flexible memory mapping observation log](https://gist.github.com/orezraey/95e052751bbc5c199202630c9c0244da)

[2] [PS5 FW 13.60 flexible release observation logs](https://gist.github.com/orezraey/bb39fad9050000ad2202daa23dc14b97)
