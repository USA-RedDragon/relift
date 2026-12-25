//! The SNES cartridge reader against synthetic images.

use relift_snes_formats::synth::{Spec, cart, with_copier};
use relift_snes_formats::{Cart, Chip, Error, Kind, Layout, Options, Target, checksum, mirror};

fn parse(img: &[u8]) -> Cart {
    Cart::parse(img, Options::default()).expect("a valid image")
}

#[test]
fn layouts_are_found_by_score() {
    for (layout, len) in [
        (Layout::LoRom, 0x8_0000),
        (Layout::LoRom, 0x20_0000),
        (Layout::HiRom, 0x10_0000),
        (Layout::HiRom, 0x40_0000),
        (Layout::ExHiRom, 0x60_0000),
    ] {
        let c = parse(&cart(Spec::new(layout, len)));
        assert_eq!(c.layout, layout, "{len:#x}");
        assert!(!c.ambiguous, "{:?}", c.reasons);
        assert_eq!(c.header.checksum, c.computed_checksum);
        assert_eq!(c.header.vectors.reset, 0x8000);
        assert_eq!(c.header.title, "RELIFT SYNTHETIC CART");
        assert_eq!(c.chip, Chip::None);
    }
}

#[test]
fn copier_header_is_skipped() {
    let rom = cart(Spec::new(Layout::HiRom, 0x10_0000));
    let img = with_copier(&rom);
    let c = parse(&img);
    assert!(c.copier_header);
    assert_eq!(c.rom_len, rom.len());
    assert_eq!(c.layout, Layout::HiRom);
    assert_eq!(c.rom(&img), &rom[..]);
}

#[test]
fn layout_override() {
    let rom = cart(Spec::new(Layout::LoRom, 0x10_0000));
    let c = Cart::parse(
        &rom,
        Options {
            layout: Some(Layout::HiRom),
        },
    )
    .expect("valid");
    assert_eq!(c.layout, Layout::HiRom);
    assert!(matches!(
        Cart::parse(
            &rom,
            Options {
                layout: Some(Layout::ExHiRom)
            }
        ),
        Err(Error::Truncated(_))
    ));
}

#[test]
fn checksum_mirrors_odd_sizes() {
    let rom: Vec<u8> = (0..0x30_0000).map(|i| (i % 7) as u8).collect();
    let direct: u32 = rom.iter().map(|&b| u32::from(b)).sum::<u32>()
        + rom[0x20_0000..].iter().map(|&b| u32::from(b)).sum::<u32>();
    assert_eq!(checksum(&rom), direct as u16);
    assert_eq!(mirror(0x30_0000, 0x30_0000), 0x20_0000);
    assert_eq!(mirror(0x3F_FFFF, 0x30_0000), 0x2F_FFFF);
    assert_eq!(mirror(0x1234, 0x30_0000), 0x1234);
    assert_eq!(mirror(0x50_0000, 0x40_0000), 0x10_0000);
    let c = parse(&cart(Spec::new(Layout::LoRom, 0x18_0000)));
    assert_eq!(c.header.checksum, c.computed_checksum);
}

#[test]
fn chips_and_save_ram() {
    let mut s = Spec::new(Layout::LoRom, 0x10_0000);
    s.chipset = 0x02;
    s.ram_size = 3;
    let c = parse(&cart(s));
    assert!(c.battery);
    assert_eq!(c.sram_len, 8192);
    assert_eq!(c.chip, Chip::None);

    let mut s = Spec::new(Layout::LoRom, 0x10_0000);
    s.map_mode = 0x23;
    s.chipset = 0x35;
    s.ram_size = 5;
    let c = parse(&cart(s));
    assert_eq!(c.chip, Chip::Sa1);
    assert_eq!(c.map().kind, Kind::Sa1);

    let mut s = Spec::new(Layout::LoRom, 0x10_0000);
    s.chipset = 0x15;
    s.subtype = Some(0);
    s.expansion_ram = 6;
    let c = parse(&cart(s));
    assert_eq!(c.chip, Chip::SuperFx);
    assert_eq!(c.sram_len, 64 * 1024);

    let mut s = Spec::new(Layout::LoRom, 0x10_0000);
    s.chipset = 0x03;
    let c = parse(&cart(s));
    assert_eq!(c.chip, Chip::Dsp);
    assert!(c.map().dsp);

    let mut s = Spec::new(Layout::HiRom, 0x20_0000);
    s.map_mode = 0x3A;
    s.chipset = 0xF9;
    s.subtype = Some(0);
    let c = parse(&cart(s));
    assert_eq!(c.chip, Chip::Spc7110);
    assert_eq!(c.header.extended.as_ref().map(|e| e.subtype), Some(0));

    let mut s = Spec::new(Layout::LoRom, 0x10_0000);
    s.chipset = 0xF3;
    s.subtype = Some(0x10);
    assert_eq!(parse(&cart(s)).chip, Chip::Cx4);
}

#[test]
fn region_and_timing() {
    for (code, pal) in [(0x00, false), (0x01, false), (0x02, true), (0x0D, false)] {
        let mut s = Spec::new(Layout::LoRom, 0x8_0000);
        s.region = code;
        let c = parse(&cart(s));
        assert_eq!(c.header.region.pal(), pal, "{code:#x}");
    }
}

