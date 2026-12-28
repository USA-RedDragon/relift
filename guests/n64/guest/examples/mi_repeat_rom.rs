use std::{env, fs, path::PathBuf};

use relift_cache::write_if_changed;
use relift_guest::Entry;
use relift_n64::program::{Program, lift, program_c, rom_c};
use relift_n64_formats::{Cic, synth};

fn main() {
    let root = PathBuf::from(env::args_os().nth(1).expect("output"));
    let mut image = synth::rom(&synth::Spec {
        entry: 0x8000_1000,
        crc_as: Some(Cic::C6102),
        ..Default::default()
    });
    let mut boot: Vec<u32> = vec![
        0x3c08_a430,
        0x3409_010f,
        0x3c0a_a030,
        0x3c0b_1234,
        0x356b_5678,
        0xad09_0000,
        0xad4b_0004,
        0xad4b_0010,
        0x1000_ffff,
        0,
    ];
    match env::args().nth(2).as_deref() {
        Some("adjacent") => (),
        Some("annul") => {
            boot.splice(6..6, [0x5120_0001, 0xad4b_0040]);
        }
        Some("slot") => {
            boot[6] = 0x5000_0001;
            boot.insert(7, 0xad4b_0004);
        }
        Some("failed-sc") => {
            boot.insert(6, 0xe14b_0040);
            boot.splice(7..7, [0x3c0b_1234, 0x356b_5678]);
        }
        Some("cached") => {
            boot.splice(6..6, [0x3c0c_8030, 0xad8b_0040]);
        }
        other => panic!("unknown case {other:?}"),
    }
    image[0x1000..0x2000].fill(0);
    for (i, w) in boot.iter().enumerate() {
        image[0x1000 + 4 * i..0x1004 + 4 * i].copy_from_slice(&w.to_be_bytes());
    }
    let report = relift_n64_analyze::analyze_with(
        &image,
        relift_n64_analyze::Options {
            cic: Some(Cic::C6102),
        },
    )
    .expect("analyzes");
    let lifted = lift(&image, &report, [0; 32]);
    assert!(lifted.unlifted.is_empty(), "{:?}", lifted.unlifted);
    let cdir = root.join("c");
    fs::create_dir_all(&cdir).expect("directory");
    write_if_changed(&cdir.join("rom.bin"), &image).expect("authored cartridge");
    write_if_changed(&cdir.join("rom.c"), rom_c(&image, [0; 32]).as_bytes()).expect("ROM");
    let names: Vec<_> = lifted.units.iter().map(|u| u.symbol.clone()).collect();
    assert!(!names.is_empty());
    for u in &lifted.units {
        let dir = cdir.join(&u.dir);
        assert_eq!(u.output.undefined, 0);
        fs::create_dir_all(&dir).expect("unit directory");
        for f in &u.output.files {
            write_if_changed(&dir.join(&f.name), f.text.as_bytes()).expect("emitted C");
        }
        write_if_changed(
            &dir.join(relift_emit::PRELUDE_NAME),
            relift_emit::PRELUDE.as_bytes(),
        )
        .expect("prelude");
    }
    let prog = Program {
        title: "MI Repeat fixture",
        rom_path: "",
        units: &names,
        code: &lifted.code,
        cic: 6102,
        entry: report.entry,
        picture: &[],
        rdp_variants: "",
        launch: Entry::Main,
        dd: None,
        ipl_len: None,
    };
    write_if_changed(&cdir.join("program.c"), program_c(&prog).as_bytes()).expect("program");
}
