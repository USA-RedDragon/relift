use relift_bbc_analyze::map::{self, Ctl, Layout, Model, Source, acc};
use relift_bbc_analyze::{StopKind, Why, entries, stop_report};
use relift_bbc_formats::synth;

fn os() -> Vec<u8> {
    let mut os = vec![0xEA; 0x4000];
    os[0x3FFA..0x4000].copy_from_slice(&[0x00, 0xD0, 0x00, 0xC0, 0x00, 0xE0]);
    os
}

fn page(model: Model, layout: &Layout, ctl: &Ctl, a: u16) -> (Source, u32) {
    let p = map::read_page(model, layout, ctl, (a >> 8) as u8);
    (p.src, p.off)
}

#[test]
fn entries_are_the_vectors_and_each_roms_service_and_language() {
    let rom = synth::rom(0xC2, 1, "T", None, "(C)x");
    let (e, stops) = entries(&os(), &[(3, &rom)]);
    assert!(stops.is_empty());
    let mos: Vec<_> = e
        .iter()
        .filter(|x| x.slot.is_none())
        .map(|x| (x.why, x.addr))
        .collect();
    assert_eq!(
        mos,
        [(Why::Nmi, 0xD000), (Why::Reset, 0xC000), (Why::Irq, 0xE000)]
    );
    let r: Vec<_> = e
        .iter()
        .filter(|x| x.slot == Some(3))
        .map(|x| (x.why, x.addr))
        .collect();
    assert_eq!(
        r,
        [
            (Why::Service, 0x8003),
            (Why::Service, 0x8200),
            (Why::Language, 0x8000),
            (Why::Language, 0x8100)
        ]
    );
}

#[test]
fn a_rom_without_a_language_bit_has_no_language_entry() {
    let rom = synth::rom(0x82, 1, "T", None, "(C)x");
    let (e, _) = entries(&os(), &[(1, &rom)]);
    assert!(e.iter().all(|x| x.why != Why::Language));
    assert!(e.iter().any(|x| x.why == Why::Service));
}

#[test]
fn bad_images_are_stops_naming_the_bank() {
    let (e, stops) = entries(
        &[0u8; 100],
        &[
            (5, &[1, 2, 3]),
            (6, &synth::rom(0x08, 1, "Z", None, "(C)x")),
        ],
    );
    assert!(e.is_empty());
    assert_eq!(stops.len(), 3);
    assert_eq!(stops[0].slot, None);
    assert_eq!(stops[1].slot, Some(5));
    assert!(matches!(stops[2].kind, StopKind::Image(_)));
    let text = stop_report(&stops);
    assert!(text.contains("stop mos:c000"));
    assert!(text.contains("stop rom5:8000"));
    assert!(text.contains("not 6502 code"));
}

#[test]
fn the_vector_table_is_the_mos_indirection_area() {
    use relift_bbc_analyze::entries::VECTORS;
    assert_eq!(VECTORS.len(), 27);
    assert_eq!(VECTORS[0], (0x0200, "USERV"));
    assert_eq!(VECTORS[26], (0x0234, "IND3V"));
    assert!(VECTORS.windows(2).all(|w| w[1].0 == w[0].0 + 2));
}

#[test]
fn model_b_pages_follow_romsel_and_empty_slots_are_open() {
    let layout = Layout::power_on(Model::B).with_rom(3);
    let mut c = Ctl::power_on();
    assert_eq!(page(Model::B, &layout, &c, 0x8000), (Source::Open, 0));
    c = c.access(Model::B, 0xFE30, true, Some(0x83)).0;
    assert_eq!(c.romsel, Some(3));
    assert_eq!(c.ram_page, Some(false));
    assert_eq!(page(Model::B, &layout, &c, 0x8100), (Source::Rom(3), 0x100));
    assert_eq!(page(Model::B, &layout, &c, 0xC200), (Source::Mos, 0x200));
    assert_eq!(page(Model::B, &layout, &c, 0xFE00), (Source::Io, 0));
    assert_eq!(page(Model::B, &layout, &c, 0x3000), (Source::Ram, 0x3000));
    assert!(map::write_page(Model::B, &layout, &c, 0x81).is_none());
}

