//! One detached authored point. No guest reads, live selection or publication.

use super::{Conditional, Controls};

/// Copy already authorized, stable fixture slices. The serialized entry owns
/// all wave starts and user values. The single buffer window is the entire
/// permitted read set. This cannot establish coherence of a live producer.
pub struct Authored {
    original: Vec<u32>,
    controls: Controls,
    entry: Vec<u32>,
    window: Vec<u32>,
}

/// The only borrows are from the immutable compiler pin. The private owner
/// supplies cleared scratch, publication storage and a fixed no-input PS.
/// All open obligations on the conditional module remain in force.
pub struct Detached<'a> {
    pub compute: &'a [u32],
    pub reader: &'a [u32],
    pub entry: Vec<u32>,
    pub window: Vec<u32>,
}

impl Authored {
    pub fn copy(
        original: &[u32],
        controls: Controls,
        entry: &[u32],
        window: &[u32],
    ) -> Result<Self, &'static str> {
        if !(1..=65536).contains(&original.len())
            || !(48..=48 + 2 * (32 + 66 * 256)).contains(&entry.len())
            || window.len() > 16
            || !window.len().is_power_of_two()
        {
            return Err("FAST snapshot extent");
        }
        Ok(Self {
            original: original.to_vec(),
            controls,
            entry: entry.to_vec(),
            window: window.to_vec(),
        })
    }

    /// Match one independently pinned compact POS0 variant, not a survey row.
    /// The trusted fixture specifies the worker count, placement and start
    /// values. Checking their representation does not derive them from PM4.
    pub fn select<'a>(self, pin: &'a Conditional<'_>) -> Result<Detached<'a>, &'static str> {
        if self.original != pin.original {
            return Err("FAST snapshot original");
        }
        if self.controls != pin.controls {
            return Err("FAST snapshot controls");
        }
        if !(1..=2).contains(&pin.waves)
            || pin.entry_layout.version != 1
            || pin.users.len() > super::COMPACT_SLOTS
            || pin.users != pin.entry_users
            || !pin.unsupplied_users.is_empty()
            || pin.rows.len() > 256
            || pin.images != 0
            || pin.ranges.is_some()
            || pin.math_bank
            || pin.link_key.is_some()
            || pin.link_extension.is_some()
            || pin.publication_words != 901
        {
            return Err("FAST snapshot profile");
        }
        let e = &self.entry;
        let base = u64::from(e[34]) | (u64::from(e[35]) << 32);
        let bytes = self.window.len() as u32 * 4;
        if base & 3 != 0 || base > (1 << 48) - u64::from(bytes) || e[36..38] != [bytes, 7] {
            return Err("FAST snapshot window");
        }
        let n = pin.users.len() as u32;
        let rows = pin.rows.len() as u32;
        let stride = 32 + 66 * rows;
        let words = 48 + pin.waves * stride;
        if e.len() != words as usize
            || pin.entry_layout.words != words
            || e[42..48] != [1, words, pin.waves, n, 0xc0, rows]
        {
            return Err("FAST snapshot entry");
        }
        let mask = (1 << n) - 1;
        for (index, wave) in e[48..].chunks_exact(stride as usize).enumerate() {
            if wave[0] != 127
                || wave[1] != index as u32
                || (wave[2] >> 24) & 15 != wave[1]
                || wave[5] > 1
                || wave[8..10] != [mask, mask]
                || pin
                    .users
                    .iter()
                    .enumerate()
                    .any(|(i, &r)| wave[10 + i] != u32::from(r))
            {
                return Err("FAST snapshot start");
            }
            for ((_, lanes), row) in pin.rows.iter().zip(wave[32..].as_chunks::<66>().0) {
                if u64::from(row[0]) | (u64::from(row[1]) << 32) != *lanes {
                    return Err("FAST snapshot lanes");
                }
            }
        }
        Ok(Detached {
            compute: &pin.compute,
            reader: &pin.reader,
            entry: self.entry,
            window: self.window,
        })
    }
}
