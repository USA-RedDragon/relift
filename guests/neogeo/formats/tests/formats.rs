//! The set and disc readers against synthetic inputs.

use relift_neogeo_formats::cd::IPL_MAX_FILES;
use relift_neogeo_formats::set::interleave;
use relift_neogeo_formats::synth::{self, Spec};
use relift_neogeo_formats::{
    ByteOrder, Cue, Declared, Error, Ipl, LooseSet, NeoHeader, Refusal, Role, Source, TrackKind,
};

fn loose(spec: &Spec) -> LooseSet {
    let mut l = LooseSet::new();
    for (n, b) in synth::loose(spec) {
        l.add(Role::from_name(&n).expect("a role name"), b);
    }
    l
}

#[test]
fn neo_container_decodes() {
    let spec = Spec::default();
    let (h, set) = NeoHeader::set(&synth::neo(&spec)).expect("a valid container");
    assert_eq!(h.name, "Synth Test");
    assert_eq!(h.manufacturer, "Synth Maker");
    assert_eq!((h.year, h.genre, h.screenshot, h.ngh), (1994, 2, 7, 0x1234));
    assert_eq!(
        (h.p, h.s, h.m1, h.v1, h.v2, h.c),
        (0x400, 0x80, 0x100, 0x200, 0, 0x200)
    );
    assert_eq!(set.source, Source::Neo);
    assert_eq!(set.p_order, ByteOrder::Native);
    assert_eq!(set.program.entry, 0x00C0_0402);
    assert_eq!(set.program.stack, 0x0010_F300);
    assert_eq!(set.program.ngh, 0x1234);
    assert_eq!(set.v.len(), 1);
    assert_eq!(set.c.len(), 0x200);
}

#[test]
fn neo_with_two_voice_roms() {
    let spec = Spec {
        v: vec![0x200, 0x100],
        ..Spec::default()
    };
    let (h, set) = NeoHeader::set(&synth::neo(&spec)).expect("valid");
    assert_eq!((h.v1, h.v2), (0x200, 0x100));
    assert_eq!(
        set.v.iter().map(Vec::len).collect::<Vec<_>>(),
        [0x200, 0x100]
    );
}

#[test]
fn neo_errors() {
    let good = synth::neo(&Spec::default());
    let mut bad = good.clone();
    bad[3] = 2;
    assert_eq!(NeoHeader::parse(&bad), Err(Error::BadMagic));
    assert_eq!(
        NeoHeader::parse(&good[..100]),
        Err(Error::Truncated("header"))
    );
    assert_eq!(
        NeoHeader::parse(&good[..good.len() - 1]),
        Err(Error::Truncated("data"))
    );
}

#[test]
fn p_byte_order_is_detected_and_normalised() {
    let native = loose(&Spec::default()).build().expect("native set");
    let swapped = loose(&Spec {
        swapped: true,
        ..Spec::default()
    })
    .build()
    .expect("swapped set");
    assert_eq!(native.p_order, ByteOrder::Native);
    assert_eq!(swapped.p_order, ByteOrder::WordSwapped);
    assert_eq!(native.p, swapped.p);
    assert_eq!(ByteOrder::Native.name(), "native");
    let (_, set) = NeoHeader::set(&synth::neo(&Spec {
        swapped: true,
        ..Spec::default()
    }))
    .expect("a swapped container");
    assert_eq!(set.p, native.p);
}

#[test]
fn forced_order_must_match() {
    let mut l = loose(&Spec::default());
    l.p_order = Some(ByteOrder::WordSwapped);
    assert_eq!(l.build(), Err(Error::Refused(Refusal::NoProgramSignature)));
}

#[test]
fn role_names() {
    for (n, r) in [
        ("p1.rom", Role::P(1)),
        ("P2.ROM", Role::P(2)),
        ("s1.bin", Role::S),
        ("m1.rom", Role::M1),
        ("v2.rom", Role::V(2)),
        ("c4.rom", Role::C(4)),
        ("game-c3.bin", Role::C(3)),
        ("c1", Role::C(1)),
        ("game.v1", Role::V(1)),
    ] {
        assert_eq!(Role::from_name(n), Ok(r), "{n}");
    }
    for n in ["readme.txt", "x.rom", "s2.rom", "p0.rom", "c.rom"] {
        assert_eq!(
            Role::from_name(n),
            Err(Error::BadRole(n.to_string())),
            "{n}"
        );
    }
}

