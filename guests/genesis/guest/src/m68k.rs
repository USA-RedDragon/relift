//! Static 68000 units for a Mega Drive bus.

use std::collections::BTreeMap;

use relift_cpu_m68k::lift::rt::{SITE, XSITE};
use relift_cpu_m68k::{HALT, M68k, SyncPolicy, autovector, entry, site_addr, xsite_addr};
use relift_emit::Output;
use relift_guest::Frontend;
use relift_ir::{Flow, Op};

use crate::frontend::{Bus, devices};
use crate::{Blocks, emit_unit_with_guard};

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
    emit_with_guard(code, name, headers, io, image_id, false)
}

/// Emit the same CPU unit with optional core entry guards. When enabled, a
/// frontend header provides `RL_ENTRY_GUARD` for the guest memory mapping.
///
/// # Errors
/// Returns the address of an invalid or unliftable instruction.
pub fn emit_with_guard(
    code: &BTreeMap<u32, Vec<u8>>,
    name: &str,
    headers: &'static [&'static str],
    io: (&'static str, &'static str),
    image_id: [u8; 32],
    entry_guard: bool,
) -> Result<Output, String> {
    emit_guarded_from(code, name, headers, io, image_id, entry_guard, None)
        .map(|(output, _)| output)
}

/// Emit a RAM-code alternative after the previous unit’s synthetic exception entries.
///
/// # Errors
/// Returns the address of an invalid or unliftable instruction.
pub fn emit_guarded_from(
    code: &BTreeMap<u32, Vec<u8>>,
    name: &str,
    headers: &'static [&'static str],
    io: (&'static str, &'static str),
    image_id: [u8; 32],
    entry_guard: bool,
    next_site: Option<u64>,
) -> Result<(Output, u64), String> {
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
    if next_site.is_none() {
        for pc in [entry(0), entry(24)]
            .into_iter()
            .chain((1..=7).map(autovector))
        {
            insert(&bus, &mut blocks, pc, &[])?;
        }
    }
    let first_site = next_site.unwrap_or(HALT + 1);
    let next_site = first_site + blocks.range(HALT + 1..).count() as u64;
    let output = emit_unit_with_guard(
        &bus,
        name,
        &compact(blocks, first_site)?,
        image_id,
        entry_guard,
    )?;
    Ok((output, next_site))
}

fn target(pc: u64, code: u32) -> u64 {
    if code >= XSITE {
        xsite_addr(pc, code - XSITE)
    } else {
        site_addr(pc, code - SITE)
    }
}

/// The hardware PC is 24 bits. The CPU model also names exception paths
/// above 4 GiB. Pack only those synthetic paths after HALT so the runtime's
/// flat table need not span all their encoded site and subsite numbers.
fn compact(blocks: Blocks, first_site: u64) -> Result<Blocks, String> {
    let names: BTreeMap<_, _> = blocks
        .range(HALT + 1..)
        .zip(first_site..)
        .map(|((&pc, _), id)| (pc, id))
        .collect();
    let mut out = Blocks::new();
    for (pc, (mut block, raw)) in blocks {
        for i in &mut block.insts {
            if let Op::Guard(_, code) = &mut i.op
                && *code >= SITE
            {
                *code = u32::try_from(names[&target(pc, *code)])
                    .map_err(|_| "too many 68000 exception sites")?;
            }
        }
        block.pc = names.get(&pc).copied().unwrap_or(pc);
        out.insert(block.pc, (block, raw));
    }
    Ok(out)
}

fn insert(bus: &Bus<'_>, blocks: &mut Blocks, pc: u64, bytes: &[u8]) -> Result<(), String> {
    if blocks.contains_key(&pc) {
        return Ok(());
    }
    let mut block = bus
        .lift(bytes, pc)
        .map_err(|e| format!("68000 at {pc:#x}: {}", e.message))?;
    if matches!(block.exit.flow, Flow::Call { .. } | Flow::Return)
        && !matches!(bytes, [0x4e, 0x40..=0x4f | 0x73, ..])
    {
        block.exit.flow = Flow::Jump;
    }
    let targets: Vec<_> = block
        .insts
        .iter()
        .filter_map(|i| match i.op {
            Op::Guard(_, code) if code >= SITE => Some(target(pc, code)),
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
