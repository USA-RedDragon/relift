//! The format readers against synthetic files.

use relift_zx_formats::disk::{Disk, DiskFamily, FileHeader};
use relift_zx_formats::machine::Family;
use relift_zx_formats::snapshot::{self, SnapshotKind};
use relift_zx_formats::synth::{self, CpcSpec, SpectrumSpec};
use relift_zx_formats::tape::{self, Segment, Tape, to_cpc_clock};
use relift_zx_formats::{Basis, Error, Kind, Machine, detect, rom};

fn pulses(segs: &[Segment]) -> Vec<u32> {
    segs.iter()
        .filter_map(|s| match s {
            Segment::Pulse(t) => Some(*t),
            _ => None,
        })
        .collect()
}

#[test]
fn machines_have_names_and_numbers() {
    for m in Machine::ALL {
        assert_eq!(m.name().parse::<Machine>().expect("a name"), m);
        assert_eq!(m.to_string(), m.name());
    }
    assert_eq!(Machine::Zx48.clock_hz(), 3_500_000);
    assert_eq!(Machine::Zx128.clock_hz(), 3_546_900);
    assert_eq!(Machine::Cpc6128.clock_hz(), 4_000_000);
    assert_eq!(Machine::Zx48.tstates_per_frame(), 69_888);
    assert_eq!(Machine::ZxPlus3.tstates_per_frame(), 70_908);
    assert_eq!(Machine::ZxPlus3.rom_pages(), 4);
    assert_eq!(Machine::Zx48.rom_pages(), 1);
    assert_eq!(Machine::Cpc464.rom_pages(), 2);
    assert_eq!(Machine::Cpc6128.rom_pages(), 3);
    assert_eq!(Machine::Cpc6128.ram_bytes(), 131_072);
    assert_eq!(Machine::of_family(Family::Cpc).len(), 3);
    assert_eq!(
        "c64".parse::<Machine>(),
        Err(Error::UnknownMachine("c64".into()))
    );
}

#[test]
fn tap_expands_as_standard_speed() {
    let code = synth::pattern(1, 10);
    let bytes = synth::tap_code("TEST", &code, 0x8000);
    let t = Tape::from_tap(&bytes).expect("a valid tap");
    assert_eq!(t.blocks.len(), 2);
    assert_eq!(t.blocks[0].name, "header");
    assert!(
        t.blocks[0].detail.contains("TEST"),
        "{}",
        t.blocks[0].detail
    );
    let segs = t.segments().expect("expands");
    let p = pulses(&segs);
    let header_bits = 19 * 8 * 2;
    assert_eq!(&p[..3], &[2168, 2168, 2168]);
    assert_eq!(p[8062], 2168);
    assert_eq!(&p[8063..8065], &[667, 735]);
    let header_total = 8063 + 2 + header_bits;
    assert_eq!(t.blocks[0].pulses, header_total as u64);
    let data_start = header_total;
    assert_eq!(p[data_start], 2168);
    assert_eq!(p[data_start + 3222], 2168);
    assert_eq!(&p[data_start + 3223..data_start + 3225], &[667, 735]);
    let pause = segs
        .iter()
        .filter(|s| matches!(s, Segment::Hold(3_500_000)))
        .count();
    assert_eq!(pause, 2);
    let first_data_bit = p[8065];
    assert_eq!(first_data_bit, 855);
}

#[test]
fn tap_bit_timing_follows_the_data() {
    let bytes = synth::tap_file(&[(0xFF, vec![0b1000_0000])]);
    let p = pulses(&Tape::from_tap(&bytes).expect("tap").segments().expect("x"));
    let data = &p[3223 + 2 + 16..];
    assert_eq!(data.len(), 2 * 8 * 2);
    assert_eq!(&data[..2], &[1710, 1710]);
    assert_eq!(&data[2..4], &[855, 855]);
    assert_eq!(&data[14..16], &[855, 855]);
    assert_eq!(&data[16..18], &[855, 855]);
    assert_eq!(&data[18..20], &[1710, 1710]);
}

