//! Lifts the synthetic cartridge of the runtime's `test-ws` and writes its
//! C: `synth_c <out dir>` writes each unit's files under its directory,
//! `code.c` (the `rl_ws_code` tables, symbol `rl_ws_test_code`) and `rom.c`
//! (the image as `rl_ws_test_rom` and `rl_ws_test_rom_len`).
//!
//! The image is two 64 KiB banks built with `relift_ws_formats::synth`
//! (Color, footer far jump to 4000:0080, image offset 0x80 with bank port
//! 0xC0 at 0xFF). The prologue sets DS to zero, writes a far jump to
//! 4000:0000 into RAM at 0000:2000 and jumps to it. The analyzer must
//! recover the five bytes and lift them before the test runs. Hand-assembled
//! V30MZ code at 4000:0000, never game data:
//!
//! ```text
//! 00 FA                 CLI
//! 01 31 C0              XOR  AX,AX
//! 03 8E D0              MOV  SS,AX
//! 05 BC 00 20           MOV  SP,2000h
//! 08 8E D8              MOV  DS,AX
//! 0A C7 06 98 00 68 00  MOV  word [0098h],0068h   IVT entry 26h: IP
//! 10 C7 06 9A 00 00 40  MOV  word [009Ah],4000h   IVT entry 26h: CS
//! 16 C7 06 00 00 73 00  MOV  word [0000h],0073h   IVT entry 0: IP
//! 1C C7 06 02 00 00 40  MOV  word [0002h],4000h   IVT entry 0: CS
//! 22 B0 20              MOV  AL,20h
//! 24 E6 B0              OUT  0B0h,AL              interrupt base 20h
//! 26 B0 FF              MOV  AL,0FFh
//! 28 E6 B6              OUT  0B6h,AL              acknowledge all
//! 2A B0 40              MOV  AL,40h
//! 2C E6 B2              OUT  0B2h,AL              enable VBlank (bit 6)
//! 2E FB                 STI
//! 2F BE 00 10           MOV  SI,1000h
//! 32 B9 05 00           MOV  CX,5
//! 35 BB 03 00           MOV  BX,3
//! 38 8B C1              MOV  AX,CX                loop
//! 3A F7 E3              MUL  BX
//! 3C 05 07 00           ADD  AX,7
//! 3F 35 0F 0F           XOR  AX,0F0Fh
//! 42 89 04              MOV  [SI],AX
//! 44 31 D2              XOR  DX,DX
//! 46 B8 E8 03           MOV  AX,1000
//! 49 F7 F1              DIV  CX
//! 4B 89 44 02           MOV  [SI+2],AX
//! 4E 89 54 04           MOV  [SI+4],DX
//! 51 83 C6 06           ADD  SI,6
//! 54 E2 E2              LOOP 38h
//! 56 F4                 HLT                       wait
//! 57 83 3E 00 0F 03     CMP  word [0F00h],3
//! 5C 72 F8              JB   56h
//! 5E C7 06 02 0F 55 AA  MOV  word [0F02h],0AA55h  done marker
//! 64 FA                 CLI
//! 65 F4                 HLT
//! 66 EB FE              JMP  $
//! 68 50                 PUSH AX                   VBlank handler
//! 69 FF 06 00 0F        INC  word [0F00h]
//! 6D B0 40              MOV  AL,40h
//! 6F E6 B6              OUT  0B6h,AL              acknowledge VBlank
//! 71 58                 POP  AX
//! 72 CF                 IRET
//! 73 CF                 IRET                      divide error handler
//! ```
//!
//! For CX from 5 down to 1 the loop stores `(3 * CX + 7) ^ 0F0Fh`,
//! `1000 / CX` and `1000 % CX` at 0:1000h plus 6 per round: 0F19 00C8 0000,
//! 0F1C 00FA 0000, 0F1F 014D 0001, 0F02 01F4 0000, 0F05 03E8 0000.

use std::fmt::Write as _;
use std::path::PathBuf;

use relift_ws::program;
use relift_ws_analyze::{Config, RESET, analyze_from};
use relift_ws_formats::synth;

