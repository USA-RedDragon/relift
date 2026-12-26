//! The Vita readers over fixtures built by `synth`; no game data is used.

use object::elf as e;

const R_ARM_NONE: u32 = e::R_ARM_NONE.0;
const R_ARM_ABS32: u32 = e::R_ARM_ABS32.0;
const R_ARM_REL32: u32 = e::R_ARM_REL32.0;
const R_ARM_THM_CALL: u32 = e::R_ARM_THM_PC22.0;
const R_ARM_CALL: u32 = e::R_ARM_CALL.0;
const R_ARM_JUMP24: u32 = e::R_ARM_JUMP24.0;
const R_ARM_TARGET1: u32 = e::R_ARM_TARGET1.0;
const R_ARM_TARGET2: u32 = e::R_ARM_TARGET2.0;
const R_ARM_V4BX: u32 = e::R_ARM_V4BX.0;
const R_ARM_PREL31: u32 = e::R_ARM_PREL31.0;
const R_ARM_MOVW_ABS_NC: u32 = e::R_ARM_MOVW_ABS_NC.0;
const R_ARM_MOVT_ABS: u32 = e::R_ARM_MOVT_ABS.0;
const R_ARM_THM_MOVW_ABS_NC: u32 = e::R_ARM_THM_MOVW_ABS_NC.0;
const R_ARM_THM_MOVT_ABS: u32 = e::R_ARM_THM_MOVT_ABS.0;

use relift_vita_formats::reloc::{self, NO_SEGMENT, SceReloc};
use relift_vita_formats::synth::{
    ElfSpec, ExportSpec, ImportSpec, ModuleSpec, long_reloc, sce_self, sfo, short_reloc,
};
use relift_vita_formats::{App, Error, Kind, Module, Sfo, Tree, Value, VitaElf, load};

const PLACE: u32 = 0x8100_0200;

fn run(code: u32, init: &[u8], target: u32) -> Vec<u8> {
    let mut mem = init.to_vec();
    reloc::apply(code as u8, &mut mem, 0, target, PLACE).unwrap();
    mem
}

fn fails(code: u32, init: &[u8], target: u32) -> bool {
    let mut mem = init.to_vec();
    reloc::apply(code as u8, &mut mem, 0, target, PLACE).is_err()
}

fn w(v: u32) -> [u8; 4] {
    v.to_le_bytes()
}

fn hw(a: u16, b: u16) -> [u8; 4] {
    let mut o = [0; 4];
    o[..2].copy_from_slice(&a.to_le_bytes());
    o[2..].copy_from_slice(&b.to_le_bytes());
    o
}

#[test]
fn none_and_v4bx_leave_the_word() {
    let init = w(0x1234_5678);
    assert_eq!(run(R_ARM_NONE, &init, 0x8100_0000), init);
    assert_eq!(run(R_ARM_V4BX, &init, 0x8100_0000), init);
}

#[test]
fn abs32_and_target1_store_the_target() {
    assert_eq!(run(R_ARM_ABS32, &w(0), 0x8100_0104), w(0x8100_0104));
    assert_eq!(run(R_ARM_TARGET1, &w(7), 0x8100_0104), w(0x8100_0104));
}

#[test]
fn rel32_stores_the_distance_and_target2_the_target() {
    assert_eq!(run(R_ARM_REL32, &w(0), 0x8100_0104), w(0xffff_ff04));
    assert_eq!(run(R_ARM_TARGET2, &w(0), 0x8100_0300), w(0x8100_0300));
}

#[test]
fn prel31_keeps_bit_31() {
    assert_eq!(
        run(R_ARM_PREL31, &w(0x8000_0000), 0x8100_0300),
        w(0x8000_0100)
    );
    assert_eq!(run(R_ARM_PREL31, &w(0), 0x8100_0104), w(0x7fff_ff04));
    assert_eq!(run(R_ARM_PREL31, &w(0), 0x0100_0300), w(0x0000_0100));
}