#[test]
fn tap_with_a_bad_chain_is_refused() {
    assert!(Tape::from_tap(&[5, 0, 1]).is_err());
    assert!(Tape::from_tap(&[1, 0, 0, 7]).is_err());
}

#[test]
fn tzx_standard_matches_tap() {
    let data = synth::pattern(9, 20);
    let mut framed = vec![0xFF];
    framed.extend(&data);
    framed.push(framed.iter().fold(0, |a, b| a ^ b));
    let a = Tape::from_tzx(&synth::tzx_file(&[synth::standard(1000, &framed)])).expect("tzx");
    let b = Tape::from_tap(&synth::tap_file(&[(0xFF, data)])).expect("tap");
    assert_eq!(a.segments().expect("a"), b.segments().expect("b"));
    assert_eq!(a.blocks[0].id, Some(0x10));
}

#[test]
fn tzx_turbo_tone_pulses_data_and_pause() {
    let t = synth::Turbo {
        pilot: 1000,
        sync1: 300,
        sync2: 400,
        zero: 500,
        one: 900,
        pilot_count: 4,
        used: 3,
        pause_ms: 10,
    };
    let file = synth::tzx_file(&[
        synth::turbo(&t, &[0b1010_0000, 0b1100_0000]),
        synth::pure_tone(777, 3),
        synth::pulses(&[11, 22, 33]),
        synth::pure_data(100, 200, 2, 0, &[0b0100_0000]),
    ]);
    let tape = Tape::from_tzx(&file).expect("tzx");
    let b0 = &tape.blocks[0];
    assert_eq!(b0.pulses, 4 + 2 + (8 + 3) * 2);
    assert_eq!(b0.tstates, 4000 + 700 + 14_200 + 35_000);
    assert_eq!(tape.blocks[1].pulses, 3);
    assert_eq!(tape.blocks[1].tstates, 3 * 777);
    assert_eq!(tape.blocks[2].tstates, 66);
    let p = pulses(&tape.segments().expect("x"));
    let tail = &p[p.len() - 4..];
    assert_eq!(tail, &[100, 100, 200, 200]);
}

#[test]
fn direct_recording_makes_runs() {
    let file = synth::tzx_file(&[synth::direct(158, 0, 4, &[0b1100_0011, 0b1010_0000])]);
    let tape = Tape::from_tzx(&file).expect("tzx");
    let segs = tape.segments().expect("x");
    let total: u64 = segs.iter().map(|s| s.tstates()).sum();
    assert_eq!(total, 12 * 158);
    let levels: Vec<bool> = segs
        .iter()
        .filter_map(|s| match s {
            Segment::Level(l) => Some(*l),
            _ => None,
        })
        .collect();
    assert_eq!(levels, vec![true, false, true, false, true, false]);
}

#[test]
fn csw_raw_and_zlib_agree() {
    let rle = [10u8, 20, 0, 5, 0, 0, 0, 30];
    let a = synth::tzx_file(&[synth::csw(44_100, 0, false, 4, &rle)]);
    let b = synth::tzx_file(&[synth::csw(44_100, 0, true, 4, &rle)]);
    let ta = Tape::from_tzx(&a).expect("raw");
    let tb = Tape::from_tzx(&b).expect("z-rle");
    let sa = ta.segments().expect("a");
    assert_eq!(sa, tb.segments().expect("b"));
    assert_eq!(pulses(&sa).len(), 4);
    assert_eq!(
        pulses(&sa)[0],
        tape::div_round_even(10 * 3_500_000, 44_100) as u32
    );
    let bad = synth::tzx_file(&[synth::csw(44_100, 0, false, 9, &rle)]);
    assert!(Tape::from_tzx(&bad).is_err());
}

#[test]
fn generalized_block_equals_standard_encoding() {
    let data = [0xA5u8, 0x0F];
    let g = synth::tzx_file(&[synth::generalized_standard(0, 5, &data)]);
    let tape = Tape::from_tzx(&g).expect("tzx");
    let p = pulses(&tape.segments().expect("x"));
    assert_eq!(&p[..5], &[2168; 5]);
    assert_eq!(&p[5..7], &[667, 735]);
    assert_eq!(p.len(), 5 + 2 + 16 * 2);
    assert_eq!(&p[7..9], &[1710, 1710]);
    assert_eq!(&p[9..11], &[855, 855]);
}

