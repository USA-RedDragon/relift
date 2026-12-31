use super::{ConstantOperand, ConstantOverlap, ConstantRange, ConstantRoot, ConstantWait};
use super::{Definition, Entry, Result, Scalar, Trace, Vector, Write, require};
use crate::Inst;
use std::ops::Range;

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
pub enum ConstantSource {
    Direct,
    Pointer(u32),
    Buffer(u32),
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
pub struct Constant {
    pub at: usize,
    pub source: ConstantSource,
    pub offset: u32,
    pub words: u32,
}

#[derive(Default)]
pub(super) struct Constants {
    pub values: Vec<Constant>,
    links: Vec<(usize, u32, u32, bool)>,
    pending: Vec<Range<u32>>,
}

impl Constants {
    pub fn issue(&mut self, i: Inst) -> Result<()> {
        let dst = i.field("SDATA").ok_or(ConstantRange)?;
        let words = i
            .op()
            .operands
            .iter()
            .find(|o| o.field == Some("SDATA") && o.output)
            .map(|o| u32::from(o.bits) / 32)
            .ok_or(ConstantRange)?;
        require(
            words > 0 && dst % words.min(4) == 0 && dst + words <= 106,
            ConstantRange,
        )?;
        let span = dst..dst + words;
        require(
            self.pending
                .iter()
                .all(|other| span.start >= other.end || other.start >= span.end),
            ConstantOverlap,
        )?;
        self.pending.push(span);
        Ok(())
    }

    pub fn check_write(&self, i: Inst) -> Result<()> {
        if let Some(dst) = i.field("SDST")
            && let Some(op) = i
                .op()
                .operands
                .iter()
                .find(|o| o.field == Some("SDST") && o.output)
        {
            let end = dst + u32::from(op.bits) / 32;
            require(
                self.pending.iter().all(|p| dst >= p.end || p.start >= end),
                ConstantOverlap,
            )?;
        }
        Ok(())
    }

    pub fn wait(&mut self) {
        self.pending.clear();
    }

    pub fn finish(&self) -> Result<()> {
        require(
            !self.values.is_empty() && self.values.len() <= 4 && self.links.iter().all(|l| l.3),
            ConstantRoot,
        )
    }
}

impl Trace<'_> {
    pub(super) fn constant(&mut self, at: usize, root: u8, buffer: bool) -> Result<()> {
        let i = self.inst(at);
        let base = i.field("SBASE").filter(|&b| b < 53).ok_or(ConstantRoot)? as u8 * 2;
        let offset = i.raw[1] & 0x1ff_ffff;
        require(
            i.raw[0] & 0x3e000 == 0
                && i.raw[1] >> 25 == 125
                && offset < 1 << 20
                && offset.is_multiple_of(4),
            ConstantRange,
        )?;
        let source = if !buffer
            && base == root
            && [base, base + 1]
                .into_iter()
                .all(|r| self.d.before(at, Scalar(r)) == Entry)
        {
            let link = match i.name() {
                "S_LOAD_DWORDX2" => 2,
                "S_LOAD_DWORDX4" => 4,
                "S_LOAD_DWORDX8" | "S_LOAD_DWORDX16" => 0,
                _ => return Err(ConstantRange),
            };
            if link != 0 {
                self.constants.links.push((at, offset, link, false));
                self.used.insert(at);
                return Ok(());
            }
            ConstantSource::Direct
        } else {
            require(
                matches!(
                    (buffer, i.name()),
                    (true, "S_BUFFER_LOAD_DWORDX16")
                        | (
                            false,
                            "S_LOAD_DWORDX4" | "S_LOAD_DWORDX8" | "S_LOAD_DWORDX16"
                        )
                ),
                ConstantRoot,
            )?;
            let Write { node, word: 0 } = self.d.before(at, Scalar(base)) else {
                return Err(ConstantRoot);
            };
            let width = if buffer { 4 } else { 2 };
            require(
                u32::from(base) + width <= 106 && base.is_multiple_of(width as u8),
                ConstantRoot,
            )?;
            for word in 1..width as u8 {
                require(
                    self.d.before(at, Scalar(base + word)) == Write { node, word },
                    ConstantRoot,
                )?;
            }
            self.waited(node, at).map_err(|_| ConstantWait)?;
            let link = self
                .constants
                .links
                .iter_mut()
                .find(|l| l.0 == node && l.2 == width)
                .ok_or(ConstantRoot)?;
            link.3 = true;
            if buffer {
                ConstantSource::Buffer(link.1)
            } else {
                ConstantSource::Pointer(link.1)
            }
        };
        let words = match i.name() {
            "S_LOAD_DWORDX4" => 4,
            "S_LOAD_DWORDX8" => 8,
            _ => 16,
        };
        require(
            i.field("SDATA").is_some_and(|dst| dst + words <= 104),
            ConstantRange,
        )?;
        self.constants.values.push(Constant {
            at,
            source,
            offset,
            words,
        });
        Ok(())
    }