#[test]
fn c_pairs_interleave_odd_even() {
    let a = [1u8, 2, 3];
    let b = [9u8, 8, 7];
    assert_eq!(interleave(&[&a, &b]).expect("a pair"), [1, 9, 2, 8, 3, 7]);
    assert!(matches!(interleave(&[&a]), Err(Error::BadSize(_))));
    assert!(matches!(interleave(&[&a, &b[..2]]), Err(Error::BadSize(_))));
    let set = loose(&Spec {
        c_pairs: vec![0x40, 0x20],
        ..Spec::default()
    })
    .build()
    .expect("two pairs");
    assert_eq!(set.c.len(), 2 * 0x40 + 2 * 0x20);
    assert_eq!(set.source, Source::Loose);
}

#[test]
fn split_p_roms_concatenate_in_order() {
    let spec = Spec::default();
    let p = synth::p_rom(&spec);
    let mut l = LooseSet::new();
    l.add(Role::P(2), p[0x200..].to_vec());
    l.add(Role::P(1), p[..0x200].to_vec());
    for (n, b) in synth::loose(&spec).into_iter().skip(1) {
        l.add(Role::from_name(&n).expect("role"), b);
    }
    assert_eq!(l.build().expect("a split P").p, p);
}

#[test]
fn encrypted_and_protected_sets_are_refused() {
    let kinds: [(Declared, &str); 5] = [
        (
            Declared {
                cmc: true,
                ..Declared::default()
            },
            "CMC-encrypted",
        ),
        (
            Declared {
                m1_encrypted: true,
                ..Declared::default()
            },
            "encrypted M1",
        ),
        (
            Declared {
                pcm2: true,
                ..Declared::default()
            },
            "PCM2-encrypted",
        ),
        (
            Declared {
                sma: true,
                ..Declared::default()
            },
            "SMA-protected",
        ),
        (
            Declared {
                pvc: true,
                ..Declared::default()
            },
            "PVC-protected",
        ),
    ];
    for (d, word) in kinds {
        let mut l = loose(&Spec::default());
        l.declared = d;
        let e = l.build().expect_err("a declared set is refused");
        assert!(matches!(e, Error::Refused(Refusal::Declared(_))), "{e}");
        assert!(e.to_string().contains(word), "{e}");
    }
}

#[test]
fn undeclared_encryption_is_caught_by_the_data() {
    let e = loose(&Spec {
        no_signature: true,
        ..Spec::default()
    })
    .build()
    .expect_err("no signature");
    assert_eq!(e, Error::Refused(Refusal::NoProgramSignature));
    let e = NeoHeader::set(&synth::neo(&Spec {
        s: 0,
        ..Spec::default()
    }))
    .expect_err("no fix ROM");
    assert_eq!(e, Error::Refused(Refusal::FixInGraphics));
    assert!(e.to_string().contains("decrypted"));
}

#[test]
fn missing_and_odd_roms() {
    let e = LooseSet::new().build().expect_err("empty");
    assert_eq!(e, Error::Missing("P"));
    let mut l = LooseSet::new();
    l.add(Role::P(1), vec![0; 7]);
    assert!(matches!(l.build(), Err(Error::BadSize(_))));
    let e = loose(&Spec {
        s: 0,
        c_pairs: vec![],
        ..Spec::default()
    })
    .build()
    .expect_err("no S");
    assert_eq!(e, Error::Missing("S"));
}

fn cue_text() -> &'static str {
    "REM comment\r\nFILE \"game one.bin\" BINARY\r\n  TRACK 01 MODE1/2352\r\n    INDEX 01 00:00:00\r\n  TRACK 02 AUDIO\r\n    INDEX 00 03:10:00\r\n    INDEX 01 03:12:05\r\n"
}

