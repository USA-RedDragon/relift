//! Discovery on synthetic Commodore 64 images assembled here.

mod order;
use order::analyze;
use relift_c64_analyze::{
    CartError, Config, Image, Loc, Miss, Region, Report, SRC_KERNAL, SRC_RAM, SRC_ROMH, SRC_ROML,
    io_map, region,
};
use relift_c64_formats::{Cartridge, Prg, synth};
use relift_ir::AddrClass;

const ROM: usize = 0x2000;

fn put(rom: &mut [u8], base: u16, addr: u16, bytes: &[u8]) {
    let off = usize::from(addr - base);
    rom[off..off + bytes.len()].copy_from_slice(bytes);
}

fn kernal(reset: &[u8], irq: u16, nmi: u16) -> Vec<u8> {
    let mut rom = vec![0x40u8; ROM];
    put(&mut rom, 0xE000, 0xE000, reset);
    put(&mut rom, 0xE000, 0xE050, &[0x40]);
    put(&mut rom, 0xE000, 0xE060, &[0x40]);
    let (i, n) = (irq.to_le_bytes(), nmi.to_le_bytes());
    put(
        &mut rom,
        0xE000,
        0xFFFA,
        &[n[0], n[1], 0x00, 0xE0, i[0], i[1]],
    );
    rom
}

const PORT_ON: [u8; 8] = [0xA9, 0x2F, 0x85, 0x00, 0xA9, 0x37, 0x85, 0x01];

fn with(head: &[u8], tail: &[u8]) -> Vec<u8> {
    [head, tail].concat()
}

fn has(r: &Report, src: u32, addr: u16) -> bool {
    r.code.contains_key(&Loc { src, addr })
}

#[test]
fn a_clobbered_stack_dispatch_is_not_an_ordinary_return() {
    let mut rom = kernal(
        &[0xa2, 0xff, 0x9a, 0xa9, 0xe0, 0x48, 0xa9, 0x1f, 0x48, 0x60],
        0xe050,
        0xe060,
    );
    put(&mut rom, 0xe000, 0xe020, &[0x4c, 0x20, 0xe0]);
    put(&mut rom, 0xe000, 0xe060, &[0xee, 0xff, 0x01, 0x40]);
    let r = analyze(&Image::new().with_kernal(&rom), &[], Config::default());
    let site = Loc {
        src: SRC_KERNAL,
        addr: 0xe009,
    };
    assert!(!r.truncated && r.code.contains_key(&site));
    assert_eq!(r.unresolved.get(&site), Some(&[Miss::Computed].into()));
}

#[test]
fn interrupt_entry_preserves_a_pushed_return() {
    for program in [
        &[0xa2, 0xff, 0x9a, 0x8a, 0x48, 0x48, 0x60][..],
        &[0xa2, 1, 0x9a, 0xa9, 0xff, 0x48, 0x48, 0x60],
        &[0xa2, 0, 0x9a, 0xa9, 0xff, 0x48, 0x48, 0x60],
    ] {
        let rom = kernal(program, 0xe050, 0xe060);
        let r = analyze(&Image::new().with_kernal(&rom), &[], Config::default());
        let site = Loc {
            src: SRC_KERNAL,
            addr: 0xdfff + program.len() as u16,
        };
        assert!(!r.truncated && r.code.contains_key(&site));
        assert_eq!(r.unresolved.get(&site), Some(&[Miss::NoCode(0)].into()));
    }
}

#[test]
fn interrupt_store_can_change_a_pushed_return() {
    let mut rom = kernal(&[0xa2, 0xff, 0x9a, 0x8a, 0x48, 0x48, 0x60], 0xe050, 0xe060);
    put(&mut rom, 0xe000, 0xe060, &[0xee, 0xff, 0x01, 0x40]);
    let r = analyze(&Image::new().with_kernal(&rom), &[], Config::default());
    let site = Loc {
        src: SRC_KERNAL,
        addr: 0xe006,
    };
    assert!(!r.truncated && r.code.contains_key(&site));
    assert!(
        r.unresolved
            .get(&site)
            .is_some_and(|m| m.contains(&Miss::Computed)),
        "{:?}",
        r.unresolved
    );
}

