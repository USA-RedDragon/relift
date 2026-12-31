use super::{MaskWidth, image_forms, images};
use crate::cfg::Layout;
use crate::table::{Kind, flag};
use crate::{Decode, Inst, Isa};
use std::collections::{BTreeMap, VecDeque};

type Check<T> = Result<T, &'static str>;

struct Registers {
    scalar: u128,
    vector: [bool; 256],
}

impl Registers {
    fn mark(&mut self, code: u32) {
        match code {
            0..=105 => self.scalar |= 1 << code,
            256..=511 => self.vector[code as usize - 256] = true,
            _ => (),
        }
    }

    fn reserve(&mut self, i: &Inst, width: MaskWidth) -> Check<()> {
        if i.name().contains("MOVREL") || i.name().contains("GPR_IDX") {
            return Err("lane spill relative register");
        }
        for operand in i.op().operands {
            let Some(field) = operand.field else { continue };
            let Some(r) = i.field(field) else {
                return Err("lane spill missing field");
            };
            let mut words = if matches!(operand.format, "NUM_M64" | "NUM_B1") {
                width.bits.count_ones()
            } else {
                u32::from(operand.bits).div_ceil(32).max(1)
            };
            let code = match field {
                "SBASE" => r * 2,
                "SRSRC" | "SSAMP" => r * 4,
                "VADDR" if i.field("NSA").is_some() => {
                    if let Ok(coords) = images::coordinates(i) {
                        for v in coords {
                            self.mark(256 + v);
                        }
                        continue;
                    }
                    if i.field("NSA") != Some(0) {
                        for &word in &i.raw[2..i.words()] {
                            for v in word.to_le_bytes() {
                                self.mark(256 + u32::from(v));
                            }
                        }
                    }
                    words = 16;
                    256 + r
                }
                "VDATA" => {
                    if image_forms::sampled(i.name()) {
                        words = image_forms::result_words(i);
                    }
                    words += i.field("TFE").unwrap_or(0);
                    256 + r
                }
                "VSRC0" if i.field("S0") == Some(1) => r,
                "VSRC1" if i.field("S1") == Some(1) => r,
                "VSRC" | "VSRC0" | "VSRC1" | "VSRC2" | "VSRC3" => 256 + r,
                _ => match operand.kind {
                    Kind::Vgpr => 256 + r,
                    Kind::VgprOrLds
                    | Kind::SrcVgpr
                    | Kind::Src
                    | Kind::SrcNolds
                    | Kind::SrcSimple
                    | Kind::Sdst
                    | Kind::SdstExec
                    | Kind::SdstM0
                    | Kind::Sreg
                    | Kind::SregM0Inl
                    | Kind::SregNonull
                    | Kind::Ssrc
                    | Kind::SsrcLanesel
                    | Kind::SsrcNolds
                    | Kind::SsrcSpecialScc
                    | Kind::SmemOffset
                    | Kind::Vcc => r,
                    Kind::Attr
                    | Kind::Clause
                    | Kind::Dsmem
                    | Kind::Exec
                    | Kind::FlatScratch
                    | Kind::Gpumem
                    | Kind::Hwreg
                    | Kind::Label
                    | Kind::Param
                    | Kind::Pc
                    | Kind::Sendmsg
                    | Kind::Simm16
                    | Kind::Simm32
                    | Kind::Tgt
                    | Kind::Version
                    | Kind::Waitcnt
                    | Kind::WaitcntDepctr => continue,
                },
            };
            if code < 106 && words > 1 {
                self.mark(code & !1);
            }
            for offset in 0..words {
                self.mark(code + offset);
            }
        }
        Ok(())
    }

    fn allocate(&mut self) -> Check<u32> {
        let r = (0..=105)
            .rev()
            .find(|&r| self.scalar & (1 << r) == 0)
            .ok_or("lane spill no free scalar")?;
        self.mark(r);
        Ok(r)
    }
}

