//! Independent, bounded PS pins. No ordinary catalog key or emitted row changes.

use super::super::{Catalog, graphics_reachable, word};

#[cfg(test)]
mod tests;

/// Launch projection of the unique ordinary emission, not effective draw state.
#[derive(Clone, Copy, PartialEq, Eq)]
pub struct PixelKey {
    pub users: u32,
    pub mode: u32,
    pub inputs: u32,
    pub colour: u32,
    pub depth_format: u32,
    pub wave: u32,
    pub requirements: u32,
}

/// One pre-relocation AGC v24 original and its independently derived ordinary
/// executable. Lengths are exact word counts. Keep a separate pin per original,
/// even if the ordinary catalog coalesces their executable and module.
pub struct PixelBinding {
    header: Box<[u32]>,
    payload: Box<[u32]>,
    reachable: Box<[u32]>,
    key: PixelKey,
    fragment: Box<[u32]>,
}

fn words(data: &[u8]) -> Box<[u32]> {
    data.as_chunks::<4>()
        .0
        .iter()
        .copied()
        .map(u32::from_le_bytes)
        .collect()
}

impl PixelBinding {
    /// Compile one complete record in isolation. These are identity checks,
    /// not a resource plan, a live creation witness or permission to draw.
    pub fn compile(header: &[u8], data: &[u8]) -> Result<Self, String> {
        if !(96..=4096).contains(&header.len())
            || !header.len().is_multiple_of(4)
            || &header[..8] != b"1234\x18\0\0\0"
            || header[90] != 1
            || header[16..24] != [0; 8]
            || word(&header[64..]) as usize != header.len()
        {
            return Err("FAST PS header".into());
        }
        if !(16..=8192).contains(&data.len())
            || !data.len().is_multiple_of(4)
            || word(&header[68..]) as usize != data.len()
        {
            return Err("FAST PS extent".into());
        }
        let (reachable, _) = graphics_reachable(data)?;
        let mut rows = Catalog::default();
        rows.lower(&[(0, header)], 0, 0, &header[..96], data)?;
        if rows.conflict.is_some() || rows.entries.len() != 1 {
            return Err("FAST PS multiplicity".into());
        }
        let (row, (_, fragment)) = rows.entries.pop_first().ok_or("FAST PS missing")?;
        let payload = words(data);
        if row.stage != 1
            || reachable.len() < 4
            || row.code != reachable
            || payload.get(..reachable.len()) != Some(reachable.as_slice())
        {
            return Err("FAST PS code".into());
        }
        if !(6..=1_048_576).contains(&fragment.len()) {
            return Err("FAST PS module extent".into());
        }
        Ok(Self {
            header: words(header),
            payload,
            reachable: reachable.into_boxed_slice(),
            key: PixelKey {
                users: row.users,
                mode: row.mode,
                inputs: row.inputs,
                colour: row.colour,
                depth_format: row.depth_format,
                wave: row.wave,
                requirements: row.requirements,
            },
            fragment: fragment.into_boxed_slice(),
        })
    }

    pub fn header(&self) -> &[u32] {
        &self.header
    }

    pub fn payload(&self) -> &[u32] {
        &self.payload
    }

    pub fn reachable(&self) -> &[u32] {
        &self.reachable
    }

    pub fn key(&self) -> PixelKey {
        self.key
    }

    pub fn fragment(&self) -> &[u32] {
        &self.fragment
    }
}
