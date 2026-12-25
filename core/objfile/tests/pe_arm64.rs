//! Windows ARM64, ARM64EC and ARM64X structures in synthetic PE32+ images:
//! `.pdata` (packed, `.xdata`, link), `.xdata` headers, unwind codes, the
//! CHPE metadata with its code map, and ARM64X dynamic relocations.

use relift_objfile::pe::{
    self, AnyRegKind, Arm64Unwind, Arm64UnwindCode as C, Arm64xFixup, CodeKind, EpilogScope,
    PackedUnwind, Pe,
};

const BASE: u64 = 0x1_4000_0000;
const TEXT_OFF: usize = 0x200;
const DATA_OFF: usize = 0x400;
const DATA_RVA: u32 = 0x2000;

/// A PE32+ image with a `.text` section at RVA 0x1000 and a writable
/// `.rdata` section at RVA 0x2000 of 0x1000 bytes.
struct Image {
    f: Vec<u8>,
    opt: usize,
}

impl Image {
    fn new(machine: u16) -> Image {
        let mut f = vec![0u8; DATA_OFF + 0x1000];
        f[..2].copy_from_slice(b"MZ");
        f[0x3C] = 0x80;
        f[0x80..0x84].copy_from_slice(b"PE\0\0");
        let fh = 0x84;
        let mut img = Image { f, opt: fh + 20 };
        img.put16(fh, machine);
        img.put16(fh + 2, 2);
        img.put16(fh + 16, 240);
        img.put16(fh + 18, 0x22);
        let o = img.opt;
        img.put16(o, 0x20B);
        img.put32(o + 16, 0x1000);
        img.f[o + 24..o + 32].copy_from_slice(&BASE.to_le_bytes());
        img.put32(o + 32, 0x1000);
        img.put32(o + 36, 0x200);
        img.put32(o + 56, 0x3000);
        img.put32(o + 60, 0x200);
        img.put16(o + 68, 3);
        img.put32(o + 108, 16);
        img.section(0, b".text", 0x1000, 0x200, TEXT_OFF, 0x6000_0020);
        img.section(1, b".rdata", DATA_RVA, 0x1000, DATA_OFF, 0xC000_0040);
        for (i, b) in img.f[TEXT_OFF..DATA_OFF].iter_mut().enumerate() {
            *b = i as u8;
        }
        img
    }

    fn put16(&mut self, at: usize, v: u16) {
        self.f[at..at + 2].copy_from_slice(&v.to_le_bytes());
    }

    fn put32(&mut self, at: usize, v: u32) {
        self.f[at..at + 4].copy_from_slice(&v.to_le_bytes());
    }

    fn section(&mut self, i: usize, name: &[u8], rva: u32, size: u32, off: usize, ch: u32) {
        let s = self.opt + 240 + 40 * i;
        self.f[s..s + name.len()].copy_from_slice(name);
        self.put32(s + 8, size);
        self.put32(s + 12, rva);
        self.put32(s + 16, size);
        self.put32(s + 20, off as u32);
        self.put32(s + 36, ch);
    }

    fn dir(&mut self, i: usize, rva: u32, size: u32) {
        let o = self.opt + 112 + 8 * i;
        self.put32(o, rva);
        self.put32(o + 4, size);
    }

    fn data(&self, rva: u32) -> usize {
        DATA_OFF + (rva - DATA_RVA) as usize
    }

    fn word(&mut self, rva: u32, v: u32) {
        let a = self.data(rva);
        self.put32(a, v);
    }

    fn words(&mut self, rva: u32, v: &[u32]) {
        for (i, w) in v.iter().enumerate() {
            self.word(rva + 4 * i as u32, *w);
        }
    }

    fn halves(&mut self, rva: u32, v: &[u16]) {
        for (i, h) in v.iter().enumerate() {
            let a = self.data(rva) + 2 * i;
            self.put16(a, *h);
        }
    }

    fn quad(&mut self, rva: u32, v: u64) {
        let a = self.data(rva);
        self.f[a..a + 8].copy_from_slice(&v.to_le_bytes());
    }