#[derive(Clone, Copy)]
struct Access {
    vector: u32,
    lane: u32,
    write: bool,
    scalar: u32,
}

fn access(i: &Inst, width: MaskWidth) -> Check<Option<Access>> {
    let write = match i.name() {
        "V_WRITELANE_B32" => true,
        "V_READLANE_B32" => false,
        _ => return Ok(None),
    };
    let [w, z, ..] = i.raw;
    if !matches!(i.encoding().name, "ENC_VOP3" | "VOP3_INST_LITERAL")
        || w & 0xff00 != 0
        || z >> 18 != 0
    {
        return Err("lane spill encoding");
    }
    let index = match z >> 9 & 511 {
        c @ 128..=192 => c - 128,
        c @ 193..=208 => 192u32.wrapping_sub(c),
        _ => return Err("lane spill dynamic index"),
    };
    let lane = index & if width.bits == 1 { 31 } else { 63 };
    let src = z & 511;
    let dst = w & 255;
    let (vector, scalar) = if write {
        if !matches!(src, 0..=105 | 128..=208 | 240..=248 | 255) {
            return Err("lane spill scalar input");
        }
        (dst, src)
    } else {
        if src < 256 || dst > 105 {
            return Err("lane spill scalar output");
        }
        (src - 256, dst)
    };
    Ok(Some(Access {
        vector,
        lane,
        write,
        scalar,
    }))
}

/// Collect scalar inputs for one private slot without allocating a scratch SGPR.
/// Unlike projection, checked addresses cannot rely on selector wraparound.
pub(super) fn private_writes(
    graph: &super::Graph,
    read: usize,
    wide: bool,
) -> Check<Vec<Option<u32>>> {
    let width = MaskWidth::from_wide(wide);
    let slot = access(&graph.nodes[read].inst, width)?.ok_or("lane read encoding")?;
    let mut registers = Registers {
        scalar: 0,
        vector: [false; 256],
    };
    registers.vector[..4].fill(true);
    let mut writes = vec![None; graph.nodes.len()];
    for (n, node) in graph.nodes.iter().enumerate() {
        let i = &node.inst;
        if matches!(i.name(), "V_WRITELANE_B32" | "V_READLANE_B32") {
            let [w, z, ..] = i.raw;
            if !matches!(i.encoding().name, "ENC_VOP3" | "VOP3_INST_LITERAL")
                || w & 0xff00 != 0
                || z >> 18 != 0
            {
                return Err("lane spill encoding");
            }
            if n != read && (i.name() == "V_READLANE_B32" || w & 255 != slot.vector) {
                continue;
            }
        }
        let Some(a) = access(i, width)? else {
            registers.reserve(i, width)?;
            continue;
        };
        if (i.raw[1] >> 9) & 511 != 128 + a.lane {
            return Err("lane range");
        }
        if a.write && a.lane == slot.lane {
            writes[n] = Some(a.scalar);
        }
    }
    if registers.vector[slot.vector as usize] {
        return Err("lane vector alias");
    }
    Ok(writes)
}

