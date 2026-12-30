//! The same stored sectors can be indexed by either descriptor format.

use std::sync::Arc;

use relift_cdimage::cue::{CueFile, CueTrack};
use relift_cdimage::disc::{RAW, USER};
use relift_cdimage::{CcdSheet, CueSheet, Disc, Error, Memory, Mode, SectorReader};

#[test]
fn descriptors_share_the_sector_map() {
    let cue =
        CueSheet::parse("FILE \"data.bin\" BINARY\n TRACK 01 MODE1/2352\n INDEX 01 00:00:00\n")
            .expect("cue");
    let ccd = CcdSheet::parse("[CloneCD]\nVersion=3\n[Disc]\nTocEntries=2\n[Entry 1]\nPoint=0xa2\nPLBA=1\n[Entry 0]\nPoint=1\nControl=4\nPLBA=0\n[TRACK 1]\nMODE=1\nINDEX 1=0\n")
        .expect("ccd");
    let mut bin = vec![0u8; RAW];
    bin[16..16 + USER].fill(42);
    let data = Arc::new(Memory(bin));
    let a = Disc::from_sheet(&cue, vec![data.clone()]).expect("cue disc");
    let b = Disc::from_ccd(&ccd, data, None).expect("ccd disc");
    assert_eq!(a.tracks(), b.tracks());
    for disc in [a, b] {
        let mut user = [0; USER];
        disc.read_user(0, &mut user).expect("user bytes");
        assert_eq!(user, [42; USER]);
    }
}

#[test]
fn incomplete_track_indexes_are_rejected() {
    for indexes in [vec![], vec![(0, 1), (1, 0)], vec![(0, 0)]] {
        let sheet = CueSheet {
            files: vec![CueFile {
                name: "data.bin".into(),
                tracks: vec![CueTrack {
                    number: 1,
                    mode: Mode::Mode1Cooked,
                    pregap: 0,
                    indexes,
                }],
            }],
        };
        let data = Arc::new(Memory(vec![0; USER * 2]));
        assert!(Disc::from_sheet(&sheet, vec![data]).is_err());
    }
}

const MIXED: &str = "[CloneCD]\nVersion=3\n[Disc]\nSessions=1\nTocEntries=3\n\
[Entry 0]\nSession=1\nPoint=1\nControl=4\nPLBA=0\n\
[Entry 1]\nSession=1\nPoint=2\nControl=0\nPLBA=4\n\
[Entry 2]\nSession=1\nPoint=0xa2\nPLBA=6\n\
[TRACK 1]\nMODE=1\nINDEX 1=0\n[TRACK 2]\nMODE=0\nINDEX 0=2\nINDEX 1=4\n";

fn clone_cd(text: &str, sectors: usize) -> Result<Disc, Error> {
    let sheet = CcdSheet::parse(text)?;
    Disc::from_ccd(&sheet, Arc::new(Memory(vec![0; sectors * RAW])), None)
}

#[test]
fn clone_cd_preserves_stored_pregap_and_bounds_the_last_track() {
    let disc = clone_cd(MIXED, 6).expect("mixed");
    let table: Vec<_> = disc
        .tracks()
        .iter()
        .map(|t| (t.number, t.pregap_lba, t.start_lba, t.end_lba))
        .collect();
    assert_eq!(table, [(1, 0, 0, 2), (2, 2, 4, 6)]);
    assert_eq!(disc.sector_count(), 6);
    for sectors in [5, 7] {
        assert!(matches!(
            clone_cd(MIXED, sectors),
            Err(Error::BadField {
                field: "CCD lead-out",
                ..
            })
        ));
    }
    assert!(matches!(
        clone_cd(&MIXED.replace("Point=0xa2", "Point=0xa0"), 6),
        Err(Error::BadField {
            field: "CCD lead-out",
            ..
        })
    ));
}

#[test]
fn clone_cd_refuses_another_session_or_missing_track() {
    for text in [
        MIXED.replace("Sessions=1", "Sessions=2"),
        MIXED.replace("Session=1\nPoint=2", "Session=2\nPoint=2"),
        format!("{MIXED}[Session 2]\n"),
    ] {
        assert!(
            matches!(clone_cd(&text, 6), Err(Error::Unsupported(s)) if s.contains("multiple sessions"))
        );
    }
    let missing = MIXED.split_once("[TRACK 2]").unwrap().0;
    assert!(matches!(
        clone_cd(missing, 6),
        Err(Error::BadField {
            field: "CCD track section",
            ..
        })
    ));
}
