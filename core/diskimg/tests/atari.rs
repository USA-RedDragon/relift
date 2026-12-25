//! The Atari ST image readers (ST, MSA, STX) against synthetic images.

use relift_diskimg::msa::{self, MsaError};
use relift_diskimg::st::{self, StGeometry};
use relift_diskimg::stx::{FDC_CRC, FDC_DELETED, FDC_FUZZY, FDC_RNF, FDC_TIMING};
use relift_diskimg::synth;
use relift_diskimg::{
    FloppyFormat, FloppyImage, Stx, StxError, Tracks, detect_floppy_format, load_floppy_image,
};

#[test]
fn st_layout_from_the_boot_sector_then_the_size() {
    let bytes = synth::st(80, 1, 9);
    assert_eq!(
        st::detect_geometry(&bytes),
        Some(StGeometry {
            cylinders: 80,
            heads: 1,
            sectors: 9
        })
    );
    let mut blank = bytes.clone();
    blank[..512].fill(0);
    assert_eq!(
        st::detect_geometry(&blank),
        Some(StGeometry {
            cylinders: 80,
            heads: 1,
            sectors: 9
        }),
        "the size alone prefers 80 cylinders"
    );
    let ten = synth::st(82, 2, 10);
    let image = load_floppy_image(&ten, Some("st")).unwrap();
    assert_eq!(image.format, FloppyFormat::St);
    let g = image.physical_geometry().unwrap();
    assert_eq!((g.cylinders, g.heads, g.sectors_per_track), (82, 2, 10));
    assert!(st::from_bytes(&[0u8; 1000]).is_err());
    assert!(st::from_bytes(&[]).is_err());
}

#[test]
fn st_sectors_are_in_cylinder_head_sector_order() {
    let bytes = synth::st(80, 2, 9);
    let image = FloppyImage::from_st_bytes(&bytes).unwrap();
    let at = ((3 * 2 + 1) * 9 + 4) * 512;
    let s = image.disk().find_sector(3, 1, 5, 2).unwrap();
    assert_eq!(s.data, &bytes[at..at + 512]);
    assert_eq!(s.source_offset, Some(at as u64));
    assert!(image.disk().find_sector(3, 1, 10, 2).is_none());
}

#[test]
fn st_is_chosen_by_extension_only() {
    let bytes = synth::st(80, 2, 9);
    assert_eq!(
        detect_floppy_format(&bytes, Some("ST")).unwrap(),
        FloppyFormat::St
    );
    assert_eq!(
        detect_floppy_format(&bytes, None).unwrap(),
        FloppyFormat::Img,
        "720 KiB without a hint stays IMG"
    );
}

#[test]
fn st_writes_back_and_refuses_an_irregular_disk() {
    let bytes = synth::st(80, 2, 9);
    let mut image = FloppyImage::from_st_bytes(&bytes).unwrap();
    image
        .find_sector_on_track_index_mut(5, 2, 1, 3, 2)
        .unwrap()
        .data[0] ^= 0xFF;
    let out = image.to_bytes();
    assert_eq!(out.len(), bytes.len());
    assert_ne!(out, bytes);
    image
        .find_sector_on_track_index_mut(5, 2, 1, 3, 2)
        .unwrap()
        .status = 0xB0;
    assert!(image.lossless_reemit_error().is_some());
}

#[test]
fn msa_parses_packed_and_stored_tracks_and_writes_them_back() {
    let bytes = synth::msa(2, 9, 0, 79);
    let image = load_floppy_image(&bytes, None).unwrap();
    assert_eq!(image.format, FloppyFormat::Msa);
    let packed = image.disk().find_sector(0, 0, 1, 2).unwrap();
    assert_eq!(&packed.data[..3], &[0xE5, 0x00, 0x00]);
    assert_eq!(
        image.disk().find_sector(0, 0, 9, 2).unwrap().data[511],
        0x12
    );
    assert_eq!(image.to_bytes(), bytes);
    let extra = image.msa_extra().unwrap();
    assert_eq!((extra.header.heads, extra.header.sectors), (2, 9));
    assert_eq!(extra.bodies.len(), 160);
}