#[test]
fn movw_and_movt_set_the_immediate() {
    assert_eq!(
        run(R_ARM_MOVW_ABS_NC, &w(0xe300_0000), 0x8100_2345),
        w(0xe302_0345)
    );
    assert_eq!(
        run(R_ARM_MOVT_ABS, &w(0xe340_0000), 0x8100_2345),
        w(0xe348_0100)
    );
    assert_eq!(
        run(R_ARM_MOVW_ABS_NC, &w(0xe301_1abc), 0x8100_2345),
        w(0xe302_1345)
    );
    assert!(fails(R_ARM_MOVW_ABS_NC, &w(0xe1a0_0000), 0x8100_2345));
}

#[test]
fn thumb_movw_and_movt_set_the_immediate() {
    assert_eq!(
        run(R_ARM_THM_MOVW_ABS_NC, &hw(0xf240, 0x0100), 0x8c00_2345),
        hw(0xf242, 0x3145)
    );
    assert_eq!(
        run(R_ARM_THM_MOVT_ABS, &hw(0xf2c0, 0x0100), 0x8c00_2345),
        hw(0xf6c8, 0x4100)
    );
    assert_eq!(
        run(R_ARM_THM_MOVT_ABS, &hw(0xf2c0, 0x0000), 0x8100_2345),
        hw(0xf2c8, 0x1000)
    );
    assert!(fails(
        R_ARM_THM_MOVW_ABS_NC,
        &hw(0xbf00, 0xbf00),
        0x8100_2345
    ));
}

#[test]
fn thm_call_keeps_the_linkers_bl_or_blx() {
    let bl = hw(0xf000, 0xf800);
    assert_eq!(run(R_ARM_THM_CALL, &bl, 0x8100_02fd), hw(0xf000, 0xf87e));
    assert_eq!(run(R_ARM_THM_CALL, &bl, 0x8100_00fd), hw(0xf7ff, 0xff7e));
    let blx = hw(0xf000, 0xe800);
    assert_eq!(run(R_ARM_THM_CALL, &blx, 0x8100_02fc), hw(0xf000, 0xe87e));
    assert_eq!(run(R_ARM_THM_CALL, &blx, 0x8100_02fe), hw(0xf000, 0xe880));
    let bw = hw(0xf000, 0xb800);
    assert_eq!(run(R_ARM_THM_CALL, &bw, 0x8100_02fd), hw(0xf000, 0xb87e));
    assert!(fails(R_ARM_THM_CALL, &hw(0xf000, 0x8000), 0x8100_02fd));
    assert!(fails(R_ARM_THM_CALL, &bl, 0x9100_0301));
    assert!(fails(R_ARM_THM_CALL, &hw(0xbf00, 0xbf00), 0x8100_0301));
}

#[test]
fn call_and_jump24_encode_arm_branches() {
    assert_eq!(
        run(R_ARM_CALL, &w(0xeb00_0000), 0x8100_02f8),
        w(0xeb00_003e)
    );
    assert_eq!(
        run(R_ARM_JUMP24, &w(0xea00_0000), 0x8100_02f8),
        w(0xea00_003e)
    );
    assert_eq!(
        run(R_ARM_CALL, &w(0x1b00_0000), 0x8100_02f8),
        w(0x1b00_003e)
    );
    assert_eq!(
        run(R_ARM_CALL, &w(0xfa00_0000), 0x8100_02f9),
        w(0xfa00_003e)
    );
    assert_eq!(
        run(R_ARM_CALL, &w(0xfa00_0000), 0x8100_02fb),
        w(0xfb00_003e)
    );
    assert_eq!(
        run(R_ARM_CALL, &w(0xeb00_0000), 0x8100_00f8),
        w(0xebff_ffbe)
    );
    assert!(fails(R_ARM_JUMP24, &w(0xfa00_0000), 0x8100_02f9));
    assert!(fails(R_ARM_CALL, &w(0xeb00_0000), 0x8100_02fa));
    assert!(fails(R_ARM_CALL, &w(0xeb00_0000), 0x9200_0300));
}

#[test]
fn unknown_codes_and_short_sites_are_errors() {
    let mut mem = vec![0u8; 3];
    assert!(reloc::apply(R_ARM_ABS32 as u8, &mut mem, 0, 0, 0).is_err());
    assert!(reloc::apply(0xee, &mut [0u8; 4], 0, 0, 0).is_err());
}

