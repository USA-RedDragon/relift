//! Home menu banner asset metadata. Models and audio are not rendered.

use std::ops::Range;

use crate::bytes::{array_at, slice, u8_at, u32_at};
use crate::error::{Error, Result};
use crate::shared_font::lz_decompress_limited;

const GRAPHICS_LIMIT: usize = 0x80000;
const HEADER_LEN: u64 = 0x88;

/// A named object in a CGFX DATA dictionary.
#[derive(Debug, PartialEq, Eq)]
pub struct Resource {
    /// Resource class as the dictionary's slot in DATA.
    pub class: usize,
    /// Name bytes, excluding the terminator.
    pub name: Vec<u8>,
    /// Object location in the decompressed CGFX file.
    pub object: u64,
}

/// A decompressed graphics container's resource index and image bounds.
#[derive(Debug, PartialEq, Eq)]
pub struct Graphics {
    /// CGFX revision.
    pub revision: u32,
    /// Named graphics objects.
    pub resources: Vec<Resource>,
    /// IMAG payload extents in the decompressed file.
    pub images: Vec<Range<u64>>,
}

/// Sample encoding of a CWAV audio asset.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Encoding {
    /// Signed 8-bit PCM.
    Pcm8,
    /// Signed 16-bit PCM.
    Pcm16,
    /// DSP differential samples.
    DspAdpcm,
    /// IMA differential samples.
    ImaAdpcm,
}

/// A banner sound's stream parameters and channel data spans.
#[derive(Debug, PartialEq, Eq)]
pub struct Sound {
    /// Storage encoding shared by the channels.
    pub encoding: Encoding,
    /// Sample rate in frames per second.
    pub rate: u32,
    /// Loop start, when looping is enabled.
    pub loop_start: Option<u32>,
    /// Number of sample frames.
    pub frames: u32,
    /// Encoded sample bytes for each channel, relative to CWAV start.
    pub samples: Vec<Range<u64>>,
}

/// The graphics variants and optional sound in a CBMD banner.
#[derive(Debug)]
pub struct Banner {
    /// Common graphics, followed by the 13 locale slots in on-disk order.
    pub graphics: [Option<Graphics>; 14],
    /// Embedded sound, when present.
    pub sound: Option<Sound>,
}

impl Banner {
    /// Selects the requested locale's graphics, falling back to common graphics.
    pub fn graphics_for(&self, locale: usize) -> Option<&Graphics> {
        locale
            .checked_add(1)
            .and_then(|i| self.graphics.get(i))
            .and_then(Option::as_ref)
            .or(self.graphics[0].as_ref())
    }

    /// Reads CBMD, every declared LZ11 graphics variant, and the optional CWAV.
    ///
    /// # Errors
    /// An asset range, compressed stream, dictionary, or wave record is invalid.
    pub fn parse(bytes: &[u8]) -> Result<Self> {
        slice(bytes, "CBMD header", 0, HEADER_LEN)?;
        if !bytes.starts_with(b"CBMD") {
            return Err(Error::BadMagic("CBMD"));
        }
        let mut offsets = [0; 14];
        for (i, offset) in offsets.iter_mut().enumerate() {
            *offset = u64::from(u32_at(bytes, "CBMD graphics offset", 8 + 4 * i as u64)?);
        }
        let sound = u64::from(u32_at(bytes, "CBMD sound offset", 0x84)?);
        let end = bytes.len() as u64;
        for at in offsets.into_iter().chain([sound]).filter(|&at| at != 0) {
            if !(HEADER_LEN..end).contains(&at) {
                return Err(Error::Malformed("a banner asset lies outside the banner"));
            }
        }
        if sound != 0 && offsets.contains(&sound) {
            return Err(Error::Malformed("banner sound overlaps graphics"));
        }
        let bounded_asset = |at| {
            let next = offsets
                .into_iter()
                .chain([sound])
                .filter(|&next| next > at)
                .min()
                .unwrap_or(end);
            slice(bytes, "CBMD asset", at, next - at)
        };
        let mut graphics = std::array::from_fn(|_| None);
        for (at, slot) in offsets.into_iter().zip(&mut graphics) {
            if at == 0 {
                continue;
            }
            let compressed = bounded_asset(at)?;
            if compressed.first() != Some(&0x11) {
                return Err(Error::Lz("a banner graphics entry must use LZ11"));
            }
            *slot = Some(Graphics::parse(&lz_decompress_limited(
                compressed,
                GRAPHICS_LIMIT,
            )?)?);
        }
        let sound = if sound == 0 {
            None
        } else {
            Some(Sound::parse(bounded_asset(sound)?)?)
        };
        Ok(Self { graphics, sound })
    }
}