#[test]
fn control_blocks_loop_stop_and_set_level() {
    let file = synth::tzx_file(&[
        synth::group_start("part"),
        synth::loop_start(3),
        synth::pure_tone(100, 2),
        synth::loop_end(),
        synth::group_end(),
        synth::signal_level(true),
        synth::pause(0),
        synth::pause(2),
        synth::stop_if_48k(),
        synth::text("hello"),
        synth::archive_info("Title", "Author"),
    ]);
    let tape = Tape::from_tzx(&file).expect("tzx");
    assert_eq!(tape.blocks[0].detail, "part");
    assert_eq!(tape.blocks[9].detail, "hello");
    assert_eq!(tape.blocks[10].detail, "title: Title; author: Author");
    let segs = tape.segments().expect("x");
    assert_eq!(pulses(&segs).len(), 6);
    assert!(segs.contains(&Segment::Stop));
    assert!(segs.contains(&Segment::StopIf48K));
    assert!(segs.contains(&Segment::Level(true)));
    assert!(segs.contains(&Segment::Hold(7000)));
}

#[test]
fn unknown_and_truncated_blocks() {
    let mut f = synth::tzx_file(&[synth::pure_tone(1, 1)]);
    f.extend([0x77, 2, 0, 0, 0, 9, 9]);
    let tape = Tape::from_tzx(&f).expect("an extension block is stepped over");
    assert_eq!(tape.blocks[1].name, "unknown");
    let mut cut = synth::tzx_file(&[synth::standard(0, &[1, 2, 3])]);
    cut.truncate(cut.len() - 1);
    assert!(Tape::from_tzx(&cut).is_err());
    assert!(Tape::from_tzx(b"nope").is_err());
}

#[test]
fn cpc_clock_scaling_rounds_half_to_even() {
    assert_eq!(to_cpc_clock(7), 8);
    assert_eq!(to_cpc_clock(2168), 2478);
    assert_eq!(to_cpc_clock(0), 0);
    assert_eq!(tape::div_round_even(5, 2), 2);
    assert_eq!(tape::div_round_even(7, 2), 4);
    assert_eq!(tape::div_round_even(1, 3), 0);
    assert_eq!(tape::div_round_even(2, 3), 1);
    let file = synth::tzx_file(&[synth::pure_tone(2168, 1)]);
    let t = Tape::from_tzx(&file).expect("tzx");
    assert_eq!(t.segments_cpc().expect("x"), vec![Segment::Pulse(2478)]);
}

#[test]
fn z80_snapshots_map_to_state() {
    let spec = SpectrumSpec::default();
    for (bytes, version, machine) in [
        (synth::z80_v1(&spec, true), 1, Machine::Zx48),
        (synth::z80_v1(&spec, false), 1, Machine::Zx48),
        (synth::z80_v3_48k(&spec), 3, Machine::Zx48),
    ] {
        let s = snapshot::from_z80(&bytes).expect("a snapshot");
        assert_eq!(s.kind, SnapshotKind::Z80(version));
        assert_eq!(s.machine, machine);
        assert_eq!(s.regs.pc, 0x8000);
        assert_eq!(s.regs.af, 0x1234);
        assert_eq!(s.regs.hl_alt, 0x89AB);
        assert_eq!(s.regs.r, 0xA5);
        assert_eq!(s.border, 5);
        assert_eq!(s.banks.len(), 3);
        assert_eq!(s.bank(5).expect("bank 5").data, synth::pattern(8, 0x4000));
        assert_eq!(s.bank(2).expect("bank 2").data, synth::pattern(4, 0x4000));
        assert_eq!(s.bank(0).expect("bank 0").data, synth::pattern(5, 0x4000));
    }
    let s = snapshot::from_z80(&synth::z80_v3_128k(&spec)).expect("128k");
    assert_eq!(s.machine, Machine::Zx128);
    assert_eq!(s.port_7ffd, Some(0x10));
    assert_eq!(s.banks.len(), 8);
    assert_eq!(s.bank(7).expect("bank 7").data, synth::pattern(10, 0x4000));
    let ay = s.ay.expect("ay");
    assert_eq!(ay.selected, 7);
    assert_eq!(ay.regs[3], 0x13);
    let s = snapshot::from_z80(&synth::z80_v3_plus3(&spec, 0x05)).expect("+3");
    assert_eq!(s.machine, Machine::ZxPlus3);
    assert_eq!(s.port_1ffd, Some(0x05));
}

