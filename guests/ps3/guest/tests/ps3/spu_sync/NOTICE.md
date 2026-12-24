# `spu_sync.elf` provenance and notices

relift's own test program, MIT like the rest of the repository: `main.c` (PPU), `spu.c` (SPU), `heap.c` (newlib glue) and `build.sh` are written for relift; `../rl_out.c` is the output adapter `hello_spu_simd` uses too.

It runs one SPU thread group of four threads at once. Each thread takes a seed from its inbound mailbox, DMAs a 4 KiB block in and out, adds 1000 to a counter in a shared 128-byte line with `getllar`/`putllc` retry loops while the PPU adds 3000 to the same word with `lwarx`/`stwcx.`, and publishes where its reply sits in its local store. The PPU reads the reply with `sys_spu_thread_read_ls`, writes a value back with `sys_spu_thread_write_ls`, sends a second mailbox word, joins the group and writes the counter, the checksums and the exit statuses to `/dev_hdd0/tmp/spu_sync.txt`. Every printed value is fixed by the program, so `expected.txt` holds for every interleaving.

## Regeneration

With `PS3DEV` pointing to a ps3dev install that holds PSL1GHT (`PSL1GHT` defaults to `PS3DEV`):

```sh
PS3DEV="$PS3DEV" OUT="$OUT" ELF_ONLY=1 sh build.sh
cp "$OUT/spu_sync.stripped.elf" spu_sync.elf
```

The SDK was [PSL1GHT `f649a08fd536a9e27c08c7db2d93a2d7ee4c3bbe`](https://github.com/ps3dev/PSL1GHT/tree/f649a08fd536a9e27c08c7db2d93a2d7ee4c3bbe) built with PPU and SPU GCC and Newlib, the same toolchain as `../NOTICE.md` describes.

## Runtime notices

The linked ELF contains, besides the sources above, PSL1GHT's `librt`, `liblv2` and startup code ([PSL1GHT license](../licenses/PSL1GHT.txt), MIT), SPU `libsputhread`, Newlib target libraries ([Newlib notices](../licenses/Newlib-COPYING.NEWLIB.txt)) and GCC runtime code under the [GCC Runtime Library Exception](../licenses/GCC-COPYING.RUNTIME.txt) ([GPLv3](../licenses/GCC-COPYING3.txt)). `heap.c` replaces librt's `sbrk` and newlib's thread-local `__getreent`, so the program uses no spinlock or thread-local storage.
