//! The disc reader and boot record against synthetic discs.

use std::sync::Arc;

use relift_pcfx_formats::cue::CueSheet;
use relift_pcfx_formats::disc::USER;
use relift_pcfx_formats::synth::{self, Spec};
use relift_pcfx_formats::{Boot, Disc, Error, Memory, SectorReader, Storage, TrackKind};

fn iso(spec: &Spec) -> Disc {
    Disc::from_iso_bytes(synth::track(spec)).expect("a cooked image")
}

#[test]
fn boot_record_decodes() {
    let d = iso(&Spec::default());
    let b = Boot::find(&d).expect("a PC-FX disc");
    assert_eq!(b.track, 1);
    assert_eq!(b.title, "SYNTH TEST");
    assert_eq!((b.sector, b.sectors), (2, 2));
    assert_eq!((b.load, b.entry), (0x8000, 0x8000));
    assert_eq!(b.maker_id, "ZZ");
    assert_eq!(b.maker, "synth");
    assert_eq!((b.version, b.country), (0x0100, 1));
    assert_eq!(b.date, "20261225");
    let p = b.program(&d).expect("readable");
    assert_eq!(p.len(), 2 * USER);
    assert_eq!(&p[..3000], &Spec::default().program[..]);
}

#[test]
fn boot_track_after_an_audio_track() {
    let cue = "FILE \"a.bin\" BINARY\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\nFILE \"b.bin\" BINARY\n  TRACK 02 MODE1/2352\n    INDEX 00 00:00:00\n    INDEX 01 00:02:00\n";
    let sheet = CueSheet::parse(cue).expect("a sheet");
    let data = synth::track(&Spec::default());
    let mut b = synth::audio(150, 3);
    b.extend(synth::raw(&data, 160));
    let files: Vec<Arc<dyn Storage>> =
        vec![Arc::new(Memory(synth::audio(10, 1))), Arc::new(Memory(b))];
    let d = Disc::from_sheet(&sheet, files).expect("a disc");
    assert_eq!(d.tracks()[0].kind, TrackKind::Audio);
    let boot = Boot::find(&d).expect("a PC-FX disc");
    assert_eq!(boot.track, 2);
    assert_eq!(boot.track_lba, 160);
    assert_eq!(
        &boot.program(&d).expect("readable")[..3000],
        &Spec::default().program[..]
    );
    assert_eq!(d.toc().entries[1].2, 160 + 150);
}

#[test]
fn not_a_pcfx_disc() {
    let mut t = synth::track(&Spec::default());
    t[0] = b'X';
    let d = Disc::from_iso_bytes(t).expect("an image");
    assert_eq!(Boot::find(&d), Err(Error::NotPcfx));
}

#[test]
fn bad_records_are_refused() {
    let too_big = Spec {
        load: 0x1F_F800,
        entry: 0x1F_F800,
        ..Spec::default()
    };
    assert!(matches!(
        Boot::find(&iso(&too_big)),
        Err(Error::BadField {
            field: "program extent",
            ..
        })
    ));
    let bad_entry = Spec {
        entry: 0x4000,
        ..Spec::default()
    };
    assert!(matches!(
        Boot::find(&iso(&bad_entry)),
        Err(Error::BadField { field: "entry", .. })
    ));
    let mut t = synth::track(&Spec {
        tail: 0,
        ..Spec::default()
    });
    t[USER + 0x24] = 9;
    let d = Disc::from_iso_bytes(t).expect("an image");
    assert!(matches!(
        Boot::find(&d),
        Err(Error::BadField {
            field: "program extent",
            ..
        })
    ));
}

#[test]
fn shift_jis_title() {
    let d = iso(&Spec {
        title: vec![0x83, 0x65, 0x83, 0x58, 0x83, 0x67, 0x81, 0x40],
        ..Spec::default()
    });
    assert_eq!(
        Boot::find(&d).expect("valid").title,
        "\u{30c6}\u{30b9}\u{30c8}"
    );
}

#[test]
fn files_on_disk_through_a_sheet() {
    let dir = std::path::PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("pcfx-cue");
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("creatable");
    let data = synth::track(&Spec::default());
    relift_cache::write_if_changed(&dir.join("g.bin"), &synth::raw(&data, 0)).expect("writable");
    relift_cache::write_if_changed(
        &dir.join("g.cue"),
        b"FILE \"g.bin\" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n",
    )
    .expect("writable");
    let d = Disc::open(&dir.join("g.cue")).expect("a disc");
    assert_eq!(Boot::find(&d).expect("valid").sectors, 2);
}