    fn parse(&self) -> Pe {
        Pe::parse(&self.f).expect("parses")
    }
}

/// The exception table: a packed entry (Microsoft's example 1), two
/// `.xdata` entries, a link record and an entry whose `.xdata` has
/// version 1.
fn arm64_image() -> Image {
    let mut m = Image::new(pe::MACHINE_ARM64);
    m.dir(pe::dir::EXCEPTION, 0x2000, 40);
    m.words(
        0x2000,
        &[
            0x1000,
            0x4161_01ED,
            0x1200,
            0x2100,
            0x1300,
            0x2200,
            0x1400,
            0x2003,
            0x1500,
            0x2300,
        ],
    );
    m.words(
        0x2100,
        &[
            16 | (1 << 20) | (2 << 22) | (2 << 27),
            12,
            14 | (4 << 22),
            0x81_42_C8_E1,
            0xE3_E4_02_E4,
            0x1700,
            0xDEAD_BEEF,
        ],
    );
    m.words(
        0x2200,
        &[
            0x10,
            1 | (2 << 16),
            4 | (1 << 22),
            0x00_01_00_E0,
            0xE3_E3_E3_E4,
        ],
    );
    m.words(0x2300, &[16 | (1 << 18) | (1 << 27), 0xE4E4_E4E4]);
    m
}

#[test]
fn arm64_pdata_entries_decode_packed_xdata_and_link_forms() {
    let pe = arm64_image().parse();
    let f = pe.arm64_functions();
    assert_eq!(f.len(), 5);
    assert_eq!(f[0].begin, 0x1000);
    assert_eq!(f[0].length, 492);
    assert_eq!(
        f[0].unwind,
        Arm64Unwind::Packed(PackedUnwind {
            flag: 1,
            reg_f: 0,
            reg_i: 1,
            h: false,
            cr: 3,
            frame_size: 2080,
        })
    );
    assert_eq!((f[1].length, f[1].unwind), (64, Arm64Unwind::Xdata(0x2100)));
    assert_eq!((f[2].length, f[2].unwind), (64, Arm64Unwind::Xdata(0x2200)));
    assert_eq!((f[3].length, f[3].unwind), (0, Arm64Unwind::Link(0x2000)));
    assert_eq!(f[3].word, 0x2003);
    let rf = pe.runtime_functions();
    let ends: Vec<(u32, u32)> = rf.iter().map(|r| (r.begin, r.end)).collect();
    assert_eq!(
        ends,
        [
            (0x1000, 0x1000 + 492),
            (0x1200, 0x1240),
            (0x1300, 0x1340),
            (0x1500, 0x1540)
        ]
    );
    assert_eq!(rf[1].unwind, 0x2100);
    assert!(pe.pdata_is_arm64());
}

#[test]
fn xdata_reads_scopes_codes_and_handler() {
    let pe = arm64_image().parse();
    let x = pe.arm64_xdata(0x2100).expect("xdata");
    assert_eq!(x.length, 64);
    assert!(x.has_handler);
    assert_eq!(x.single_epilog, None);
    assert_eq!(
        x.epilogs,
        [
            EpilogScope {
                offset: 48,
                start_index: 0
            },
            EpilogScope {
                offset: 56,
                start_index: 4
            }
        ]
    );
    assert_eq!(x.codes, [0xE1, 0xC8, 0x42, 0x81, 0xE4, 0x02, 0xE4, 0xE3]);
    assert_eq!(x.handler, Some(0x1700));
    assert_eq!(x.handler_data, Some(0x2118));
    assert_eq!(
        pe::arm64_unwind_codes(&x.codes),
        [
            C::SetFp,
            C::SaveRegP {
                reg: 20,
                offset: 16
            },
            C::SaveFpLrX(16),
            C::End,
            C::AllocS(32),
            C::End,
            C::Nop,
        ]
    );
}

