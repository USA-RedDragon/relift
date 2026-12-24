# openMSX reference for the MSX SRAM boards

Run by hand, never in CI: openMSX is GPL, so it is used only as the
unmodified release binary (openMSX 22.0, `openmsx-22.0-linux-x86_64-bin.zip`,
SHA-256 of the zip 25b3ac129a98dc522537100b188f4cea6d494195ce40c9b4321636458e36c26e).
Its source is never read.

    python3 gen_sram_cart.py a8  0x40000 0x20 > a8.rom     # ASCII8, SRAM bit 0x20
    python3 gen_sram_cart.py a16 0x40000 0x10 > a16.rom    # ASCII16, SRAM bit 0x10
    ./run.sh /path/to/openmsx a8.rom ASCII8SRAM8 out8
    ./run.sh /path/to/openmsx a16.rom ASCII16SRAM2 out16

Machine `C-BIOS_MSX1`, mapper types `ASCII8SRAM8` and `ASCII16SRAM2`, headless
(`set renderer none`). `run.sh` points HOME at a temporary directory so
nothing is written to `~/.openMSX`. It runs the cartridge twice on one
persistent SRAM and prints the SHA-256 of each SRAM file; those four numbers
are baked into `relift/tests/e2e_msx.rs`.
