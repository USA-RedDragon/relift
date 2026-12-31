use crate::Isa;
use crate::cfg::{Flow, Graph};

type Check<T> = Result<T, &'static str>;

/// A ready register immediately before an issued instruction, or a proof
/// that the wave-zero request precedes this other wave's export. Supply 1
/// for a proved order, 0 or None otherwise. Vector arguments are VGPR, lane.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum NggExportRead {
    Scc,
    Vcc,
    Exec,
    Scalar(u8),
    M0,
    Vector(u8, u8),
    RequestVisible,
}

use NggExportRead as Read;

/// Physical records in group slot order. None denotes a null primitive or
/// a disabled parameter component, never an unknown value. Parameter arrays
/// follow the exact order of the supplied link. No primitive is renumbered.
#[derive(Debug)]
pub struct NggExports {
    pub positions: Vec<[u32; 4]>,
    pub parameters: Vec<Vec<[Option<u32>; 4]>>,
    pub primitives: Vec<Option<[u32; 3]>>,
}

impl NggExports {
    /// Mesa d31140da ac_nir_prerast_utils.c:814-856 sends 1:1, not 0:0,
    /// for this workaround. Recognize the pattern without inferring intent.
    pub fn is_culled_pattern(&self) -> bool {
        self.primitives == [Some([0; 3])]
            && self.positions == [[u32::MAX; 4]]
            && self.parameters.is_empty()
    }
}

/// The caller proves the live SPI_SHADER_POS_FORMAT and PA_CL_VS_OUT_CNTL
/// and identifies POS1 as clip distances starting at distance zero.
#[derive(Clone, Copy, Debug)]
pub struct NggClipWitness {
    pub position_format: u32,
    pub output_control: u32,
    pub clip_mask: u8,
}

/// Raw clip distances in the same physical order as `exports.positions`.
/// None is a disabled component, never a missing source.
#[derive(Debug)]
pub struct NggClipExports {
    pub exports: NggExports,
    pub distances: Vec<[Option<u32>; 4]>,
}

fn layout(graph: &Graph, link: &[(u8, u8)], clip: Option<u8>) -> Check<()> {
    let bad = "NGG export layout";
    let mut expected = vec![0xf8000941];
    if let Some(mask) = clip {
        expected.extend([0xf80000cf, 0xf80008d0 | u32::from(mask)]);
    } else {
        expected.push(0xf80008cf);
    }
    let mut used = 0u64;
    for &(target, en) in link {
        if !(32..64).contains(&target) || !(1..16).contains(&en) || used & (1 << target) != 0 {
            return Err(bad);
        }
        used |= 1 << target;
        expected.push(0xf8000000 | u32::from(target) << 4 | u32::from(en));
    }
    let mut exports = expected.into_iter();
    let mut writer = false;
    let mut sent = false;
    for (at, node) in graph.nodes.iter().enumerate() {
        if node.flow.successors().any(|to| to <= at) {
            return Err("NGG export cycle");
        }
        let i = &node.inst;
        match i.name() {
            "S_SENDMSG" => {
                if !writer || sent || i.raw[0] != 0xbf900009 {
                    return Err("NGG export message");
                }
                sent = true;
            }
            "EXP" if !sent || exports.next() != Some(i.raw[0]) => return Err(bad),
            n if n.starts_with("S_") && i.field("SDST") == Some(124) => {
                if writer || n != "S_OR_B32" || i.raw[0] & 255 >= 106 || i.raw[0] >> 8 & 255 >= 106
                {
                    return Err("NGG export writer");
                }
                writer = true;
            }
            _ => (),
        }
    }
    if exports.next().is_some() {
        return Err(bad);
    }
    Ok(())
}

