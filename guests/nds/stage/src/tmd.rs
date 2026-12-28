use std::fs::File;
use std::io::Read;
use std::path::{Path, PathBuf};

const HEADER: usize = 0x1E4;
const RECORD: usize = 0x24;
const MAX_CONTENTS: usize = 0x200;

pub(super) fn is_path(path: &Path) -> bool {
    path.file_name()
        .and_then(|name| name.to_str())
        .is_some_and(|name| name.eq_ignore_ascii_case("title.tmd"))
}

pub(super) struct Boot {
    pub(super) srl: PathBuf,
    pub(super) content_id: u32,
    title: u64,
    size: u64,
}

impl Boot {
    /// Cleartext title routing from the installed-file metadata layout in
    /// <https://problemkaputt.de/gbatek-dsi-sd-mmc-dsiware-tickets-and-title-metadata.htm>.
    ///
    /// coverage: nds/dsi dsiware.tmd dsiware.nand.layout dsiware.import
    pub(super) fn read(path: &Path) -> Option<Self> {
        if !path.metadata().ok()?.is_file() {
            return None;
        }
        let mut bytes = Vec::new();
        File::open(path)
            .ok()?
            .take((HEADER + RECORD * MAX_CONTENTS + 1) as u64)
            .read_to_end(&mut bytes)
            .ok()?;
        let (header, contents) = bytes.split_at_checked(HEADER)?;
        if header[..4] != [0, 1, 0, 1] || header[0x180] != 0 {
            return None;
        }
        let count = usize::from(u16::from_be_bytes(header[0x1DE..0x1E0].try_into().ok()?));
        if count > MAX_CONTENTS || contents.len() != RECORD * count {
            return None;
        }
        let boot = &header[0x1E0..0x1E2];
        let mut selected = contents
            .as_chunks::<RECORD>()
            .0
            .iter()
            .filter(|r| &r[4..6] == boot);
        let entry = selected.next()?;
        if entry[6..8] != [0, 1] || selected.next().is_some() {
            return None;
        }
        let id = u32::from_be_bytes(entry[..4].try_into().ok()?);
        Some(Self {
            srl: path.with_file_name(format!("{id:08x}.app")),
            content_id: id,
            title: u64::from_be_bytes(header[0x18C..0x194].try_into().ok()?),
            size: u64::from_be_bytes(entry[8..16].try_into().ok()?),
        })
    }

    pub(super) fn matches(&self, rom: &[u8], len: u64) -> bool {
        self.size == len && super::dsi_srl_title(rom) == Some(self.title)
    }

    pub(super) fn present(&self) -> bool {
        relift_stage::header::<{ relift_nds_formats::dsi::DSI_HEADER_LEN }>(&self.srl)
            .is_some_and(|(rom, len)| self.matches(&rom, len))
    }
}
