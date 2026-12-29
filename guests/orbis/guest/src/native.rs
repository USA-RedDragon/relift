//! Closed PS4 and PS5 regions restricted to the common Jaguar and Zen 2 subset.

mod windows;
use crate::{Discovered, Program};
use relift_cpu_x86::native::{Boundary, Plan, outlined_data, outlined_leaves, register_leaf};
use relift_orbis_formats::{elf::PT_LOAD, nid};
use std::fmt::Write as _;
pub use windows::{windows_region, windows_unit};

/// Build a closed entry region and bind each call to its exact import index.
pub fn region(p: &Program, found: &Discovered) -> Result<Plan, String> {
    let entry = p.entry();
    let s = p
        .elf
        .segments
        .iter()
        .find(|s| {
            s.kind == PT_LOAD
                && s.flags & 1 != 0
                && (s.vaddr + p.bias..s.vaddr + p.bias + s.filesz).contains(&entry)
        })
        .ok_or("native-x64-unproved-edge: entry")?;
    if let Some(d) = &p.elf.dynamic {
        for rel in d.rela.iter().chain(&d.jmprel) {
            let at = rel
                .offset
                .checked_add(p.bias)
                .ok_or("native-x64-relocation")?;
            if (0..8).any(|i| p.is_code(at.saturating_add(i))) {
                return Err("native-x64-text-relocation".into());
            }
        }
    }
    let start = (entry - p.base) as usize;
    let end = (s.vaddr + p.bias + s.filesz - p.base) as usize;
    let mut functions = std::collections::BTreeSet::new();
    let mut pending = vec![entry];
    while let Some(at) = pending.pop() {
        if functions.insert(at) {
            let f = found
                .layout
                .functions
                .get(&at)
                .ok_or("native-x64-unproved-edge: function")?;
            if f.kind == relift_analyze::EntryKind::Root(relift_guest::RootKind::Table) {
                return Err("native-x64-unproved-edge: continuation".into());
            }
            pending.extend(f.calls.iter().map(|&(target, _)| target));
        }
    }
    let starts = functions.into_iter().flat_map(|owner| {
        let f = &found.layout.functions[&owner];
        f.pcs()
            .filter(|pc| !f.failed.iter().any(|(bad, _)| pc == bad))
            .map(move |pc| (pc, owner))
    });
    let text = p
        .image
        .get(start..end)
        .ok_or("native-x64-unproved-edge: text")?;
    let import = |slot| {
        let import = p.import_at(slot)?;
        match import.nid.nid {
            n if n == nid("_write") => Some(Boundary::Resume),
            n if n == nid("_exit") => Some(Boundary::Exit),
            _ => None,
        }
    };
    let plain = |addr: u64, width, store| {
        let Some(end) = addr.checked_add(width) else {
            return false;
        };
        let required = if store { 6 } else { 4 };
        p.elf.segments.iter().any(|s| {
            let Some(base) = s.vaddr.checked_add(p.bias) else {
                return false;
            };
            s.kind == PT_LOAD
                && s.flags & (required | 1) == required
                && addr >= base
                && end <= base.saturating_add(s.memsz)
        }) && !p
            .imports
            .iter()
            .any(|i| i.slot < end && i.slot.saturating_add(8) > addr)
    };
    let original = outlined_data(entry, text, starts, import, plain);
    let caller = &found.layout.functions[&entry];
    if original.is_ok()
        || caller.calls.is_empty()
        || !caller.pads.is_empty()
        || !caller.failed.is_empty()
    {
        return original;
    }
    let mut leaves = std::collections::BTreeSet::new();
    for &(target, _) in &caller.calls {
        let f = &found.layout.functions[&target];
        if target < entry
            || target < caller.reach
            || f.reach > p.base + end as u64
            || f.reach < target
            || !f.calls.is_empty()
            || !f.failed.is_empty()
            || !f.pads.is_empty()
            || !register_leaf(
                &text[(target - entry) as usize..(f.reach - entry) as usize],
                target,
                f.pcs(),
            )
        {
            return original;
        }
        leaves.insert(target);
    }
    outlined_leaves(
        entry,
        text,
        caller.pcs().map(|pc| (pc, entry)),
        |slot| import(slot).filter(|kind| *kind == Boundary::Exit),
        plain,
        &leaves,
    )
}

/// Imports run through the existing HLE path with the guest return address on its stack.
pub fn unit(p: &Program, plan: &Plan, id: [u8; 32]) -> String {
    let mut adapter = String::from(
        r#"#include "orbis.h"
#define native_release(addr, size) 0
static int native_place(uint64_t page, const uint8_t *image, size_t size)
{
    rl_vm *vm = rl_orbis_vm();
    rl_vm_block b;
    if (!vm->linked_only || !rl_vm_uniform(vm, page, size, &b) || b.perm != (RL_VM_R | RL_VM_X)) return -1;
    return rl_vm_map_host_file(vm, page, image, size, NULL, 0);
}
static int native_service(rl_ctx *c, uint8_t *mem, uint64_t slot)
{
    uint64_t stub = 0;
    switch (slot) {
"#,
    );
    let mut loads = std::collections::BTreeSet::new();
    for site in &plan.sites {
        if let Some(target) = site.lifted_target()
            && loads.insert(site.arg)
        {
            writeln!(
                adapter,
                r#"    case UINT64_C({:#x}): {{
        const char *trace = getenv("RELIFT_X64_NATIVE_TRACE");
        if (trace && !strcmp(trace, "1")) fputs("native-x64: lifted leaf\n", stderr);
        return rl_x64_native_leaf(c, mem, UINT64_C({target:#x}), rl_orbis_write);
    }}"#,
                site.arg
            )
            .unwrap();
        }
        if let Some((dst, disp)) = site.fs_read()
            && loads.insert(site.arg)
        {
            writeln!(adapter, "    case UINT64_C({:#x}): return rl_orbis_read(c->fs_base + UINT64_C({:#x}), &c->r[{dst}], 8) ? 0 : -1;", site.arg, disp).unwrap();
        }
    }
    for (i, import) in p.imports.iter().enumerate() {
        writeln!(
            adapter,
            "    case UINT64_C({:#x}): stub = rl_orbis_stub_address({i}); break;",
            import.slot
        )
        .unwrap();
    }
    adapter.push_str(
        r#"    default: return -1;
    }
    if (!stub || rl_orbis_ld64(slot) != stub) return -1;
    uint64_t resume = c->pc;
    c->r[RL_X64_RSP] -= 8;
    if (!rl_orbis_write(c->r[RL_X64_RSP], &resume, 8)) return -1;
    c->pc = stub;
    uint64_t to = rl_orbis_miss(c, stub)(c, mem);
    c->pc = resume;
    return to == resume ? 0 : to == RL_PENDING ? RL_PENDING : -1;
}
"#,
    );
    plan.direct_unit(id, &adapter, 0x4000)
}
