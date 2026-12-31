//! C11 initializer for a single authored GeometryPin, never a private input or catalog.

use relift_gpu_amdgpu::lower::fast_aot::Obligation;
use relift_orbis_stage::fast_aot::geometry::GeometryPin;
use std::fmt::Write;

/// Adapter v1 names this ordered list as contract 1. A changed set requires
/// another contract, not a silently weakened projection.
const POINT: &[Obligation] = {
    use Obligation::*;
    &[
        DirectPointDraw,
        MatchingProgramAndControls,
        NoSystemDebugger,
        WaveMembership,
        EntryValues,
        UserPlacement,
        LaneReadiness,
        CounterRetirement,
        FloatSemantics,
        ImmutableReadAuthority,
        DescriptorPolicy,
        LdsOwnershipAndVisibility,
        OneReachedAllocation,
        AllocationVisibility,
        PhysicalSlots,
        LinkedOutputs,
        CapacityAndDisjointBindings,
        FaultFreeCommit,
    ]
};

fn array(out: &mut String, words: &[u32]) {
    out.push_str("{\n");
    for line in words.chunks(8) {
        for word in line {
            write!(out, "0x{word:08x}u,").unwrap();
        }
        out.push('\n');
    }
    out.push('}');
}

fn span(out: &mut String, name: &str, words: &[u32]) -> Result<(), &'static str> {
    if words.is_empty() || words.len() > 1_048_576 {
        return Err("FAST authored word extent");
    }
    write!(
        out,
        ".{name} = {{ .count = {}, .data = (uint32_t[])",
        words.len()
    )
    .unwrap();
    array(out, words);
    out.push_str("},\n");
    Ok(())
}

pub(super) fn initializer(out: &mut String, pin: &GeometryPin) -> Result<(), &'static str> {
    let r = pin.record();
    if r.required != POINT {
        return Err("FAST geometry obligations");
    }
    if r.ranges == Some(0) || r.rows.is_empty() || r.rows.len() > 256 {
        return Err("FAST authored geometry extent");
    }
    writeln!(
        out,
        "{{ .adapter = 1, .contract = 1, .groups = {}, .start_valid = {},",
        r.groups, r.start_valid
    )
    .unwrap();
    span(out, "header", &r.header)?;
    span(out, "reachable", &r.reachable)?;
    out.push_str(".candidate = {\n");
    let [abi, set, binding] = r.math.unwrap_or_default();
    for (name, value) in [
        ("version", r.version),
        ("stage", u32::from(r.stage)),
        ("wave_size", r.wave_size),
        ("ranges", r.ranges.unwrap_or_default()),
        ("images", r.images),
        ("image_capacity", r.image_capacity),
        ("publication_abi", r.publication_abi),
        ("scratch_words", r.scratch_words),
        ("publication_words", r.publication_words),
        ("math_abi", abi),
        ("math_set", set),
        ("math_binding", binding),
        ("math_required", u32::from(r.math_required)),
        ("nan_stop", u32::from(r.nan_stop)),
    ] {
        writeln!(out, ".{name} = {value}u,").unwrap();
    }
    for (map, fields) in [
        (
            &r.sh,
            &[
                (0xc8, "es_lo"),
                (0xc9, "es_hi"),
                (0x8a, "rsrc1"),
                (0x8b, "rsrc2"),
            ][..],
        ),
        (
            &r.context,
            &[
                (0x1b1, "out_config"),
                (0x1c2, "idx_format"),
                (0x1c3, "pos_format"),
                (0x207, "vs_out_cntl"),
                (0x2d3, "subgroup"),
                (0x2e4, "gs_instance"),
            ][..],
        ),
    ] {
        for (reg, name) in fields {
            let value = map.get(reg).ok_or("FAST authored register projection")?;
            writeln!(out, ".{name} = {value}u,").unwrap();
        }
    }
    for (count, name, users) in [
        ("user_count", "users", &r.users),
        ("entry_count", "entry_users", &r.entry_users),
        ("omitted_count", "omitted_users", &r.omitted_users),
    ] {
        if users.len() > 32 {
            return Err("FAST authored users");
        }
        writeln!(out, ".{count} = {},", users.len()).unwrap();
        if !users.is_empty() {
            write!(out, ".{name} = ").unwrap();
            array(
                out,
                &users.iter().copied().map(u32::from).collect::<Vec<_>>(),
            );
            out.push_str(",\n");
        }
    }
    if let Some(key) = r.link_key {
        out.push_str(".link_key = ");
        array(out, &key);
        out.push_str(",\n");
    }
    if let Some(extension) = r.link_extension {
        out.push_str(".link_extension = ");
        array(out, &extension);
        out.push_str(",\n");
    }
    writeln!(
        out,
        ".row_count = {}, .rows = (rl_fast_row[]){{",
        r.rows.len()
    )
    .unwrap();
    for (reg, mask) in &r.rows {
        writeln!(out, "{{ {reg}, UINT64_C(0x{mask:016x}) }},").unwrap();
    }
    out.push_str("},\n");
    span(out, "original", &r.payload)?;
    span(out, "reader", &r.reader)?;
    out.push_str(".variants = {\n");
    for v in &r.variants {
        let e = &v.entry;
        writeln!(
            out,
            "{{ .waves = {}, .entry = {{ {}, {}, {}, {}, {}, {}, {}, {} }},",
            v.waves,
            e.version,
            e.indices,
            e.values,
            e.vectors,
            e.stride,
            e.images,
            e.ranges,
            e.words
        )
        .unwrap();
        span(out, "compute", &v.compute)?;
        out.push_str("},\n");
    }
    out.push_str("} } }");
    Ok(())
}
