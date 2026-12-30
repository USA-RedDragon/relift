use super::{Catalog, Inst, Isa, Lower, Options, Stage, Variant};
use relift_gpu_amdgpu::Decode;
use relift_gpu_amdgpu::lower::{RawWindow, check_vertex_exports, vertex_lane_local, vertex_reader};
use std::collections::BTreeMap;

/// The runtime snapshots the contiguous union of V# byte ranges. Binding 1 always has
/// exactly this range; the ordinary wave access checks apply to every load,
/// including addresses computed after a branch or a descriptor update.
fn window(program: &[Inst], users: u32) -> Result<(Option<RawWindow>, u32), String> {
    let mut bases = 0u32;
    let mut address = false;
    for i in program {
        let q = if i.name().starts_with("BUFFER_LOAD_") {
            4 * i.field("SRSRC").ok_or("VS SRSRC")?
        } else if i.name().starts_with("S_BUFFER_LOAD_") {
            2 * i.field("SBASE").ok_or("VS SBASE")?
        } else {
            address |= i.name().starts_with("GLOBAL_LOAD_") || i.name().starts_with("S_LOAD_");

            continue;
        };
        if q + 4 > users {
            return Err("VS V# window exceeds user SGPRs".into());
        }
        bases |= 1 << q;
    }
    if bases == 0 {
        return if address {
            Err("VS pointer load without bounded V# window".into())
        } else {
            Ok((None, 0))
        };
    }
    let first = bases.trailing_zeros();
    let mut quads = 0;
    if bases.count_ones() > 1 {
        if bases & !0x1111_1111 != 0 {
            return Err("VS multiple V# windows require aligned quads".into());
        }
        for q in 0..8 {
            quads |= ((bases >> (4 * q)) & 1) << q;
        }
    }
    let raw = RawWindow {
        pair: first + 1,
        size_word: first + 3,
        ..RawWindow::default()
    };
    Ok((Some(raw), quads))
}

/// Direct s[0:7] is the sole linear 2D T#. A straight-line fetch prefix
/// keeps descriptor provenance and forces completion before consumers.
fn image_binding(p: &[Inst], users: u32) -> Result<bool, String> {
    let Some(last) = p.iter().rposition(|i| i.name().starts_with("IMAGE_")) else {
        return Ok(false);
    };
    if users < 8 || p.iter().any(|i| i.name().contains("BRANCH")) {
        return Err("VS image binding requires direct s[0:7] without back edges".into());
    }
    for (n, i) in p[..=last].iter().enumerate() {
        match i.name() {
            "IMAGE_LOAD"
                if i.raw[0] & !0xf00 == 0xf0000008
                    && i.raw[1] >> 16 == 0
                    && p.get(n + 1).is_some_and(|w| w.raw[0] == 0xbf8c0070) => {}
            "V_MOV_B32" | "S_NOP" | "S_WAITCNT" | "S_INST_PREFETCH" => (),
            _ => return Err("VS image binding, immutable 2D T# or VM wait".into()),
        }
    }
    Ok(true)
}

/// Mesa ac_nir_prerast_utils.c: without a misc vector the first distance
/// is POS1.x. GFX10 packs layer and viewport together in POS1.z. Elide
/// only a private, adjacent constant producer on an unbranched path.
fn uniform_position(program: &mut Vec<Inst>, control: u32, users: u32) -> Result<u32, String> {
    let (kind, mask, mut source, reason) = match control {
        0x00400101 => (1, 1, 242, "VS clip distance requires +1.0"),
        0x00400100 => (2, 1, 242, "VS cull distance requires +1.0"),
        0x01240000 => (3, 4, 128, "VS requires constant layer 0..255"),
        0x01280000 => (4, 4, 128, "VS requires constant viewport 0..15"),
        0x012c0000 => (5, 4, 128, "VS requires constant layer and viewport"),
        _ => return Err("VS PA_CL_VS_OUT_CNTL unsupported position outputs".into()),
    };
    let pos = program
        .iter()
        .position(|i| i.name() == "EXP")
        .ok_or(reason)?;
    let extra = program.get(pos + 1).ok_or(reason)?;
    let reg = if mask == 1 {
        extra.raw[1] & 255
    } else {
        extra.raw[1] >> 16 & 255
    };
    let mut route = 0;
    if mask == 4 && pos != 0 {
        let producer = program[pos - 1];
        source = producer.raw[0] & 511;
        let value = match source {
            s if s < users => {
                use relift_gpu_amdgpu::table::Kind;
                if !program[..pos - 1].iter().all(|i| {
                    i.name().starts_with("V_")
                        && !i.name().starts_with("V_CMPX_")
                        && i.op()
                            .operands
                            .iter()
                            .all(|op| !op.output || matches!(op.kind, Kind::Vgpr | Kind::Vcc))
                }) {
                    return Err("VS route requires untouched user SGPR and EXEC".into());
                }
                route = (1 << 31) | (s << 19);
                0
            }
            128..=192 => source - 128,
            255 if producer.words() == 2 => producer.raw[1],
            _ => return Err(reason.into()),
        };
        let allowed = match kind {
            3 => 0xff,
            4 => 0xf0000,
            _ => 0xf00ff,
        };
        if value & !allowed != 0 {
            return Err(reason.into());
        }
        route |= ((value & 255) << 19) | ((value >> 16) << 27);
    }
    if pos == 0
        || program[pos].raw[0] != 0xf80000cf
        || extra.raw[0] != 0xf80008d0 | mask
        || program[pos - 1].raw[0] != 0x7e000200 | (reg << 17) | source
        || program[..pos].iter().any(|i| i.name().contains("BRANCH"))
        || program[pos + 2..]
            .iter()
            .any(|i| !matches!(i.name(), "EXP" | "S_ENDPGM"))
        || program[pos..].iter().enumerate().any(|(k, i)| {
            k != 1 && i.name() == "EXP" && i.raw[1].to_le_bytes().contains(&(reg as u8))
        })
    {
        return Err(reason.into());
    }
    program[pos] = Isa::Ps5
        .decode(&[0xf80008cf, program[pos].raw[1]])
        .map_err(|e| e.to_string())?;
    program.remove(pos + 1);
    program.remove(pos - 1);
    Ok((kind << 16) | route)
}