fn branch(name: &str, read: &impl Fn(Read) -> Option<u64>) -> Check<bool> {
    let bad = "NGG export branch";
    Ok(match name {
        "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" => {
            let bit = read(Read::Scc).filter(|&x| x <= 1).ok_or(bad)?;
            (bit != 0) == name.ends_with('1')
        }
        "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ" => {
            (read(Read::Vcc).ok_or(bad)? == 0) != name.ends_with("NZ")
        }
        "S_CBRANCH_EXECZ" | "S_CBRANCH_EXECNZ" => {
            (read(Read::Exec).ok_or(bad)? == 0) != name.ends_with("NZ")
        }
        _ => return Err(bad),
    })
}

fn triangle(word: u32, vertices: u32) -> Check<Option<[u32; 3]>> {
    if word & (1 << 30) != 0 {
        return Err("NGG export flags");
    }
    let indices = [word & 1023, (word >> 10) & 1023, (word >> 20) & 1023];
    if indices.iter().any(|&index| index >= vertices) {
        return Err("NGG export index");
    }
    Ok((word >> 31 == 0).then_some(indices))
}

fn counts(a: u64, b: u64, waves: usize) -> Check<(u32, u32)> {
    if a > 128 || b > 128 << 12 || b & 4095 != 0 || (a == 0) != (b == 0) {
        return Err("NGG export counts");
    }
    let pair = (a as u32, (b >> 12) as u32);
    if pair.0.max(pair.1) as usize > waves * 64 {
        return Err("NGG export capacity");
    }
    Ok(pair)
}

/// Check one complete, independently witnessed group for the Wave64 FAST
/// triangle ABI with separate 128 ceilings and slot = wave * 64 + lane.
/// The caller proves the launch, link (ordered target, EN), control and
/// ready register facts, including all ALU and memory effects. `facts` is
/// indexed by wave and dense graph node. Use the same words as the mask
/// proof; stitch its `path()` slices through END, sharing endpoints once.
/// Missing facts are refusals. Repeat for every feasible joint path before
/// generalizing. This is not an admission check, draw or translation.
pub fn ngg_wave64_exports(
    words: &[u32],
    waves: usize,
    paths: &[&[usize]],
    link: &[(u8, u8)],
    facts: impl Fn(usize, usize, Read) -> Option<u64>,
) -> Check<NggExports> {
    Ok(records(words, waves, paths, link, None, facts)?.exports)
}

/// As in [`ngg_wave64_exports`], but require a second position export.
/// Mesa d31140da ac_nir_prerast_utils.c:349-417 puts the first distances
/// here only without misc. Require the clip-only control convention of
/// Orbis graphics.c; even overlapping cull enables are outside this proof.
pub fn ngg_wave64_clip_exports(
    words: &[u32],
    waves: usize,
    paths: &[&[usize]],
    link: &[(u8, u8)],
    witness: NggClipWitness,
    facts: impl Fn(usize, usize, Read) -> Option<u64>,
) -> Check<NggClipExports> {
    let mask = witness.clip_mask;
    let out = witness.output_control;
    if witness.position_format != 0x44 {
        return Err("NGG POS1 format");
    }
    if out & 0x00200000 != 0 {
        return Err("NGG POS1 misc");
    }
    if out & 0xff00 != 0 {
        return Err("NGG POS1 cull");
    }
    if !matches!(mask, 1 | 15) {
        return Err("NGG POS1 clip mask");
    }
    if out != 0x00400000 | u32::from(mask) {
        return Err("NGG POS1 clip control");
    }
    records(words, waves, paths, link, Some(mask), facts)
}

