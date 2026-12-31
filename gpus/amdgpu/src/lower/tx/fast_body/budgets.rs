use super::{Conditional, Contract, Pixel, emit_config};

/// Part of the module key, in [vertices, primitives] order. Match both
/// pairs, not their minimum. Physical storage and wave limits still apply.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SlotKey {
    pub declared: [u32; 2],
    pub reserved: [u32; 2],
}

impl Default for SlotKey {
    fn default() -> Self {
        Self {
            declared: [128; 2],
            reserved: [128; 2],
        }
    }
}

/// Emit one factor-one variant. Supply the same independently witnessed
/// key for both variants; neither the key nor emission admits a draw.
pub fn emit_unit_keyed<'a>(
    contract: &'a Contract<'_>,
    waves: u32,
    users: &[u8],
    math_bank: bool,
    pixel: Option<Pixel<'_>>,
    ranges: Option<u32>,
    slot_key: SlotKey,
) -> Result<Conditional<'a>, String> {
    if !contract.controls().single_phase() {
        return Err("FAST unit slot domain".into());
    }
    for pair in [slot_key.declared, slot_key.reserved] {
        if pair
            .iter()
            .any(|n| !(1..=contract.limits().slots).contains(n))
        {
            return Err("FAST unit slot limit".into());
        }
    }
    emit_config(
        contract,
        waves,
        users,
        math_bank,
        pixel,
        ranges,
        (super::super::fast_images::MAX, slot_key),
    )
}
