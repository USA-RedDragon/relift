//! The otadata partition: two 4 KiB sectors, each starting with an
//! `esp_ota_select_entry_t`, that pick which OTA app slot boots.

use crate::error::{Result, cstr, need, u32le};

/// Length of one sector.
pub const SECTOR: usize = 0x1000;
/// Length of `esp_ota_select_entry_t`.
pub const ENTRY_LEN: usize = 32;
/// `ESP_OTA_IMG_NEW`.
pub const STATE_NEW: u32 = 0;
/// `ESP_OTA_IMG_PENDING_VERIFY`.
pub const STATE_PENDING_VERIFY: u32 = 1;
/// `ESP_OTA_IMG_VALID`.
pub const STATE_VALID: u32 = 2;
/// `ESP_OTA_IMG_INVALID`.
pub const STATE_INVALID: u32 = 3;
/// `ESP_OTA_IMG_ABORTED`.
pub const STATE_ABORTED: u32 = 4;
/// `ESP_OTA_IMG_UNDEFINED`.
pub const STATE_UNDEFINED: u32 = u32::MAX;

/// The CRC IDF stores for sequence number `seq`: the reflected CRC-32 of
/// its four little-endian bytes, started at `0xFFFFFFFF`
/// (`esp_rom_crc32_le(UINT32_MAX, &ota_seq, 4)`).
#[must_use]
pub fn seq_crc(seq: u32) -> u32 {
    let mut h = crc32fast::Hasher::new_with_initial(u32::MAX);
    h.update(&seq.to_le_bytes());
    h.finalize()
}

/// One `esp_ota_select_entry_t`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct OtaEntry {
    /// The sequence number; 1 selects slot 0.
    pub ota_seq: u32,
    /// The label (unused by IDF).
    pub seq_label: String,
    /// The image state.
    pub ota_state: u32,
    /// The stored CRC of `ota_seq`.
    pub crc: u32,
}

impl OtaEntry {
    /// Parse an entry at the start of `d`.
    ///
    /// # Errors
    ///
    /// `d` is shorter than 32 bytes.
    pub fn parse(d: &[u8]) -> Result<OtaEntry> {
        need("otadata entry", d, ENTRY_LEN)?;
        Ok(OtaEntry {
            ota_seq: u32le(d, 0),
            seq_label: cstr(&d[4..24]),
            ota_state: u32le(d, 24),
            crc: u32le(d, 28),
        })
    }

    /// The bootloader's "invalid": blank, or marked invalid or aborted.
    #[must_use]
    pub fn invalid(&self) -> bool {
        self.ota_seq == u32::MAX || matches!(self.ota_state, STATE_INVALID | STATE_ABORTED)
    }

    /// The bootloader's "valid": not invalid and the CRC matches.
    #[must_use]
    pub fn valid(&self) -> bool {
        !self.invalid() && self.crc == seq_crc(self.ota_seq)
    }

    /// The state's name.
    #[must_use]
    pub fn state_name(&self) -> &'static str {
        match self.ota_state {
            STATE_NEW => "new",
            STATE_PENDING_VERIFY => "pending_verify",
            STATE_VALID => "valid",
            STATE_INVALID => "invalid",
            STATE_ABORTED => "aborted",
            STATE_UNDEFINED => "undefined",
            _ => "unknown",
        }
    }
}

/// Both sectors of an otadata partition.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct OtaData {
    /// The entries of sector 0 and sector 1.
    pub entries: [OtaEntry; 2],
}

impl OtaData {
    /// Parse the two sectors.
    ///
    /// # Errors
    ///
    /// `d` ends before the entry of the second sector.
    pub fn parse(d: &[u8]) -> Result<OtaData> {
        need("otadata", d, SECTOR + ENTRY_LEN)?;
        Ok(OtaData {
            entries: [OtaEntry::parse(d)?, OtaEntry::parse(&d[SECTOR..])?],
        })
    }

    /// The active sector, as `bootloader_common_get_active_otadata`
    /// picks it: the valid one with the higher sequence, or none.
    #[must_use]
    pub fn active(&self) -> Option<usize> {
        let [a, b] = &self.entries;
        match (a.valid(), b.valid()) {
            (true, true) => Some(if a.ota_seq >= b.ota_seq { 0 } else { 1 }),
            (true, false) => Some(0),
            (false, true) => Some(1),
            (false, false) => None,
        }
    }

    /// Whether both entries are invalid, which makes the bootloader fall
    /// back to the factory app.
    #[must_use]
    pub fn both_invalid(&self) -> bool {
        self.entries.iter().all(OtaEntry::invalid)
    }

    /// The OTA slot that boots with `ota_count` OTA app partitions:
    /// `(seq - 1) % ota_count` of the active entry.
    #[must_use]
    pub fn slot(&self, ota_count: u32) -> Option<u32> {
        if ota_count == 0 {
            return None;
        }
        self.active()
            .map(|i| self.entries[i].ota_seq.wrapping_sub(1) % ota_count)
    }
}
