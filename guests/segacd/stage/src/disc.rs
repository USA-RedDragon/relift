use std::io::Write;
use std::path::Path;

use relift_segacd_formats::{BootHeader, Disc, RAW_SIZE, SectorEdc};
use relift_stage::BoxError;
use sha2::{Digest, Sha256};

const MAX_LBA: u32 = 450_000;
const SUB_BYTES: usize = 96;
const EDC_VERIFIED: u8 = 2;
const EDC_MISMATCH: u8 = 4;

pub(crate) fn media(path: &Path) -> Result<Disc, BoxError> {
    let disc = Disc::open(path).map_err(|err| format!("{}: {err}", path.display()))?;
    if !(1..=MAX_LBA).contains(&disc.lead_out())
        || !(1..=99).contains(&disc.tracks().len())
        || disc.tracks().first().is_none_or(|track| track.start != 0)
    {
        return Err("Sega CD: invalid track count or disc size".into());
    }
    Ok(disc)
}

pub(crate) fn open(path: &Path) -> Result<(Disc, BootHeader), BoxError> {
    let disc = media(path)?;
    let header = BootHeader::parse(&disc.read_sector(0)?)?;
    Ok((disc, header))
}

pub(crate) fn pack(disc: &Disc, mut out: impl Write) -> Result<String, BoxError> {
    let mut id = Sha256::new();
    id.update(disc.lead_out().to_le_bytes());
    id.update([disc.tracks().len() as u8]);
    for t in disc.tracks() {
        id.update([t.number, u8::from(t.kind.is_data())]);
        id.update(t.start.to_le_bytes());
        id.update(t.length.to_le_bytes());
        id.update(t.index0.unwrap_or(u32::MAX).to_le_bytes());
        id.update(t.pregap.to_le_bytes());
        id.update(t.postgap.to_le_bytes());
    }
    let mut record = [0; RAW_SIZE + 1 + SUB_BYTES];
    for lba in 0..disc.lead_out() {
        record[..RAW_SIZE].copy_from_slice(&disc.read_raw(lba)?);
        let sub = disc.read_subcode(lba)?;
        record[RAW_SIZE] = u8::from(sub.is_some());
        record[RAW_SIZE + 1..].copy_from_slice(&sub.unwrap_or([0; SUB_BYTES]));
        id.update(record);
        let (data, flags) = record.split_at_mut(RAW_SIZE);
        flags[0] |= match disc.packed_edc(lba, data.try_into()?)? {
            SectorEdc::Unknown => 0,
            SectorEdc::Verified => EDC_VERIFIED,
            SectorEdc::Mismatch => EDC_MISMATCH,
        };
        out.write_all(&record)?;
    }
    out.flush()?;
    Ok(relift_stage::hex(&id.finalize()))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn packed_disc_distinguishes_absent_subcode_from_a_supplied_zero_frame() {
        let dir = tempfile::tempdir().unwrap();
        let iso = dir.path().join("source.iso");
        let mut data = [0u8; 2048];
        data[..16].copy_from_slice(b"SEGADISCSYSTEM  ");
        relift_cache::write_if_changed(&iso, &data).unwrap();
        let (cooked, _) = open(&iso).unwrap();
        let bin = dir.path().join("disc.bin");
        let raw = cooked.read_raw(0).unwrap();
        relift_cache::write_if_changed(&bin, &raw).unwrap();
        let cue = dir.path().join("disc.cue");
        relift_cache::write_if_changed(
            &cue,
            b"FILE \"disc.bin\" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n",
        )
        .unwrap();
        let (disc, _) = open(&cue).unwrap();
        let mut absent = Vec::new();
        let absent_id = pack(&disc, &mut absent).unwrap();
        relift_cache::write_if_changed(&dir.path().join("disc.sub"), &[0; SUB_BYTES]).unwrap();
        let (disc, _) = open(&cue).unwrap();
        let mut present = Vec::new();
        let present_id = pack(&disc, &mut present).unwrap();
        assert_ne!(absent_id, present_id);
        assert_eq!(present.len(), RAW_SIZE + 1 + SUB_BYTES);
        assert_eq!(absent.len(), present.len());
        assert_eq!(absent[..RAW_SIZE], raw);
        assert_eq!(present[..RAW_SIZE], raw);
        assert_eq!((absent[RAW_SIZE], present[RAW_SIZE]), (0, 1));
        assert_eq!(present[RAW_SIZE + 1..], [0; SUB_BYTES]);
        let mut cooked_pack = Vec::new();
        assert_eq!(pack(&cooked, &mut cooked_pack).unwrap(), absent_id);
        assert_eq!(&cooked_pack[..2064], &raw[..2064]);
        assert_ne!(&cooked_pack[2064..2068], &raw[2064..2068]);
        assert_eq!(&cooked_pack[2068..RAW_SIZE], &absent[2068..RAW_SIZE]);
        assert_eq!(cooked_pack[RAW_SIZE], EDC_VERIFIED);
        assert_eq!(&cooked_pack[RAW_SIZE + 1..], &absent[RAW_SIZE + 1..]);
    }
}