#[test]
fn lorom_map() {
    let mut s = Spec::new(Layout::LoRom, 0x10_0000);
    s.chipset = 0x02;
    s.ram_size = 3;
    let m = parse(&cart(s)).map();
    assert_eq!(m.resolve(0x00_8000), Target::Rom(0));
    assert_eq!(m.resolve(0x80_FFFF), Target::Rom(0x7FFF));
    assert_eq!(m.resolve(0x01_8000), Target::Rom(0x8000));
    assert_eq!(m.resolve(0x1F_FFFF), Target::Rom(0xF_FFFF));
    assert_eq!(m.resolve(0x20_8000), Target::Rom(0));
    assert_eq!(m.resolve(0x70_0000), Target::Sram(0));
    assert_eq!(m.resolve(0x70_2001), Target::Sram(1));
    assert_eq!(m.resolve(0x00_0123), Target::Wram(0x123));
    assert_eq!(m.resolve(0x7F_0001), Target::Wram(0x1_0001));
    assert_eq!(m.resolve(0x00_2100), Target::Io(0x2100));
    assert_eq!(m.resolve(0x80_4200), Target::Io(0x4200));
    assert_eq!(m.resolve(0x40_0000), Target::Open);
}

#[test]
fn hirom_map() {
    let mut s = Spec::new(Layout::HiRom, 0x20_0000);
    s.chipset = 0x02;
    s.ram_size = 3;
    let m = parse(&cart(s)).map();
    assert_eq!(m.resolve(0xC0_0000), Target::Rom(0));
    assert_eq!(m.resolve(0x00_8000), Target::Rom(0x8000));
    assert_eq!(m.resolve(0x40_1234), Target::Rom(0x1234));
    assert_eq!(m.resolve(0xDF_FFFF), Target::Rom(0x1F_FFFF));
    assert_eq!(m.resolve(0xE0_0000), Target::Rom(0));
    assert_eq!(m.resolve(0x20_6000), Target::Sram(0));
    assert_eq!(m.resolve(0xB0_7FFF), Target::Sram(0x1FFF));
    assert_eq!(m.resolve(0x00_6000), Target::Open);
}

#[test]
fn exhirom_map() {
    let m = parse(&cart(Spec::new(Layout::ExHiRom, 0x60_0000))).map();
    assert_eq!(m.resolve(0xC0_0000), Target::Rom(0));
    assert_eq!(m.resolve(0x40_0000), Target::Rom(0x40_0000));
    assert_eq!(m.resolve(0x00_8000), Target::Rom(0x40_8000));
    assert_eq!(m.resolve(0x80_8000), Target::Rom(0x8000));
    assert_eq!(m.resolve(0x5F_FFFF), Target::Rom(0x5F_FFFF));
}

#[test]
fn sa1_map() {
    let mut s = Spec::new(Layout::LoRom, 0x40_0000);
    s.map_mode = 0x23;
    s.chipset = 0x35;
    s.ram_size = 5;
    let m = parse(&cart(s)).map();
    assert_eq!(m.resolve(0x00_8000), Target::Rom(0));
    assert_eq!(m.resolve(0x20_8000), Target::Rom(0x10_0000));
    assert_eq!(m.resolve(0x80_8000), Target::Rom(0x20_0000));
    assert_eq!(m.resolve(0xA0_8000), Target::Rom(0x30_0000));
    assert_eq!(m.resolve(0xC0_0000), Target::Rom(0));
    assert_eq!(m.resolve(0xF0_0000), Target::Rom(0x30_0000));
    assert_eq!(m.resolve(0x00_6000), Target::Bwram(0));
    assert_eq!(m.resolve(0x40_0000), Target::Bwram(0));
    assert_eq!(m.resolve(0x00_3000), Target::Iram(0));
    assert_eq!(m.resolve(0x00_2200), Target::ChipIo(0x2200));
}

#[test]
fn superfx_map() {
    let mut s = Spec::new(Layout::LoRom, 0x20_0000);
    s.chipset = 0x15;
    s.subtype = Some(0);
    s.expansion_ram = 6;
    let m = parse(&cart(s)).map();
    assert_eq!(m.resolve(0x00_8000), Target::Rom(0));
    assert_eq!(m.resolve(0x40_0000), Target::Rom(0));
    assert_eq!(m.resolve(0x5F_FFFF), Target::Rom(0x1F_FFFF));
    assert_eq!(m.resolve(0x70_0000), Target::Sram(0));
    assert_eq!(m.resolve(0x71_0000), Target::Sram(0));
    assert_eq!(m.resolve(0x00_3000), Target::ChipIo(0x3000));
}

#[test]
fn dsp_map() {
    let mut s = Spec::new(Layout::LoRom, 0x10_0000);
    s.chipset = 0x03;
    let m = parse(&cart(s)).map();
    assert_eq!(m.resolve(0x30_8000), Target::Dsp(false));
    assert_eq!(m.resolve(0x30_C000), Target::Dsp(true));
    let mut s = Spec::new(Layout::HiRom, 0x10_0000);
    s.chipset = 0x03;
    let m = parse(&cart(s)).map();
    assert_eq!(m.resolve(0x00_6000), Target::Dsp(false));
    assert_eq!(m.resolve(0x00_7000), Target::Dsp(true));
}

#[test]
fn bad_inputs() {
    assert_eq!(Cart::parse(&[], Options::default()), Err(Error::Empty));
    assert!(matches!(
        Cart::parse(&[0; 1000], Options::default()),
        Err(Error::Truncated(_))
    ));
    assert!(matches!(
        Cart::parse(&vec![0; 0x90_0000], Options::default()),
        Err(Error::Unsupported(_))
    ));
}

#[test]
fn blank_image_is_ambiguous() {
    let c = parse(&vec![0xFFu8; 0x10_0000]);
    assert!(c.ambiguous);
}
