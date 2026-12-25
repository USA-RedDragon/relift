//! CAS tape images, as the A8CAS project describes them: chunks of a
//! 4-letter type, a 16-bit length, a 16-bit aux field and the data, all
//! little endian, starting with a `FUJI` chunk. Standard SIO records live in
//! `data` chunks (aux: the gap before the record, in ms) at the rate of the
//! last `baud` chunk; `fsk ` holds raw FSK signal lengths and the `pwm*`
//! chunks hold turbo (PWM) signals.

use crate::atr::BootHeader;
use crate::error::{Error, Result, le16};

/// The chunk header length.
pub const CHUNK_HEADER: usize = 8;
/// The baud rate before any `baud` chunk.
pub const DEFAULT_BAUD: u16 = 600;
/// A standard record's length: 2 sync bytes, control, 128 data, checksum.
pub const RECORD_LEN: usize = 132;
/// The data bytes of a record.
pub const RECORD_DATA: usize = 128;

/// The chunk types.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ChunkKind {
    /// `FUJI`: the tape description.
    Fuji,
    /// `baud`: the rate of the next data chunks.
    Baud,
    /// `data`: a standard SIO record.
    Data,
    /// `fsk `: raw FSK signal lengths.
    Fsk,
    /// `pwms`: turbo settings.
    Pwms,
    /// `pwmc`: a turbo signal sequence.
    Pwmc,
    /// `pwmd`: a turbo data block.
    Pwmd,
    /// `pwml`: raw turbo states.
    Pwml,
    /// Any other type.
    Other,
}

impl ChunkKind {
    /// The kind of a 4-byte type.
    #[must_use]
    pub fn of(tag: [u8; 4]) -> ChunkKind {
        match &tag {
            b"FUJI" => ChunkKind::Fuji,
            b"baud" => ChunkKind::Baud,
            b"data" => ChunkKind::Data,
            b"fsk " => ChunkKind::Fsk,
            b"pwms" => ChunkKind::Pwms,
            b"pwmc" => ChunkKind::Pwmc,
            b"pwmd" => ChunkKind::Pwmd,
            b"pwml" => ChunkKind::Pwml,
            _ => ChunkKind::Other,
        }
    }
}

/// One chunk.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Chunk {
    /// The 4-byte type.
    pub tag: [u8; 4],
    /// The aux field.
    pub aux: u16,
    /// The data.
    pub data: Vec<u8>,
    /// The file offset of the header.
    pub offset: usize,
}

impl Chunk {
    /// The chunk's kind.
    #[must_use]
    pub fn kind(&self) -> ChunkKind {
        ChunkKind::of(self.tag)
    }

    /// The type as text.
    #[must_use]
    pub fn tag_text(&self) -> String {
        String::from_utf8_lossy(&self.tag).into_owned()
    }

    /// The 16-bit values of an `fsk ` or `pwml` chunk.
    #[must_use]
    pub fn words(&self) -> Vec<u16> {
        self.data
            .as_chunks::<2>()
            .0
            .iter()
            .map(|w| u16::from_le_bytes(*w))
            .collect()
    }

    /// The signals of a `pwmc` chunk: (pulse length, pulses).
    #[must_use]
    pub fn signals(&self) -> Vec<(u8, u16)> {
        self.data
            .as_chunks::<3>()
            .0
            .iter()
            .map(|s| (s[0], u16::from_le_bytes([s[1], s[2]])))
            .collect()
    }

    /// The settings of a `pwms` chunk.
    #[must_use]
    pub fn pwm_settings(&self) -> Option<PwmSettings> {
        (self.kind() == ChunkKind::Pwms && self.data.len() >= 2).then(|| PwmSettings {
            pulse_type: (self.aux & 3) as u8,
            msb_first: self.aux & 4 != 0,
            sample_rate: le16(&self.data, 0),
        })
    }

    /// The pulse lengths of a `pwmd` chunk: (logical 0, logical 1).
    #[must_use]
    pub fn pwm_pulses(&self) -> (u8, u8) {
        (self.aux as u8, (self.aux >> 8) as u8)
    }
}

/// The turbo settings of a `pwms` chunk.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PwmSettings {
    /// Bits 0-1: `1` falling then rising edge, `2` rising then falling.
    pub pulse_type: u8,
    /// Bit 2: the data bit order.
    pub msb_first: bool,
    /// The base rate of pulse lengths, in Hz.
    pub sample_rate: u16,
}

/// The control byte of a standard record.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Control {
    /// `$FC`: 128 data bytes.
    Full,
    /// `$FA`: a partial record; the last data byte is the count.
    Partial,
    /// `$FE`: end of file.
    End,
    /// Another value.
    Other(u8),
}

impl Control {
    /// The control of a byte.
    #[must_use]
    pub fn of(b: u8) -> Control {
        match b {
            0xFC => Control::Full,
            0xFA => Control::Partial,
            0xFE => Control::End,
            x => Control::Other(x),
        }
    }

    /// The byte.
    #[must_use]
    pub fn byte(self) -> u8 {
        match self {
            Control::Full => 0xFC,
            Control::Partial => 0xFA,
            Control::End => 0xFE,
            Control::Other(x) => x,
        }
    }
}

/// The SIO checksum: the bytes summed with end-around carry.
#[must_use]
pub fn sio_checksum(bytes: &[u8]) -> u8 {
    let mut s: u16 = 0;
    for b in bytes {
        s += u16::from(*b);
        if s > 0xFF {
            s = (s & 0xFF) + 1;
        }
    }
    s as u8
}

