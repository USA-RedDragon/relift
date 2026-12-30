use super::{Plan, Source, State, scalar};

impl Plan {
    pub(super) fn image_initializer(&self, key: u32) -> String {
        let Some(ids) = self.image_ids.get(&key) else {
            return key.to_string();
        };
        let words = ids.map(|id| format!("{id}u")).join(", ");
        format!("UINT32_MAX, .image_ids = &(const uint32_t[8]){{ {words} }}")
    }

    /// A marked image carries all eight reaching scalar versions, even when
    /// only one word was moved. Never use this recipe to follow a pointer.
    pub(super) fn image(&mut self, site: usize, state: &State, base: u32) -> Result<u32, String> {
        if let Ok(id) = state.span(base, 8)
            && id >= 33
            && self.loads.iter().any(|l| {
                let src = l.frozen;
                src.site + 1 == state.0[base as usize].site
                    && base >= src.dst
                    && id - 33 == src.offset + base - src.dst
            })
        {
            return Ok(id);
        }
        let words = state
            .0
            .get(base as usize..base as usize + 8)
            .ok_or("pixel snapshot computed image span")?;
        let ids = self.descriptor::<8>(words, "image")?;
        let key = u32::try_from(site)
            .ok()
            .filter(|&k| k < scalar::BASE - 33)
            .ok_or("pixel snapshot computed image site")?
            | scalar::BASE;
        self.image_ids.insert(key, ids);
        Ok(key + 33)
    }

    fn descriptor<const N: usize>(
        &mut self,
        regs: &[Source],
        kind: &str,
    ) -> Result<[u32; N], String> {
        let mut ids = [0; N];
        for (id, word) in ids.iter_mut().zip(regs) {
            if word.pending || word.lane_mask || word.shift != 0 || word.id == 0 {
                return Err(format!("pixel snapshot unavailable computed {kind}"));
            }
            *id = word.id;
            self.scalar.require(*id);
        }
        Ok(ids)
    }

    pub(super) fn sampler(&mut self, site: usize, regs: &[Source]) -> Result<u32, String> {
        let ids = self.descriptor::<4>(regs, "sampler")?;
        let key = u32::try_from(site)
            .ok()
            .filter(|&k| k < scalar::BASE - 1)
            .ok_or("pixel snapshot computed sampler site")?
            | scalar::BASE;
        self.computed.insert(key, ids);
        Ok(key)
    }
}