#[test]
fn sce_relocation_forms_parse() {
    let mut s = long_reloc(1, 2, 0, 0x1234_5678, 0xdead_beef);
    s.extend(short_reloc(0, 3, 2, 0x12345, 0x7ab));
    s.extend(long_reloc(NO_SEGMENT, 2, 1, 4, 9));
    let got = reloc::parse(&s).unwrap();
    assert_eq!(
        got,
        vec![
            SceReloc {
                symseg: 1,
                code: 2,
                datseg: 0,
                offset: 0x1234_5678,
                addend: 0xdead_beef
            },
            SceReloc {
                symseg: 0,
                code: 3,
                datseg: 2,
                offset: 0x12345,
                addend: 0x7ab
            },
            SceReloc {
                symseg: NO_SEGMENT,
                code: 2,
                datseg: 1,
                offset: 4,
                addend: 9
            },
        ]
    );
    let mut bad = long_reloc(0, 2, 0, 0, 0);
    bad[2] = 0x10;
    assert!(matches!(reloc::parse(&bad), Err(Error::Unsupported(_))));
    assert!(reloc::parse(&[0xf, 0, 0, 0, 0, 0, 0, 0]).is_err());
    assert!(reloc::parse(&[1, 0, 0]).is_err());
}

#[test]
fn load_maps_segments_and_applies_relocations() {
    let mut a = vec![0u8; 0x20];
    a[0x10..0x14].copy_from_slice(&w(0xe300_0000));
    let b = vec![0u8; 0x10];
    let mut rela = long_reloc(1, R_ARM_ABS32 as u8, 0, 0, 0x8);
    rela.extend(short_reloc(0, R_ARM_REL32 as u8, 1, 4, 0x18));
    rela.extend(long_reloc(1, R_ARM_MOVW_ABS_NC as u8, 0, 0x10, 0x2345));
    rela.extend(long_reloc(NO_SEGMENT, R_ARM_ABS32 as u8, 1, 8, 0x55));
    let mut spec = ElfSpec::new().segment(a).segment(b).relocs(rela);
    spec.segments[1].memsz = 0x40;
    let bytes = spec.build();
    let elf = VitaElf::parse(&bytes).unwrap();
    assert_eq!(elf.kind, Kind::RelExec);
    let image = load(&elf, &[0x8100_0000, 0x8200_0000]).unwrap();
    assert_eq!(image.segments[1].data.len(), 0x40);
    assert_eq!(image.u32_at(0x8100_0000), Some(0x8200_0008));
    assert_eq!(
        image.u32_at(0x8200_0004),
        Some(0x8100_0018u32.wrapping_sub(0x8200_0004))
    );
    assert_eq!(image.u32_at(0x8100_0010), Some(0xe302_0345));
    assert_eq!(image.u32_at(0x8200_0008), Some(0x55));
    assert!(load(&elf, &[0x8100_0000]).is_err());
}

#[test]
fn load_rejects_bad_segment_references() {
    let rela = long_reloc(0, R_ARM_ABS32 as u8, 3, 0, 0);
    let bytes = ElfSpec::new().segment(vec![0; 8]).relocs(rela).build();
    let elf = VitaElf::parse(&bytes).unwrap();
    assert!(load(&elf, &[0]).is_err());
    let rela = long_reloc(4, R_ARM_ABS32 as u8, 0, 0, 0);
    let bytes = ElfSpec::new().segment(vec![0; 8]).relocs(rela).build();
    let elf = VitaElf::parse(&bytes).unwrap();
    assert!(load(&elf, &[0]).is_err());
    let rela = long_reloc(0, R_ARM_ABS32 as u8, 0, 6, 0);
    let bytes = ElfSpec::new().segment(vec![0; 8]).relocs(rela).build();
    let elf = VitaElf::parse(&bytes).unwrap();
    assert!(load(&elf, &[0]).is_err());
}

#[test]
fn elf_types_and_machine_are_checked() {
    for (ty, kind) in [
        (0xfe00, Kind::Exec),
        (0xfe04, Kind::RelExec),
        (0xffa5, Kind::Psp2RelExec),
    ] {
        let mut spec = ElfSpec::new().segment(vec![0; 4]);
        spec.e_type = ty;
        let bytes = spec.build();
        assert_eq!(VitaElf::parse(&bytes).unwrap().kind, kind);
    }
    let mut spec = ElfSpec::new().segment(vec![0; 4]);
    spec.e_type = 2;
    assert!(matches!(
        VitaElf::parse(&spec.build()),
        Err(Error::Unsupported(_))
    ));
    let mut spec = ElfSpec::new().segment(vec![0; 4]);
    spec.machine = 8;
    assert!(matches!(
        VitaElf::parse(&spec.build()),
        Err(Error::Unsupported(_))
    ));
    assert!(VitaElf::parse(b"nope").is_err());
    let good = ElfSpec::new().segment(vec![0; 4]).build();
    assert!(VitaElf::parse(&good[..60]).is_err());
}