#[test]
fn cue_sheet_parses() {
    let c = Cue::parse(cue_text()).expect("a cue sheet");
    assert_eq!(c.tracks.len(), 2);
    assert_eq!(c.tracks[0].file, "game one.bin");
    assert_eq!(
        c.tracks[0].kind,
        TrackKind::Data {
            sector: 2352,
            skip: 16
        }
    );
    assert_eq!(c.tracks[1].kind, TrackKind::Audio);
    assert_eq!(c.tracks[1].start, (3 * 60 + 12) * 75 + 5);
    assert_eq!(c.data_track().map(|t| t.number), Some(1));
    for bad in [
        "",
        "TRACK 01 MODE1/2352\n",
        "FILE a.bin BINARY\nTRACK 01 MODE9/9\n",
        "FILE a.bin BINARY\nTRACK xx AUDIO\n",
        "FILE a.bin BINARY\nTRACK 01 AUDIO\nINDEX 01 00:99:00\n",
        "INDEX 01 00:00:00\n",
    ] {
        assert!(
            matches!(Cue::parse(bad), Err(Error::Malformed(_))),
            "{bad:?}"
        );
    }
}

#[test]
fn ipl_parses() {
    let bytes = synth::ipl_txt(&["fix_cd.fix,0,00", "PROG.PRG,1,058000", "a.z80,0,0"]);
    let ipl = Ipl::parse(&bytes).expect("an IPL");
    assert_eq!(ipl.entries.len(), 3);
    assert_eq!(ipl.entries[0].file, "FIX_CD.FIX");
    assert_eq!((ipl.entries[1].bank, ipl.entries[1].offset), (1, 0x58000));
    assert_eq!(ipl.entries[2].file, "A.Z80");
}

#[test]
fn ipl_errors() {
    for bad in [
        &["a.prg,0"][..],
        &["toolongname.prg,0,0"],
        &["a.prg,10,0"],
        &["a.prg,0,123456789"],
        &["a.prg,0,xyz"],
        &["a.b.c,0,0"],
    ] {
        let e = Ipl::parse(&synth::ipl_txt(bad)).expect_err("a bad line");
        assert!(matches!(e, Error::Malformed(_)), "{bad:?}");
    }
    let many: Vec<String> = (0..=IPL_MAX_FILES)
        .map(|i| format!("f{i}.prg,0,0"))
        .collect();
    let refs: Vec<&str> = many.iter().map(String::as_str).collect();
    assert!(matches!(
        Ipl::parse(&synth::ipl_txt(&refs)),
        Err(Error::Malformed(_))
    ));
    let ok: Vec<&str> = refs[..IPL_MAX_FILES].to_vec();
    assert_eq!(
        Ipl::parse(&synth::ipl_txt(&ok))
            .expect("32 files")
            .entries
            .len(),
        IPL_MAX_FILES
    );
}

#[test]
fn ipl_is_read_from_the_iso_data_track() {
    let ipl = synth::ipl_txt(&["FIX_CD.FIX,0,00", "PROG_CD.PRG,0,0"]);
    let big = vec![0xA5u8; 5000];
    let (cue, bin) = synth::disc(&[("OTHER.DAT", &big), ("IPL.TXT", &ipl)]);
    let cue = Cue::parse(&cue).expect("cue");
    let t = cue.data_track().expect("a data track");
    assert_eq!(t.file, "disc.bin");
    let got = Ipl::from_track(t, &bin).expect("IPL.TXT on the disc");
    assert_eq!(got.entries.len(), 2);
    assert_eq!(got.entries[1].file, "PROG_CD.PRG");
    assert_eq!(t.root_file(&bin, "other.dat").expect("a file"), big);
}

#[test]
fn disc_errors() {
    let (cue, bin) = synth::disc(&[("A.TXT", b"x")]);
    let cue = Cue::parse(&cue).expect("cue");
    let t = cue.data_track().expect("track");
    assert!(matches!(Ipl::from_track(t, &bin), Err(Error::Malformed(_))));
    assert!(matches!(
        t.root_file(&bin[..2352 * 3], "A.TXT"),
        Err(Error::Malformed(_))
    ));
    let mut broken = bin.clone();
    broken[2352 * 16 + 16 + 1] = b'X';
    assert!(matches!(
        t.root_file(&broken, "A.TXT"),
        Err(Error::Malformed(_))
    ));
    let audio = Cue::parse("FILE a.bin BINARY\nTRACK 01 AUDIO\nINDEX 01 00:00:00\n").expect("cue");
    assert_eq!(audio.data_track(), None);
    assert_eq!(audio.tracks[0].sector(&bin, 0), None);
}
