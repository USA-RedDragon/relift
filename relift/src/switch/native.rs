//! `relift build --emit.exec native|both` for a Switch program: the native patch table of every module
//! (`relift_cpu_arm64::native`) written as `program_native.c`, the module table `rl_program_native` that
//! `rl_switch_set_native` takes.

use relift_cpu_arm64::native::{Entry, Host, build_hooked};
use relift_native::{CTypes, Coverage, Exec, Report, emit_c};
use relift_switch::program::{Placed, load_size};

/// The name of the module table and its length in `program_native.c`.
pub const TABLE: &str = "rl_program_native";

/// The build's `emit.exec` for a Switch program.
///
/// # Errors
///
/// The setting is not one of `lifted`, `native`, `both`.
pub fn exec_mode(setting: &str) -> Result<Exec, String> {
    let e = Exec::parse(setting).map_err(|e| format!("emit.{e}"))?;
    Ok(e)
}

/// What the native step made.
pub struct Native {
    /// The C file.
    pub c: String,
    /// Per module (name, report).
    pub reports: Vec<(String, Report)>,
    /// Per module, the island's (offset from the module base, size in bytes).
    pub layouts: Vec<(u64, u64)>,
}

/// One host call a patched function entry runs: the C symbol of an `rl_arm64_native_hook_fn` and its kind.
pub struct HookSpec {
    /// The C function's name, defined by the runtime or the game's hook code.
    pub symbol: String,
    /// Remaining bundled hooks at the same entry, in mod order.
    pub chain: Vec<String>,
    /// A replaced export (true) or an entry hook (false).
    pub replace: bool,
}

/// One function entry a build selected for a host call in one module.
pub struct Selected {
    /// Module offset of the function's first word.
    pub off: u64,
    /// The C symbol of the host function (`RL_FN_OVERRIDE`'s `host_fn`, or an `RL_HOOK_ENTRY` unit).
    pub symbol: String,
    /// A replaced function (true: `RL_FN_OVERRIDE`) or an entry hook (false: `RL_HOOK_ENTRY`).
    pub replace: bool,
}

/// The per-module entry lists and the one hook table for `selected[i]` = module `i`'s selections. The table
/// holds each (symbol, replace) pair once, in first-use order; an `Entry.index` is the position in it.
pub fn entries_from_selected(selected: &[Vec<Selected>]) -> (Vec<Vec<Entry>>, Vec<HookSpec>) {
    let mut hooks: Vec<HookSpec> = Vec::new();
    let mut entries = Vec::new();
    for m in selected {
        let mut list: Vec<Entry> = Vec::new();
        for s in m {
            if !s.replace
                && let Some(e) = list.iter().find(|e| e.off == s.off && !e.replace)
            {
                hooks[e.index as usize].chain.push(s.symbol.clone());
                continue;
            }
            let index = hooks
                .iter()
                .position(|h| h.symbol == s.symbol && h.replace == s.replace)
                .unwrap_or_else(|| {
                    hooks.push(HookSpec {
                        symbol: s.symbol.clone(),
                        chain: Vec::new(),
                        replace: s.replace,
                    });
                    hooks.len() - 1
                });
            list.push(Entry {
                off: s.off,
                index: index as u32,
                replace: s.replace,
            });
        }
        list.sort_by_key(|e| e.off);
        entries.push(list);
    }
    (entries, hooks)
}

/// `program_native.c` for `placed` with no hooked entries: `rl_program_native_install` passes no host call table.
///
/// # Errors
///
/// A module whose stub would be out of branch range of its site, or a `coverage` of the wrong length.
pub fn native_c(placed: &[Placed], coverage: &[Coverage]) -> Result<Native, String> {
    native_hooked_c(placed, coverage, &[], &[])
}

