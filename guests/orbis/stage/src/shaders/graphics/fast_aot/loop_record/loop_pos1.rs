//! Detached post-exchange clip readers. No launch, pixel identity or device grant.

use super::super::{Graph, OrdinaryLaunch};
use super::{Key, LoopPin, LoopRecord, Pixel, Profile};

#[cfg(test)]
mod tests;

/// The checked stream is PRIM.DONE, POS0, POS1.DONE, then consecutive PARAMs.
/// Binding 2 holds one clip plane before PARAM0, even for a single distance.
#[derive(Clone, Copy, PartialEq, Eq)]
pub struct Layout {
    pub target: u32,
    pub mask: u32,
    pub done: bool,
    pub format: u32,
    pub output: u32,
    pub clip_word: u32,
    pub param_word: u32,
    pub params: u32,
}

/// The distance array has exactly `distances` floats. No cull distances.
#[derive(Clone, Copy, PartialEq, Eq)]
pub struct ClipRequirements {
    pub shader_clip_distance: bool,
    pub distances: u32,
    pub vertex_outputs: u32,
    pub fragment_inputs: u32,
}

/// Enabled logical feature and physical limits, not a claim about the console.
#[derive(Clone, Copy)]
pub struct Device {
    pub shader_clip_distance: bool,
    pub max_clip_distances: u32,
    pub max_combined_clip_and_cull_distances: u32,
    pub max_vertex_output_components: u32,
    pub max_fragment_input_components: u32,
}

#[derive(Clone, PartialEq, Eq)]
pub struct ClipRecord {
    pub body: LoopRecord,
    pub layout: Layout,
    pub required: ClipRequirements,
}

pub struct ClipPin {
    body: LoopPin,
    layout: Layout,
    required: ClipRequirements,
}

/// Refine errors only. Never use this partial decode to admit a program.
pub(super) fn refusal(key: &Key, original: String) -> String {
    let Ok(graph) = Graph::decode_fragment(OrdinaryLaunch, &key.original) else {
        return original;
    };
    let Some(site) = graph.nodes.iter().filter(|n| n.inst.name() == "EXP").nth(2) else {
        return original;
    };
    let word = site.inst.raw[0];
    let mask = word & 15;
    if word >> 4 & 63 != 13 {
        "FAST loop POS1 target".into()
    } else if !matches!(mask, 1 | 15) {
        "FAST loop POS1 mask".into()
    } else if word & (1 << 11) == 0 {
        "FAST loop POS1 DONE".into()
    } else if key.context.get(&0x207) != Some(&(0x400000 | mask)) {
        "FAST loop clip control".into()
    } else {
        original
    }
}

impl ClipPin {
    /// Reuse the full checked header, guard and retirement proof, then both
    /// workers and the canonical linked reader. The pixel is conditional only.
    pub fn compile(
        header: &[u8],
        code: &[u8],
        users: &[u8],
        math_bank: bool,
        pixel: Pixel<'_>,
        ranges: Option<u32>,
    ) -> Result<Self, String> {
        let body = LoopPin::compile_profile(
            header,
            code,
            users,
            math_bank,
            (Profile::Pos1, Some(pixel)),
            ranges,
        )?;
        let g = &body.record().geometry;
        let [abi, mask, params, _, _, inputs, ..] = g.link_key.ok_or("FAST loop POS1 link")?;
        if !matches!(mask, 1 | 15) {
            return Err("FAST loop POS1 mask".into());
        }
        if params == 0 {
            return Err("FAST loop POS1 requires PARAM".into());
        }
        let clip_word = match (abi, g.link_extension.is_some()) {
            (2, false) => 910,
            (3, true) => 914,
            _ => return Err("FAST loop POS1 ABI".into()),
        };
        let param_word = clip_word + 4 * 128;
        if g.publication_words != param_word + 4 * 128 * params {
            return Err("FAST loop POS1 layout".into());
        }
        let layout = Layout {
            target: 13,
            mask,
            done: true,
            format: g.context[&0x1c3],
            output: g.context[&0x207],
            clip_word,
            param_word,
            params,
        };
        let distances = mask.count_ones();
        let required = ClipRequirements {
            shader_clip_distance: true,
            distances,
            vertex_outputs: 4 + distances + 4 * inputs,
            fragment_inputs: 4 * inputs,
        };
        Ok(Self {
            body,
            layout,
            required,
        })
    }

    pub fn record(&self) -> ClipRecord {
        ClipRecord {
            body: self.body.record().clone(),
            layout: self.layout,
            required: self.required,
        }
    }

    pub fn verify(&self, rows: &[ClipRecord]) -> Result<(), &'static str> {
        let row = match rows {
            [] => return Err("FAST missing loop POS1 record"),
            [one] => one,
            _ => return Err("FAST ambiguous loop POS1 records"),
        };
        let a = self.layout;
        let b = row.layout;
        if a.mask != b.mask {
            return Err("FAST loop POS1 mask");
        }
        if a.target != b.target {
            return Err("FAST loop POS1 target");
        }
        if a.done != b.done {
            return Err("FAST loop POS1 DONE");
        }
        if a.output != b.output || row.body.geometry.context.get(&0x207) != Some(&a.output) {
            return Err("FAST loop clip control");
        }
        if a != b {
            return Err("FAST loop POS1 layout");
        }
        if self.required != row.required {
            return Err("FAST loop clip obligations");
        }
        self.body.verify(std::slice::from_ref(&row.body))
    }

    /// Only the pinned requirements can be used to check the device.
    pub fn check_device(&self, device: Device) -> Result<(), &'static str> {
        let r = self.required;
        if !device.shader_clip_distance {
            return Err("FAST loop shaderClipDistance");
        }
        if device.max_clip_distances < r.distances {
            return Err("FAST loop maxClipDistances");
        }
        if device.max_combined_clip_and_cull_distances < r.distances {
            return Err("FAST loop maxCombinedClipAndCullDistances");
        }
        if device.max_vertex_output_components < r.vertex_outputs {
            return Err("FAST loop maxVertexOutputComponents");
        }
        if device.max_fragment_input_components < r.fragment_inputs {
            return Err("FAST loop maxFragmentInputComponents");
        }
        Ok(())
    }
}