#[test]
fn msa_repacks_only_a_changed_track() {
    let bytes = synth::msa(1, 9, 0, 3);
    let mut image = FloppyImage::from_msa_bytes(&bytes).unwrap();
    image
        .find_sector_on_track_index_mut(4, 2, 0, 1, 2)
        .unwrap()
        .data[7] = 0x99;
    let out = image.to_bytes();
    assert_eq!(&out[..10], &bytes[..10]);
    let back = FloppyImage::from_msa_bytes(&out).unwrap();
    assert_eq!(back.disk().find_sector(2, 0, 1, 2).unwrap().data[7], 0x99);
    for t in [0u8, 1, 3] {
        assert_eq!(
            back.disk().find_sector(t, 0, 1, 2).unwrap().data,
            image.disk().find_sector(t, 0, 1, 2).unwrap().data
        );
    }
    assert_eq!(msa::pack(&[7; 9000]).len(), 4);
    assert_eq!(msa::pack(&[1, 2, 3]), vec![1, 2, 3]);
}

#[test]
fn msa_tracks_before_the_first_are_empty_slots() {
    let image = FloppyImage::from_msa_bytes(&synth::msa(1, 10, 2, 5)).unwrap();
    assert_eq!(image.disk().sector_count(0), 0);
    assert_eq!(image.disk().sector_count(4), 10);
    assert!(image.disk().find_sector(1, 0, 1, 2).is_none());
}

#[test]
fn msa_rejects_bad_headers_and_tracks() {
    assert!(matches!(
        msa::header(&[0, 0, 0, 9, 0, 1, 0, 0, 0, 79]),
        Err(MsaError::BadMagic(0))
    ));
    assert!(msa::header(&[0x0E, 0x0F, 0, 9, 0, 1, 0, 5, 0, 4]).is_err());
    assert!(msa::header(&[0x0E, 0x0F, 0, 0, 0, 1, 0, 0, 0, 4]).is_err());
    assert!(msa::header(&[0x0E, 0x0F, 0, 9, 0, 2, 0, 0, 0, 4]).is_err());
    let mut m = vec![0x0E, 0x0F, 0, 9, 0, 0, 0, 0, 0, 0];
    m.extend_from_slice(&4u16.to_be_bytes());
    m.extend_from_slice(&[0xE5, 0, 0x10, 0x00]);
    assert!(matches!(
        msa::from_bytes(&m),
        Err(MsaError::BadTrack { .. })
    ));
    m.truncate(12);
    assert!(matches!(
        msa::from_bytes(&m),
        Err(MsaError::Truncated { .. })
    ));
    assert!(
        detect_floppy_format(&m, None).is_err(),
        "a broken MSA is not detected as one"
    );
}

#[test]
fn stx_round_trips_byte_for_byte() {
    let bytes = synth::stx_protected();
    let stx = Stx::from_bytes(&bytes).unwrap();
    assert_eq!(stx.to_bytes(), bytes);
    assert_eq!((stx.tool(), stx.revision(), stx.tracks.len()), (1, 2, 2));
    assert!(
        stx.tracks[1].data.ends_with(&synth::pattern(64, 0x66)),
        "the timing record is kept"
    );
}

#[test]
fn stx_keeps_what_protection_relies_on() {
    let stx = Stx::from_bytes(&synth::stx_protected()).unwrap();
    let plain = stx.track(0, 0).unwrap().sectors().unwrap();
    assert_eq!(plain.len(), 9);
    assert_eq!(plain[8].data, synth::pattern(512, 9));
    assert_eq!((plain[8].r, plain[8].n), (9, 2));
    let t = stx.track(1, 0).unwrap();
    let (raw, sync) = t.raw_track().unwrap();
    assert_eq!(raw, synth::pattern(6250, 9));
    assert_eq!(sync, Some(12));
    assert_eq!(t.length(), 6250);
    let s = t.sectors().unwrap();
    assert_eq!(s[0].c, 40, "an ID of another track");
    assert_eq!(s[1].status & FDC_CRC, FDC_CRC);
    assert_eq!(s[2].status & FDC_RNF, FDC_RNF);
    assert!(s[2].data.is_empty());
    assert_eq!(s[3].status & FDC_FUZZY, FDC_FUZZY);
    assert_eq!(s[3].fuzzy, Some(&[0xFF; 512][..]));
    assert_eq!(s[3].data, synth::pattern(512, 4));
    assert_eq!(
        (s[4].n, s[4].declared_len(), s[4].data.len()),
        (3, 1024, 1024)
    );
    assert_eq!(s[5].status & FDC_TIMING, FDC_TIMING);
    assert_eq!(s[5].read_time, 16_000);
    assert_eq!(s[5].position, 300 + 6 * 5000);
    assert_eq!(s[1].id_crc, 0xABCD);
    assert_eq!(s[0].status & FDC_DELETED, 0);
}

