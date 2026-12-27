# Measured Zen 2 reciprocal coefficients

The x86 Sail model supplies instruction decode, register operands, memory accesses, scalar merge and vector writeback. Relift supplies the exact binary32 words captured from a desktop AMD Zen 2 for `RCPPS`, `RCPSS`, `RSQRTPS`, `RSQRTSS` and their VEX forms. The coefficients were produced by executing the instructions on synthetic binary32 inputs, not copied from vendor firmware, a manual, or another implementation. The capture program, decoder, generator, table and replay utility are Relift MIT project files. The table applies only to Relift's Zen 2 profile; desktop Zen 2 bit parity with PS5 silicon has not been measured.

| Provenance | Value |
| --- | --- |
| Vendor / CPUID.1:EAX | AuthenticAMD / `00870f10` |
| Family / model / stepping | `17h` / `71h` / `0` |
| XCR0 | `0000000000000007` |
| Guarded capture executable SHA-256 | `04b5899d95f77194c1a42d77d54cc6f6f031d254004302d49f44368ea6dabcd9` |
| Raw capture gzip SHA-256 | `40dd8c18b5117e69d46f8c7530ed8f5083a6f0cdf5b8c503256a60bb3caaf417` |
| Raw stdout SHA-256 | `2d00d4025cb62a6891644784aedcdf1d974bb354ebd9416327e69b2f58cde62f` |
| Raw stdout body SHA-256, after first LF through `END\n` | `2543d872fb3077df631042e2313ea2ec1f0b5c38c6c00d392dc4eaa6c6d84c1c` |
| Packed verifier table SHA-256 | `f67cd4b0bc622f303a31964a253e9d38b259361cdec6718ded6a96fc4893d784` |
| Generated C coefficient header SHA-256 | `fa8ff23440eb2743bf5aee2c56461648ddc38afe719e4e608c7c643dad03cdc9` |

The gzip is retained separately from Git as `zen2-capture.stdout.gz`. Verify its hash before decompressing. Run from the repository root, replacing `$CAPTURE` with an absolute path and `$TMP` with a fresh directory:

```sh
gzip -dc "$CAPTURE" > "$TMP/zen2.stdout"
python3 cpus/x86/gen/zen2/gen-zen2-table.py "$TMP/zen2.stdout" "$TMP/verify.bin" \
  --signature 00870f10 --sha256 2d00d4025cb62a6891644784aedcdf1d974bb354ebd9416327e69b2f58cde62f \
  --c-header "$TMP/zen2_approx_table.h"
cmp "$TMP/zen2_approx_table.h" runtime/cpus/x86/zen2_approx_table.h
```

The capture stores ten legacy/VEX register forms and four DAZ/FTZ modes. `R op mode start count first step` supplies contiguous affine runs modulo 2^32; `D form mode start count first step` would override the shared result (no overrides were observed). `U` rows record sampled upper-state changes. The verifier validates the header, ordered section rosters, full low-word domain, hashes, and both encoded representations against the capture. The portable C runtime has three `uint16_t[4096]` curves, 24,576 bytes in total: RCP normal inputs, RSQRT positive normal inputs with odd biased exponent, and RSQRT positive normal inputs with even biased exponent. Low 11 mantissa bits do not affect these buckets. Integer scale and special-case rules account for the other inputs. Replay numerical C results independently with the optional full-domain driver:

```sh
clang -O3 -std=c11 -ffunction-sections -fdata-sections -Iruntime/core/include \
  -Iruntime/cpus/x86/include -Iruntime/third_party/softfloat3e -Wl,--gc-sections \
  runtime/cpus/x86/fp.c cpus/x86/gen/zen2/verify_zen2_approx.c -o "$TMP/verify"
"$TMP/verify" < "$TMP/zen2.stdout"
```

Build the capture with GCC `-O3 -std=gnu11 -Wall -Wextra -Werror -static -nostdlib -fno-pie -no-pie -fno-stack-protector -fno-builtin`. It rejects nonmatching AMD hardware, missing AVX/SSE4a and invalid OS state before executing any measured instruction. It writes stdout and takes no arguments. `-DCAPTURE_TEST` is for a separate comparison binary and its distinct header is rejected by the production generator.

The desktop 7950X Zen 4 test run (`00a60f12`) matched the same 91,913,908-byte body byte for byte. It is comparison evidence, not the source of the shipped data. The SSE4a section is not used by this reciprocal implementation. Its 425,984 samples covered every masked field pair and the recorded prior-register profiles: the low qword matched truncated unsigned extract/insert (`len=0` means 64), the second qword was zeroed and the upper YMM half was preserved. This includes the pairs AMD documents as undefined; it is sampled register-state evidence, not a claim about arbitrary states or other chips.