/// The code at 4000:0000 (image offset 0).
pub const CODE: &[u8] = &[
    0xFA, 0x31, 0xC0, 0x8E, 0xD0, 0xBC, 0x00, 0x20, 0x8E, 0xD8, 0xC7, 0x06, 0x98, 0x00, 0x68, 0x00,
    0xC7, 0x06, 0x9A, 0x00, 0x00, 0x40, 0xC7, 0x06, 0x00, 0x00, 0x73, 0x00, 0xC7, 0x06, 0x02, 0x00,
    0x00, 0x40, 0xB0, 0x20, 0xE6, 0xB0, 0xB0, 0xFF, 0xE6, 0xB6, 0xB0, 0x40, 0xE6, 0xB2, 0xFB, 0xBE,
    0x00, 0x10, 0xB9, 0x05, 0x00, 0xBB, 0x03, 0x00, 0x8B, 0xC1, 0xF7, 0xE3, 0x05, 0x07, 0x00, 0x35,
    0x0F, 0x0F, 0x89, 0x04, 0x31, 0xD2, 0xB8, 0xE8, 0x03, 0xF7, 0xF1, 0x89, 0x44, 0x02, 0x89, 0x54,
    0x04, 0x83, 0xC6, 0x06, 0xE2, 0xE2, 0xF4, 0x83, 0x3E, 0x00, 0x0F, 0x03, 0x72, 0xF8, 0xC7, 0x06,
    0x02, 0x0F, 0x55, 0xAA, 0xFA, 0xF4, 0xEB, 0xFE, 0x50, 0xFF, 0x06, 0x00, 0x0F, 0xB0, 0x40, 0xE6,
    0xB6, 0x58, 0xCF, 0xCF,
];

/// The VBlank handler's block address.
pub const HANDLER: u32 = 0x4000_0068;

/// The divide error handler's block address.
pub const DIVIDE: u32 = 0x4000_0073;

fn image() -> Vec<u8> {
    let mut rom = synth::rom(&synth::Spec {
        len: 0x2_0000,
        entry_offset: 0x80,
        ..Default::default()
    });
    rom[..CODE.len()].copy_from_slice(CODE);
    let prologue = [
        0xB8, 0x00, 0x00, 0x8E, 0xD8, 0xC7, 0x06, 0x00, 0x20, 0xEA, 0x00, 0xC7, 0x06, 0x02, 0x20,
        0x00, 0x00, 0xC6, 0x06, 0x04, 0x20, 0x40, 0xEA, 0x00, 0x20, 0x00, 0x00,
    ];
    rom[0x80..0x80 + prologue.len()].copy_from_slice(&prologue);
    let n = rom.len();
    let sum = relift_ws_formats::footer::sum(&rom[..n - 2]);
    rom[n - 2..].copy_from_slice(&sum.to_le_bytes());
    rom
}

fn main() {
    let Some(out) = std::env::args().nth(1).map(PathBuf::from) else {
        eprintln!("usage: synth_c <out dir>");
        std::process::exit(2);
    };
    let rom = image();
    let report =
        analyze_from(&rom, &[RESET, HANDLER, DIVIDE], Config::default()).expect("a footer");
    if !report.unresolved.is_empty() {
        eprintln!("unresolved: {:x?}", report.unresolved);
        std::process::exit(1);
    }
    let lifted = program::lift(&rom, &report.instructions, [0; 32]);
    if !lifted.unlifted.is_empty() {
        eprintln!("not lifted: {:?}", lifted.unlifted);
        std::process::exit(1);
    }
    assert_eq!(
        lifted.iram_groups,
        [vec![(0x2000, vec![0xEA, 0, 0, 0, 0x40])]]
    );
    let mut files = Vec::new();
    for u in std::iter::once(&lifted.entries).chain(&lifted.units) {
        for f in &u.output.files {
            files.push((PathBuf::from(&u.dir).join(&f.name), f.text.clone()));
        }
    }
    files.push((
        PathBuf::from("code.c"),
        program::code_c(&lifted, "rl_ws_test_code"),
    ));
    let mut rom_c = String::from(
        "#include <stddef.h>\n#include <stdint.h>\nconst uint8_t rl_ws_test_rom[] = {",
    );
    for (i, b) in rom.iter().enumerate() {
        if i % 32 == 0 {
            rom_c.push('\n');
        }
        let _ = write!(rom_c, "{b},");
    }
    let _ = write!(
        rom_c,
        "\n}};\nconst size_t rl_ws_test_rom_len = {}u;\n",
        rom.len()
    );
    files.push((PathBuf::from("rom.c"), rom_c));
    for (path, text) in files {
        let p = out.join(path);
        if let Some(d) = p.parent() {
            std::fs::create_dir_all(d).expect("creates the directory");
        }
        relift_cache::write_if_changed(&p, text.as_bytes()).expect("writes the file");
    }
}
