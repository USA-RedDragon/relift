//! Emit one function per control word for the Teakra differential check.

use relift_cpu_teak::{decode, lift_sequenced, registers};
use relift_emit::{Function, Insn, Options, emit};
use relift_guest::{Frontend, Home, LiftFailure};
use relift_ir::{Block, CryptoOp, FpOp, Reg, RegFile, Width};
use std::{collections::BTreeMap, fmt::Write, path::PathBuf};

struct Check;

impl Frontend for Check {
    fn granule(&self) -> u64 {
        1
    }
    fn regs(&self) -> RegFile {
        registers()
    }
    fn stack_pointer(&self) -> Option<Reg> {
        None
    }
    fn preserved(&self) -> Vec<Reg> {
        Vec::new()
    }
    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let words: Vec<_> = bytes
            .chunks_exact(2)
            .map(|v| u16::from_le_bytes([v[0], v[1]]))
            .collect();
        lift_sequenced(pc as u32, &words).map_err(|w| LiftFailure {
            insn: w.into(),
            message: "unsupported Teak word".into(),
        })
    }
    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/arm64/abi.h"]
    }
    fn home(&self, r: Reg) -> Home {
        Home::Field(format!("teak_regs[{}]", r.index()))
    }
    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        match name {
            "teak_irq_return" => Some("teak_irq_return".into()),
            "teak_irq_vector" => Some("teak_irq_vector".into()),
            "teak_check_loop"
            | "teak_read_if"
            | "teak_store_if"
            | "teak_program_read"
            | "teak_program_write"
            | "teak_data_read"
            | "teak_data_write"
            | "teak_check_minus_modulo" => Some(format!("{name}({})", args.join(", "))),
            _ => None,
        }
    }
    fn trap(&self, _: u32) -> String {
        panic!("unexpected trap")
    }
    fn undefined(&self, _: u64, _: u64) -> String {
        panic!("unexpected undefined")
    }
    fn monitor(&self) -> &'static str {
        "NULL"
    }
    fn fp(
        &self,
        _op: FpOp,
        _from: Width,
        _to: Width,
        _args: &[String],
        _reg: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        None
    }

    fn crypto(&self, _op: CryptoOp, _arg: &str) -> Option<String> {
        None
    }

    fn fp_state(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn guard_state(&self, _code: u32) -> Option<Reg> {
        None
    }

    fn guard_slow(&self, _code: u32, _pc: u64, _insn: u64) -> Option<String> {
        None
    }
}
fn main() {
    let dir = PathBuf::from(std::env::args_os().nth(1).unwrap());
    if std::env::args().nth(2).as_deref() == Some("demo") {
        demo(&dir);
        return;
    }
    let mut inputs = String::new();
    let mut samples = [0; 443];
    let blocks: Vec<_> = (0..=u16::MAX)
        .filter(|&word| {
            if let Some((id @ (96..=100 | 107..=113 | 115..=116 | 119), _, _)) = decode(word) {
                return id != 110 || matches!((word >> 4) & 127, 0 | 63 | 64 | 126);
            }
            if let Some((89..=95 | 106 | 153..=155, _, _)) = decode(word) {
                return relift_cpu_teak::named_stop(word).is_none();
            }
            if let Some((128..=152 | 238..=242 | 265..=266, _, _)) = decode(word) {
                return relift_cpu_teak::named_stop(word).is_none();
            }
            if let Some((
                id @ (186..=199
                | 201..=206
                | 211
                | 213..=226
                | 228..=231
                | 236
                | 243..=260
                | 262
                | 264
                | 267..=282
                | 284..=306),
                _,
                _,
            )) = decode(word)
            {
                return relift_cpu_teak::named_stop(word).is_none()
                    && match id {
                        191 | 196..=199 | 206 | 211 | 213 | 220 | 286 => {
                            matches!(word & 255, 0 | 127 | 128 | 255)
                        }
                        194 | 215 => matches!(word & 127, 0 | 63 | 64 | 127),
                        217 | 223 | 290 => matches!(word & 31, 0 | 15 | 16 | 31),
                        _ => true,
                    };
            }
            if let Some((id @ (48..=83 | 86 | 326..=328 | 350..=359 | 363..=442), _, _)) =
                decode(word)
            {
                if relift_cpu_teak::named_stop(word).is_some() {
                    return false;
                }
                samples[id] += 1;
                return match id {
                    74 | 76 => true,
                    72 | 73 | 75 => {
                        matches!(word & 31, 0 | 31) && (id != 75 || matches!(word & 96, 0 | 96))
                    }
                    77 | 78 => matches!(word & 255, 0 | 127 | 128 | 255),
                    _ => {
                        samples[id] <= 4
                            || matches!(word, 0xc83f | 0xc93f | 0x5e2f | 0x6f9f | 0x917f)
                    }
                };
            }
            if let Some((
                id @ (1..=2 | 84..=85 | 87..=88 | 101..=103 | 156..=165 | 168..=185),
                _,
                _,
            )) = decode(word)
            {
                return relift_cpu_teak::named_stop(word).is_none()
                    && (id != 160 || matches!(word & 255, 0 | 127 | 128 | 255));
            }
            if let Some((id @ 4..=47, _, _)) = decode(word) {
                if relift_cpu_teak::named_stop(word).is_some() {
                    return false;
                }
                return match id {
                    4 | 26 | 31 => matches!(word & 255, 0 | 127 | 128 | 255),
                    27 => matches!(word & 127, 0 | 63 | 64 | 127),
                    _ => true,
                };
            }
            matches!(word & 0xfff0, 0x5020 | 0x53e0 | 0x5400 | 0x57e0)
                || matches!(
                    decode(word),
                    Some((
                        0
                        | 310..=313
                        | 317..=325
                        | 329..=349
                        | 360..=362
                        | 104
                        | 120..=127
                        | 166
                        | 167
                        | 200
                        | 227
                        | 261
                        | 263
                        | 283
                        | 207..=210
                        | 212
                        | 232..=235
                        | 237
                        | 307..=309
                        | 314..=316,
                        _,
                        _,
                    ))
                )
        })
        .map(|word| (u32::from(word), word, None))
        .chain([(65536, 0x0028, Some(16)), (65537, 0x0028, Some(31))])
        .chain((1..=5u16).flat_map(|r| {
            [0x1800, 0x1c00].map(|base| {
                let word = base | (r << 5) | 8 | r;
                (u32::from(word), word, None)
            })
        }))
        .map(|(case, word, extension)| {
            let imm = extension.unwrap_or_else(|| {
                if decode(word).unwrap().0 == 164 {
                    word & 15
                } else {
                    word.wrapping_mul(0x91af) ^ 0xaaaa | 1
                }
            });
            let (id, _, length) = decode(word).unwrap();
            let pc = match case {
                65536 => 3,
                65537 => 7,
                0 => 2,
                0x5dd1 => 0,
                _ => u64::from(word) * 4,
            };
            writeln!(inputs, "{case} {word} {id} {imm} {length} {pc}").unwrap();
            let block = Check
                .lift(&[word.to_le_bytes(), imm.to_le_bytes()].concat(), pc)
                .unwrap();
            block.verify().unwrap();
            (case, block)
        })
        .chain([(65538, relift_cpu_teak::lift_interrupt(0x400000))])
        .collect();
    relift_cache::write_if_changed(&dir.join("inputs"), inputs.as_bytes()).unwrap();
    let mut table = String::from("#include <relift/arm64/abi.h>\n");
    let mut functions: Vec<_> = blocks
        .iter()
        .map(|(word, b)| {
            let name = format!("control_{word}");
            writeln!(table, "RL_LIFTED({name});").unwrap();
            Function {
                entry: b.pc,
                name,
                guest_name: None,
                span: b.len.into(),
                insts: BTreeMap::from([(
                    b.pc,
                    Insn::Lifted {
                        block: b,
                        raw: if *word > 65535 {
                            0x0028
                        } else {
                            u64::from(*word)
                        },
                    },
                )]),
                tables: BTreeMap::new(),
                pads: Default::default(),
                guesses: Default::default(),
                entries: Default::default(),
            }
        })
        .collect();
    functions.sort_by_key(|f| f.entry);
    let out = emit(&Check, &functions, &[], &Options::default());
    assert_eq!(out.undefined, 0);
    table.push_str("const rl_fn cases[65539] = {\n");
    for (word, _) in &blocks {
        writeln!(table, "    [{word}] = control_{word},").unwrap();
    }
    table.push_str("};\n");
    relift_cache::write_if_changed(&dir.join("cases.c"), table.as_bytes()).unwrap();
    for file in out.files {
        relift_cache::write_if_changed(&dir.join(file.name), file.text.as_bytes()).unwrap();
    }
}
fn demo(dir: &std::path::Path) {
    let program = [
        0x5dd1u16, 0x0480, 0x6dc2, 0x7dc0, 0x0482, 0x0501, 0x7dbe, 0x0512, 0x7dc6, 0x05fe, 0x7dc6,
        0x0023, 0xabcd,
    ];
    let words = program
        .into_iter()
        .enumerate()
        .map(|(pc, w)| (if pc == 0 { 0 } else { 0x40000 + pc as u32 }, w))
        .collect();
    let image = relift_cpu_teak_frontend::prepare("demo", &words, &[0]).unwrap();
    let out = relift_emit::emit_blocks(
        &relift_cpu_teak_frontend::Teak,
        &image.blocks,
        &Options::default(),
    );
    assert_eq!(out.undefined, 0);
    relift_cache::write_if_changed(&dir.join("table.c"), image.table.as_bytes()).unwrap();
    for file in out.files {
        relift_cache::write_if_changed(&dir.join(file.name), file.text.as_bytes()).unwrap();
    }
}