#[test]
fn the_kernal_vectors_and_jump_table_seed_discovery() {
    let reset = with(&PORT_ON, &[0x20, 0x20, 0xE0, 0x4C, 0x30, 0xE0]);
    let mut rom = kernal(&reset, 0xE050, 0xE060);
    put(&mut rom, 0xE000, 0xE020, &[0x60]);
    put(&mut rom, 0xE000, 0xE030, &[0x4C, 0x30, 0xE0]);
    let r = analyze(&Image::new().with_kernal(&rom), &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    for a in [0xE000, 0xE020, 0xE030, 0xE050, 0xE060, 0xFF81, 0xFFF3] {
        assert!(has(&r, SRC_KERNAL, a), "{a:#06x}");
    }
    assert!(has(&r, SRC_KERNAL, 0xE00B), "return after the call");
    assert_eq!(r.sources.len(), 1);
}

#[test]
fn a_nonlocal_rts_does_not_resume_a_brk() {
    let mut rom = kernal(&[0x20, 0x10, 0xe0, 0x4c, 3, 0xe0], 0xe100, 0xe060);
    put(&mut rom, 0xe000, 0xe010, &[0xba, 0x20, 0x20, 0xe0, 0x40]);
    put(&mut rom, 0xe000, 0xe020, &[0x9a, 0x60]);
    put(&mut rom, 0xe000, 0xff81, &[0x4c, 0xfe, 0xff]);
    let r = analyze(&Image::new().with_kernal(&rom), &[], Config::default());
    assert!(!r.truncated);
    for addr in [0xe003, 0xe014, 0xe021, 0xfffe] {
        assert!(has(&r, SRC_KERNAL, addr));
    }
    let brk = Loc {
        src: SRC_KERNAL,
        addr: 0xfffe,
    };
    assert!(r.unresolved[&brk].contains(&Miss::NoCode(0)));
    assert_eq!(r.unresolved.len(), 1, "{:?}", r.unresolved);
}

#[test]
fn a_brk_resumes_after_its_padding_without_an_rts_target() {
    let rom = kernal(&[0, 0xea, 0x4c, 2, 0xe0], 0xe050, 0xe060);
    let r = analyze(&Image::new().with_kernal(&rom), &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(has(&r, SRC_KERNAL, 0xe002));
    assert!(!has(&r, SRC_KERNAL, 0xe001));
    assert!(r.returns.is_empty(), "{:?}", r.returns);
}

#[test]
fn a_known_rts_to_missing_code_is_reported_at_the_rts() {
    let bytes = [0, 0xc0, 0xa2, 0xff, 0x9a, 0x8a, 0x48, 0x48, 0x60];
    let prg = Prg::parse(&bytes).expect("a program");
    let r = analyze(&Image::new().with_prg(&prg), &[], Config::default());
    let rts = Loc {
        src: SRC_RAM,
        addr: 0xc006,
    };
    assert!(r.unresolved[&rts].contains(&Miss::NoCode(0)));
}

#[test]
fn a_basic_sys_stub_seeds_its_target() {
    let mut bytes = synth::basic_sys(0x080D);
    bytes.extend_from_slice(&[0xA9, 0x00, 0x8D, 0x20, 0xD0, 0x60]);
    let prg = Prg::parse(&bytes).expect("a program");
    assert_eq!(prg.sys_address(), Some(0x080D));
    let r = analyze(&Image::new().with_prg(&prg), &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(has(&r, SRC_RAM, 0x080D));
    assert!(has(&r, SRC_RAM, 0x0812));
    assert_eq!(r.code.len(), 3);
}

#[test]
fn a_program_not_at_the_basic_start_seeds_its_load_address() {
    let mut bytes = vec![0x00, 0xC0];
    bytes.extend_from_slice(&[0xA2, 0x00, 0x60]);
    let prg = Prg::parse(&bytes).expect("a program");
    let r = analyze(&Image::new().with_prg(&prg), &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(has(&r, SRC_RAM, 0xC000));
}

fn roml(code: &[(u16, &[u8])]) -> Vec<u8> {
    let mut rom = vec![0xEAu8; ROM];
    put(&mut rom, 0x8000, 0x8000, &[0x09, 0x80, 0x0F, 0x80]);
    put(&mut rom, 0x8000, 0x8004, &[0xC3, 0xC2, 0xCD, 0x38, 0x30]);
    for (a, b) in code {
        put(&mut rom, 0x8000, *a, b);
    }
    rom
}

#[test]
fn a_cbm80_cartridge_seeds_its_autostart_vectors() {
    let rom = roml(&[(0x8009, &[0x78, 0x4C, 0x0F, 0x80]), (0x800F, &[0x60])]);
    let crt = Cartridge::parse(&synth::crt(0, 0, 1, &[(0, 0x8000, &rom)])).expect("a cartridge");
    let img = Image::new().with_cartridge(&crt).expect("type 0");
    let r = analyze(&img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    for a in [0x8009, 0x800A, 0x800F] {
        assert!(has(&r, SRC_ROML, a), "{a:#06x}");
    }
    assert_eq!(r.sources.len(), 1);
}

#[test]
fn a_cartridge_without_the_signature_has_no_autostart() {
    let mut rom = roml(&[(0x8009, &[0x60])]);
    rom[4] = 0;
    let img = Image::new().with_cart_parts(Some(&rom), None, false, true);
    let r = analyze(&img, &[], Config::default());
    assert!(r.code.is_empty());
}

#[test]
fn an_ultimax_cartridge_is_entered_through_its_romh_vectors() {
    let mut rom = vec![0x40u8; ROM];
    put(&mut rom, 0xE000, 0xE000, &[0x4C, 0x00, 0xE0]);
    put(
        &mut rom,
        0xE000,
        0xFFFA,
        &[0x20, 0xE0, 0x00, 0xE0, 0x10, 0xE0],
    );
    let crt = Cartridge::parse(&synth::crt(0, 1, 0, &[(0, 0xE000, &rom)])).expect("a cartridge");
    let img = Image::new().with_cartridge(&crt).expect("type 0");
    assert!(img.ultimax());
    let r = analyze(&img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    for a in [0xE000, 0xE010, 0xE020] {
        assert!(has(&r, SRC_ROMH, a), "{a:#06x}");
    }
}

#[test]
fn a_banked_or_hidden_cartridge_is_refused() {
    let off = Cartridge::parse(&synth::crt(0, 1, 1, &[])).expect("a cartridge");
    assert_eq!(
        Image::new().with_cartridge(&off).err(),
        Some(CartError::Off)
    );
    let ocean = Cartridge::parse(&synth::crt(5, 0, 1, &[])).expect("a cartridge");
    assert_eq!(
        Image::new().with_cartridge(&ocean).err(),
        Some(CartError::Hardware(5))
    );
}

#[test]
fn a_store_to_the_port_switches_the_kernal_out_for_ram() {
    let rom = kernal(&[0x4C, 0x00, 0xE0], 0xE050, 0xE060);
    let mut bytes = vec![0x00, 0xC0];
    bytes.extend_from_slice(&[0xA9, 0x2F, 0x85, 0x00, 0xA9, 0x35, 0x85, 0x01]);
    bytes.extend_from_slice(&[0x4C, 0x00, 0xE0]);
    let prg = Prg::parse(&bytes).expect("a program");
    let img = Image::new()
        .with_kernal(&rom)
        .with_prg(&prg)
        .with_ram(0xE000, &[0xE8, 0x60]);
    let r = analyze(&img, &[], Config::default());
    let vector_misses = r.unresolved.keys().all(|l| l.src == SRC_RAM && l.addr < 3);
    assert!(vector_misses, "{:?}", r.unresolved);
    assert!(has(&r, SRC_RAM, 0xC000));
    assert!(has(&r, SRC_RAM, 0xE000));
    assert!(has(&r, SRC_RAM, 0xE001));
    assert!(has(&r, SRC_KERNAL, 0xE000));
    assert_ne!(
        r.code[&Loc {
            src: SRC_RAM,
            addr: 0xE000
        }],
        r.code[&Loc {
            src: SRC_KERNAL,
            addr: 0xE000
        }]
    );
}

#[test]
fn a_rom_that_switches_itself_out_and_goes_on_is_reported() {
    let reset = [0xA9, 0x2F, 0x85, 0x00, 0xA9, 0x35, 0x85, 0x01];
    let rom = kernal(&reset, 0xE050, 0xE060);
    let r = analyze(&Image::new().with_kernal(&rom), &[], Config::default());
    let at = Loc {
        src: SRC_KERNAL,
        addr: 0xE006,
    };
    assert!(r.unresolved[&at].contains(&Miss::SourceSwitch));
    assert!(!has(&r, SRC_RAM, 0xE008));
}

#[test]
fn an_indirect_jump_follows_the_vector_a_constant_store_wrote() {
    let reset = with(
        &PORT_ON,
        &[
            0xA9, 0x50, 0x8D, 0x14, 0x03, 0xA9, 0xE0, 0x8D, 0x15, 0x03, 0x4C, 0x30, 0xE0,
        ],
    );
    let mut rom = kernal(&reset, 0xE040, 0xE060);
    put(&mut rom, 0xE000, 0xE030, &[0x4C, 0x30, 0xE0]);
    put(&mut rom, 0xE000, 0xE040, &[0x6C, 0x14, 0x03]);
    let r = analyze(&Image::new().with_kernal(&rom), &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    let at = Loc {
        src: SRC_KERNAL,
        addr: 0xE040,
    };
    assert!(r.vectors[&at].contains(&0xE050));
    assert!(has(&r, SRC_KERNAL, 0xE050));
}

#[test]
fn an_unknowable_computed_jump_is_reported() {
    let rom = kernal(&[0x6C, 0x00, 0x04], 0xE050, 0xE060);
    let r = analyze(&Image::new().with_kernal(&rom), &[], Config::default());
    assert!(!r.complete());
    let at = Loc {
        src: SRC_KERNAL,
        addr: 0xE000,
    };
    assert!(r.unresolved[&at].contains(&Miss::Computed));
}

#[test]
fn a_target_in_io_or_missing_rom_is_reported_as_no_code() {
    let reset = with(&PORT_ON, &[0x4C, 0x00, 0xD0]);
    let rom = kernal(&reset, 0xE050, 0xE060);
    let r = analyze(&Image::new().with_kernal(&rom), &[], Config::default());
    let at = Loc {
        src: SRC_KERNAL,
        addr: 0xE008,
    };
    assert!(r.unresolved[&at].contains(&Miss::NoCode(0xD000)));
}

#[test]
fn a_target_under_an_unknown_mode_is_found_in_every_source_that_can_show_there() {
    let rom = kernal(&[0x4C, 0x00, 0xE0], 0xE050, 0xE060);
    let img = Image::new()
        .with_kernal(&rom)
        .with_ram(0xE000, &[0xE8, 0x60]);
    let r = analyze(&img, &[0xE000], Config::default());
    assert!(r.all_modes.contains(&0xE000));
    assert!(has(&r, SRC_KERNAL, 0xE000));
    assert!(has(&r, SRC_RAM, 0xE000));
}

#[test]
fn the_pla_regions_follow_the_port_lines_and_cartridge_lines() {
    assert_eq!(region(0xE000, 7, true, true), Region::Kernal);
    assert_eq!(region(0xE000, 6, true, true), Region::Kernal);
    assert_eq!(region(0xE000, 5, true, true), Region::Ram);
    assert_eq!(region(0xE000, 4, true, true), Region::Ram);
    assert_eq!(region(0xA000, 7, true, true), Region::Basic);
    assert_eq!(region(0xA000, 6, true, true), Region::Ram);
    assert_eq!(region(0xD000, 7, true, true), Region::Io);
    assert_eq!(region(0xD000, 3, true, true), Region::Char);
    assert_eq!(region(0xD000, 0, true, true), Region::Ram);
    assert_eq!(region(0x8000, 7, false, true), Region::Roml);
    assert_eq!(region(0xA000, 7, false, false), Region::Romh);
    assert_eq!(region(0xE000, 0, true, false), Region::Romh);
    assert_eq!(region(0x4000, 7, true, false), Region::Open);
}

#[test]
fn the_port_addresses_and_the_registers_reach_the_machine() {
    for ultimax in [false, true] {
        let m = io_map(ultimax);
        for a in [0x0000u64, 0x0001] {
            assert_eq!(m.class_of(a, false), AddrClass::Device);
            assert_eq!(m.class_of(a, true), AddrClass::Device);
        }
        assert_eq!(m.class_of(0x0002, true), AddrClass::Memory);
        assert_eq!(m.class_of(0xD020, false), AddrClass::Device);
        assert_eq!(m.class_of(0xD020, true), AddrClass::Device);
        assert_eq!(m.class_of(0xE000, false), AddrClass::Device);
        assert_eq!(m.class_of(0xE000, true), AddrClass::Memory);
        assert_eq!(m.class_of(0x0800, true), AddrClass::Memory);
    }
    let (open, ultimax) = (io_map(false), io_map(true));
    assert_eq!(open.class_of(0x4000, false), AddrClass::Memory);
    assert_eq!(ultimax.class_of(0x4000, false), AddrClass::Device);
    assert_eq!(ultimax.class_of(0xC000, true), AddrClass::Device);
}

#[test]
fn romh_at_a000_in_sixteen_kilobyte_mode_is_a_separate_source() {
    let mut low = vec![0xEAu8; ROM];
    put(&mut low, 0x8000, 0x8000, &[0x09, 0x80, 0x09, 0x80]);
    put(&mut low, 0x8000, 0x8004, &[0xC3, 0xC2, 0xCD, 0x38, 0x30]);
    put(&mut low, 0x8000, 0x8009, &[0x4C, 0x00, 0xA0]);
    let high = [0x60u8; ROM];
    let img = Image::new().with_cart_parts(Some(&low), Some(&high), false, false);
    let r = analyze(&img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(has(&r, SRC_ROML, 0x8009));
    assert!(has(&r, SRC_ROMH, 0xA000));
}

fn interrupted_pointer(mask: u8) -> Report {
    let mut rom = kernal(
        &[
            mask, 0xa9, 0x70, 0x85, 0x80, 0xa9, 0xe0, 0x85, 0x81, 0x8d, 0x20, 0xd0, 0x6c, 0x80, 0,
        ],
        0xe050,
        0xe060,
    );
    put(&mut rom, 0xe000, 0xe050, &[0xa9, 0x71, 0x85, 0x80, 0x40]);
    analyze(&Image::new().with_kernal(&rom), &[], Config::default())
}
#[test]
fn a_masked_irq_preserves_a_ram_pointer() {
    let r = interrupted_pointer(0x78);
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(has(&r, SRC_KERNAL, 0xe070));
}
#[test]
fn an_enabled_irq_invalidates_a_ram_pointer_at_sync() {
    let r = interrupted_pointer(0x58);
    assert!(has(&r, SRC_KERNAL, 0xe050));
    assert!(
        r.unresolved
            .get(&Loc {
                src: SRC_KERNAL,
                addr: 0xe00c
            })
            .is_some_and(|m| m.contains(&Miss::Computed)),
        "{:?}",
        r.unresolved
    );
}
#[test]
fn a_return_uses_the_page_selected_by_the_callee() {
    let rom = kernal(&[0x20, 0, 0xc0, 0x40], 0xe050, 0xe060);
    let img = Image::new()
        .with_kernal(&rom)
        .with_ram(0xc000, &[0xa9, 0x35, 0x85, 1, 0x60])
        .with_ram(0xe003, &[0x40]);
    let r = analyze(&img, &[], Config::default());
    assert!(has(&r, SRC_RAM, 0xe003));
    assert!(!has(&r, SRC_KERNAL, 0xe003));
}
#[test]
fn reset_does_not_assume_the_booted_port_direction() {
    let mut rom = kernal(&[0xa5, 0, 0xc9, 0x2f, 0xf0, 1, 0x40, 0x40], 0xe050, 0xe060);
    put(&mut rom, 0xe000, 0xff81, &[0x4c, 0, 0xe1]);
    put(
        &mut rom,
        0xe000,
        0xe100,
        &[0xa5, 0, 0xc9, 0x2f, 0xf0, 1, 0x40, 0x40],
    );
    let r = analyze(&Image::new().with_kernal(&rom), &[], Config::default());
    assert!(has(&r, SRC_KERNAL, 0xe006));
    assert!(!has(&r, SRC_KERNAL, 0xe007));
    assert!(has(&r, SRC_KERNAL, 0xe107));
    assert!(!has(&r, SRC_KERNAL, 0xe106));
}
#[test]
fn an_unknown_handler_jump_invalidates_live_ram() {
    let mut rom = kernal(
        &[
            0x58, 0xa9, 0x70, 0x85, 0x80, 0xa9, 0xe0, 0x85, 0x81, 0x8d, 0x20, 0xd0, 0x6c, 0x80, 0,
        ],
        0xe050,
        0xe060,
    );
    put(&mut rom, 0xe000, 0xe050, &[0x6c, 0, 3]);
    let r = analyze(&Image::new().with_kernal(&rom), &[], Config::default());
    for addr in [0xe050, 0xe00c] {
        assert!(
            r.unresolved
                .get(&Loc {
                    src: SRC_KERNAL,
                    addr
                })
                .is_some_and(|m| m.contains(&Miss::Computed))
        );
    }
}

#[test]
fn asynchronous_vectors_keep_pairs_from_disjoint_paths() {
    let mut rom = kernal(
        &[
            0xd0, 12, 0xa9, 0x80, 0x8d, 0, 3, 0xa9, 0xe0, 0x8d, 1, 3, 0x40, 0x40, 0xa9, 0x90, 0x8d,
            0, 3, 0xa9, 0xe1, 0x8d, 1, 3, 0x40,
        ],
        0xe050,
        0xe060,
    );
    put(&mut rom, 0xe000, 0xe050, &[0x6c, 0, 3]);
    let r = analyze(&Image::new().with_kernal(&rom), &[], Config::default());
    assert_eq!(
        r.vectors[&Loc {
            src: SRC_KERNAL,
            addr: 0xe050
        }],
        [0xe080, 0xe190].into()
    );
    assert!(!has(&r, SRC_KERNAL, 0xe090));
    assert!(!has(&r, SRC_KERNAL, 0xe180));
}