#[test]
fn spectrum_sna_maps_to_state() {
    let spec = SpectrumSpec::default();
    let s = snapshot::from_sna(&synth::sna_48k(&spec)).expect("48k");
    assert_eq!(s.kind, SnapshotKind::Sna48);
    assert_eq!(s.machine, Machine::Zx48);
    assert_eq!(s.regs.pc, 0x8000);
    assert_eq!(s.regs.sp, 0xFF00);
    assert_eq!(s.regs.ix, 0x9ABC);
    assert_eq!(s.regs.im, 1);
    assert_eq!(s.ram_len(), 49152);
    let s = snapshot::from_sna(&synth::sna_128k(&spec)).expect("128k");
    assert_eq!(s.kind, SnapshotKind::Sna128);
    assert_eq!(s.machine, Machine::Zx128);
    assert_eq!(s.port_7ffd, Some(0x10));
    assert_eq!(s.regs.pc, 0x8000);
    assert_eq!(s.ram_len(), 8 * 0x4000);
    assert_eq!(s.bank(0).expect("bank 0").data, synth::pattern(0, 0x4000));
    assert_eq!(s.bank(7).expect("bank 7").data, synth::pattern(7, 0x4000));
    let paged_two = SpectrumSpec {
        port_7ffd: 0x12,
        ..SpectrumSpec::default()
    };
    let bytes = synth::sna_128k(&paged_two);
    assert_eq!(bytes.len(), 147_487);
    assert_eq!(
        snapshot::from_sna(&bytes).expect("paged 2").ram_len(),
        8 * 0x4000
    );
    assert!(snapshot::from_sna(&bytes[..1000]).is_err());
}

#[test]
fn cpc_sna_v3_reads_every_field() {
    let s = snapshot::from_cpc_sna(&synth::cpc_sna(&CpcSpec::default())).expect("v3");
    assert_eq!(s.kind, SnapshotKind::CpcSna(3));
    assert_eq!(s.machine, Machine::Cpc6128);
    assert_eq!(s.regs.af, 0x4146);
    assert_eq!(s.regs.bc, 0x4243);
    assert_eq!(s.regs.de, 0x4445);
    assert_eq!(s.regs.hl, 0x484C);
    assert_eq!(s.regs.ix, 0x9158);
    assert_eq!(s.regs.iy, 0x9259);
    assert_eq!(s.regs.sp, 0xBF00);
    assert_eq!(s.regs.pc, 0x1234);
    assert_eq!(s.regs.af_alt, 0x6166);
    assert_eq!(s.regs.i, 0x49);
    assert_eq!(s.regs.r, 0x52);
    assert!(s.regs.iff1 && s.regs.iff2);
    assert_eq!(s.regs.im, 1);
    let ay = s.ay.expect("psg");
    assert_eq!(ay.selected, 9);
    assert_eq!(ay.regs[15], 0x5F);
    let c = s.cpc.expect("cpc");
    assert_eq!(c.ga_pen, 3);
    assert_eq!(c.ga_palette[16], 17);
    assert_eq!(c.ga_multi, 0x8E);
    assert_eq!(c.ram_config, 0xC0);
    assert_eq!(c.crtc_selected, 7);
    assert_eq!(c.crtc_regs[17], 0x41);
    assert_eq!(c.upper_rom, 7);
    assert_eq!(c.ppi, [0xA0, 0xB0, 0xC0, 0x82]);
    assert_eq!(c.cpc_type, Some(2));
    let v3 = c.v3.expect("v3");
    assert!(v3.fdd_motor);
    assert_eq!(v3.fdd_track, 17);
    assert_eq!(v3.crtc_type, 1);
    assert_eq!(v3.ga_int_counter, 40);
    assert!(v3.int_request);
    assert_eq!(s.banks.len(), 8);
    assert_eq!(s.banks[0].data, synth::cpc_block(0)[..0x4000]);
}

