use super::{BTreeMap, Catalog, Variant};
use relift_gpu_amdgpu::cfg::Graph;

impl Catalog {
    pub(super) fn key_partition(
        &mut self,
        sh: &BTreeMap<u32, u32>,
        ctx: &BTreeMap<u32, u32>,
        graph: &Graph,
        users: u32,
        code: Vec<u32>,
        pc: u64,
    ) -> Result<(), String> {
        let mode = sh.get(&0x8a).ok_or("NGG missing RSRC1")? & 0x8ff000;
        if mode != 0xc0000 || sh.get(&0x8b).is_none_or(|v| v & 0xf7fc_ffc0 != 0) {
            return Err("NGG partition requires ordinary FP32 flush and no shared state".into());
        }
        if sh.get(&0xc8) != Some(&0)
            || sh.get(&0xc9) != Some(&0)
            || ctx.get(&0x207) != Some(&0)
            || ctx.get(&0x1b1) != Some(&0)
            || ctx.get(&0x1c3) != Some(&4)
            || ctx.get(&0x2d3) != Some(&1)
        {
            return Err("NGG partition requires unit passthrough POS0 and PARAM0".into());
        }
        let (spv, recipe) = relift_gpu_amdgpu::lower::lower_ngg_partition(graph, users)
            .map_err(|e| format!("NGG partition {e}"))?;
        let wide = graph
            .nodes
            .iter()
            .any(|n| n.inst.name() == "EXP" && n.inst.raw[0] == 0xf800020f);
        self.ngg_channels
            .entry(code.clone())
            .or_insert([if wide { 15 } else { 3 }, 0, 0, 0]);
        let key = Variant {
            stage: 2,
            code,
            users,
            mode,
            inputs: 0,
            colour: 0,
            depth_format: 0,
            wave: 64,
            requirements: if wide { 11 } else { 3 },
            raw_quads: 0,
            raw: Some(recipe),
            indirect: None,
            multiplier: None,
            tables: None,
        };
        self.record(key, pc, spv, None);
        Ok(())
    }
}