/// Project private lane slots into fresh scalar registers, retaining word offsets.
/// Run snapshot, coverage and operand proofs on the result, not the original.
pub fn project_pixel_lanes(program: &[Inst], users: u32, wide: bool) -> Check<Option<Vec<Inst>>> {
    if !program
        .iter()
        .any(|i| matches!(i.name(), "V_WRITELANE_B32" | "V_READLANE_B32"))
    {
        return Ok(None);
    }
    if users > 32 {
        return Err("lane spill user count");
    }
    let width = MaskWidth::from_wide(wide);
    let mut registers = Registers {
        scalar: (2 << users) - 1,
        vector: [false; 256],
    };
    registers.vector[..4].fill(true);
    let mut accesses = Vec::with_capacity(program.len());
    let mut keys = BTreeMap::new();
    let mut slots = Vec::new();
    for i in program {
        if i.isa != Isa::Ps5 {
            return Err("lane spill ISA");
        }
        if let Some(a) = access(i, width)? {
            registers.mark(a.scalar);
            let slot = *keys.entry((a.vector, a.lane)).or_insert_with(|| {
                slots.push(None);
                slots.len() - 1
            });
            if a.write {
                let value = (a.scalar, i.raw[2]);
                slots[slot] = Some(match slots[slot] {
                    Some(old) if old == value && a.scalar > 105 => old,
                    None if a.scalar > 105 => value,
                    _ => (u32::MAX, 0),
                });
            }
            accesses.push(Some((slot, a)));
        } else {
            registers.reserve(i, width)?;
            accesses.push(None);
        }
    }
    prove_definitions(program, &accesses, slots.len())?;
    for slot in slots.iter_mut().flatten() {
        if slot.0 == u32::MAX {
            slot.0 = registers.allocate()?;
        }
    }
    let nop = Isa::Ps5
        .decode(&[0xbf80_0000])
        .map_err(|_| "lane spill NOP")?;
    let mut out = Vec::with_capacity(program.len());
    for (i, access) in program.iter().zip(accesses) {
        let Some((index, a)) = access else {
            out.push(*i);
            continue;
        };
        if registers.vector[a.vector as usize] {
            return Err("lane spill vector alias");
        }
        let (slot, bits) = slots[index].ok_or("lane spill undefined slot")?;
        let (dst, src, literal) = if a.write {
            if slot > 105 {
                out.extend(std::iter::repeat_n(nop, i.words()));
                continue;
            }
            (slot, a.scalar, i.raw[2])
        } else {
            (a.scalar, slot, bits)
        };
        let mov = Isa::Ps5
            .decode(&[0xbe80_0300 | dst << 16 | src, literal])
            .map_err(|_| "lane spill move")?;
        out.push(mov);
        out.extend(std::iter::repeat_n(nop, i.words() - mov.words()));
    }
    Ok(Some(out))
}

/// Propagate the slots that can reach a site without a write. EXEC never
/// gates a lane access. An iteration cannot initialize its own first entry.
fn prove_definitions(
    program: &[Inst],
    accesses: &[Option<(usize, Access)>],
    count: usize,
) -> Check<()> {
    let layout = Layout::new(program).ok_or("lane spill layout")?;
    let mut edges = Vec::with_capacity(program.len());
    for (k, i) in program.iter().enumerate() {
        let flags = i.op().flags;
        if flags & flag::INDIRECT != 0 {
            return Err("lane spill unresolved edge");
        }
        let branch = flags & flag::BRANCH != 0;
        let taken = if branch {
            Some(
                layout
                    .target(k)
                    .filter(|&j| j < program.len())
                    .ok_or("lane spill unresolved edge")?,
            )
        } else {
            None
        };
        let next = flags & flag::TERMINATOR == 0 && (!branch || flags & flag::CONDITIONAL != 0);
        edges.push([taken, (next && k + 1 < program.len()).then_some(k + 1)]);
    }
    prove_slots(&edges, count, |k| {
        accesses[k].map(|(slot, a)| (slot, a.write))
    })
}

pub(super) fn prove_slots(
    edges: &[[Option<usize>; 2]],
    count: usize,
    access: impl Fn(usize) -> Option<(usize, bool)>,
) -> Check<()> {
    for base in (0..count).step_by(128) {
        let mut missing = vec![0u128; edges.len()];
        missing[0] = u128::MAX;
        let mut queue = VecDeque::from([0]);
        while let Some(k) = queue.pop_front() {
            let mut out = missing[k];
            if let Some((slot, write)) = access(k)
                && (base..base + 128).contains(&slot)
            {
                let bit = 1 << (slot - base);
                if write {
                    out &= !bit;
                } else if out & bit != 0 {
                    return Err("lane spill undefined slot");
                }
            }
            for target in edges[k].into_iter().flatten() {
                if out & !missing[target] != 0 {
                    missing[target] |= out;
                    queue.push_back(target);
                }
            }
        }
    }
    Ok(())
}
