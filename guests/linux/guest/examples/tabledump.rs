//! `tabledump [--transfers] FILE...`: discovers each ELF executable and
//! prints its function entries and every jump table, one line each,
//! sorted, so two analyzers' outputs can be compared with diff.
//! `--transfers` also reports indirect sites and accepts a dynamic image
//! at its file addresses without requiring providers or claiming a binding.

use std::collections::BTreeMap;

use relift_analyze::{Analysis, discover, slot_uses, unresolved_transfers};
use relift_linux::cpu::Arch;
use relift_linux::lift;
use relift_linux::program::{self, Input, Placed, Role};
use relift_objfile::{Binding, Object, RelocKind, SymbolKind, elf};

fn loader_slots(o: &Object) -> BTreeMap<u64, &str> {
    let mut slots = BTreeMap::new();
    for r in &o.relocations {
        let name = o.relocation_symbol(r).filter(|s| {
            matches!(r.kind, RelocKind::GlobalData | RelocKind::JumpSlot)
                && r.addend == 0
                && !s.defined
                && s.bind != Binding::Local
                && s.kind == SymbolKind::Function
                && !s.name.is_empty()
        });
        slots
            .entry(r.offset)
            .and_modify(|v| *v = None)
            .or_insert(name);
    }
    slots
        .into_iter()
        .filter_map(|(addr, s)| Some((addr, s?.name.as_str())))
        .collect()
}

fn report(name: &str, o: &Object, analysis: &Analysis) {
    let slots = loader_slots(o);
    let addrs = slots.keys().copied().collect();
    let mut loader = 0;
    let mut total = 0;
    for f in analysis.functions.values() {
        let sites = unresolved_transfers(f, &[]);
        if sites.is_empty() {
            continue;
        }
        total += sites.len();
        let via = slot_uses(f, &addrs, o.word_size.bytes()).transfers;
        for site in sites {
            let at = site.pc;
            let entry = f.entry;
            if let Some(symbol) = via.get(&at).and_then(|addr| slots.get(addr)) {
                loader += 1;
                println!("{name} transfer {entry:#x} {at:#x} loader-mediated {symbol}");
            } else {
                println!("{name} transfer {entry:#x} {at:#x} unresolved");
            }
        }
    }
    let unresolved = total - loader;
    println!("{name} transfers loader-mediated={loader} unresolved={unresolved} total={total}");
}

fn place(input: Input, transfers: bool) -> Option<(Arch, Placed)> {
    if transfers {
        let object = elf::parse(&input.bytes).ok()?;
        if object.interpreter.is_some()
            || object
                .dynamic
                .as_ref()
                .is_some_and(|d| !d.needed.is_empty())
        {
            let arch = Arch::of(object.machine)?;
            let image = object.image(arch.address_limit()).ok()?;
            return Some((
                arch,
                Placed {
                    name: input.name,
                    role: input.role,
                    paths: input.paths,
                    file_len: input.bytes.len(),
                    file: input.bytes,
                    align: object.segments.iter().map(|s| s.align).max()?,
                    object,
                    image,
                },
            ));
        }
    }
    let p = program::place(vec![input], Vec::new()).ok()?;
    Some((p.arch, p.modules.into_iter().next()?))
}

fn main() {
    let mut paths = std::env::args().skip(1).peekable();
    let transfers = paths.next_if(|arg| arg == "--transfers").is_some();
    for path in paths {
        let bytes = std::fs::read(&path).expect("read");
        let input = Input {
            name: path.clone(),
            role: Role::Main,
            paths: Vec::new(),
            bytes,
        };
        let Some((arch, placed)) = place(input, transfers) else {
            println!("{path}: not placed");
            continue;
        };
        let m = program::module(&placed);
        let a = match arch {
            relift_linux::cpu::Arch::X64 => discover(&lift::frontend_x64(), &m),
            relift_linux::cpu::Arch::Aarch64 => {
                discover(&lift::frontend(relift_linux::cpu::GuestCpu::CortexA57), &m)
            }
            relift_linux::cpu::Arch::I386 => discover(&lift::frontend_i386(), &m),
            relift_linux::cpu::Arch::Ppc => discover(&lift::frontend_ppc(), &m),
            relift_linux::cpu::Arch::Riscv64 => discover(&relift_linux::riscv::RV64, &m),
            relift_linux::cpu::Arch::Riscv32 => discover(&relift_linux::riscv::RV32, &m),
            relift_linux::cpu::Arch::MipsO32
            | relift_linux::cpu::Arch::MipsO32El
            | relift_linux::cpu::Arch::MipsN32
            | relift_linux::cpu::Arch::MipsN32El
            | relift_linux::cpu::Arch::MipsN64
            | relift_linux::cpu::Arch::MipsN64El => {
                discover(&relift_linux::mips::Mips::for_object(&placed.object), &m)
            }
            relift_linux::cpu::Arch::Arm => discover(&relift_linux::arm::ArmLinux::default(), &m),
        };
        let name = path.rsplit('/').next().unwrap_or(&path);
        for (e, f) in &a.functions {
            println!("{name} fn {e:#x}");
            for (j, t) in &f.tables {
                let ts: Vec<String> = t.iter().map(|x| format!("{x:#x}")).collect();
                println!("{name} table {e:#x} {j:#x} [{}]", ts.join(" "));
            }
        }
        if transfers {
            report(name, &placed.object, &a);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use relift_objfile::{RelocTable, Relocation, Symbol};

    #[test]
    fn only_unambiguous_import_relocations_name_a_loader_slot() {
        let mut o = elf::parse(include_bytes!(
            "../../../../core/objfile/tests/fixtures/elf64x/tiny64"
        ))
        .unwrap();
        let sym = Symbol {
            name: "absent".into(),
            value: 0,
            size: 0,
            kind: SymbolKind::Function,
            bind: Binding::Global,
            defined: false,
        };
        o.dynamic_symbols = vec![sym; 5];
        o.dynamic_symbols[2].defined = true;
        o.dynamic_symbols[2].bind = Binding::Local;
        o.dynamic_symbols[3].defined = true;
        o.dynamic_symbols[4].name.clear();
        let slot = |offset, symbol| Relocation {
            offset,
            symbol,
            kind: RelocKind::GlobalData,
            addend: 0,
            table: RelocTable::Addend,
        };
        o.relocations = vec![
            slot(8, Some(1)),
            slot(16, Some(2)),
            slot(24, Some(3)),
            slot(32, None),
            slot(40, Some(4)),
            slot(48, Some(99)),
            slot(56, Some(1)),
            slot(56, Some(3)),
            Relocation {
                kind: RelocKind::Relative,
                ..slot(64, Some(1))
            },
            Relocation {
                kind: RelocKind::JumpSlot,
                ..slot(72, Some(1))
            },
        ];
        assert_eq!(
            loader_slots(&o),
            BTreeMap::from([(8, "absent"), (72, "absent")])
        );
    }
}
