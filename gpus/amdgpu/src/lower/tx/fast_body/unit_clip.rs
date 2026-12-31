//! Opt-in, single-plane authored triangle. Not a PM4 or pixel pin.
use super::{Conditional, Contract, Controls, Pixel, SlotKey, emit_unit_keyed};
use crate::lower::fast_graph::OrdinaryGraph;

/// Use the enabled feature, not just physical-device support.
#[derive(Clone, Copy, Debug)]
pub struct Device {
    pub shader_clip_distance: bool,
    pub max_clip_distances: u32,
    pub max_combined_clip_and_cull_distances: u32,
    pub max_vertex_output_components: u32,
}

/// The authored profile assumes POS1.x is clip distance zero without a
/// miscellaneous vector. This is not a measured console mapping.
pub struct UnitClip<'a>(Contract<'a>);

impl<'a> UnitClip<'a> {
    /// Narrow the shared export grammar before its full contract checks.
    /// Name mismatches independently, including otherwise legal four-plane output.
    pub fn check(graph: OrdinaryGraph<'a>, controls: Controls) -> Result<Self, String> {
        if !controls.single_phase() {
            return Err("FAST unit clip domain".into());
        }
        let [_, format, out, _] = controls.geometry();
        if format != 0x44 {
            return Err("FAST unit clip format".into());
        }
        if out & 0xff00 != 0 {
            return Err("FAST unit clip cull".into());
        }
        let enabled = out & 0xff;
        if enabled == 0 || out & 0x00400000 == 0 {
            return Err("FAST unit clip disabled".into());
        }
        if enabled.count_ones() != 1 {
            return Err("FAST unit clip multiple".into());
        }
        if enabled != 1 {
            return Err("FAST unit clip slot".into());
        }
        if out != 0x00400001 {
            return Err("FAST unit clip control".into());
        }
        let mut exports = graph
            .graph()
            .nodes
            .iter()
            .filter(|node| node.inst.name() == "EXP");
        let pos1 = exports.nth(2).ok_or("FAST unit clip missing")?.inst.raw[0];
        if (pos1 >> 4) & 63 != 13 {
            return Err("FAST unit clip target".into());
        }
        if pos1 & 15 != 1 {
            return Err("FAST unit clip mask".into());
        }
        if exports.next().is_some() {
            return Err("FAST unit clip extra export".into());
        }
        let contract = Contract::check(graph, controls)?;
        if contract.graph().cyclic() || contract.requires_image_views() {
            return Err("FAST unit clip profile".into());
        }
        Ok(Self(contract))
    }

    /// Seal both widths with the same placement and same-draw no-input PS.
    /// Only the one-worker variant is for dispatch, after independent launch,
    /// entry, allocation, link and resource checks. Never dispatch a peer.
    pub fn emit(
        &self,
        waves: u32,
        users: &[u8],
        pixel: Pixel<'_>,
        device: Device,
    ) -> Result<Conditional<'_>, String> {
        if !device.shader_clip_distance {
            return Err("FAST unit shaderClipDistance".into());
        }
        if device.max_clip_distances == 0 {
            return Err("FAST unit maxClipDistances".into());
        }
        if device.max_combined_clip_and_cull_distances == 0 {
            return Err("FAST unit maxCombinedClipAndCullDistances".into());
        }
        let slots = SlotKey {
            declared: [3, 1],
            reserved: [3, 1],
        };
        let module = emit_unit_keyed(&self.0, waves, users, false, Some(pixel), None, slots)?;
        module.reader_for_device(device.max_vertex_output_components, 0)?;
        Ok(module)
    }
}