/// A standard tape record decoded from a `data` chunk.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Record {
    /// The index of its chunk.
    pub chunk: usize,
    /// The baud rate.
    pub baud: u16,
    /// The gap before it, in ms.
    pub gap_ms: u16,
    /// The control byte.
    pub control: Control,
    /// The data bytes the record carries: 128, the count of a partial
    /// record, or none at the end of file.
    pub data: Vec<u8>,
    /// Whether the checksum matches.
    pub checksum_ok: bool,
}

/// The boot file of a tape: its first record's boot header and the bytes
/// of all its records up to the end of file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct BootFile {
    /// The boot header from the first 6 bytes.
    pub header: BootHeader,
    /// The bytes loaded at `header.load`.
    pub data: Vec<u8>,
    /// The records read.
    pub records: usize,
}

/// A parsed tape image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Cas {
    /// The chunks in file order.
    pub chunks: Vec<Chunk>,
}

impl Cas {
    /// Read a tape image.
    ///
    /// # Errors
    ///
    /// The file does not start with a `FUJI` chunk or a chunk runs past
    /// the end.
    pub fn parse(b: &[u8]) -> Result<Cas> {
        Error::need("CAS", CHUNK_HEADER, b.len())?;
        if &b[..4] != b"FUJI" {
            return Err(Error::Signature("CAS"));
        }
        let mut chunks = Vec::new();
        let mut at = 0;
        while at < b.len() {
            Error::need("CAS", at + CHUNK_HEADER, b.len())?;
            let len = usize::from(le16(b, at + 4));
            Error::need("CAS", at + CHUNK_HEADER + len, b.len())?;
            let mut tag = [0u8; 4];
            tag.copy_from_slice(&b[at..at + 4]);
            chunks.push(Chunk {
                tag,
                aux: le16(b, at + 6),
                data: b[at + CHUNK_HEADER..at + CHUNK_HEADER + len].to_vec(),
                offset: at,
            });
            at += CHUNK_HEADER + len;
        }
        Ok(Cas { chunks })
    }

    /// The description of the first `FUJI` chunk.
    #[must_use]
    pub fn description(&self) -> String {
        String::from_utf8_lossy(&self.chunks[0].data).into_owned()
    }

    /// The standard records of the `data` chunks, each at the rate of the
    /// last `baud` chunk before it. A chunk that is not a 132-byte record
    /// with two `$55` sync bytes is left out.
    #[must_use]
    pub fn records(&self) -> Vec<Record> {
        let mut baud = DEFAULT_BAUD;
        let mut out = Vec::new();
        for (i, c) in self.chunks.iter().enumerate() {
            match c.kind() {
                ChunkKind::Baud => baud = c.aux,
                ChunkKind::Data => {
                    let d = &c.data;
                    if d.len() != RECORD_LEN || d[0] != 0x55 || d[1] != 0x55 {
                        continue;
                    }
                    let control = Control::of(d[2]);
                    let body = &d[3..3 + RECORD_DATA];
                    let data = match control {
                        Control::Partial => {
                            body[..usize::from(body[127]).min(RECORD_DATA - 1)].to_vec()
                        }
                        Control::End => Vec::new(),
                        _ => body.to_vec(),
                    };
                    out.push(Record {
                        chunk: i,
                        baud,
                        gap_ms: c.aux,
                        control,
                        data,
                        checksum_ok: sio_checksum(&d[..RECORD_LEN - 1]) == d[RECORD_LEN - 1],
                    });
                }
                _ => {}
            }
        }
        out
    }

    /// The first file on the tape, read as a boot file.
    ///
    /// # Errors
    ///
    /// There is no record, a record's checksum is wrong, the first record
    /// is too short for a boot header, or the file ends before the record
    /// count the header gives.
    pub fn boot_file(&self) -> Result<BootFile> {
        let mut data = Vec::new();
        let mut records = 0;
        for r in self.records() {
            if !r.checksum_ok {
                let stored = self.chunks[r.chunk].data[RECORD_LEN - 1];
                let computed = sio_checksum(&self.chunks[r.chunk].data[..RECORD_LEN - 1]);
                return Err(Error::Checksum {
                    format: "CAS record",
                    stored: u32::from(stored),
                    computed: u32::from(computed),
                });
            }
            records += 1;
            if r.control == Control::End {
                break;
            }
            data.extend_from_slice(&r.data);
            if r.control == Control::Partial {
                break;
            }
        }
        let header = BootHeader::parse(&data)
            .ok_or_else(|| Error::malformed("CAS", "no record with a boot header"))?;
        let need = header.sector_count() as usize * RECORD_DATA;
        if data.len() < need {
            return Err(Error::Short {
                format: "CAS boot file",
                need,
                have: data.len(),
            });
        }
        data.truncate(need);
        Ok(BootFile {
            header,
            data,
            records,
        })
    }

    /// The file bytes.
    #[must_use]
    pub fn encode(&self) -> Vec<u8> {
        let mut out = Vec::new();
        for c in &self.chunks {
            out.extend_from_slice(&c.tag);
            out.extend_from_slice(&(c.data.len() as u16).to_le_bytes());
            out.extend_from_slice(&c.aux.to_le_bytes());
            out.extend_from_slice(&c.data);
        }
        out
    }
}

/// A standard 132-byte record with the right checksum.
#[must_use]
pub fn record(control: Control, data: &[u8]) -> Vec<u8> {
    let mut r = vec![0x55, 0x55, control.byte()];
    let mut body = [0u8; RECORD_DATA];
    let n = data.len().min(RECORD_DATA);
    body[..n].copy_from_slice(&data[..n]);
    if control == Control::Partial {
        body[127] = n as u8;
    }
    r.extend_from_slice(&body);
    r.push(sio_checksum(&r));
    r
}
