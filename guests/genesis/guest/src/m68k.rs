//! Static 68000 units for a Mega Drive bus.

use std::collections::BTreeMap;

use relift_cpu_m68k::lift::rt::{SITE, XSITE};
use relift_cpu_m68k::{M68k, SyncPolicy, autovector, entry, site_addr, xsite_addr};
use relift_emit::Output;
use relift_guest::Frontend;
use relift_ir::{Flow, Op};

use crate::frontend::{Bus, devices};
use crate::{Blocks, emit_unit};

/// Emit `rl_unit_{name}` from instructions keyed by CPU address. `headers`
/// must declare the 68000 ABI and both `io` functions. Reset, autovectors,
/// and the guard exits of every block get their own dispatch entries.
/// Subroutine returns follow the actual popped PC. RTE returns to the
/// runtime's nested exception or interrupt call. Unknown targets reach the
/// CPU's dispatch miss, never a decoder.
///
/// # Errors
/// Returns the address of an invalid or unliftable instruction.
pub fn emit(
    code: &BTreeMap<u32, Vec<u8>>,
    name: &str,
    headers: &'static [&'static str],
    io: (&'static str, &'static str),
    image_id: [u8; 32],
) -> Result<Output, String> {
    let mut cpu = M68k::new(devices());
    cpu.sync = SyncPolicy::Every;
    let bus = Bus {
        cpu: &cpu,
        headers,
        io,
    };
    let mut blocks = Blocks::new();
    for (&pc, bytes) in code {
        if pc >= 0x100_0000 {
            return Err(format!("68000 code outside bus at {pc:#x}"));
        }
        insert(&bus, &mut blocks, u64::from(pc), bytes)?;
    }
    for pc in [entry(0), entry(24)]
        .into_iter()
        .chain((1..=7).map(autovector))
    {
        insert(&bus, &mut blocks, pc, &[])?;
    }
    emit_unit(&bus, name, &blocks, image_id)
}

fn insert(bus: &Bus<'_>, blocks: &mut Blocks, pc: u64, bytes: &[u8]) -> Result<(), String> {
    if blocks.contains_key(&pc) {
        return Ok(());
    }
    let mut block = bus
        .lift(bytes, pc)
        .map_err(|e| format!("68000 at {pc:#x}: {}", e.message))?;
    if matches!(block.exit.flow, Flow::Call { .. } | Flow::Return)
        && !bytes.starts_with(&[0x4e, 0x73])
    {
        block.exit.flow = Flow::Jump;
    }
    let targets: Vec<_> = block
        .insts
        .iter()
        .filter_map(|i| match i.op {
            Op::Guard(_, code) if code >= XSITE => Some(xsite_addr(pc, code - XSITE)),
            Op::Guard(_, code) if code >= SITE => Some(site_addr(pc, code - SITE)),
            _ => None,
        })
        .collect();
    let raw = bytes
        .iter()
        .take(8)
        .fold(0u64, |v, b| v << 8 | u64::from(*b));
    blocks.insert(pc, (block, raw));
    for target in targets {
        insert(bus, blocks, target, bytes)?;
    }
    Ok(())
}