#[test]
fn cpc_sna_older_versions_and_types() {
    let v1 = snapshot::from_cpc_sna(&synth::cpc_sna(&CpcSpec {
        version: 1,
        dump_kb: 64,
        ..CpcSpec::default()
    }))
    .expect("v1");
    assert_eq!(v1.machine, Machine::Cpc464);
    assert_eq!(v1.banks.len(), 4);
    assert!(v1.cpc.expect("cpc").v3.is_none());
    let v2 = snapshot::from_cpc_sna(&synth::cpc_sna(&CpcSpec {
        version: 2,
        cpc_type: 1,
        dump_kb: 64,
        ..CpcSpec::default()
    }))
    .expect("v2");
    assert_eq!(v2.machine, Machine::Cpc664);
    assert_eq!(v2.cpc.expect("cpc").multimode, [1, 1, 1, 0, 0, 0]);
}

#[test]
fn cpc_sna_chunks_compressed_memory_and_plus() {
    let s = snapshot::from_cpc_sna(&synth::cpc_sna(&CpcSpec {
        dump_kb: 0,
        mem_chunks: vec![0, 1],
        extra_chunk: true,
        ..CpcSpec::default()
    }))
    .expect("chunks");
    assert_eq!(s.banks.len(), 8);
    assert_eq!(s.banks[0].data, synth::cpc_block(100)[..0x4000]);
    assert_eq!(s.banks[4].data, synth::cpc_block(101)[..0x4000]);
    let names = s.cpc.expect("cpc").chunks;
    assert_eq!(names, vec!["MEM0", "MEM1", "XTRA"]);
    let plus = synth::cpc_sna(&CpcSpec {
        plus_chunk: true,
        ..CpcSpec::default()
    });
    assert!(matches!(
        snapshot::from_cpc_sna(&plus),
        Err(Error::Unsupported(_))
    ));
    let plus_type = synth::cpc_sna(&CpcSpec {
        cpc_type: 4,
        ..CpcSpec::default()
    });
    assert!(matches!(
        snapshot::from_cpc_sna(&plus_type),
        Err(Error::Unsupported(_))
    ));
    let mut short = synth::cpc_sna(&CpcSpec::default());
    short.truncate(0x1000);
    assert!(snapshot::from_cpc_sna(&short).is_err());
    assert_eq!(
        snapshot::unrle_cpc(&[0xE5, 3, 0x11, 0xE5, 0, 7], 100).expect("rle"),
        vec![0x11, 0x11, 0x11, 0xE5, 7]
    );
    assert!(snapshot::unrle_cpc(&[0xE5, 200, 1], 10).is_err());
    assert!(snapshot::unrle_cpc(&[0xE5], 10).is_err());
}

#[test]
fn cpc_rle_round_trips() {
    let m = synth::cpc_block(3);
    assert_eq!(
        snapshot::unrle_cpc(&synth::cpc_rle(&m), 1 << 20).expect("rle"),
        m
    );
}

#[test]
fn cpc_data_disk_lists_files_with_amsdos_headers() {
    let bytes = synth::cpc_data_disk();
    let d = Disk::parse(&bytes).expect("a disk");
    assert_eq!(d.family, DiskFamily::CpcData);
    assert!(d.extended());
    assert_eq!((d.image.tracks_per_side, d.image.sides), (40, 1));
    assert_eq!(d.sector(0, 0, 0xC1).expect("sector").nominal_size(), 512);
    let dir = d.directory.expect("a directory");
    assert_eq!(dir.len(), 3);
    assert_eq!(dir[0].name, "GAME.BIN");
    match dir[0].header {
        Some(FileHeader::Amsdos {
            file_type,
            load,
            length,
            entry,
        }) => {
            assert_eq!((file_type, load, length, entry), (2, 0x4000, 700, 0x4010));
        }
        ref o => panic!("{o:?}"),
    }
    assert!(matches!(
        dir[1].header,
        Some(FileHeader::Amsdos { file_type: 0, .. })
    ));
    assert_eq!(dir[2].header, None);
}