#[test]
fn xdata_extension_word_and_packed_epilog() {
    let mut m = arm64_image();
    let pe = m.parse();
    let x = pe.arm64_xdata(0x2200).expect("extended");
    assert_eq!(x.length, 64);
    assert!(!x.has_handler);
    assert_eq!(
        x.epilogs,
        [EpilogScope {
            offset: 16,
            start_index: 1
        }]
    );
    assert_eq!(x.codes.len(), 8);
    assert_eq!(
        pe::arm64_unwind_codes(&x.codes)[..2],
        [C::AllocL(4096), C::End]
    );
    m.words(
        0x2400,
        &[8 | (1 << 21) | (3 << 22) | (1 << 27), 0xE4E3_E3E3],
    );
    let x = m.parse().arm64_xdata(0x2400).expect("packed epilog");
    assert_eq!(x.single_epilog, Some(3));
    assert!(x.epilogs.is_empty());
    assert_eq!(x.codes, [0xE3, 0xE3, 0xE3, 0xE4]);
    assert_eq!(x.handler, None);
}

#[test]
fn bad_xdata_and_tables_give_nothing_without_panicking() {
    let mut m = arm64_image();
    let pe = m.parse();
    assert_eq!(pe.arm64_xdata(0x2300), None);
    assert_eq!(pe.arm64_xdata(0x9000), None);
    m.word(0x2FFC, 16 | (5 << 27));
    assert_eq!(m.parse().arm64_xdata(0x2FFC), None);
    m.words(0x2FF8, &[16 | (1 << 20) | (1 << 27), 0]);
    assert_eq!(m.parse().arm64_xdata(0x2FF8), None);
    m.word(0x2FFC, 16);
    assert_eq!(m.parse().arm64_xdata(0x2FFC), None);
    m.dir(pe::dir::EXCEPTION, 0x2FF8, 0x100);
    m.words(0x2FF8, &[0x1000, 0x2001]);
    let f = m.parse().arm64_functions();
    assert_eq!(f.len(), 1);
    m.dir(pe::dir::EXCEPTION, 0xFFFF_FFF8, 0xFFFF_FFF0);
    assert!(m.parse().arm64_functions().is_empty());
    let pe = Image::new(pe::MACHINE_ARM64).parse();
    assert_eq!(pe.arm64ec_metadata(), None);
    assert!(pe.arm64ec_code_map().is_empty());
    assert!(pe.arm64x_relocations().is_empty());
    assert_eq!(pe.arm64x_ec_view(), None);
}

