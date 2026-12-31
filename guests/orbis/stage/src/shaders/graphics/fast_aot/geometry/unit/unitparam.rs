//! One authored flat PARAM0. Never select this from a geometry header alone.

use super::super::super::PixelBinding;
use super::{Contract, Pixel, SlotKey, UnitPin, UnitRecord};
use relift_gpu_amdgpu::{Decode, Isa};

/// The actual ordinary PS and the geometry emitted for that PS. This is not
/// a launch witness. Effective controls must come from the same authored draw.
pub struct FlatPin {
    geometry: UnitPin,
    pixel: PixelBinding,
}

/// Ordinary move-only rows carry flags, not the exact channel mask. Read
/// ATTRCHAN at every P0 use in the pinned executable, never in its suffix.
fn reads(pixel: &PixelBinding) -> Result<u32, &'static str> {
    let code = Isa::Ps5
        .decode_all(pixel.reachable())
        .map_err(|_| "FAST unit PS decode")?;
    let mut mask = 0;
    for i in &code {
        if i.name().starts_with("V_INTERP_") {
            if i.name() != "V_INTERP_MOV_F32" || i.field("VSRC") != Some(2) {
                return Err("FAST unit smooth input");
            }
            if i.field("ATTR") != Some(0) {
                return Err("FAST unit input slot");
            }
            mask |= 1 << i.field("ATTRCHAN").ok_or("FAST unit channel")?;
        }
    }
    if mask == 0 {
        return Err("FAST unit missing input");
    }
    let k = pixel.key();
    let h = pixel.header();
    if h.len() != 48
        || h[6..10] != [72, 0, 112, 0]
        || h[22..24] != [0x06010000, 4]
        || h[24..36] != [0x1c4, 0, 0x1c5, 9, 0x1b3, 2, 0x1b4, 2, 0x1b6, 1, 0x1b8, 0]
        || h[36..44] != [8, 0, 9, 0, 10, 0xc0000, 11, 0]
        || (k.users, k.mode, k.inputs, k.colour, k.depth_format, k.wave)
            != (0, 0xc0000, 2, 9, 0, 64)
        || k.requirements != 64 | if mask & 12 != 0 { 128 } else { 0 }
    {
        return Err("FAST unit PS profile");
    }
    Ok(mask)
}

fn input<'a>(
    pixel: &PixelBinding,
    controls: &'a [u32],
    provoking_last: bool,
) -> Result<Pixel<'a>, &'static str> {
    if provoking_last {
        return Err("FAST unit provoking vertex");
    }
    let &[control] = controls else {
        return Err("FAST unit input count");
    };
    if control & 0x320 != 0 {
        return Err("FAST unit default input");
    }
    if control & 31 != 0 {
        return Err("FAST unit input slot");
    }
    if control & 0x400 == 0 {
        return Err("FAST unit smooth input");
    }
    if control != 0x400 {
        return Err("FAST unit input control");
    }
    Ok(Pixel {
        channels: [reads(pixel)?, 0, 0, 0],
        flat: 1,
        controls,
        provoking_last,
    })
}

pub(super) fn link_key(contract: &Contract<'_>, ps: Pixel<'_>) -> Result<[u32; 9], &'static str> {
    let output = match contract.open().exports.as_slice() {
        [_, _] => return Err("FAST unit missing output"),
        [_, _, output] if output.target == 32 => output,
        _ => return Err("FAST unit output count"),
    };
    let mask = u32::from(output.mask);
    if mask == 0 {
        return Err("FAST unit missing output");
    }
    if mask != ps.channels[0] {
        return Err("FAST unit channel mask");
    }
    Ok([2, 0, 1, mask, 0, 1, 1, mask, 0])
}

impl FlatPin {
    /// One effective SPI_PS_INPUT_CNTL_0 and first provoking vertex in the
    /// original ordered triangle list. The ordinary POS0-only pin stays closed.
    pub fn compile(
        header: &[u8],
        code: &[u8],
        users: &[u8],
        slots: SlotKey,
        pixel: PixelBinding,
        controls: &[u32],
        provoking_last: bool,
    ) -> Result<Self, String> {
        let ps = input(&pixel, controls, provoking_last)?;
        let geometry = UnitPin::emit(header, code, users, slots, Some(ps))?;
        Ok(Self { geometry, pixel })
    }

    pub fn record(&self) -> &UnitRecord {
        self.geometry.record()
    }

    pub fn pixel(&self) -> &PixelBinding {
        &self.pixel
    }

    /// Match the sealed producer and exact ordinary consumer, not just the
    /// same number of channels. Compare both variants before selecting one.
    pub fn verify(
        &self,
        records: &[UnitRecord],
        pixel: &PixelBinding,
        controls: &[u32],
        provoking_last: bool,
    ) -> Result<(), &'static str> {
        self.geometry.verify(records)?;
        let ps = input(pixel, controls, provoking_last)?;
        let g = &self.record().geometry;
        let Some([2, 0, 1, writes, 0, 1, 1, reads, 0]) = g.link_key else {
            return Err("FAST unit output link");
        };
        if writes != ps.channels[0] || reads != writes {
            return Err("FAST unit channel mask");
        }
        if pixel.header() != self.pixel.header()
            || pixel.payload() != self.pixel.payload()
            || pixel.reachable() != self.pixel.reachable()
            || pixel.key() != self.pixel.key()
            || pixel.fragment() != self.pixel.fragment()
        {
            return Err("FAST unit pixel identity");
        }
        Ok(())
    }
}
