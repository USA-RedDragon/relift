# PS4 startup and import provenance

The relift-owned files below are covered by the repository's MIT license. The
original PS4 SDK work (`6d07612e69`, `0da1a49112`, `c76a17d222`,
`df534759d5`) recorded public interface sources. The shipped SDK sources do
not include OpenOrbis code or Sony binaries. The OpenOrbis-linked ELF was used
to check import names, not as implementation source.

| File | Interface facts and source |
| --- | --- |
| `crt1.S` | [System V AMD64 psABI](https://gitlab.com/x86-psABIs/x86-64-ABI) calling convention; the PS4 loader's `rdi` argument block and ORBI process parameters, documented in public PS4 ELF loader notes and the [PS4 DEV Wiki](https://www.psdevwiki.com/ps4/). Constructor coordination is relift code, with the two possible loader behaviors exercised by `tests/test_sdk.py`. |
| `crtlib.S` | [PS4 DEV Wiki](https://www.psdevwiki.com/ps4/) SCE module parameter notes and [ELF gABI](https://gabi.xinuos.com/) constructor and destructor arrays. The module initialization and finalization loops are relift code. |
| `link.ld` | [ELF gABI](https://gabi.xinuos.com/) segments and section layout, PS4 loader alignment and SCE parameter sections from public [PS4 DEV Wiki](https://www.psdevwiki.com/ps4/) notes, and LLVM libunwind's bare-metal `__eh_frame_*` interface. |
| `gen_stubs.py` | Relift generator using ELF symbol and `DT_SONAME` semantics from the [ELF gABI](https://gabi.xinuos.com/). Stub bodies trap and are not meant to execute. |
| `imports.txt` | API names from the [PS4 DEV Wiki libkernel export list](https://www.psdevwiki.com/ps4/Libkernel) and the platform's GNM, VideoOut, Pad and UserService library interfaces. Coverage checked against the undefined dynamic symbols of the OpenOrbis-linked ELF. |
| `include/orbis/libkernel.h` | PS4 kernel names and signatures are interface declarations, based on the public libkernel API and FreeBSD declarations for POSIX types. |
| `include/orbis/Pad.h` | Public Pad interface signatures, button values and state layout; declarations only. |
| `include/orbis/UserService.h` | Public UserService initialization and user-ID interfaces; declarations only. |
| `include/orbis/VideoOut.h` | Public VideoOut signatures and flip status and buffer attribute layouts; declarations only. |
| `tests/baseline-undefined.txt` | Undefined dynamic names from the OpenOrbis-linked comparison ELF, with no code or object bytes. |
| `tests/test_sdk.py` | Relift-authored tests using synthetic objects and ELF metadata; no externally authored fixture code. |

The separate source-built C runtime still has the third-party inputs and
notices described in `scripts/toolchain/ps4-runtime/README.md`. The comparison
ELFs are test outputs, not inputs to the relift SDK link.