#[test]
fn unwind_codes_follow_the_microsoft_table() {
    assert_eq!(
        pe::arm64_unwind_codes(&[0xE1, 0x91, 0x22, 0xE4]),
        [C::SetFp, C::SaveFpLrX(144), C::SaveR19R20X(16), C::End]
    );
    let codes = [
        0x1F, 0x7F, 0xC7, 0xFF, 0xCD, 0x41, 0xD2, 0x3F, 0xD5, 0x21, 0xD6, 0xC3, 0xD9, 0x7F, 0xDA,
        0x40, 0xDC, 0x81, 0xDE, 0xE3, 0xDF, 0x05, 0xE2, 0x0C, 0xE5, 0xE6, 0xE7, 0x73, 0x02, 0xE7,
        0x02, 0x45, 0xE7, 0x01, 0x83, 0xE7, 0x48, 0xC1, 0xE7, 0x10, 0xC3, 0xE7, 0x14, 0xC0, 0xE7,
        0x11, 0xC0, 0xE7, 0x80, 0x00, 0xE8, 0xE9, 0xEA, 0xEB, 0xEC, 0xED, 0xF0, 0xF8, 0x00, 0xF9,
        0x00, 0x00, 0xFA, 0, 0, 0, 0xFB, 0, 0, 0, 0, 0xFC, 0xFF,
    ];
    let want = [
        C::AllocS(496),
        C::SaveFpLr(504),
        C::AllocM(0x7FF * 16),
        C::SaveRegPX {
            reg: 24,
            offset: 16,
        },
        C::SaveReg {
            reg: 27,
            offset: 504,
        },
        C::SaveRegX {
            reg: 28,
            offset: 16,
        },
        C::SaveLrPair {
            reg: 25,
            offset: 24,
        },
        C::SaveFRegP {
            reg: 13,
            offset: 504,
        },
        C::SaveFRegPX { reg: 9, offset: 8 },
        C::SaveFReg { reg: 10, offset: 8 },
        C::SaveFRegX {
            reg: 15,
            offset: 32,
        },
        C::AllocZ(5),
        C::AddFp(96),
        C::EndC,
        C::SaveNext,
        C::SaveAnyReg {
            kind: AnyRegKind::X,
            reg: 19,
            pair: true,
            writeback: true,
            offset: 32,
        },
        C::SaveAnyReg {
            kind: AnyRegKind::D,
            reg: 2,
            pair: false,
            writeback: false,
            offset: 40,
        },
        C::SaveAnyReg {
            kind: AnyRegKind::Q,
            reg: 1,
            pair: false,
            writeback: false,
            offset: 48,
        },
        C::SaveZReg { reg: 16, slot: 129 },
        C::SaveVgSm(24),
        C::SavePReg { reg: 4, slot: 0 },
        C::Reserved(0xE7),
        C::Reserved(0xE7),
        C::TrapFrame,
        C::MachineFrame,
        C::Context,
        C::EcContext,
        C::ClearUnwoundToCall,
        C::Reserved(0xED),
        C::Reserved(0xF0),
        C::Reserved(0xF8),
        C::Reserved(0xF9),
        C::Reserved(0xFA),
        C::Reserved(0xFB),
        C::PacSignLr,
        C::Reserved(0xFF),
    ];
    assert_eq!(pe::arm64_unwind_codes(&codes), want);
    assert_eq!(pe::arm64_unwind_codes(&[0xE4, 0xC8]), [C::End]);
    assert_eq!(pe::arm64_unwind_codes(&[0xE0, 1, 2]), []);
}

/// An ARM64X image: a load configuration with CHPE metadata (version 2),
/// a three-range code map, one entry range, one redirection, one extra x64
/// exception entry, and a version 1 dynamic relocation table holding a
/// non-ARM64X record and an ARM64X block.
fn arm64x_image(machine: u16) -> Image {
    let mut m = arm64_image();
    m.put16(0x84, machine);
    m.dir(pe::dir::LOAD_CONFIG, 0x2400, 0x140);
    m.word(0x2400, 0x140);
    m.quad(0x2400 + 0xC8, BASE + 0x2600);
    m.word(0x2400 + 0xE0, 0x800);
    m.halves(0x2400 + 0xE4, &[2]);
    let mut chpe = vec![2, 0x2700, 3, 0x2720, 0x2740];
    chpe.extend(0x1F00..0x1F06);
    chpe.extend([0x1F06, 1, 1, 0x1F10, 0x1F14, 0x2760, 12, 0x1F18, 0x1F1C]);
    chpe.extend([0x1F20, 0x1F24, 0x5]);
    m.words(0x2600, &chpe);
    m.words(0x2700, &[0x1000, 0x100, 0x1101, 0x80, 0x1182, 0x80]);
    m.words(0x2720, &[0x1180, 0x1200, 0x1190]);
    m.words(0x2740, &[0x1100, 0x1180]);
    m.words(0x2760, &[0x1180, 0x11C0, 0x2780]);
    m.words(0x2800, &[1, 56, 3, 0, 0, 6, 0, 32, 0x1000, 32]);
    m.halves(
        0x2828,
        &[
            0x8004, 0xD010, 0x1111, 0x2222, 0x3333, 0x4444, 0xE020, 0x0002, 0x5030, 0xABCD, 0x0040,
            0,
        ],
    );
    m
}

