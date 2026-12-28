//! Lift RAM code with live operands and a check before every instruction.

use std::collections::BTreeMap;
use std::fmt::Write;

use relift_cpu_z80::{Entry, HALF, SyncPolicy, Z80, opcode_mask};
use relift_emit::{Alternatives, Choice, alt_key};
use relift_genesis_analyze::Code;
use relift_guest::Frontend;
use relift_ir::{Block, Inst, Konst, Next, Op, Value, Width};

use crate::frontend::{Bus, devices};
use crate::{Blocks, Unit, emit_unit};

fn check(block: &mut Block, mask: u32, expected: u32) {
    let constants = [block.pc as u32, mask, expected].map(|n| Inst {
        op: Op::Const(Konst::new(u128::from(n))),
        width: Some(Width::W32),
    });
    let call = Inst {
        op: Op::intrinsic("md_z80_check", vec![Value(0), Value(1), Value(2)]),
        width: None,
    };
    let shift = |v: &Value| Value(v.0 + 4);
    for i in &mut block.insts {
        i.op = i.op.map_values(&shift);
    }
    match &mut block.exit.next {
        Next::Dynamic(v) | Next::Select { cond: v, .. } => *v = shift(v),
        Next::Const(_) => {}
    }
    block.insts.splice(..0, constants.into_iter().chain([call]));
}

pub(crate) fn unit<'a>(
    images: impl IntoIterator<Item = (&'a [u8], &'a Code)>,
    image_id: [u8; 32],
) -> Result<Unit, String> {
    let mut cpu = Z80::new(devices());
    cpu.sync = SyncPolicy::Every;
    cpu.live_operands = true;
    let bus = Bus {
        cpu: &cpu,
        headers: &["md_z80.h"],
        io: ("md_z80_read", "md_z80_write"),
    };
    let mut forms = BTreeMap::<u64, BTreeMap<(u32, u32), [u8; 4]>>::new();
    for (image, code) in images {
        for (&addr, &len) in &code.instructions {
            if addr + u32::from(len) > 0x4000 {
                return Err(format!("Z80 code leaves sound RAM at {addr:#x}"));
            }
            let bytes = std::array::from_fn(|i| image[(addr as usize + i) & 0x1fff]);
            let mut bits = opcode_mask(&bytes).map_err(|e| e.to_string())?;
            if matches!(bytes[0], 0xDD | 0xFD) {
                bits |= 0b10;
            }
            let mask = u32::from_le_bytes(std::array::from_fn(|i| {
                if bits & (1 << i) != 0 { 255 } else { 0 }
            }));
            let raw = u32::from_le_bytes(bytes);
            forms
                .entry(u64::from(addr))
                .or_default()
                .entry((mask, raw & mask))
                .or_insert(bytes);
        }
    }
    let mut blocks = Blocks::new();
    let mut alternatives = BTreeMap::new();
    let mut variants = BTreeMap::new();
    let mut next_half = relift_cpu_z80::ENTRY + 0x100;
    for (&pc, versions) in &forms {
        if versions.len() >= 4096 {
            return Err(format!("too many Z80 opcode variants at {pc:#x}"));
        }
        let mut keys = versions.keys();
        while let Some(&(mask, op)) = keys.next() {
            if keys
                .clone()
                .any(|&(other_mask, other_op)| (op ^ other_op) & (mask & other_mask) == 0)
            {
                return Err(format!("ambiguous Z80 opcode masks at {pc:#x}"));
            }
        }
        let multi = versions.len() > 1;
        let mut at = Alternatives::default();
        let mut choice = Choice::Key(pc);
        if multi {
            let _ = writeln!(
                at.prologue,
                "    const uint32_t z80_op = md_z80_opcode_word(c, {pc});"
            );
        }
        let mut extra = Blocks::new();
        let mut half_used = false;
        for (index, (&(mask, expected), bytes)) in versions.iter().enumerate() {
            let mut block = bus.lift(bytes, pc).map_err(|e| e.message)?;
            let raw = u64::from(u32::from_le_bytes(*bytes));
            if let Next::Select { taken, .. } = &mut block.exit.next
                && *taken == pc | HALF
            {
                let half = bus.lift(bytes, pc | HALF).map_err(|e| e.message)?;
                if half_used {
                    *taken = next_half;
                    next_half += 1;
                }
                half_used = true;
                blocks.insert(*taken, (half, raw));
            }
            if !multi {
                check(&mut block, mask, expected);
            } else {
                at.cond.push(format!(
                    "(z80_op & UINT32_C({mask:#x})) == UINT32_C({expected:#x})"
                ));
            }
            if index == 0 {
                blocks.insert(pc, (block, raw));
            } else {
                let key = alt_key(pc, index as u64);
                extra.insert(key, (block, raw));
                choice = Choice::If {
                    switch: index,
                    on: Box::new(Choice::Key(key)),
                    off: Box::new(choice),
                };
            }
        }
        if multi {
            let _ = writeln!(
                at.prologue,
                "    if (!({})) md_z80_opcode_miss({pc});",
                at.cond.join(" || ")
            );
            at.at.insert(pc, choice);
            alternatives.insert(pc, at);
            variants.insert(pc, extra);
        }
    }
    for entry in [Entry::Nmi, Entry::Im0, Entry::Im1, Entry::Im2] {
        let block = bus.lift(&[0; 4], entry.addr()).map_err(|e| e.message)?;
        blocks.insert(entry.addr(), (block, 0));
    }
    Ok(Unit {
        dir: "z80".into(),
        instructions: forms.len(),
        output: emit_unit(&bus, "md_z80", &blocks, image_id, alternatives, &variants)?,
    })
}