fn sample_module() -> ModuleSpec {
    ModuleSpec {
        name: "sample_mod".into(),
        nid: 0xabcd_0001,
        exports: vec![
            ExportSpec {
                library: None,
                nid: 0x1111_1111,
                funcs: vec![(0x935c_d196, 0x20)],
                vars: vec![(0x70fb_a1e7, 0x24)],
            },
            ExportSpec {
                library: Some("SampleLib".into()),
                nid: 0x2222_2222,
                funcs: vec![(1, 0x28), (2, 0x2c)],
                vars: vec![],
            },
        ],
        imports: vec![
            ImportSpec {
                library: "SceLongLib".into(),
                nid: 0x3333_3333,
                short: false,
                funcs: vec![(0xa1, 0x30), (0xa2, 0x34)],
                vars: vec![(0xb1, 0x38)],
                tls: vec![(0xc1, 0x3c)],
            },
            ImportSpec {
                library: "SceShortLib".into(),
                nid: 0x4444_4444,
                short: true,
                funcs: vec![(0xd1, 0x40)],
                vars: vec![(0xe1, 0x44), (0xe2, 0x48)],
                tls: vec![],
            },
        ],
    }
}

#[test]
fn module_tables_are_read_after_relocation() {
    let bytes = sample_module().build();
    let elf = VitaElf::parse(&bytes).unwrap();
    assert_eq!(elf.module_info_place().0, 0);
    let bases = [0x8100_0000];
    let image = load(&elf, &bases).unwrap();
    let m = Module::read(&elf, &image, &bases).unwrap();
    assert_eq!(m.info.name, "sample_mod");
    assert_eq!(m.info.module_nid, 0xabcd_0001);
    assert_eq!(m.info.version, 0x0101);
    assert_eq!(m.exports.len(), 2);
    assert_eq!(m.exports[0].library, None);
    assert_eq!(m.exports[0].library_nid, 0x1111_1111);
    assert_eq!(m.exports[0].funcs[0].nid, 0x935c_d196);
    assert_eq!(m.exports[0].funcs[0].address, 0x20);
    assert_eq!(m.exports[0].vars[0].nid, 0x70fb_a1e7);
    assert_eq!(m.exports[1].library.as_deref(), Some("SampleLib"));
    assert_eq!(m.exports[1].funcs.len(), 2);
    assert_eq!(m.imports.len(), 2);
    let long = &m.imports[0];
    assert_eq!(long.entry_size, 0x34);
    assert_eq!(long.library, "SceLongLib");
    assert_eq!(long.library_nid, 0x3333_3333);
    assert_eq!(
        long.funcs.iter().map(|s| s.nid).collect::<Vec<_>>(),
        [0xa1, 0xa2]
    );
    assert_eq!(long.funcs[1].address, 0x34);
    assert_eq!(long.vars[0].nid, 0xb1);
    assert_eq!(long.tls_vars[0].nid, 0xc1);
    let short = &m.imports[1];
    assert_eq!(short.entry_size, 0x24);
    assert_eq!(short.library, "SceShortLib");
    assert_eq!(short.library_nid, 0x4444_4444);
    assert_eq!(short.funcs[0].nid, 0xd1);
    assert_eq!(short.vars.len(), 2);
    assert!(short.tls_vars.is_empty());
}

#[test]
fn module_read_reports_bad_tables() {
    let bytes = sample_module().build();
    let elf = VitaElf::parse(&bytes).unwrap();
    let image = load(&elf, &[0x8100_0000]).unwrap();
    assert!(Module::read(&elf, &image, &[]).is_err());
    let mut broken = image.clone();
    let info = (elf.module_info_place().1 as usize) + 44;
    broken.segments[0].data[info..info + 4].copy_from_slice(&w(0x10));
    broken.segments[0].data[info + 4..info + 8].copy_from_slice(&w(0x40));
    assert!(Module::read(&elf, &broken, &[0x8100_0000]).is_err());
}

