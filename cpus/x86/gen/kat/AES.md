# x86 AES instruction known answers

`tests/aes-native-vectors.txt` contains 144 synthetic deterministic rows from AMD Ryzen 9 7950X (AuthenticAMD, CPUID.1:EAX `00a60f12`). Each row is operation number, little-endian state as a 128-bit integer, operand as a 128-bit integer, and destination as a 128-bit integer. Operations 0–5 are AESIMC, AESENC, AESENCLAST, AESDEC, AESDECLAST, and AESKEYGENASSIST with immediate `0x1b`. The native runner checks identical low results for legacy and VEX.128, preservation of the upper half on legacy and zeroing on VEX.128. These synthetic uniform-alias-free samples are not a hardware proof of every memory fault or console model.

Rebuild the native fixture on an AES/AVX x86-64 host from the repository root:

```sh
clang -O2 -std=c11 -Wall -Wextra -Werror cpus/x86/gen/kat/runner64-aes.c -o /tmp/relift-aes-kat
/tmp/relift-aes-kat > /tmp/relift-aes-vectors.txt
cmp /tmp/relift-aes-vectors.txt cpus/x86/tests/aes-native-vectors.txt
```

Expected SHA-256: `14d8831f8946b1a509ef74151d5ee17203d2366bcfd6cc6b72a0149b33ed0bc1`.

The pinned Sail model supplies encoding, operand and destination handling, ShiftRows, immediate handling and the round-key XOR. The existing Relift CryptoOp operations and shared run-time code supply only the AES byte transformations and column mixing as specified by [FIPS 197](https://csrc.nist.gov/pubs/fips/197/final). This is guest instruction compatibility, not an application encryption API or a constant-time guarantee.