#[test]
fn chpe_metadata_code_map_and_extra_rfe_table() {
    let pe = arm64x_image(pe::MACHINE_ARM64).parse();
    let md = pe.arm64ec_metadata().expect("chpe");
    assert_eq!(md.version, 2);
    assert_eq!((md.code_map, md.code_map_count), (0x2700, 3));
    assert_eq!(md.dispatch_call_no_redirect, 0x1F00);
    assert_eq!(md.dispatch_icall_cfg, 0x1F04);
    assert_eq!(md.alternate_entry_point, 0x1F05);
    assert_eq!(md.code_ranges_to_entry_points_count, 1);
    assert_eq!(md.redirection_metadata_count, 1);
    assert_eq!(md.get_x64_information_function_pointer, 0x1F10);
    assert_eq!((md.extra_rfe_table, md.extra_rfe_table_size), (0x2760, 12));
    assert_eq!(md.dispatch_fptr, 0x1F18);
    assert_eq!(md.auxiliary_iat_copy, 0x1F1C);
    assert_eq!(md.auxiliary_delayload_iat, Some(0x1F20));
    assert_eq!(md.auxiliary_delayload_iat_copy, Some(0x1F24));
    assert_eq!(md.hybrid_image_info_bitfield, Some(5));
    let kinds: Vec<(u32, u32, CodeKind)> = pe
        .arm64ec_code_map()
        .iter()
        .map(|r| (r.start, r.length, r.kind))
        .collect();
    assert_eq!(
        kinds,
        [
            (0x1000, 0x100, CodeKind::Arm64),
            (0x1100, 0x80, CodeKind::Arm64ec),
            (0x1180, 0x80, CodeKind::Amd64)
        ]
    );
    let e = pe.arm64ec_entry_ranges();
    assert_eq!((e[0].start, e[0].end, e[0].entry), (0x1180, 0x1200, 0x1190));
    let r = pe.arm64ec_redirections();
    assert_eq!((r[0].source, r[0].destination), (0x1100, 0x1180));
    let x = pe.extra_rfe_functions();
    assert_eq!(x.len(), 1);
    assert_eq!(
        (x[0].begin, x[0].end, x[0].unwind),
        (0x1180, 0x11C0, 0x2780)
    );
}

#[test]
fn chpe_version_1_and_short_load_config() {
    let mut m = arm64x_image(pe::MACHINE_ARM64);
    m.word(0x2600, 1);
    let md = m.parse().arm64ec_metadata().expect("v1");
    assert_eq!(md.auxiliary_delayload_iat, None);
    assert_eq!(md.hybrid_image_info_bitfield, None);
    m.word(0x2400, 0xC8);
    let pe = m.parse();
    assert_eq!(pe.arm64ec_metadata(), None);
    assert!(pe.arm64x_relocations().is_empty());
}

#[test]
fn arm64ec_images_keep_arm64_pdata_and_x64_images_keep_x64_pdata() {
    let pe = arm64x_image(pe::MACHINE_AMD64).parse();
    assert!(pe.pdata_is_arm64());
    assert_eq!(pe.runtime_functions()[0].end, 0x1000 + 492);
    let mut m = Image::new(pe::MACHINE_AMD64);
    m.dir(pe::dir::EXCEPTION, 0x2000, 24);
    m.words(0x2000, &[0x1000, 0x1010, 0x2100, 0x1010, 0x1030, 0x2100]);
    let pe = m.parse();
    assert!(!pe.pdata_is_arm64());
    let rf = pe.runtime_functions();
    assert_eq!(rf.len(), 2);
    assert_eq!(
        (rf[1].begin, rf[1].end, rf[1].unwind),
        (0x1010, 0x1030, 0x2100)
    );
}