#[test]
fn a_self_around_a_plain_elf_is_unwrapped() {
    let elf_bytes = sample_module().build();
    let wrapped = sce_self(&elf_bytes, 2, 1);
    let elf = VitaElf::parse(&wrapped).unwrap();
    assert_eq!(elf.phdrs.len(), 2);
    let hdr = relift_vita_formats::SelfFile::parse(&wrapped).unwrap();
    assert_eq!(hdr.segments.len(), 2);
    assert_eq!(hdr.elf(), &elf_bytes[..]);
    assert_eq!(hdr.version, 3);
}

#[test]
fn an_encrypted_self_is_refused() {
    let elf_bytes = sample_module().build();
    let wrapped = sce_self(&elf_bytes, 1, 1);
    let err = VitaElf::parse(&wrapped).unwrap_err();
    assert_eq!(err, Error::Encrypted);
    assert!(err.to_string().contains("decrypted dump"));
    let mut opaque = sce_self(&elf_bytes, 2, 1);
    let at = u64::from_le_bytes(opaque[0x40..0x48].try_into().unwrap()) as usize;
    opaque[at] = 0x99;
    assert_eq!(VitaElf::parse(&opaque).unwrap_err(), Error::Encrypted);
    let packed = sce_self(&elf_bytes, 2, 2);
    assert!(matches!(
        VitaElf::parse(&packed),
        Err(Error::Unsupported(_))
    ));
    assert!(VitaElf::parse(&wrapped[..0x40]).is_err());
}

#[test]
fn param_sfo_reads_strings_and_integers() {
    let bytes = sfo(
        &[("TITLE_ID", "TEST00001"), ("TITLE", "Synthetic")],
        &[("PARENTAL_LEVEL", 5)],
    );
    let s = Sfo::parse(&bytes).unwrap();
    assert_eq!(s.str("TITLE_ID"), Some("TEST00001"));
    assert_eq!(s.int("PARENTAL_LEVEL"), Some(5));
    assert!(matches!(s.get("TITLE"), Some(Value::Str(_))));
    assert!(Sfo::parse(b"not an sfo at all, really").is_err());
}

struct MemTree(Vec<(String, Vec<u8>)>);

impl Tree for MemTree {
    fn read(&mut self, path: &str) -> relift_vita_formats::Result<Vec<u8>> {
        self.0
            .iter()
            .find(|(p, _)| p.eq_ignore_ascii_case(path))
            .map(|(_, d)| d.clone())
            .ok_or_else(|| Error::NotFound(path.to_string()))
    }

    fn files(&mut self) -> relift_vita_formats::Result<Vec<String>> {
        let mut v: Vec<String> = self.0.iter().map(|(p, _)| p.clone()).collect();
        v.sort();
        Ok(v)
    }
}

#[test]
fn app_tree_reads_eboot_sfo_and_modules() {
    let elf_bytes = sample_module().build();
    let mut app = App::new(MemTree(vec![
        ("eboot.bin".into(), sce_self(&elf_bytes, 2, 1)),
        (
            "sce_sys/param.sfo".into(),
            sfo(&[("TITLE_ID", "TEST00001")], &[]),
        ),
        ("sce_module/b.suprx".into(), b"y".to_vec()),
        ("SCE_MODULE/a.suprx".into(), b"x".to_vec()),
    ]));
    assert_eq!(app.param_sfo().unwrap().str("TITLE_ID"), Some("TEST00001"));
    let boot = app.boot_executable().unwrap();
    assert!(VitaElf::parse(&boot).is_ok());
    assert_eq!(
        app.modules().unwrap(),
        ["SCE_MODULE/a.suprx", "sce_module/b.suprx"]
    );
    assert_eq!(app.read("sce_module/a.suprx").unwrap(), b"x");
    assert!(matches!(app.read("missing.bin"), Err(Error::NotFound(_))));
}

#[test]
fn app_over_a_missing_directory_reports_not_found() {
    let mut app = App::open("/nonexistent-relift-vita-root");
    assert!(app.boot_executable().is_err());
}