#[test]
fn plus3_disk_has_plus3dos_headers() {
    let d = Disk::parse(&synth::plus3_disk()).expect("a disk");
    assert_eq!(d.family, DiskFamily::IbmOrPlus3);
    let dir = d.directory.expect("a directory");
    assert_eq!(dir.len(), 2);
    assert_eq!(dir[0].name, "LOADER.");
    assert!(matches!(
        dir[1].header,
        Some(FileHeader::Plus3Dos {
            basic_type: 3,
            param1: 0x8000,
            length: 600,
            ..
        })
    ));
}

#[test]
fn layout_is_named_by_the_first_id() {
    let d = Disk::parse(&synth::dsk(3, 1)).expect("dsk");
    assert_eq!(d.family, DiskFamily::IbmOrPlus3);
    assert_eq!(d.family.machine(), Some(Machine::ZxPlus3));
    assert!(!d.extended());
    let d = Disk::parse(&synth::dsk(3, 0x41)).expect("dsk");
    assert_eq!(d.family, DiskFamily::CpcSystem);
    let d = Disk::parse(&synth::dsk(3, 0xC1)).expect("dsk");
    assert_eq!(d.family, DiskFamily::CpcData);
    assert_eq!(d.image.creator(), "relift synth");
    let d = Disk::parse(&synth::edsk(1, &[Some(Vec::new())])).expect("edsk");
    assert_eq!(d.family, DiskFamily::Other(None));
    assert_eq!(d.family.machine(), None);
}

#[test]
fn edsk_reports_ids_status_and_weak_copies() {
    let d = Disk::parse(&synth::edsk_protected()).expect("edsk");
    assert!(d.extended());
    let t = d.track(1, 0).expect("track 1");
    assert_eq!(t.sectors.len(), 6);
    let w = &t.sectors[3];
    assert_eq!((w.c, w.h, w.r, w.n), (1, 0, 0xC2, 2));
    assert_eq!(w.copies(), 3);
    assert_eq!(w.copy(2).expect("copy").len(), 512);
    assert!(w.copy(3).is_none());
    assert!(w.data_crc_error());
    assert!(t.sectors[4].deleted());
    assert_eq!(t.sectors[0].copies(), 1);
    assert_eq!((t.sectors[2].c, t.sectors[2].h), (39, 1));
    assert!(d.track(2, 0).expect("blank").is_blank());
    assert!(d.track(3, 0).expect("slot").header.is_none());
}

#[test]
fn disk_errors() {
    assert!(Disk::parse(b"MV - CPC").is_err());
    assert!(Disk::parse(&[0u8; 300]).is_err());
    let mut d = synth::dsk(2, 0xC1);
    d.truncate(d.len() - 600);
    assert!(Disk::parse(&d).is_err());
}

#[test]
fn headers_need_a_good_checksum() {
    let code = synth::pattern(3, 100);
    let d = Disk::parse(&synth::cpc_data_disk()).expect("disk");
    let block = d.sector(2, 0, 0xC1).map(|s| s.data.clone());
    assert!(block.is_some());
    let mut h = vec![0u8; 128];
    h[..8].copy_from_slice(b"PLUS3DOS");
    h[8] = 0x1A;
    assert_eq!(relift_zx_formats::disk::file_header(&h), None);
    h[127] = h[..127].iter().fold(0u8, |a, b| a.wrapping_add(*b));
    assert!(relift_zx_formats::disk::file_header(&h).is_some());
    assert_eq!(relift_zx_formats::disk::file_header(&code), None);
    assert_eq!(relift_zx_formats::disk::file_header(&[0; 10]), None);
}

