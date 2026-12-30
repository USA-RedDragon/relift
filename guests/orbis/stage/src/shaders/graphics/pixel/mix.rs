use super::{Inst, State, Value};

impl State {
    pub(super) fn mix(&mut self, i: &Inst) -> Result<(), String> {
        let sources = relift_gpu_amdgpu::lower::ps5_pixel_mix_sources(i)
            .ok_or("pixel V_FMA_MIX_F32 sources or modifiers")?;
        for (code, need) in sources {
            if let Some(reg) = code.checked_sub(256) {
                match self.values[reg as usize] {
                    Value::PartialHalf(have) if have & need == need => (),
                    Value::PartialHalf(_) => return Err("pixel V_FMA_MIX_F32 missing half".into()),
                    _ => {
                        self.require(reg)?;
                    }
                }
            }
        }
        let dst = (i.raw[0] & 255) as usize;
        if self.values[dst] == Value::Pending {
            return Err("pixel V_FMA_MIX_F32 pending overwrite".into());
        }
        self.values[dst] = Value::Ready;
        Ok(())
    }
}
