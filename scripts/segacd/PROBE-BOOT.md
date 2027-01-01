# Sega CD probe: original BIOS boot

## The Sub-CPU handoff

In Sega's Mode 2 (boot from disc), the Main CPU transfers CD-SYSTEM and CD-BOOT to Sub-CPU Program RAM before releasing Sub-CPU reset [1].
CD-BOOT then loads the disc's IP (Initial Program) for the Main CPU and SP (System Program) for the Sub CPU [1, 2].

The Sub-CPU memory map places the user header at `0x6000` and the user program area at `0x6020` [1].
Sega identifies the first user module as the BIOS-uploaded CD-BOOT program, and Megadev independently documents the disc SP load address as `0x6000`: the disc SP replaces the initial CD-BOOT module at the same address [1, 2].
The callable entry points are described by the header, not fixed at `0x6000` or `0x6020` [1].
This replacement does not extend below `0x6000` into the CD-SYSTEM code or BIOS jump table [1, 2].

### What is at `0x18000`?

`0x18000` is a **Sub-CPU Program RAM address**, inside the manual's user-program area and still in Main CPU PRG RAM window bank 0 (`0x00000`–`0x1FFFF` in Sub-CPU addresses) [1, 5, 6].
It is neither another documented SP load base nor a hardware bank boundary [2, 6].

The authored `overlapping_boot_rom()` in [`guests/segacd/guest/tests/bios.rs`](../../guests/segacd/guest/tests/bios.rs) puts a BIOS-side helper there and calls it from the pre-disc module. That demonstrates the intended test case, not the purpose of that region in a retail BIOS. The sources reviewed do not identify a fixed firmware role or upload length at `0x18000` across models, revisions, or regions. If a particular BIOS populates that range before reset release, describe it as part of **that BIOS's upload**; the address alone says nothing about the role or lifetime of its contents.

## Original media and region

Use an unmodified retail Boot ROM from the user's own hardware, matching the emulated console and the original disc's market. Sega documents separate Japan, US, and Europe retail Boot ROMs and regional disc requirements; Libretro lists the same three matched BIOS inputs [3, 4]. For European releases, use PAL timing; the Japan and US rows below use their usual NTSC configurations [3].

| Target | Console configuration | User-provided BIOS | User-provided disc |
| --- | --- | --- | --- |
| Japan | Japanese Mega Drive / Mega-CD, NTSC-J | Unmodified Japanese retail Mega-CD Boot ROM dump | Unmodified bootable Japanese Mega-CD disc dump |
| U.S. | U.S. Genesis / Sega CD, NTSC-U | Unmodified U.S. retail Sega CD Boot ROM dump | Unmodified bootable U.S. Sega CD disc dump |
| Europe | European Mega Drive / Mega-CD, PAL | Unmodified European retail Mega-CD Boot ROM dump | Unmodified bootable European Mega-CD disc dump |

The current authored probe marks its disc U.S., contains no Sega regional boot program, and does not press any controller buttons. A region letter alone does not supply the required regional boot material [3]. A retail BIOS can also wait for input: Sega's North American Model 1 manual describes selecting CD-ROM with Start and beginning the game with A, B, or C [7]. A fixed frame budget without any input is therefore not evidence that an original BIOS refused a disc.

The two files are not alternatives. The user's BIOS supplies the original firmware and its own pre-disc upload; the user's disc supplies its original boot data, IP, SP, and track layout. Keep each in its original role. Do not extract a donor payload from either input, transplant regional material, patch the region, or skip the firmware's checks. No proprietary input or derived bytes belong in the repository or the probe report.

## What counts as proof

- The authored fixture in the [probe README](README.md) proves the probe plumbing only. If an original BIOS does not hand off to that authored disc, report **unresolved**, not a pass.
- For original-boot evidence, use an intact matching pair and distinguish BIOS upload and Sub-CPU reset release from later execution at the disc SP's indicated entry. A BIOS menu or a write at `0x6000` alone is not a disc boot.
- An intact retail disc can demonstrate the original handoff but does not emit the authored probe's ABI completion record. Do not count one as the other. No retail BIOS or disc was run for this note.

## Sources

[1] https://segaretro.org/images/4/44/MCDBios.pdf — Sega, Mega-CD BIOS Manual v2.00, §§1-4 and 4-2–4-3 (printed pp. 4, 30–32)
[2] https://raw.githubusercontent.com/drojaazu/megadev/7a7246c14b845ad2f1bd3c7d73afb04cf67d83ef/docs/boot.md — Megadev (MIT), The IP and SP
[3] https://segaretro.org/images/2/2e/Sega-CD_Technical_Bulletins.pdf — Sega-CD Technical Bulletins, PAL Conversions and Types of BOOT-ROM (PDF pp. 4, 11, 73)
[4] https://docs.libretro.com/library/genesis_plus_gx — Libretro, Genesis Plus GX: BIOS table
[5] https://raw.githubusercontent.com/ares-emulator/ares/620acad1fa87ad7e04abc1994621e21932693064/ares/md/mcd/bus-internal.cpp — ares (permissive), Mega CD Sub-CPU bus
[6] https://raw.githubusercontent.com/ares-emulator/ares/620acad1fa87ad7e04abc1994621e21932693064/ares/md/mcd/bus-external.cpp — ares (permissive), Mega CD Main-CPU banked PRG RAM window
[7] https://archive.org/download/sega-cd-users-manual/sega-cd-users-manual_text.pdf — Sega CD Model 1 User's Manual, Video Game CD-ROMs