#[test]
fn rom_identification_uses_hashes_only() {
    let junk = synth::unknown_rom(16384);
    let id = rom::identify(&junk);
    assert_eq!(id.len, 16384);
    assert_eq!(id.sha256.len(), 64);
    assert!(id.known.is_none());
    assert_eq!(
        rom::sha256_hex(b"abc"),
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
    );
    assert_eq!(rom::KNOWN.len(), 13);
    for k in rom::KNOWN {
        assert_eq!(k.sha256.len(), 64);
        assert!(
            k.sha256
                .bytes()
                .all(|c| c.is_ascii_hexdigit() && !c.is_ascii_uppercase())
        );
        assert!(matches!(k.len, 16384 | 32768));
        assert!(!k.machines.is_empty());
    }
    let mut names: Vec<_> = rom::KNOWN.iter().map(|k| k.sha256).collect();
    names.sort_unstable();
    names.dedup();
    assert_eq!(names.len(), rom::KNOWN.len());
}

#[test]
fn detection_goes_by_content() {
    let spec = SpectrumSpec::default();
    let cases: Vec<(Vec<u8>, Kind, Basis, Option<Machine>)> = vec![
        (
            synth::tap_code("X", &[1, 2, 3], 0x8000),
            Kind::Tap,
            Basis::Structure,
            None,
        ),
        (
            synth::tzx_file(&[synth::pure_tone(1, 1)]),
            Kind::Tzx,
            Basis::Magic,
            None,
        ),
        (
            synth::z80_v1(&spec, true),
            Kind::Z80,
            Basis::Structure,
            Some(Machine::Zx48),
        ),
        (
            synth::z80_v3_128k(&spec),
            Kind::Z80,
            Basis::Structure,
            Some(Machine::Zx128),
        ),
        (
            synth::sna_48k(&spec),
            Kind::SnaSpectrum,
            Basis::Length,
            Some(Machine::Zx48),
        ),
        (
            synth::sna_128k(&spec),
            Kind::SnaSpectrum,
            Basis::Length,
            Some(Machine::Zx128),
        ),
        (
            synth::cpc_sna(&CpcSpec::default()),
            Kind::SnaCpc,
            Basis::Magic,
            Some(Machine::Cpc6128),
        ),
        (synth::dsk(2, 0xC1), Kind::Dsk, Basis::Magic, None),
        (synth::cpc_data_disk(), Kind::Edsk, Basis::Magic, None),
        (synth::edsk_protected(), Kind::Edsk, Basis::Magic, None),
    ];
    for (bytes, kind, basis, machine) in cases {
        let d = detect(&bytes, "noname").expect("detected");
        assert_eq!(
            (d.kind, d.basis, d.machine),
            (kind, basis, machine),
            "{kind:?}"
        );
    }
    let d = detect(&synth::cpc_data_disk(), "x.dsk").expect("disk");
    assert_eq!(d.family, Some(Family::Cpc));
    let d = detect(&synth::plus3_disk(), "x.dsk").expect("disk");
    assert_eq!(d.family, Some(Family::Spectrum));
    let d = detect(&synth::dsk(2, 1), "x.dsk").expect("disk");
    assert_eq!((d.kind, d.family), (Kind::Dsk, Some(Family::Spectrum)));
}

#[test]
fn detection_rejects_bad_taps_and_uses_extensions_last() {
    let mut tap = synth::tap_code("X", &[1, 2, 3], 0x8000);
    let n = tap.len();
    tap[n - 1] ^= 0xFF;
    assert_eq!(detect(&tap, "noname"), None);
    let d = detect(&tap, "game.tap").expect("by extension");
    assert_eq!((d.kind, d.basis), (Kind::Tap, Basis::Extension));
    let junk = synth::unknown_rom(16384);
    assert_eq!(detect(&junk, "x.bin").map(|d| d.kind), Some(Kind::Rom));
    assert_eq!(detect(&junk, "x.txt"), None);
    assert_eq!(detect(&[], "x"), None);
    let d = detect(&synth::tzx_file(&[]), "tape.cdt").expect("cdt");
    assert_eq!(d.family, Some(Family::Cpc));
}