fn records(
    words: &[u32],
    waves: usize,
    paths: &[&[usize]],
    link: &[(u8, u8)],
    clip: Option<u8>,
    facts: impl Fn(usize, usize, Read) -> Option<u64>,
) -> Check<NggClipExports> {
    if !(1..=2).contains(&waves) || waves != paths.len() {
        return Err("NGG export waves");
    }
    let graph = Graph::decode(Isa::Ps5, words).map_err(|_| "NGG export graph")?;
    layout(&graph, link, clip)?;
    let mut distances = Vec::new();
    let mut request = None;
    let mut out = NggExports {
        positions: Vec::new(),
        parameters: vec![Vec::new(); link.len()],
        primitives: Vec::new(),
    };
    for (wave, &path) in paths.iter().enumerate() {
        let mut next = Some(0);
        let mut packed = None;
        for &at in path {
            if next != Some(at) {
                return Err("NGG export edge");
            }
            let node = graph.nodes.get(at).ok_or("NGG export path")?;
            let i = &node.inst;
            let read = |r| facts(wave, at, r);
            next = match node.flow {
                Flow::End => None,
                Flow::Jump(to) | Flow::Next(to) => Some(to),
                Flow::Branch { taken, fallthrough } => Some(if branch(i.name(), &read)? {
                    taken
                } else {
                    fallthrough
                }),
                _ => return Err("NGG export path"),
            };
            match i.name() {
                "S_OR_B32" if i.field("SDST") == Some(124) => {
                    let a = read(Read::Scalar(i.raw[0] as u8)).ok_or("NGG export operands")?;
                    let b =
                        read(Read::Scalar((i.raw[0] >> 8) as u8)).ok_or("NGG export operands")?;
                    packed = Some(counts(a, b, waves)?);
                }
                "S_SENDMSG" => {
                    if wave != 0 || request.is_some() {
                        return Err("NGG export sender");
                    }
                    let (v, p) = packed.ok_or("NGG export operands")?;
                    if read(Read::M0) != Some(u64::from(v | (p << 12))) {
                        return Err("NGG export M0");
                    }
                    request = Some((v, p));
                }
                "EXP" => {
                    let (v, p) = request.ok_or("NGG export sender")?;
                    let target = (i.raw[0] >> 4 & 63) as u8;
                    let count = if target == 20 { p } else { v };
                    let lanes = count.saturating_sub(wave as u32 * 64).min(64);
                    let expected = u64::MAX.checked_shr(64 - lanes).unwrap_or(0);
                    if read(Read::Exec) != Some(expected) {
                        return Err("NGG export lanes");
                    }
                    if wave != 0 && lanes != 0 && read(Read::RequestVisible) != Some(1) {
                        return Err("NGG export order");
                    }
                    for lane in 0..lanes as u8 {
                        let mut values = [None; 4];
                        for (channel, reg) in i.raw[1].to_le_bytes().into_iter().enumerate() {
                            if i.raw[0] & (1 << channel) != 0 {
                                values[channel] = Some(
                                    read(Read::Vector(reg, lane))
                                        .and_then(|x| u32::try_from(x).ok())
                                        .ok_or("NGG export source")?,
                                );
                            }
                        }
                        match target {
                            20 => out
                                .primitives
                                .push(triangle(values[0].ok_or("NGG export primitive")?, v)?),
                            12 => {
                                let [Some(x), Some(y), Some(z), Some(w)] = values else {
                                    return Err("NGG export position");
                                };
                                out.positions.push([x, y, z, w]);
                            }
                            13 => distances.push(values),
                            _ => {
                                let slot = link
                                    .iter()
                                    .position(|&(t, _)| t == target)
                                    .ok_or("NGG export parameter")?;
                                out.parameters[slot].push(values);
                            }
                        }
                    }
                }
                _ => (),
            }
        }
        if next.is_some() {
            return Err("NGG export path");
        }
    }
    let (v, p) = request.ok_or("NGG export sender")?;
    if out.positions.len() != v as usize
        || out.primitives.len() != p as usize
        || out.parameters.iter().any(|a| a.len() != v as usize)
    {
        return Err("NGG export incomplete");
    }
    if clip.is_some() && distances.len() != v as usize {
        return Err("NGG POS1 incomplete");
    }
    Ok(NggClipExports {
        exports: out,
        distances,
    })
}