/// `program_native.c` for `placed`, patching only the words inside `coverage[i]` (offsets from module `i`'s base)
/// and the function entries `entries[i]` (an empty or short list means none), with `hooks` as the host call table
/// the entries index. `rl_program_native_install(origin)` hands both to `rl_switch_set_native`.
///
/// # Errors
///
/// A module whose stub would be out of branch range of its site, a `coverage` of the wrong length, more entry
/// lists than modules, or an entry whose hook index is not in `hooks`.
pub fn native_hooked_c(
    placed: &[Placed],
    coverage: &[Coverage],
    entries: &[Vec<Entry>],
    hooks: &[HookSpec],
) -> Result<Native, String> {
    if placed.len() != coverage.len() {
        return Err(format!(
            "native: {} modules but {} coverage lists",
            placed.len(),
            coverage.len()
        ));
    }
    if entries.len() > placed.len() {
        return Err(format!(
            "native: {} entry lists for {} modules",
            entries.len(),
            placed.len()
        ));
    }
    let mut modules = Vec::new();
    let mut reports = Vec::new();
    // Modules are packed with no gaps (rtld's bss ends where main starts), so an island right after its own
    // module's bss lands in the next module. Every island goes above the highest module end, after earlier islands.
    let mut free = placed
        .iter()
        .map(|p| p.base + load_size(&p.nso))
        .max()
        .unwrap_or(0);
    for (i, (p, cov)) in placed.iter().zip(coverage).enumerate() {
        let text = &p.nso.segments[0];
        let range =
            u64::from(text.memory_offset)..u64::from(text.memory_offset) + u64::from(text.size);
        let es = entries.get(i).map_or(&[][..], Vec::as_slice);
        if let Some(e) = es.iter().find(|e| e.index as usize >= hooks.len()) {
            return Err(format!(
                "native: module {}: entry at {:#x} names hook {} but the table has {}",
                p.name,
                e.off,
                e.index,
                hooks.len()
            ));
        }
        let end = free.max(p.base + load_size(&p.nso)) - p.base;
        let m = build_hooked(&p.nso.image, range, end, cov, Host::Linux, es)
            .map_err(|e| format!("native: module {}: {e}", p.name))?;
        free = p.base + m.layout.island_off + m.island.len() as u64;
        reports.push((p.name.clone(), m.report.clone()));
        modules.push(m);
    }
    let mut c = String::from(
        "/* Generated by relift build (emit.exec): the native patch table of every module. */\n#include <stdint.h>\n#include <relift/arm64/native.h>\n#include \"loader.h\"\n",
    );
    c.push_str(&emit_c(
        &modules,
        TABLE,
        CTypes {
            site: "rl_arm64_native_site",
            module: "rl_switch_native_module",
        },
    ));
    c.push_str(&format!(
        "const uint32_t {TABLE}_count = {}u;\n",
        modules.len()
    ));
    let (table, count) = if hooks.is_empty() {
        ("NULL".to_string(), "0".to_string())
    } else {
        // Overrides return x0. Bundled entries instead return an int indicating
        // rl_return; the generated mod has already written the result registers.
        for (n, h) in hooks.iter().enumerate() {
            let ret = if h.replace { "uint64_t" } else { "int" };
            let mut calls = Vec::new();
            for sym in std::iter::once(&h.symbol).chain(&h.chain) {
                c.push_str(&format!("extern {ret} {sym}(rl_ctx *c, uint8_t *mem);\n"));
                calls.push(format!("{sym}(c, mem)"));
            }
            c.push_str(&format!(
                "static uint64_t rl_native_thunk{n}(rl_ctx *c, uint8_t *mem, void *user) {{ (void)user; return {}; }}\n",
                calls.join(" || ")
            ));
        }

        c.push_str(&format!(
            "const rl_arm64_native_hook {TABLE}_hooks[] = {{\n"
        ));
        for (n, h) in hooks.iter().enumerate() {
            c.push_str(&format!(
                "    {{ rl_native_thunk{n}, NULL, {} }},\n",
                if h.replace {
                    "RL_NATIVE_REPLACE"
                } else {
                    "RL_NATIVE_MOD"
                }
            ));
        }
        c.push_str("};\n");
        c.push_str(&format!(
            "const uint32_t {TABLE}_hook_count = {}u;\n",
            hooks.len()
        ));
        (format!("{TABLE}_hooks"), format!("{TABLE}_hook_count"))
    };
    c.push_str(&format!(
        "int {TABLE}_install(uint64_t origin) {{\n    return rl_switch_set_native({TABLE}, {TABLE}_count, origin, {table}, {count});\n}}\n"
    ));
    let layouts = modules
        .iter()
        .map(|m| (m.layout.island_off, m.island.len() as u64))
        .collect();
    Ok(Native {
        c,
        reports,
        layouts,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use relift_switch_formats::nso::{Nso, NsoSpec, build as build_nso};

    fn placed(text: &[u32]) -> Placed {
        let bytes: Vec<u8> = text.iter().flat_map(|w| w.to_le_bytes()).collect();
        let nso = Nso::parse(&build_nso(&NsoSpec {
            text: bytes,
            rodata: vec![0; 16],
            data: vec![0; 16],
            bss: 0x100,
            ..NsoSpec::default()
        }))
        .unwrap();
        Placed {
            name: "main".into(),
            base: 0x8000000,
            nso,
        }
    }

    const SVC1: u32 = 0xD400_0021;
    const RET: u32 = 0xD65F_03C0;

    #[test]
    fn a_covered_svc_becomes_a_branch_and_a_site_in_the_module_table() {
        let p = placed(&[SVC1, RET]);
        let n = native_c(&[p], &[Coverage::new(std::iter::once(0..8))]).unwrap();
        assert!(
            n.c.contains("const rl_switch_native_module rl_program_native[] = {"),
            "{}",
            n.c
        );
        assert!(n.c.contains("const uint32_t rl_program_native_count = 1u;"));
        assert!(n.c.contains("native_text0[]"));
        assert_eq!(n.reports[0].0, "main");
        assert_eq!(n.reports[0].1.patched_of("svc"), 1);
        assert!(n.reports[0].1.uncovered.is_empty());
    }

    /// rtld-sized module packed right below main (FE: rtld 0x20000 bytes, main at base + 0x20000): no island may
    /// land inside another module's guest range or another island.
    #[test]
    fn islands_never_overlap_the_next_modules_range() {
        let mut rtld = placed(&[SVC1, RET]);
        rtld.name = "rtld".into();
        let mut main = placed(&[SVC1, RET]);
        main.base = rtld.base + load_size(&rtld.nso);
        let mods = [rtld, main];
        let n = native_c(
            &mods,
            &[
                Coverage::new(std::iter::once(0..8)),
                Coverage::new(std::iter::once(0..8)),
            ],
        )
        .unwrap();
        let mut ranges: Vec<(u64, u64)> = mods
            .iter()
            .map(|p| (p.base, p.base + load_size(&p.nso)))
            .collect();
        for (p, l) in mods.iter().zip(&n.layouts) {
            ranges.push((p.base + l.0, p.base + l.0 + l.1));
        }
        for (i, a) in ranges.iter().enumerate() {
            for b in &ranges[i + 1..] {
                assert!(a.1 <= b.0 || b.1 <= a.0, "{a:#x?} overlaps {b:#x?}");
            }
        }
    }

    #[test]
    fn an_svc_outside_the_coverage_is_reported_and_left_alone() {
        let p = placed(&[RET, SVC1]);
        let n = native_c(&[p], &[Coverage::new(std::iter::once(0..4))]).unwrap();
        assert_eq!(n.reports[0].1.patched_of("svc"), 0);
        assert_eq!(n.reports[0].1.uncovered, vec![(4, "svc".to_string())]);
    }

    #[test]
    fn the_exec_setting_accepts_lifted_native_and_both_and_refuses_junk() {
        assert_eq!(exec_mode("lifted"), Ok(Exec::Lifted));
        assert_eq!(exec_mode("both"), Ok(Exec::Both));
        assert_eq!(exec_mode("native").unwrap(), Exec::Native);
        assert!(exec_mode("jit").unwrap_err().contains("emit.exec"));
    }

    #[test]
    fn a_coverage_list_per_module_is_required() {
        let p = placed(&[RET]);
        assert!(native_c(&[p], &[]).is_err());
    }

    #[test]
    fn hooked_modules_emit_entry_sites_a_hook_table_and_the_five_argument_install() {
        let p = placed(&[RET, RET]);
        let hooks = [
            HookSpec {
                symbol: "rl_arm64_memmove".into(),
                chain: vec![],
                replace: true,
            },
            HookSpec {
                symbol: "rl_hook_test".into(),
                chain: vec!["rl_hook_next".into()],
                replace: false,
            },
        ];
        let entries = [vec![
            Entry {
                off: 0,
                index: 1,
                replace: false,
            },
            Entry {
                off: 4,
                index: 0,
                replace: true,
            },
        ]];
        let n = native_hooked_c(
            &[p],
            &[Coverage::new(std::iter::once(0..8))],
            &entries,
            &hooks,
        )
        .unwrap();
        if let Ok(path) = std::env::var("RELIFT_TEST_DUMP_NATIVE_C") {
            relift_cache::write_if_changed(std::path::Path::new(&path), n.c.as_bytes()).unwrap();
        }
        // Entry sites: kind 7 with the hook index as arg.
        assert!(n.c.contains("{ 7u, 0x1u, UINT64_C(0x0),"), "{}", n.c);
        assert!(n.c.contains("{ 7u, 0x0u, UINT64_C(0x4),"), "{}", n.c);
        assert!(
            n.c.contains("uint64_t rl_arm64_memmove(rl_ctx *c, uint8_t *mem);"),
            "{}",
            n.c
        );
        assert!(
            n.c.contains("const rl_arm64_native_hook rl_program_native_hooks[] = {"),
            "{}",
            n.c
        );
        let t = n.c.split("rl_program_native_hooks[] = {").nth(1).unwrap();
        let (a, b) = (t.find("thunk0").unwrap(), t.find("thunk1").unwrap());
        assert!(a < b);
        assert!(
            t.contains("{ rl_native_thunk0, NULL, RL_NATIVE_REPLACE }")
                && t.contains("{ rl_native_thunk1, NULL, RL_NATIVE_MOD }")
                && n.c.contains("extern int rl_hook_test(")
                && n.c
                    .contains("return rl_hook_test(c, mem) || rl_hook_next(c, mem);"),
            "{t}"
        );
        assert!(n.c.contains("const uint32_t rl_program_native_hook_count = 2u;"));
        assert!(
            n.c.contains("rl_switch_set_native(rl_program_native, rl_program_native_count, origin, rl_program_native_hooks, rl_program_native_hook_count)"),
            "{}", n.c
        );
    }

    #[test]
    fn without_hooks_the_install_passes_a_null_table_and_zero_count() {
        let p = placed(&[SVC1, RET]);
        let n = native_c(&[p], &[Coverage::new(std::iter::once(0..8))]).unwrap();
        if let Ok(path) = std::env::var("RELIFT_TEST_DUMP_NATIVE_C_PLAIN") {
            relift_cache::write_if_changed(std::path::Path::new(&path), n.c.as_bytes()).unwrap();
        }
        assert!(!n.c.contains("{ 7u,"));
        assert!(
            n.c.contains(
                "rl_switch_set_native(rl_program_native, rl_program_native_count, origin, NULL, 0)"
            ),
            "{}",
            n.c
        );
        assert!(!n.c.contains("rl_program_native_hooks"));
    }

    #[test]
    fn an_entry_naming_a_hook_that_is_not_in_the_table_is_refused() {
        let p = placed(&[RET]);
        let entries = [vec![Entry {
            off: 0,
            index: 0,
            replace: false,
        }]];
        assert!(
            native_hooked_c(&[p], &[Coverage::new(std::iter::once(0..4))], &entries, &[]).is_err()
        );
    }

    #[test]
    fn selected_entries_map_each_index_to_its_symbol() {
        let sel = |off, sym: &str, replace| Selected {
            off,
            symbol: sym.into(),
            replace,
        };
        let selected = vec![
            vec![
                sel(0x40, "memcpy_host", true),
                sel(0x10, "rl_hook_0_entry_main_0x10", false),
            ],
            vec![
                sel(0x80, "memcpy_host", true),
                sel(0x20, "memset_host", true),
            ],
        ];
        let (entries, hooks) = entries_from_selected(&selected);
        let syms: Vec<(&str, bool)> = hooks
            .iter()
            .map(|h| (h.symbol.as_str(), h.replace))
            .collect();
        assert_eq!(
            syms,
            [
                ("memcpy_host", true),
                ("rl_hook_0_entry_main_0x10", false),
                ("memset_host", true)
            ]
        );
        for (m, list) in entries.iter().enumerate() {
            for e in list {
                let want = selected[m].iter().find(|s| s.off == e.off).unwrap();
                assert_eq!(hooks[e.index as usize].symbol, want.symbol);
                assert_eq!(hooks[e.index as usize].replace, e.replace);
            }
        }
        assert_eq!(
            entries[0].iter().map(|e| e.off).collect::<Vec<_>>(),
            [0x10, 0x40]
        );
        assert_eq!(entries[0][1].index, 0);
        assert_eq!(entries[1][1].index, 0);
    }
}