/// Canonical three-vector interface for the wave prepass and narrow draws.
/// A direct VS may retain the original dense suffix once this check succeeds.
/// A branch must still reach the start of this uninterrupted suffix.
fn exports(program: &mut Vec<Inst>, config: u32, point: bool) -> Result<u32, String> {
    let count = match config {
        128 => 0,
        0..=62 if config & 1 == 0 => config / 2 + 1,
        _ => return Err("VS SPI_VS_OUT_CONFIG".into()),
    };
    let start = program
        .len()
        .checked_sub(count as usize + 2 + usize::from(point))
        .ok_or("VS export count")?;
    let pos = program[start];
    if point {
        let size = program[start + 1];
        if pos.raw[0] != 0xf80000cf || size.name() != "EXP" || size.raw[0] != 0xf80008d1 {
            return Err("VS requires POS0 followed by POS1.x DONE".into());
        }
        program.remove(start + 1);
        program[start] = Isa::Ps5
            .decode(&[0xf80008cf, pos.raw[1]])
            .map_err(|e| e.to_string())?;
    } else if pos.name() != "EXP" || pos.raw[0] != 0xf80008cf {
        return Err("VS requires full POS0 before parameters".into());
    }
    let mut args = [pos.raw[1]; 2];
    let mut seen = 0u32;
    let mut channels = if point { 128 } else { 0 };
    for i in &program[start + 1..program.len() - 1] {
        let Some(target @ 32..=63) = i.field("TGT") else {
            return Err("VS parameter target".into());
        };
        let index = target - 32;
        let mask = i.raw[0] & 15;
        if i.name() != "EXP"
            || i.raw[0] != 0xf8000000 | target << 4 | mask
            || mask == 0
            || index >= count
            || seen & (1 << index) != 0
        {
            return Err("VS parameter export format or duplicate target".into());
        }
        seen |= 1 << index;
        if index == 0 {
            channels |= match mask {
                3 => 2,
                15 => 10,
                _ => return Err("VS PARAM0 requires XY or XYZW".into()),
            };
        }
        if index == 1 && mask == 15 {
            channels |= 64;
        }
        if let Some(arg) = args.get_mut(index as usize) {
            for k in 0..4 {
                if mask & (1 << k) != 0 {
                    let bits = 255 << (8 * k);
                    *arg = (*arg & !bits) | (i.raw[1] & bits);
                }
            }
        }
    }
    let end = program.pop().ok_or("VS termination")?;
    program.truncate(start + 1);
    for (target, arg) in [0xf800020f, 0xf800021f].into_iter().zip(args) {
        program.push(Isa::Ps5.decode(&[target, arg]).map_err(|e| e.to_string())?);
    }
    program.push(end);
    check_vertex_exports(program).map_err(|e| e.to_string())?;
    Ok(if count == 2 && channels & 10 == 10 {
        channels
    } else {
        channels | ((count + 1) << 8)
    })
}

