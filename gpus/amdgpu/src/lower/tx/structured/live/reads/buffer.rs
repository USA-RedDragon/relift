//! Narrow raw MUBUF reads use the ISA element width for guest bounds,
//! but the entire backing word for the immutable range and descriptor.

use super::{Kind, POLICY, Read, Res, Tx, guard, op, preflight, reject, scalar, stop};
use crate::lower::vmem::Buf;

#[derive(Clone, Copy)]
pub(super) struct Element {
    bytes: u32,
    extend: u16,
}

pub(super) fn shape(name: &str) -> Res<(Kind, u32)> {
    const LOADS: [(&str, u32, u16); 4] = [
        ("BUFFER_LOAD_UBYTE", 1, op::SHIFT_RIGHT_LOGICAL),
        ("BUFFER_LOAD_SBYTE", 1, op::SHIFT_RIGHT_ARITHMETIC),
        ("BUFFER_LOAD_USHORT", 2, op::SHIFT_RIGHT_LOGICAL),
        ("BUFFER_LOAD_SSHORT", 2, op::SHIFT_RIGHT_ARITHMETIC),
    ];
    for (opcode, bytes, extend) in LOADS {
        if name == opcode {
            return Ok((Kind::Subword(Element { bytes, extend }), 1));
        }
    }
    Err(stop(if name.starts_with("BUFFER_STORE_") {
        "PIX1 MUBUF store"
    } else if name.starts_with("BUFFER_ATOMIC_") {
        "PIX1 MUBUF atomic"
    } else if name.contains("D16") {
        "PIX1 MUBUF D16"
    } else {
        "PIX1 MUBUF opcode"
    }))
}

impl Read {
    pub(super) fn subword(
        &self,
        t: &mut Tx,
        fault: u32,
        lane: u32,
        buf: Buf,
        d: scalar::Descriptor,
        element: Element,
    ) -> Res<()> {
        let size = t.cu(element.bytes);
        let yes = t.m.c_bool(true);
        let (addr, fetch) = t.formatted_address(&buf, lane, size, yes, true);
        let lo = t.lo(addr);
        if element.bytes == 2 {
            let odd = t.opk(op::BITWISE_AND, lo, 1);
            let odd = t.nz(odd);
            let bad = t.and_b(fetch, odd);
            reject(t, fault, bad, POLICY);
        }
        let start = t.opk64(op::BITWISE_AND, addr, !3);
        let four = t.cu(4);
        let at = preflight(t, fault, d, start, four, fetch);
        guard(t, fault, |t| {
            let word = t.window_load(at, fetch);
            let within = t.opk(op::BITWISE_AND, lo, 3);
            let shift = t.opk(op::SHIFT_LEFT_LOGICAL, within, 3);
            let value = t.op(op::SHIFT_RIGHT_LOGICAL, word, shift);
            let pad = 32 - element.bytes * 8;
            let high = t.opk(op::SHIFT_LEFT_LOGICAL, value, pad);
            let extended = t.opk(element.extend, high, pad);
            t.set_vreg(self.dst, lane, extended);
            Ok(())
        })
    }
}