#[test]
fn stx_rejects_bad_inputs() {
    let bytes = synth::stx_protected();
    assert_eq!(
        Stx::from_bytes(&bytes[..8]).unwrap_err(),
        StxError::Truncated {
            what: "file header",
            at: 0
        }
    );
    let mut v2 = bytes.clone();
    v2[4] = 2;
    assert_eq!(Stx::from_bytes(&v2).unwrap_err(), StxError::BadVersion(2));
    let mut sig = bytes.clone();
    sig[0] = b'X';
    assert_eq!(Stx::from_bytes(&sig).unwrap_err(), StxError::BadSignature);
    let mut short = bytes.clone();
    short.truncate(bytes.len() - 1);
    assert!(matches!(
        Stx::from_bytes(&short),
        Err(StxError::Truncated { .. })
    ));
    let mut tiny = bytes.clone();
    tiny[16..20].copy_from_slice(&8u32.to_le_bytes());
    assert!(matches!(
        Stx::from_bytes(&tiny),
        Err(StxError::BadRecord { .. })
    ));
    for cut in 0..bytes.len() {
        let _ = Stx::from_bytes(&bytes[..cut]);
    }
}

#[test]
fn stx_maps_onto_the_shared_model() {
    let bytes = synth::stx_protected();
    assert_eq!(
        detect_floppy_format(&bytes, None).unwrap(),
        FloppyFormat::Stx
    );
    let image = load_floppy_image(&bytes, None).unwrap();
    assert_eq!(image.format, FloppyFormat::Stx);
    assert_eq!(image.to_bytes(), bytes);
    assert!(image.lossless_reemit_error().is_none());
    let disk = image.disk();
    let plain = disk.track_sectors(0);
    assert_eq!(plain.len(), 9);
    assert!(plain.iter().all(|s| s.extra.is_none() && s.size_code == 2));
    assert_eq!(plain[8].record, 9);
    let t = disk.track_sectors(2);
    assert_eq!(t.len(), 7);
    assert_eq!((t[0].cylinder, t[0].record), (40, 1), "the ID as recorded");
    assert_eq!(t[1].status, 0xB0, "data CRC error");
    assert_eq!(t[2].status, 0xF0, "no data mark");
    assert!(t[2].data.is_empty());
    let fuzzy = t[3].extra.as_deref().unwrap();
    assert_eq!(fuzzy.fuzzy.as_deref(), Some(&[0xFF; 512][..]));
    assert_eq!(fuzzy.position, Some(300 + 4 * 5000));
    assert_eq!((t[4].size_code, t[4].data.len()), (3, 1024));
    assert_eq!(t[5].extra.as_deref().unwrap().read_time, 16_000);
    assert_eq!(
        (t[6].deleted, t[6].status),
        (0x10, 0x10),
        "deleted data mark"
    );
    let extra = disk.track_extra(2).unwrap();
    assert_eq!(extra.raw.as_deref(), Some(&synth::pattern(6250, 9)[..]));
    assert_eq!(extra.raw_sync, 12);
}

#[test]
fn stx_goes_through_the_runtime_track_file() {
    let image = load_floppy_image(&synth::stx_protected(), Some("stx")).unwrap();
    let tracks = Tracks::from_floppy(&image).unwrap();
    let file = tracks.to_bytes().unwrap();
    assert_eq!(Tracks::from_bytes(&file).unwrap(), tracks);
}

#[test]
fn stx_writes_edits_back_only_when_lengths_hold() {
    let bytes = synth::stx_protected();
    let mut image = FloppyImage::from_stx_bytes(&bytes).unwrap();
    image
        .find_sector_on_track_index_mut(2, 1, 0, 2, 2)
        .unwrap()
        .data[0] ^= 0xFF;
    let out = image.to_bytes();
    assert_eq!(out.len(), bytes.len());
    let back = FloppyImage::from_stx_bytes(&out).unwrap();
    assert_eq!(
        back.disk().track_sectors(2)[1].data[0],
        synth::pattern(512, 2)[0] ^ 0xFF
    );
    image
        .find_sector_on_track_index_mut(2, 1, 0, 2, 2)
        .unwrap()
        .data
        .push(0);
    assert!(image.lossless_reemit_error().is_some());
    assert!(image.to_bytes().is_empty());
}

#[test]
fn corrupted_stx_never_panics() {
    let bytes = synth::stx_protected();
    for i in 0..bytes.len() {
        for flip in [0x01u8, 0x80, 0xFF] {
            let mut b = bytes.clone();
            b[i] ^= flip;
            if let Ok(image) = FloppyImage::from_stx_bytes(&b) {
                let _ = image.to_bytes();
                let _ = Tracks::from_floppy(&image);
            }
        }
    }
    for cut in 0..bytes.len() {
        let _ = FloppyImage::from_stx_bytes(&bytes[..cut]);
    }
}
