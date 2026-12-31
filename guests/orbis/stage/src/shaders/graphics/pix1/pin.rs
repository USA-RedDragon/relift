//! Compile only from an independently supplied launch, never from a row.
use super::{Catalog, Emitter, Key, Module, Options, Request, Requirements};
use relift_gpu_amdgpu::lower::{PixelAot, PixelLimits, lower_pixel_aot};

#[cfg(test)]
mod tests;

struct Joined;

impl Emitter for Joined {
    fn emit(&self, key: &Key, options: &Options) -> Result<Module, String> {
        let c = key.controls;
        if c.declared != 0 || !key.link.is_empty() {
            return Err("PIX1 pin parameters".into());
        }
        if !matches!(c.inputs, 2 | 0x402) {
            return Err("PIX1 pin start".into());
        }
        if c.colour != 4 || c.shader_mask != 15 {
            return Err("PIX1 pin output".into());
        }
        if key.math_bank {
            return Err("PIX1 pin math bank".into());
        }
        if key.limits.ranges != 0 || key.limits.slots != 0 {
            return Err("PIX1 pin memory".into());
        }
        let limits = PixelLimits {
            ranges: key.limits.ranges,
            slots: key.limits.slots,
            fuel: key.limits.fuel,
        };
        let pixel = lower_pixel_aot(&key.original, options, c.declared, limits)
            .map_err(|_| "PIX1 pin compiler")?;
        project(key, limits, pixel)
    }
}

fn project(key: &Key, limits: PixelLimits, pixel: PixelAot) -> Result<Module, String> {
    let c = key.controls;
    if pixel.flat != 0 {
        return Err("PIX1 pin flat".into());
    }
    if pixel.packed != 0 {
        return Err("PIX1 pin packed".into());
    }
    if pixel.declared != c.declared || pixel.channels != [0; 4] || pixel.barycentric {
        return Err("PIX1 pin parameters".into());
    }
    if pixel.ps_input_addr != c.inputs {
        return Err("PIX1 pin start".into());
    }
    if pixel.user_mask != key.user_mask {
        return Err("PIX1 pin users".into());
    }
    if pixel.limits != limits {
        return Err("PIX1 pin limits".into());
    }
    if pixel.color_format != c.colour || pixel.shader_mask != c.shader_mask {
        return Err("PIX1 pin output".into());
    }
    if pixel.depth_format != 0 {
        return Err("PIX1 pin depth".into());
    }
    if pixel.math_bank != key.math_bank {
        return Err("PIX1 pin math bank".into());
    }
    if !pixel.slot_views.is_empty() {
        return Err("PIX1 pin typed views".into());
    }
    if !pixel.exact_slots.is_empty() {
        return Err("PIX1 pin exact slots".into());
    }
    if !pixel.sites.is_empty() || !pixel.uses.is_empty() {
        return Err("PIX1 pin memory".into());
    }
    Ok(Module {
        key: key.clone(),
        fragment: pixel.fragment,
        requirements: Requirements {
            shader_mask: pixel.shader_mask,
            channels: pixel.channels,
            barycentric: pixel.barycentric,
            sites: Vec::new(),
            uses: Vec::new(),
            hints: Vec::new(),
        },
    })
}

impl Catalog {
    /// Record a conditional, parameterless full packed MRT0 program only.
    /// This never selects a program or supplies a backing format or a grant.
    pub fn record_pin(
        &mut self,
        header: &[u8],
        code: &[u8],
        request: Request,
    ) -> Result<(), String> {
        self.record(header, code, request, &Joined)
    }
}

/// Borrow a fresh compiler pin, independent of any candidate catalog. The
/// caller must supply trusted original inputs, not reconstruct them from a row.
/// All enabled slots and declared users remain keyed even if never consumed.
pub fn with_pin<T>(
    header: &[u8],
    code: &[u8],
    request: Request,
    consume: impl FnOnce(&Module) -> T,
) -> Result<T, String> {
    let mut fresh = Catalog::default();
    fresh.record_pin(header, code, request)?;
    let (key, (fragment, requirements)) = fresh.rows.pop_first().ok_or("PIX1 missing pin")?;
    Ok(consume(&Module {
        key,
        fragment,
        requirements,
    }))
}

/// Compare the complete in-memory candidate with an independent compilation.
/// Equality is not evidence of read authorization, draw state or publication.
pub fn verify_pin(
    header: &[u8],
    code: &[u8],
    request: Request,
    candidate: &Module,
) -> Result<(), String> {
    with_pin(header, code, request, |pin| {
        if pin.key != candidate.key {
            return Err("PIX1 pin key".into());
        }
        if pin.requirements != candidate.requirements {
            return Err("PIX1 pin requirements".into());
        }
        if pin.fragment != candidate.fragment {
            return Err("PIX1 pin fragment".into());
        }
        Ok(())
    })?
}