impl Catalog {
    /// Distinguish the legacy VS from merged ES/GS by the explicit
    /// SPI_SHADER_PGM_LO/HI_VS pair, not the header type alone.
    pub(super) fn vertex(
        &mut self,
        sh: &BTreeMap<u32, u32>,
        ctx: &BTreeMap<u32, u32>,
        pc: u64,
        data: &[u8],
    ) -> Result<(), String> {
        if sh.get(&0x48) != Some(&0)
            || sh.get(&0x49) != Some(&0)
            || sh.contains_key(&0xc8)
            || sh.contains_key(&0xc9)
        {
            return Err("ambiguous VS program registers".into());
        }
        let (point, extra) = match (ctx.get(&0x1c3), ctx.get(&0x207)) {
            (Some(4), Some(0)) => (false, None),
            (Some(0x44), Some(0x0121_0000)) => (true, None),
            (Some(0x44), Some(control)) => (false, Some(*control)),
            _ => return Err("VS position format or output controls".into()),
        };
        let mode = sh.get(&0x4a).ok_or("SPI_SHADER_PGM_RSRC1_VS")? & 0x8ff000;
        let r2 = *sh.get(&0x4b).ok_or("SPI_SHADER_PGM_RSRC2_VS")?;
        let users = ((r2 >> 1) & 31) | ((r2 >> 22) & 32);
        if users > 32 || mode & 0x3000 != 0 || r2 & !0x0800003e != 0 {
            return Err("VS SGPRs, system inputs or rounding".into());
        }
        let code: Vec<_> = data
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect();
        let mut program = Vec::new();
        let mut rest = code.as_slice();
        while !rest.is_empty() {
            let i = Isa::Ps5.decode(rest).map_err(|e| e.to_string())?;
            if i.name().starts_with("S_CBRANCH_CDBG") {
                program = super::super::reachable(data)?.1;
                break;
            }
            program.push(i);
            rest = &rest[i.words()..];
        }
        let mut distance = None;
        let position = match extra {
            Some(control) => match uniform_position(&mut program, control, users) {
                Ok(flag) => flag,
                Err(_) if matches!(control, 0x00400100 | 0x00400101) => {
                    let pos = program
                        .iter()
                        .position(|i| i.name() == "EXP")
                        .ok_or("VS missing POS0")?;
                    let extra = program.get(pos + 1).ok_or("VS missing POS1 distance")?;
                    if program[pos].raw[0] != 0xf80000cf
                        || extra.raw[0] != 0xf80008d1
                        || program[..pos].iter().any(|i| i.name().contains("BRANCH"))
                    {
                        return Err(
                            "VS distance requires adjacent POS0 and POS1.x without branches".into(),
                        );
                    }
                    let cull = control == 0x00400100;
                    distance = Some((extra.raw[1] as u8, cull));
                    program[pos] = Isa::Ps5
                        .decode(&[0xf80008cf, program[pos].raw[1]])
                        .map_err(|e| e.to_string())?;
                    program.remove(pos + 1);
                    (1 + u32::from(cull)) << 16
                }
                Err(reason) => return Err(reason),
            },
            None => 0,
        };
        let dense = (position == 0
            && !point
            && matches!(ctx.get(&0x1b1), Some(4..=60))
            && program
                .iter()
                .filter(|i| i.name() == "EXP")
                .all(|i| i.field("EN") == Some(15)))
        .then(|| program.clone());
        let flags = position
            | exports(
                &mut program,
                *ctx.get(&0x1b1).ok_or("SPI_VS_OUT_CONFIG")?,
                point,
            )?;
        let image = image_binding(&program, users)?;
        let (raw, raw_quads) = window(&program, users)?;
        if image && raw.is_some() {
            return Err("VS mixed T# and V# spans".into());
        }
        for wave in [32, 64] {
            let mut o = Options::graphics(Stage::Vertex, users, 0);
            o.float_mode = (mode >> 12) as u8;
            o.ieee = mode & (1 << 23) != 0;
            o.wave64 = wave == 64
                && program
                    .iter()
                    .any(|i| relift_gpu_amdgpu::lower::ps5_zero_ballot(i).is_some());
            let direct = dense.as_deref().unwrap_or(&program);
            let projected = (!image && vertex_lane_local(direct, wave == 64))
                .then(|| Isa::Ps5.lower(direct, &o))
                .and_then(Result::ok);
            let (spv, packed) = if let Some((reg, cull)) = distance {
                if projected.is_none() {
                    return Err("VS distance requires lane-local projected exports".into());
                }
                let spv = relift_gpu_amdgpu::lower::lower_ps5_distance(&program, &o, reg, cull)
                    .map_err(|e| e.to_string())?;
                (spv, false)
            } else if let Some(v) = projected {
                (v, false)
            } else {
                o.workgroup = Options::compute_wave(users, [wave, 1, 1], 0, 0).workgroup;
                o.wave64 = wave == 64;
                let mut prepass = Isa::Ps5
                    .lower(&program, &o)
                    .map_err(|e| format!("VS wave{wave}: {e}"))?;
                prepass.insert(0, prepass.len() as u32);
                prepass.extend(vertex_reader());
                (prepass, true)
            };
            let key = Variant {
                stage: 3,
                code: code.clone(),
                users,
                mode,
                inputs: 0,
                colour: 0,
                depth_format: 0,
                wave,
                requirements: flags
                    | if dense.is_some() && !packed {
                        0x4000
                    } else {
                        0
                    }
                    | if image { 32 } else { 0 }
                    | if packed { 16 } else { 0 }
                    | if raw.is_some() { 4 } else { 0 },
                raw,
                raw_quads,
                indirect: None,
                multiplier: None,
                tables: None,
            };
            self.entries.entry(key).or_insert((pc, spv));
        }
        Ok(())
    }
}