#[derive(Clone, Copy)]
struct File<'a> {
    bytes: &'a [u8],
    big: bool,
}

impl<'a> File<'a> {
    fn open(bytes: &'a [u8], magic: &'static str) -> Result<Self> {
        if slice(bytes, magic, 0, 4)? != magic.as_bytes() {
            return Err(Error::BadMagic(magic));
        }
        let big = match array_at::<2>(bytes, magic, 4)? {
            [0xFE, 0xFF] => true,
            [0xFF, 0xFE] => false,
            _ => return Err(Error::Malformed("an asset has an unknown byte order")),
        };
        let mut file = Self { bytes, big };
        file.bytes = slice(bytes, magic, 0, file.u32(12)?)?;
        Ok(file)
    }

    fn u16(self, at: u64) -> Result<u16> {
        let a = array_at::<2>(self.bytes, "asset field", at)?;
        Ok(if self.big {
            u16::from_be_bytes(a)
        } else {
            u16::from_le_bytes(a)
        })
    }

    fn u32(self, at: u64) -> Result<u64> {
        let a = array_at::<4>(self.bytes, "asset field", at)?;
        Ok(u64::from(if self.big {
            u32::from_be_bytes(a)
        } else {
            u32::from_le_bytes(a)
        }))
    }

    fn relative(self, at: u64) -> Result<u64> {
        let displacement = i64::from(self.u32(at)? as u32 as i32);
        at.checked_add_signed(displacement)
            .ok_or(Error::Malformed("an asset reference overflows"))
    }

    fn block(self, at: u64) -> Result<Range<u64>> {
        let len = self.u32(at + 4)?;
        if len < 8 {
            return Err(Error::Malformed(
                "an asset block is smaller than its header",
            ));
        }
        slice(self.bytes, "asset block", at, len)?;
        Ok(at..at + len)
    }

    fn tag(self, at: u64, tag: &'static str) -> Result<()> {
        if slice(self.bytes, tag, at, 4)? != tag.as_bytes() {
            return Err(Error::BadMagic(tag));
        }
        Ok(())
    }
}

fn extent(parent: &Range<u64>, at: u64, len: u64) -> Result<Range<u64>> {
    let end = at.checked_add(len).filter(|end| *end <= parent.end);
    match end {
        Some(end) if at >= parent.start => Ok(at..end),
        _ => Err(Error::Malformed("an asset reference leaves its block")),
    }
}

impl Graphics {
    fn parse(bytes: &[u8]) -> Result<Self> {
        let f = File::open(bytes, "CGFX")?;
        let mut at = u64::from(f.u16(6)?);
        if at < 0x14 {
            return Err(Error::Malformed("a CGFX header is too short"));
        }
        let mut resources = Vec::new();
        let mut images = Vec::new();
        let mut data_seen = false;
        for _ in 0..f.u32(16)? {
            let block = f.block(at)?;
            match array_at::<4>(f.bytes, "CGFX section", at)? {
                tag if tag == *b"DATA" && !data_seen => {
                    data_seen = true;
                    f.dictionaries(&block, &mut resources)?;
                }
                tag if tag == *b"IMAG" => images.push(at + 8..block.end),
                _ => return Err(Error::Malformed("an unexpected CGFX section")),
            }
            at = block.end;
        }
        if !data_seen {
            return Err(Error::Malformed("CGFX has no DATA block"));
        }
        Ok(Self {
            revision: f.u32(8)? as u32,
            resources,
            images,
        })
    }
}

impl File<'_> {
    fn dictionaries(self, data: &Range<u64>, resources: &mut Vec<Resource>) -> Result<()> {
        let table = data.start + 8;
        let mut end = data.end;
        let mut name_bytes = 0;
        for class in 0usize..16 {
            let entry = table + class as u64 * 8;
            if entry + 8 > end {
                break;
            }
            let count = self.u32(entry)?;
            let displacement = self.u32(entry + 4)?;
            if count == 0 && displacement == 0 {
                continue;
            }
            let at = self.relative(entry + 4)?;
            if at < entry + 8 || count == 0 || displacement == 0 {
                return Err(Error::Malformed("a CGFX dictionary reference is invalid"));
            }
            extent(data, at, 0x1C)?;
            end = end.min(at);
            self.tag(at, "DICT")?;
            let dict = self.block(at)?;
            extent(data, at, dict.end - at)?;
            if self.u32(at + 8)? != count {
                return Err(Error::Malformed("CGFX dictionary counts differ"));
            }
            let nodes = extent(&dict, at + 0x1C, count * 0x10)?;
            for i in 0..count {
                let node = nodes.start + i * 0x10;
                let name_at = self.relative(node + 8)?;
                let object = self.relative(node + 12)?;
                extent(data, name_at, 1)?;
                extent(data, object, 4)?;
                let tail = slice(
                    self.bytes,
                    "CGFX resource name",
                    name_at,
                    data.end - name_at,
                )?;
                let len = tail
                    .iter()
                    .position(|&b| b == 0)
                    .ok_or(Error::Malformed("a CGFX name is unterminated"))?;
                name_bytes += len;
                if name_bytes > GRAPHICS_LIMIT {
                    return Err(Error::Malformed(
                        "CGFX resource names exceed the graphics limit",
                    ));
                }
                resources.push(Resource {
                    class,
                    name: tail[..len].to_vec(),
                    object,
                });
            }
        }
        Ok(())
    }
}

