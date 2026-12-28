use std::{env, fs, path::PathBuf};

use relift_cache::write_if_changed;
use relift_emit::{Function, Insn, Options};
use relift_ir::Flow;
use relift_n64::frontend::{N64, fetch_check, io_map};

const PC: u64 = 0xffff_ffff_8000_1000;
const WORDS: &[(u32, u32)] = &[
    (0x00, 0x0020_0008),
    (0x04, 0x8c41_0000),
    (0x20, 0x0020_2821),
    (0x24, 0x03e0_0008),
    (0x40, 0x0080_2821),
    (0x44, 0x03e0_0008),
];

fn main() {
    let dir = PathBuf::from(env::args_os().nth(1).expect("output"));
    let jalr = env::args().nth(2).as_deref() == Some("jalr");
    let mut words = WORDS.to_vec();
    if jalr {
        words[0].1 = 0x0020_7009;
        words[3].1 = 0x01c0_0008;
        words[5].1 = 0x01c0_0008;
        words.insert(2, (0x08, 0x03e0_0008));
    }
    let mut cartridge = vec![0; 0x102000];
    cartridge[..4].copy_from_slice(&[0x80, 0x37, 0x12, 0x40]);
    cartridge[0x3e] = b'E';
    for &(off, word) in &words {
        let start = 0x1000 + off as usize;
        cartridge[start..start + 4].copy_from_slice(&word.to_be_bytes());
    }
    let blocks: Vec<_> = words
        .iter()
        .filter(|&&(off, _)| off != 4)
        .map(|&(off, word)| {
            let pc = PC + u64::from(off);
            let slot = words
                .iter()
                .find(|&&(next, _)| next == off + 4)
                .map_or(0, |&(_, w)| w);
            let mut ir = N64.lift_at(pc, word, slot).expect("lift");
            if word == 0x03e0_0008 {
                ir.exit.flow = Flow::Return;
            }
            fetch_check(&mut ir, pc);
            ir.verify().expect("valid block");
            (pc, ir, u64::from(word) | (u64::from(slot) << 32))
        })
        .collect();
    let start = if jalr { 2 } else { 1 };
    let functions: Vec<_> = [(0, start), (start, start + 2), (start + 2, start + 4)]
        .into_iter()
        .map(|(a, z)| Function {
            entry: blocks[a].0,
            name: format!("ld_test_{a}"),
            guest_name: None,
            span: if a == 0 && !jalr {
                8
            } else if a == 0 {
                16
            } else {
                12
            },
            insts: blocks[a..z]
                .iter()
                .map(|(pc, block, raw)| (*pc, Insn::Lifted { block, raw: *raw }))
                .collect(),
            tables: Default::default(),
            guesses: Default::default(),
            entries: Default::default(),
            pads: Default::default(),
        })
        .collect();
    let opts = Options {
        unit_name: "ld_test".into(),
        unit_symbol: "ld_test_unit".into(),
        module_base: PC,
        io_map: io_map(),
        enter_anywhere: Some(u64::MAX),
        entry_ranges: true,
        ..Options::default()
    };
    let output = relift_emit::emit(&N64, &functions, &[], &opts);
    assert_eq!(output.undefined, 0);
    fs::create_dir_all(&dir).expect("directory");
    write_if_changed(&dir.join("rom.z64"), &cartridge).expect("authored cartridge");
    for file in output.files {
        write_if_changed(&dir.join(file.name), file.text.as_bytes()).expect("emitted file");
    }
}
