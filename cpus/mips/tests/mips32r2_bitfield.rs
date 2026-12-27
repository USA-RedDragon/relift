use relift_cpu_mips::mips32r2::{decode, lift, regs};
use relift_ir::Endian;
use relift_ir::interp::{self, FlatMemory, NoIntrinsics, State};

fn word_bytes(word: u32, endian: Endian) -> [u8; 4] {
    match endian {
        Endian::Big => word.to_be_bytes(),
        Endian::Little => word.to_le_bytes(),
    }
}

fn field(src: u32, dst: u32, top: u32, pos: u32, funct: u32) -> u32 {
    0x7c00_0000 | (src << 21) | (dst << 16) | (top << 11) | (pos << 6) | funct
}

fn check(word: u32, name: &str, dst: usize, src: u32, old: u32, expected: u32) {
    for endian in [Endian::Big, Endian::Little] {
        let lifted = lift::lift(0x1000, &word_bytes(word, endian), None, endian)
            .unwrap_or_else(|err| panic!("{name}: {err}"));
        assert_eq!(lifted.encs[0].name(), name);
        let mut state = State::new(regs::file().len());
        state.regs[8] = src.into();
        state.regs[9] = old.into();
        let mut mem = FlatMemory {
            base: 0,
            bytes: Vec::new(),
        };
        interp::run(&lifted.block, &mut state, &mut mem, &mut NoIntrinsics).unwrap();
        assert_eq!(state.regs[dst], u128::from(expected), "{name} {word:#010x}");
    }
}

#[test]
fn ext_extracts_unsigned_fields_including_both_endpoints() {
    check(field(8, 9, 7, 8, 0), "EXT", 9, 0x12ab_cd34, 0, 0xcd);
    check(field(8, 9, 0, 31, 0), "EXT", 9, 0x8000_0000, 0, 1);
    check(field(8, 9, 31, 0, 0), "EXT", 9, 0x8123_4567, 0, 0x8123_4567);
    check(field(8, 8, 7, 8, 0), "EXT", 8, 0x12ab_cd34, 0, 0xcd);
}

#[test]
fn ins_preserves_other_bits_and_reads_aliased_source_before_write() {
    check(
        field(8, 9, 15, 8, 4),
        "INS",
        9,
        0x12ab_34cd,
        0x8956_78ef,
        0x8956_cdef,
    );
    check(field(8, 8, 15, 8, 4), "INS", 8, 0x12ab_34cd, 0, 0x12ab_cdcd);
    check(
        field(0, 9, 31, 31, 4),
        "INS",
        9,
        0,
        0xffff_ffff,
        0x7fff_ffff,
    );
    check(field(8, 0, 31, 0, 4), "INS", 0, 0xffff_ffff, 0, 0);
}

#[test]
fn shuffle_swaps_within_halfwords_and_extends_only_the_selected_width() {
    check(
        field(0, 8, 9, 2, 32),
        "WSBH",
        9,
        0x1122_3344,
        0,
        0x2211_4433,
    );
    check(
        field(0, 8, 8, 16, 32),
        "SEB",
        8,
        0x1234_7f80,
        0,
        0xffff_ff80,
    );
    check(field(0, 8, 9, 16, 32), "SEB", 9, 0xabcd_807f, 0, 0x7f);
    check(
        field(0, 8, 9, 24, 32),
        "SEH",
        9,
        0x5678_8001,
        0,
        0xffff_8001,
    );
    check(field(0, 8, 9, 24, 32), "SEH", 9, 0xfedc_7f80, 0, 0x7f80);
}

#[test]
fn invalid_special3_operands_and_unselected_shuffle_have_named_refusals() {
    let reject = |word| {
        assert!(decode::decode(word).is_none());
        for endian in [Endian::Big, Endian::Little] {
            let err = lift::lift(0x1000, &word_bytes(word, endian), None, endian)
                .err()
                .expect("reserved fields must not lift");
            assert_eq!(
                err.to_string(),
                format!("unsupported MIPS32r2 word {word:#010x}")
            );
        }
    };
    for pos in 0..32 {
        for top in 0..32 {
            if pos + top >= 32 {
                reject(field(8, 9, top, pos, 0));
            }
            if top < pos {
                reject(field(8, 9, top, pos, 4));
            }
        }
    }
    reject(field(1, 8, 9, 2, 32));
    reject(field(0, 8, 9, 3, 32));
}
