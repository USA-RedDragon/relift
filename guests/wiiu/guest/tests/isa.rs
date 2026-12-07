//! The Espresso's instruction set against binutils' 750CL: every word the
//! assembler's table accepts decodes and lifts on the Broadway profile, and
//! every word it refuses (`.long` in the disassembly) does not decode.
//! `fixture/espresso-words.txt` holds `word mnemonic` lines made by
//! `fixture/words.sh` (powerpc-eabi-objdump -M 750cl over seeded words).
//! `RELIFT_ISA_FILE` names a larger file of the same shape.

use relift_cpu_ppc::{Options, decode, lift_word};
use relift_wiiu::PROFILE;
use std::collections::BTreeMap;

fn words() -> Vec<(u32, String)> {
    let path = std::env::var("RELIFT_ISA_FILE").unwrap_or_else(|_| {
        concat!(
            env!("CARGO_MANIFEST_DIR"),
            "/tests/fixture/espresso-words.txt"
        )
        .to_string()
    });
    let text = std::fs::read_to_string(&path).unwrap_or_else(|e| panic!("{path}: {e}"));
    text.lines()
        .map(|l| {
            let (w, m) = l.split_once(' ').expect("word mnemonic");
            (u32::from_str_radix(w, 16).expect("hex word"), m.to_string())
        })
        .collect()
}

#[test]
fn decode_agrees_with_binutils() {
    let opts = Options::new(PROFILE);
    let mut missing: BTreeMap<String, (usize, u32)> = BTreeMap::new();
    let mut extra: BTreeMap<String, usize> = BTreeMap::new();
    let mut unlifted: BTreeMap<String, usize> = BTreeMap::new();
    let (mut known, mut unknown) = (0usize, 0usize);
    for (w, m) in words() {
        let d = decode(w, PROFILE);
        if m == ".long" {
            unknown += 1;
            if let Ok(e) = d {
                *extra.entry(format!("{e:?}")).or_default() += 1;
            }
        } else {
            known += 1;
            match d {
                Err(_) => {
                    missing.entry(m).or_insert((0, w)).0 += 1;
                }
                Ok(e) => {
                    if lift_word(w, 0x0200_0000, &opts).is_err() {
                        let spr = ((w >> 16) & 31) | (((w >> 11) & 31) << 5);
                        *unlifted.entry(format!("{m} spr{spr}")).or_default() += 1;
                        let _ = e;
                    }
                }
            }
        }
    }
    eprintln!("known {known}, refused {unknown}");
    eprintln!("binutils knows, relift does not decode: {missing:?}");
    eprintln!("relift decodes, binutils refuses: {extra:?}");
    eprintln!("decoded, not lifted: {unlifted:?}");
    assert!(known > 0 && unknown > 0);
    // The gaps, by mnemonic. User code of the 750: lswx and stswx (the
    // indexed string moves: a run-time byte count from XER, no lifter yet).
    // Not Espresso user code: eciwx and ecowx (external control, the
    // 750CL does not implement them), fsqrt (not on the 750), dcbi, mtsr
    // and mfsrin (supervisor only; Cafe OS user code runs none).
    let gaps: Vec<&str> = missing.keys().map(String::as_str).collect();
    let allowed = [
        "dcbi", "eciwx", "ecowx", "fsqrt.", "fsqrt", "lswx", "mfsrin", "mtsr", "stswx",
    ];
    for g in &gaps {
        assert!(allowed.contains(g), "a new gap: {g}");
    }
    for m in ["lswx", "stswx"] {
        assert!(
            gaps.contains(&m),
            "{m} decodes now: move it out of the gap list"
        );
    }
    // Words binutils prints as `.long` and relift decodes: reserved bits set
    // or an invalid form (lmw with RA in the range, an update load with
    // RA = RT, `sc` with reserved bits). The decoder ignores reserved bits,
    // as the 750 does; every one of these is a mnemonic of the decoder.
    assert!(!extra.is_empty());
    // mfspr and mtspr lift for XER, LR, CTR, GQR0..7 (912..919) and HID2
    // (920); the rest of the 750CL's SPRs (HID0, HID1, WPAR, DMA, the
    // performance counters, MMU, L2CR) are supervisor state or not yet
    // modelled, and refuse.
    for k in unlifted.keys() {
        let spr: u32 = k.rsplit("spr").next().unwrap().parse().unwrap();
        assert!(
            ![1, 8, 9, 912, 913, 914, 915, 916, 917, 918, 919, 920].contains(&spr),
            "{k}"
        );
    }
}
