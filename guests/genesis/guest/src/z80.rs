//! Lift RAM code with live operands and a check before every instruction.

use std::collections::BTreeMap;

use relift_cpu_z80::{Entry, HALF, SyncPolicy, Z80, opcode_mask};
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
    let mut blocks = Blocks::new();
    let mut forms = BTreeMap::new();
    for (image, code) in images {
        for (&addr, &len) in &code.instructions {
            if addr + u32::from(len) > 0x4000 {
                return Err(format!("Z80 code leaves sound RAM at {addr:#x}"));
            }
            let pc = u64::from(addr);
            let bytes = std::array::from_fn(|i| image[(addr as usize + i) & 0x1fff]);
            let bits = opcode_mask(&bytes).map_err(|e| e.to_string())?;
            let mask = u32::from_le_bytes(std::array::from_fn(|i| {
                if bits & (1 << i) != 0 { 255 } else { 0 }
            }));
            let raw = u32::from_le_bytes(bytes);
            let form = (mask, raw & mask);
            if let Some(old) = forms.insert(pc, form) {
                if old != form {
                    return Err(format!("conflicting Z80 upload opcodes at {pc:#x}"));
                }
                continue;
            }
            let mut block = bus.lift(&bytes, pc).map_err(|e| e.message)?;
            if matches!(block.exit.next, Next::Select { taken, .. } if taken == pc | HALF) {
                let half = bus.lift(&bytes, pc | HALF).map_err(|e| e.message)?;
                blocks.insert(pc | HALF, (half, u64::from(raw)));
            }
            check(&mut block, mask, raw & mask);
            blocks.insert(pc, (block, u64::from(raw)));
        }
    }
    for entry in [Entry::Nmi, Entry::Im0, Entry::Im1, Entry::Im2] {
        let block = bus.lift(&[0; 4], entry.addr()).map_err(|e| e.message)?;
        blocks.insert(entry.addr(), (block, 0));
    }
    Ok(Unit {
        dir: "z80".into(),
        instructions: forms.len(),
        output: emit_unit(&bus, "md_z80", &blocks, image_id)?,
    })
}
