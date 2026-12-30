use super::{Plan, Source, scalar};

impl Plan {
    /// A computed descriptor has a unique binding key per instruction, never a
    /// frozen offset. Preserve the four reaching SSA versions through compaction.
    pub(super) fn sampler(&mut self, site: usize, regs: &[Source]) -> Result<u32, String> {
        let mut ids = [0; 4];
        for (id, word) in ids.iter_mut().zip(regs) {
            if word.pending || word.lane_mask || word.shift != 0 || word.id == 0 {
                return Err("pixel snapshot unavailable computed sampler".into());
            }
            *id = word.id;
            self.scalar.require(*id);
        }
        let key = u32::try_from(site)
            .ok()
            .filter(|&k| k < scalar::BASE - 1)
            .ok_or("pixel snapshot computed sampler site")?
            | scalar::BASE;
        self.computed.insert(key, ids);
        Ok(key)
    }
}