    pub(super) fn constant_alu(&self, at: usize) -> Result<()> {
        let (_, src) = matrix_alu(&self.inst(at)).ok_or(ConstantOperand)?;
        for reg in src.into_iter().flatten() {
            let def = match reg {
                0..=103 => self.d.before(at, Scalar(reg as u8)),
                128..=208 | 240..=248 => continue,
                256..=511 => {
                    require(
                        !matches!(self.d.before(at, Vector((reg - 256) as u8)), Write { node, .. } if self.used.contains(&node)),
                        ConstantOperand,
                    )?;
                    continue;
                }
                _ => return Err(ConstantOperand),
            };
            let Definition::Write { node, .. } = def else {
                return Err(ConstantOperand);
            };
            require(
                self.constants.values.iter().any(|v| v.at == node),
                ConstantOperand,
            )?;
            self.waited(node, at).map_err(|_| ConstantWait)?;
        }
        Ok(())
    }
}

#[test]
fn matrix_literal_encodings_do_not_accept_a_scalar_word() {
    use crate::{Isa, cfg::Graph};
    for word in [0x102020ff, 0x202020ff] {
        let graph = Graph::decode(Isa::Ps5, &[word, 0x3f800000, 0xbf810000]).unwrap();
        let mut i = graph.nodes[0].inst;
        assert_eq!(i.encoding().name, "VOP2_INST_LITERAL");
        assert_eq!(matrix_alu(&i), Some((16, [None, Some(272), None])));
        i.raw[0] = (word & !511) | 10;
        assert_eq!(matrix_alu(&i), None);
    }
    let g = Graph::decode(Isa::Ps5, &[0x0a20200a, 0xbf810000]).unwrap();
    assert_eq!(g.nodes[0].inst.name(), "V_SUBREV_F32");
    assert_eq!(matrix_alu(&g.nodes[0].inst), None);
}

pub(crate) fn matrix_alu(i: &Inst) -> Option<(usize, [Option<u32>; 3])> {
    let a = i.raw[0];
    let b = i.raw[1];
    let byte = |n: u32| (n & 255) as usize;
    match (i.name(), i.encoding().name) {
        (
            "V_RSQ_F32" | "V_CVT_F32_UBYTE0" | "V_CVT_F32_UBYTE1" | "V_CVT_F32_UBYTE2"
            | "V_CVT_F32_UBYTE3",
            "ENC_VOP1",
        ) if a & 511 >= 256 => Some((byte(a >> 17), [Some(a & 511), None, None])),
        ("V_MUL_F32" | "V_MAX_F32", "VOP2_INST_LITERAL") if i.words() == 2 && a & 511 == 255 => {
            Some((byte(a >> 17), [None, Some(256 | (a >> 9 & 255)), None]))
        }
        ("V_SUBREV_F32", "ENC_VOP2") if a & 511 >= 128 => Some((
            byte(a >> 17),
            [Some(a & 511), Some(256 | (a >> 9 & 255)), None],
        )),
        ("V_MOV_B32", "ENC_VOP1") => Some((byte(a >> 17), [Some(a & 511), None, None])),
        ("V_MUL_F32", "ENC_VOP2") => Some((
            byte(a >> 17),
            [Some(a & 511), Some(256 | (a >> 9 & 255)), None],
        )),
        ("V_MAC_F32", "ENC_VOP2") => {
            let dst = byte(a >> 17);
            Some((
                dst,
                [
                    Some(a & 511),
                    Some(256 | (a >> 9 & 255)),
                    Some(256 | dst as u32),
                ],
            ))
        }
        ("V_MAC_F32", "ENC_VOP3") if a & 0xff00 == 0 && b >> 18 == 0 => {
            let dst = byte(a);
            Some((
                dst,
                [Some(b & 511), Some(b >> 9 & 511), Some(256 | dst as u32)],
            ))
        }
        ("V_MAD_F32", "ENC_VOP3") if a & 0xff00 == 0 && b >> 27 == 0 => Some((
            byte(a),
            [Some(b & 511), Some(b >> 9 & 511), Some(b >> 18 & 511)],
        )),
        _ => None,
    }
}
