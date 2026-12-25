# guests/esp32

The ESP32 format crates. They read plain (unencrypted) ESP32 firmware files; the guest itself is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-esp32-formats` | `formats` | App and bootloader images (header, segments classed by load address with their flash offsets, XOR checksum, appended SHA-256), `esp_app_desc_t`, partition tables with the MD5 entry, otadata and the boot choice, raw flash dumps, input kind detection |
| `relift-esp32-tools` | `tools` | `relift-esp32`: `info` prints the detected kind and the parsed fields as text or JSON |

The layouts follow ESP-IDF v6.1 (Apache-2.0; facts only): `esp_app_format.h`, `esp_app_desc.h`, `esp_flash_partitions.h`, `gen_esp32part.py` and the bootloader's otadata selection in `bootloader_common_loader.c` and `bootloader_utility.c`. The otadata CRC is `esp_rom_crc32_le(UINT32_MAX, &ota_seq, 4)`, the plain reflected CRC-32 of the four bytes, computed with `crc32fast`; the MD5 entry is checked with `md-5` and the image hash with `sha2`, all three already in the workspace lock.

The crates.io crate `esp-idf-part` (MIT OR Apache-2.0) was considered for the partition table and not used: it is not in the offline cargo cache, and installs need approval. The table is 32-byte records that take about a hundred lines here.

Images with flash encryption are refused as not plain images; nothing is ever decrypted. An ELF is identified by its header only.

```sh
cargo test -p relift-esp32-formats -p relift-esp32-tools
relift-esp32 info app.bin
relift-esp32 info --json flash.bin
```

Tests build their input with `synth`; no firmware of anyone else is used.
