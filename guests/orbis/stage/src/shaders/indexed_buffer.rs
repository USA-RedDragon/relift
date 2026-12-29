use super::Inst;
use relift_gpu_amdgpu::{
    Isa,
    cfg::{
        Graph,
        compute::{Origins, Refusal, Word},
    },
};

#[derive(Default)]
pub(super) struct Binding {
    pub pair: u32,
    pub extent: u32,
    pub write: bool,
    pub scalar: bool,
}

pub(super) fn prove(program: &[Inst], users: u32) -> Result<Vec<Binding>, &'static str> {
    if !program
        .iter()
        .any(|i| i.field("SRSRC").is_some() && i.field("IDXEN") == Some(1))
    {
        return Ok(Vec::new());
    }
    let mut slots: [Binding; 16] = Default::default();
    let words: Vec<_> = program
        .iter()
        .flat_map(|i| &i.raw[..i.words()])
        .copied()
        .collect();
    let graph = Graph::decode(Isa::Ps5, &words).map_err(|_| "indexed_vsharp_control")?;
    let origins = Origins::analyze(&graph, users).map_err(|_| "indexed_vsharp_control")?;
    for (at, node) in graph.nodes.iter().enumerate() {
        let i = &node.inst;
        let name = i.name();
        if name == "S_BUFFER_LOAD_DWORD" {
            let off = i
                .field("OFFSET")
                .filter(|v| v % 4 == 0 && *v < 1 << 20)
                .filter(|_| matches!(i.field("SOFFSET"), Some(0..=107 | 125)))
                .ok_or("indexed_vsharp_scalar_offset")?;
            let slot = binding(&mut slots, &origins, at, true)?;
            slot.extent = slot.extent.max(off + 4);
            continue;
        }
        if i.encoding().name == "ENC_MUBUF" {
            let (width, store) = match name {
                "BUFFER_LOAD_DWORD" => (4, false),
                "BUFFER_LOAD_DWORDX4" => (16, false),
                "BUFFER_STORE_DWORD" => (4, true),
                "BUFFER_STORE_DWORDX4" => (16, true),
                _ => return Err("indexed_vsharp_instruction"),
            };
            if i.field("IDXEN") != Some(1)
                || i.field("SOFFSET") != Some(128)
                || ["OFFEN", "LDS", "TFE"]
                    .into_iter()
                    .any(|f| i.field(f) != Some(0))
            {
                return Err("indexed_vsharp_address_mode");
            }
            let off = i.field("OFFSET").ok_or("indexed_vsharp_address_mode")?;
            if off % 4 != 0 {
                return Err("indexed_vsharp_address_mode");
            }
            let slot = binding(&mut slots, &origins, at, false)?;
            slot.extent = slot.extent.max(off + width);
            slot.write |= store;
            continue;
        }
        if i.encoding().name == "VOP2_VOP_DPP16" {
            let bits = i.raw[1];
            if name != "V_ADD_NC_U32"
                || bits & 0xf20000 != 0
                || !matches!((bits >> 8) & 511, 0..=255 | 0x101..=0x10f | 0x111..=0x11f | 0x121..=0x12f | 0x140..=0x141)
            {
                return Err("indexed_vsharp_dpp16");
            }
            continue;
        }
        if !matches!(
            i.encoding().name,
            "ENC_SOP1"
                | "ENC_SOP2"
                | "ENC_SOPC"
                | "ENC_SOPK"
                | "ENC_SOPP"
                | "ENC_VOP1"
                | "ENC_VOP2"
                | "ENC_VOPC"
                | "ENC_VOP3"
                | "ENC_VOP3P"
                | "SOP1_INST_LITERAL"
                | "SOP2_INST_LITERAL"
                | "SOPC_INST_LITERAL"
                | "VOP1_INST_LITERAL"
                | "VOP2_INST_LITERAL"
                | "VOPC_INST_LITERAL"
                | "VOP3_INST_LITERAL"
                | "VOP3_SDST_ENC_INST_LITERAL"
                | "VOP1_VOP_SDWA"
                | "VOP2_VOP_SDWA"
                | "VOP2_VOP_SDWA_SDST_ENC"
                | "VOPC_VOP_SDWA_SDST_ENC"
        ) || name.contains("MOVREL")
            || name.contains("SETREG")
            || name.contains("SENDMSG")
            || name.contains("BARRIER")
        {
            return Err("indexed_vsharp_instruction");
        }
    }
    let bindings: Vec<_> = slots.into_iter().filter(|b| b.extent != 0).collect();
    if bindings.len() > 3 {
        return Err("indexed_vsharp_tuple_limit");
    }
    if bindings.windows(2).any(|b| b[0].pair + 4 > b[1].pair) {
        return Err("indexed_vsharp_overlapping_tuples");
    }
    Ok(bindings)
}

fn binding<'a>(
    slots: &'a mut [Binding; 16],
    origins: &Origins<'_>,
    at: usize,
    scalar: bool,
) -> Result<&'a mut Binding, &'static str> {
    let descriptor = origins.descriptor(at).map_err(|e| match e {
        Refusal::SplitPair => "indexed_vsharp_mixed_tuple",
        Refusal::Unbound | Refusal::Alignment | Refusal::Special(_) => "indexed_vsharp_tuple",
        _ => "indexed_vsharp_modified_tuple",
    })?;
    let [
        Word::User(first),
        Word::User(hi),
        Word::User(count),
        Word::User(flags),
    ] = descriptor.words
    else {
        return Err("indexed_vsharp_modified_tuple");
    };
    if [hi, count, flags] != [first + 1, first + 2, first + 3] {
        return Err("indexed_vsharp_mixed_tuple");
    }
    let slot = &mut slots[usize::from(first)];
    if slot.extent != 0 && slot.scalar != scalar {
        return Err("indexed_vsharp_scalar_vector_alias");
    }
    slot.pair = u32::from(first);
    slot.scalar = scalar;
    Ok(slot)
}
