//! Runs a ROM on rustyboi's own CPU and lists the instructions it runs from
//! RAM, with where each RAM run was entered and what changed the bytes.
//!
//! `ramtrace <rom> <model> <frames> <input 0|1> [watch-hex-addr ...]` prints
//! `X <addr> <op> <bank> <8 bytes from addr>` for the first run of each RAM
//! address (work RAM, echo and high RAM), `E <from> <to> <frame>` for each jump from ROM into
//! RAM, and `W <addr> <pc> <frame> <value>` for each change of a watched
//! byte, pc being the instruction that made it. With the environment variable
//! `RAMTRACE_DUMP=<n>` each `E` line is followed by `D <addr> <hex bytes>`,
//! the `n` bytes at the entry. With `RAMTRACE_STEPS=<n>` each entry is
//! followed by `S <pc> <op>` for each of the next `n` instructions the CPU
//! runs, in RAM or not.

use relift_gb_devices::{BTN_A, BTN_START, Rlgbd};
use std::collections::BTreeSet;
use std::process::ExitCode;

fn ram(a: u16) -> bool {
    (0xC000..0xFE00).contains(&a) || a >= 0xFF80
}

fn buttons(f: u32) -> u8 {
    let mut m = 0;
    if (30..35).contains(&(f % 60)) {
        m |= BTN_A;
    }
    if (120..125).contains(&(f % 240)) {
        m |= BTN_START;
    }
    m
}

fn main() -> ExitCode {
    let a: Vec<String> = std::env::args().collect();
    if a.len() < 5 {
        eprintln!("usage: ramtrace <rom> <model> <frames> <input 0|1> [watch ...]");
        return ExitCode::from(64);
    }
    let rom = std::fs::read(&a[1]).expect("rom");
    let model: u32 = a[2].parse().unwrap_or(0);
    let frames: u32 = a[3].parse().unwrap_or(0);
    let input = a[4] == "1";
    let watch: Vec<u16> = a[5..]
        .iter()
        .map(|s| u16::from_str_radix(s.trim_start_matches("0x"), 16).expect("hex"))
        .collect();
    let dump: usize = std::env::var("RAMTRACE_DUMP")
        .ok()
        .and_then(|v| v.parse().ok())
        .unwrap_or(0);
    let steps_after: u32 = std::env::var("RAMTRACE_STEPS")
        .ok()
        .and_then(|v| v.parse().ok())
        .unwrap_or(0);
    let mut following = 0u32;
    let mut m = Rlgbd::new(model, &rom).expect("cartridge");
    let mut seen = BTreeSet::new();
    let mut last = vec![0u8; watch.len()];
    for (i, w) in watch.iter().enumerate() {
        last[i] = m.read_memory(*w);
    }
    let mut prev_rom = true;
    let mut fr = 0;
    let mut from = 0u16;
    let mut steps = 0u64;
    while fr < frames && steps < u64::from(frames) * 20_000 {
        steps += 1;
        if input {
            m.set_buttons(buttons(fr));
        }
        let pc = m.pc();
        if following > 0 {
            following -= 1;
            println!("S {pc:04x} {:02x}", m.read_memory(pc));
        }
        if ram(pc) {
            if prev_rom {
                println!("E {from:04x} {pc:04x} {fr}");
                following = steps_after;
                if dump > 0 {
                    let bytes: Vec<String> = (0..dump)
                        .map(|i| format!("{:02x}", m.read_memory(pc.wrapping_add(i as u16))))
                        .collect();
                    println!("D {pc:04x} {}", bytes.join(" "));
                }
            }
            if seen.insert(pc) {
                let run: Vec<String> = (0..8)
                    .map(|i| format!("{:02x}", m.read_memory(pc.wrapping_add(i))))
                    .collect();
                println!(
                    "X {pc:04x} {:02x} {} {}",
                    m.read_memory(pc),
                    m.rom_bank(),
                    run.join("")
                );
            }
            prev_rom = false;
        } else {
            prev_rom = true;
            from = pc;
        }
        m.step_native();
        fr = m.frame_poll();
        for (i, w) in watch.iter().enumerate() {
            let v = m.read_memory(*w);
            if v != last[i] {
                println!("W {w:04x} {pc:04x} {fr} {v:02x}");
                last[i] = v;
            }
        }
    }
    ExitCode::SUCCESS
}