#[test]
fn arm64x_dynamic_relocations_decode_and_apply() {
    let pe = arm64x_image(pe::MACHINE_ARM64).parse();
    let r = pe.arm64x_relocations();
    let got: Vec<(u32, Arm64xFixup)> = r.iter().map(|r| (r.rva, r.fixup.clone())).collect();
    assert_eq!(
        got,
        [
            (0x1004, Arm64xFixup::ZeroFill(4)),
            (
                0x1010,
                Arm64xFixup::Value(vec![0x11, 0x11, 0x22, 0x22, 0x33, 0x33, 0x44, 0x44])
            ),
            (0x1020, Arm64xFixup::Delta(-16)),
            (0x1030, Arm64xFixup::Value(vec![0xCD, 0xAB])),
            (0x1040, Arm64xFixup::ZeroFill(1)),
        ]
    );
    let native = pe.image();
    let ec = pe.arm64x_ec_view().expect("ec view");
    assert_eq!(&native[0x1004..0x1008], [4, 5, 6, 7]);
    assert_eq!(&ec[0x1004..0x1008], [0, 0, 0, 0]);
    assert_eq!(ec[0x1008], 8);
    assert_eq!(
        &ec[0x1010..0x1018],
        [0x11, 0x11, 0x22, 0x22, 0x33, 0x33, 0x44, 0x44]
    );
    let old = u32::from_le_bytes(native[0x1020..0x1024].try_into().unwrap());
    let new = u32::from_le_bytes(ec[0x1020..0x1024].try_into().unwrap());
    assert_eq!(new, old.wrapping_sub(16));
    assert_eq!(&ec[0x1030..0x1032], [0xCD, 0xAB]);
    assert_eq!(ec[0x1040], 0);
    assert_eq!(ec[0x1041], native[0x1041]);
}

#[test]
fn dynamic_relocation_tables_cut_short_stop_cleanly() {
    let mut m = arm64x_image(pe::MACHINE_ARM64);
    m.word(0x2804, 0x1000);
    assert!(m.parse().arm64x_relocations().is_empty());
    let mut m = arm64x_image(pe::MACHINE_ARM64);
    m.word(0x2800, 3);
    assert!(m.parse().arm64x_relocations().is_empty());
    let mut m = arm64x_image(pe::MACHINE_ARM64);
    m.word(0x2824, 0x1000);
    assert!(m.parse().arm64x_relocations().is_empty());
    let mut m = arm64x_image(pe::MACHINE_ARM64);
    m.halves(0x2828, &[0xD010, 0x1111]);
    m.word(0x2824, 12);
    assert!(m.parse().arm64x_relocations().is_empty());
    let mut m = arm64x_image(pe::MACHINE_ARM64);
    m.halves(0x2400 + 0xE4, &[9]);
    assert!(m.parse().arm64x_relocations().is_empty());
}

/// Prints the ARM64 exception table of the image `RELIFT_PE_ARM64` names,
/// for comparison with `llvm-readobj --unwind`.
#[test]
fn dump_arm64_unwind_of_a_real_image() {
    let Ok(path) = std::env::var("RELIFT_PE_ARM64") else {
        return;
    };
    let b = std::fs::read(path).expect("read");
    let pe = Pe::parse(&b).expect("parse");
    for f in pe.arm64_functions() {
        println!(
            "fn {:#x} len {} {:?}",
            pe.image_base + u64::from(f.begin),
            f.length,
            f.unwind
        );
        if let Arm64Unwind::Xdata(r) = f.unwind {
            let x = pe.arm64_xdata(r).expect("xdata");
            println!(
                "  xdata {:#x} len {} x {} e {:?} epilogs {:?} codes {:02x?} handler {:x?} data {:x?}",
                pe.image_base + u64::from(r),
                x.length,
                x.has_handler,
                x.single_epilog,
                x.epilogs,
                x.codes,
                x.handler.map(|h| pe.image_base + u64::from(h)),
                x.handler_data
            );
            println!("  codes {:?}", pe::arm64_unwind_codes(&x.codes));
        }
    }
    if let Some(md) = pe.arm64ec_metadata() {
        println!("chpe {md:x?}");
        println!("codemap {:x?}", pe.arm64ec_code_map());
        println!("entries {:x?}", pe.arm64ec_entry_ranges());
        println!("redirects {:x?}", pe.arm64ec_redirections());
        println!("extra_rfe {:x?}", pe.extra_rfe_functions());
    }
    for r in pe.arm64x_relocations() {
        println!("arm64x {:#x} {:x?}", r.rva, r.fixup);
    }
}