impl Sound {
    fn parse(bytes: &[u8]) -> Result<Self> {
        let f = File::open(bytes, "CWAV")?;
        let header_len = u64::from(f.u16(6)?);
        if header_len < 0x2C || f.u16(16)? != 2 {
            return Err(Error::Malformed("an invalid CWAV header"));
        }
        slice(f.bytes, "CWAV header", 0, header_len)?;
        let info = f.wave_block(0x14, 0x7000, "INFO", header_len)?;
        let data = f.wave_block(0x20, 0x7001, "DATA", header_len)?;
        if info.start < data.end && data.start < info.end {
            return Err(Error::Malformed("CWAV blocks overlap"));
        }
        extent(&info, info.start, 0x20)?;
        let encoding = match u8_at(f.bytes, "CWAV encoding", info.start + 8)? {
            0 => Encoding::Pcm8,
            1 => Encoding::Pcm16,
            2 => Encoding::DspAdpcm,
            3 => Encoding::ImaAdpcm,
            _ => return Err(Error::Unsupported("a CWAV sample encoding")),
        };
        let rate = f.u32(info.start + 0xC)? as u32;
        let frames = f.u32(info.start + 0x14)? as u32;
        let start = f.u32(info.start + 0x10)? as u32;
        let loop_start = match u8_at(f.bytes, "CWAV looping", info.start + 9)? {
            0 => None,
            1 if start < frames => Some(start),
            _ => return Err(Error::Malformed("an invalid CWAV loop")),
        };
        let channels = info.start + 0x1C;
        let count = f.u32(channels)?;
        if rate == 0 || u64::from(frames) > 3 * u64::from(rate) || count != 2 {
            return Err(Error::Malformed(
                "banner sound must be stereo and at most three seconds",
            ));
        }
        let refs = extent(&info, channels + 4, 8 * count)?;
        let sample_data = data.start + 8..data.end;
        let frames64 = u64::from(frames);
        let sample_len = match encoding {
            Encoding::Pcm8 => frames64,
            Encoding::Pcm16 => frames64 * 2,
            Encoding::DspAdpcm => {
                frames64 / 14 * 8
                    + if frames64.is_multiple_of(14) {
                        0
                    } else {
                        1 + (frames64 % 14).div_ceil(2)
                    }
            }
            Encoding::ImaAdpcm => frames64.div_ceil(2),
        };
        let mut samples = Vec::new();
        for i in 0..count {
            let ptr = refs.start + 8 * i;
            let channel = channels + f.reference(ptr, 0x7100)?;
            extent(&info, channel, 0x14)?;
            let at = sample_data.start + f.reference(channel, 0x1F00)?;
            samples.push(extent(&sample_data, at, sample_len)?);
            let adpcm = match encoding {
                Encoding::DspAdpcm => Some((0x0300, 0x2E)),
                Encoding::ImaAdpcm => Some((0x0301, 8)),
                Encoding::Pcm8 | Encoding::Pcm16 => None,
            };
            if let Some((kind, size)) = adpcm {
                let at = channel + f.reference(channel + 8, kind)?;
                extent(&info, at, size)?;
            }
        }
        Ok(Self {
            encoding,
            rate,
            loop_start,
            frames,
            samples,
        })
    }
}

impl File<'_> {
    fn reference(self, at: u64, kind: u16) -> Result<u64> {
        let offset = self.u32(at + 4)?;
        if self.u16(at)? != kind || offset == u64::from(u32::MAX) {
            return Err(Error::Malformed("an invalid CWAV reference"));
        }
        Ok(offset)
    }

    fn wave_block(
        self,
        at: u64,
        kind: u16,
        tag: &'static str,
        header_len: u64,
    ) -> Result<Range<u64>> {
        let start = self.reference(at, kind)?;
        let size = self.u32(at + 8)?;
        if start < header_len {
            return Err(Error::Malformed("a CWAV block overlaps its header"));
        }
        self.tag(start, tag)?;
        let block = self.block(start)?;
        if block.end - block.start != size {
            return Err(Error::Malformed("CWAV block sizes differ"));
        }
        Ok(block)
    }
}