#[test]
fn bplus_paged_ram_and_the_shadow_follow_the_driver() {
    let layout = Layout::power_on(Model::BPlus).with_rom(2);
    let mut c = Ctl::power_on();
    c = c.access(Model::BPlus, 0xFE30, true, Some(0x82)).0;
    assert_eq!(
        page(Model::BPlus, &layout, &c, 0x8000),
        (Source::Ram, 0x8000)
    );
    assert_eq!(
        page(Model::BPlus, &layout, &c, 0xAF00),
        (Source::Ram, 0xAF00)
    );
    assert_eq!(
        page(Model::BPlus, &layout, &c, 0xB000),
        (Source::Rom(2), 0x3000)
    );
    c = c.access(Model::BPlus, 0xFE34, true, Some(0x80)).0;
    assert_eq!(c.vdusel, Some(true));
    assert_eq!(
        page(Model::BPlus, &layout, &c, 0x4000),
        (Source::Ram, 0x4000)
    );
    c.driver = true;
    assert_eq!(
        page(Model::BPlus, &layout, &c, 0x4000),
        (Source::Ram, 0xB000 + 0x1000)
    );
    let c2 = c.access(Model::BPlus, 0xFE3C, true, Some(0)).0;
    assert_eq!(c2.vdusel, Some(false));
    assert!(c.access(Model::BPlus, 0xFE35, true, Some(0)).0 == c);
}

#[test]
fn master_andy_hazel_lynne_tst_and_sideways_ram() {
    let m = Model::Master;
    let layout = Layout::power_on(m).with_rom(9);
    let mut c = Ctl::power_on();
    c = c.access(m, 0xFE30, true, Some(5)).0;
    assert_eq!(page(m, &layout, &c, 0x8100), (Source::SwRam, 0x4100));
    c = c.access(m, 0xFE30, true, Some(0x89)).0;
    assert_eq!(page(m, &layout, &c, 0x8100), (Source::Ram, 0x8100));
    assert_eq!(page(m, &layout, &c, 0x9000), (Source::Rom(9), 0x1000));
    c = c.access(m, 0xFE34, true, Some(acc::Y)).0;
    assert_eq!(page(m, &layout, &c, 0xC100), (Source::Ram, 0x9100));
    assert_eq!(page(m, &layout, &c, 0xE000), (Source::Mos, 0x2000));
    c = c.access(m, 0xFE34, true, Some(acc::X)).0;
    assert_eq!(page(m, &layout, &c, 0x3000), (Source::Ram, 0xB000));
    c = c.access(m, 0xFE34, true, Some(acc::E)).0;
    assert_eq!(page(m, &layout, &c, 0x3000), (Source::Ram, 0x3000));
    c.driver = true;
    assert_eq!(page(m, &layout, &c, 0x3000), (Source::Ram, 0xB000));
    c = c.access(m, 0xFE34, true, Some(acc::TST)).0;
    assert_eq!(page(m, &layout, &c, 0xFE00), (Source::Mos, 0x3E00));
    assert!(map::write_page(m, &layout, &c, 0xFE).is_none());
}

#[test]
fn an_unknown_byte_loses_the_part_and_concrete_expands_it() {
    let m = Model::Master;
    let (c, lost) = Ctl::power_on().access(m, 0xFE34, true, None);
    assert!(lost);
    assert_eq!(c.acccon, None);
    assert_eq!(c.concrete(m).len(), 256);
    let (c, lost) = Ctl::power_on().access(m, 0xFE30, true, None);
    assert!(lost);
    assert_eq!(c.concrete(m).len(), 32);
    assert_eq!(c.join(&Ctl::power_on()).romsel, None);
    assert_eq!(Ctl::power_on().concrete(Model::B).len(), 1);
    assert!(Ctl::power_on().access(m, 0xFE30, false, Some(1)).0 == Ctl::power_on());
}

#[test]
fn source_ids_are_dense_and_named() {
    assert_eq!(Source::Rom(7).id(), 15);
    assert_eq!(Source::Mos.name(), "mos");
    assert_eq!(Source::Rom(12).name(), "rom12");
    assert!(Source::SwRam.writable() && !Source::Mos.writable());
}
