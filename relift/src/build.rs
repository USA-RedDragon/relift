//! `relift build` and `relift run`: lift, emit and compile the project's
//! modules for this host, then run the result.

use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};
use std::sync::Arc;

use relift_analyze::{EntryKind, Insn, Outline, Progress};
use relift_build::{BuildOptions, COLD_SCRIPT, Compile, Event, Plan};
use relift_cpu_arm64::cpu::Cpu;
use relift_cpu_arm64::frontend::Arm64;
use relift_guest::{Frontend, Root, RootKind};
use relift_progress::{Line, Metrics, Paint, Verbosity, count, duration, noun};
use relift_switch::program::{self, Placed};
use relift_switch_formats::npdm::Npdm;
use relift_switch_formats::nso::Nso;

use crate::hints::Hint;
use crate::import::{BoxError, cache_root};
use crate::mods::alts::ModulePlan;
use crate::mods::stage::{Analyzed, Found, Input, Stage};
use crate::settings::Settings;
use crate::switch::build::SWITCH_LAYERS;
use crate::ui::Ui;

mod web;

/// The runtime sources embedded for use outside a development checkout.
pub(crate) const RUNTIME_PACK: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/runtime.pack"));
const HAS_EMBEDDED_RUST_NOTICES: bool =
    !include_bytes!(concat!(env!("OUT_DIR"), "/cli-RUST-NOTICES.txt")).is_empty();

fn read_toml(path: &Path) -> Result<toml::Table, BoxError> {
    let text = std::fs::read_to_string(path).map_err(|e| format!("{}: {e}", path.display()))?;
    text.parse::<toml::Table>()
        .map_err(|e| format!("{}: {e}", path.display()).into())
}

/// The import directory relift.toml in the working directory names.
pub(crate) fn import_dir(settings: &Settings) -> Result<PathBuf, BoxError> {
    let game = crate::projectfile::merged(Path::new("relift.toml"))?;
    crate::import::import_dir_of(settings, game.get("game").and_then(|g| g.as_table()))
}

/// The modules of an import in load order, named, with its NPDM.
type Loaded = (Vec<(String, Nso)>, Option<Npdm>);

/// The modules of the import in load order, with the NPDM.
pub(crate) fn load(import: &Path) -> Result<Loaded, BoxError> {
    let (mods, npdm) = load_slots(import)?;
    Ok((mods.into_iter().map(|m| (m.name, m.nso)).collect(), npdm))
}

/// As [`load`], with each module's exefs slot.
pub(crate) fn load_slots(
    import: &Path,
) -> Result<(Vec<crate::mods::user::Loaded>, Option<Npdm>), BoxError> {
    let table = read_toml(&import.join("modules.toml"))?;
    let mut mods = Vec::new();
    for m in table
        .get("module")
        .and_then(|m| m.as_array())
        .ok_or("modules.toml lists no module")?
    {
        let field = |k: &str| m.get(k).and_then(|v| v.as_str()).unwrap_or_default();
        let path = import.join(field("path"));
        let bytes = std::fs::read(&path).map_err(|e| format!("{}: {e}", path.display()))?;
        let nso = Nso::parse(&bytes).map_err(|e| format!("{}: {e}", path.display()))?;
        mods.push(crate::mods::user::Loaded {
            slot: field("slot").to_string(),
            name: field("name").to_string(),
            nso,
        });
    }
    mods.sort_by_key(|m| program::load_rank(&m.slot));
    Ok((mods, read_npdm(import)))
}

/// The import's `main.npdm`, if it has one that parses.
fn read_npdm(import: &Path) -> Option<Npdm> {
    std::fs::read(import.join("exefs").join("main.npdm"))
        .ok()
        .and_then(|b| Npdm::parse(&b).ok())
}

/// The CPU of a program with the NPDM `npdm` ([`relift_switch::cpu::cpu`]),
/// on the console `game.console` of `game` names when it names one
/// (`switch` or `switch2`): the choice for a program without an NPDM, or
/// with one that does not tell.
pub(crate) fn program_cpu(npdm: Option<&Npdm>, game: &toml::Table) -> Result<Cpu, BoxError> {
    Ok(relift_switch::cpu::cpu(npdm, game_console(game)?)?)
}

/// The console of a program with the NPDM `npdm`
/// ([`relift_switch::cpu::program_console`]), with `game.console` of `game`.
pub(crate) fn program_console(
    npdm: Option<&Npdm>,
    game: &toml::Table,
) -> Result<relift_switch::cpu::Console, BoxError> {
    Ok(relift_switch::cpu::program_console(
        npdm,
        game_console(game)?,
    ))
}

fn application_memory_mib(game: &toml::Table) -> Result<u32, BoxError> {
    let Some(value) = game
        .get("game")
        .and_then(|g| g.get("application-memory-mib"))
    else {
        return Ok(0);
    };
    value
        .as_integer()
        .and_then(|n| u32::try_from(n).ok())
        .filter(|&n| n != 0)
        .ok_or_else(|| {
            "relift.toml: game.application-memory-mib must be a positive whole MiB count".into()
        })
}

/// The console `game.console` of `game` names, if any.
fn game_console(game: &toml::Table) -> Result<Option<relift_switch::cpu::Console>, BoxError> {
    Ok(match game.get("game").and_then(|g| g.get("console")) {
        None => None,
        Some(v) => {
            let name = v.as_str().unwrap_or_default();
            Some(relift_switch::cpu::Console::from_name(name).ok_or_else(|| {
                format!("relift.toml: game.console is {v}, not \"switch\" or \"switch2\"")
            })?)
        }
    })
}

/// The CPU of the project's program ([`program_cpu`]), from the import
/// `relift.toml` in the working directory names.
pub(crate) fn project_cpu(settings: &Settings) -> Result<Cpu, BoxError> {
    let import = import_dir(settings)?;
    program_cpu(
        read_npdm(&import).as_ref(),
        &crate::projectfile::merged(Path::new("relift.toml"))?,
    )
}

fn c_ident(s: &str) -> String {
    s.chars()
        .map(|c| if c.is_ascii_alphanumeric() { c } else { '_' })
        .collect()
}

/// What lifting and emitting the modules gave.
struct Emitted {
    files: Vec<PathBuf>,
    units: Vec<String>,
    functions: usize,
    unlifted: usize,
    unlifted_list: String,
    /// The instructions that lift to the undefined-instruction trap, in
    /// the format of `unlifted_list` ([`undefined_lines`]).
    undefined_list: String,
    /// Which functions produce FPSR flags.
    fpsr: crate::a64::fpflags::Plan,
    /// Whether lifted code drops the FPCR guards.
    fpcr: crate::a64::fpcr::Plan,
    /// The entries of every module, one `<module> <address> <kind>` line
    /// each ([`entries_line`]), for the dev server's later discovery.
    entries: String,
    /// The C files of the cold copies and code maps.
    cold_files: Vec<PathBuf>,
    /// The symbols of the cold units.
    cold_units: Vec<String>,
    /// The symbols of the code maps.
    code_maps: Vec<String>,
    /// One line per module: the class of each word of its executable pages.
    total: String,
    /// Per module, the offsets from its base of the discovered functions: what a native sweep may patch.
    coverage: Vec<relift_native::Coverage>,
    /// Native replacement and bundled entry hooks, indexed by module then offset.
    native_selected: Vec<Vec<crate::switch::native::Selected>>,
    /// Why the program makes code at run time, so the build links the run-time
    /// code engine (`relift_switch::codemem::makes_code`); `None` when it does not.
    engine: Option<String>,
}

/// One line of the entry list: the module index, the address, and `S` for
/// an entry other functions stop at or `A` for an address-taken one.
fn entries_line(module: usize, addr: u64, kind: EntryKind) -> String {
    let k = if kind == EntryKind::AddressTaken {
        'A'
    } else {
        'S'
    };
    format!("{module} {addr:#x} {k}\n")
}

/// The entries of an entry list, per module index.
pub(crate) fn parse_entries(text: &str) -> Result<Vec<BTreeMap<u64, EntryKind>>, BoxError> {
    let mut out: Vec<BTreeMap<u64, EntryKind>> = Vec::new();
    for line in text.lines() {
        let mut f = line.split(' ');
        let (Some(m), Some(a), Some(k)) = (f.next(), f.next(), f.next()) else {
            return Err(format!("a bad entry list line: {line}").into());
        };
        let m: usize = m.parse()?;
        let a = u64::from_str_radix(a.trim_start_matches("0x"), 16)?;
        let k = if k == "A" {
            EntryKind::AddressTaken
        } else {
            EntryKind::Called
        };
        if out.len() <= m {
            out.resize(m + 1, BTreeMap::new());
        }
        out[m].insert(a, k);
    }
    Ok(out)
}

/// The identity of the guest image set: the modules in load order, by
/// name and bytes, and `game.lock` when there is one.
pub(crate) fn image_id(placed: &[Placed]) -> [u8; 32] {
    let mut all = Vec::new();
    for p in placed {
        all.extend_from_slice(p.name.as_bytes());
        all.push(0);
        all.extend_from_slice(&p.base.to_le_bytes());
        all.extend_from_slice(&relift_switch_formats::sha256(&p.nso.image));
    }
    if let Ok(lock) = std::fs::read("game.lock") {
        all.extend_from_slice(&relift_switch_formats::sha256(&lock));
    }
    relift_switch_formats::sha256(&all)
}

/// The module `p` as analysis sees it, with the hints that name it as roots.
pub(crate) fn module_with_hints(p: &Placed, hints: &BTreeSet<Hint>) -> relift_guest::Module {
    let mut module = program::module(p);
    for h in hints.iter().filter(|h| h.module == p.name) {
        module.roots.push(Root {
            addr: p.base.wrapping_add(h.offset),
            kind: RootKind::Hint,
            name: None,
        });
    }
    module
}

fn unlifted_line(module: &str, pc: u64, word: u64, message: &str) -> String {
    format!("{module}\t{pc:#x}\t{word:08x}\t{message}\n")
}

/// The lines of `undefined.txt` for module `name`: each instruction of
/// `outlines` that lifts to the undefined-instruction trap
/// ([`relift_guest::Frontend::undefined_word`]), once, in address order, in
/// the format of `unlifted.txt`.
fn undefined_lines<'a>(
    name: &str,
    fe: &dyn relift_guest::Frontend,
    module: &relift_guest::Module,
    outlines: impl Iterator<Item = &'a Outline>,
) -> String {
    let mut traps = BTreeMap::new();
    for o in outlines {
        for pc in o.pcs() {
            if let Some(w) = module.bytes_at(pc).and_then(|b| fe.undefined_word(b)) {
                traps.insert(pc, w);
            }
        }
    }
    traps
        .into_iter()
        .map(|(pc, w)| unlifted_line(name, pc, w, "undefined instruction"))
        .collect()
}

/// `-I` of the build directory, where generated C files name their data
/// files as `c/<name>`: an assembler `.incbin` and a compiler's `#embed`
/// both find them there, and a dependency file records the path as
/// written instead of the directory of the including file.
pub(crate) fn build_dir_flag(out: &Path) -> String {
    format!("-I{}", out.display())
}

/// Lifts and emits `placed` into `cdir`, one directory per module; returns
/// the emitted C files and the unit symbols.
/// Why the program's lifted functions need the entry guard (docs/abi.md
/// section 6.1): the first call that can make its text writable
/// ([`relift_switch::codemem::rewrites_text`]), which the build keeps only
/// when the NPDM grants it; `None` proves no text is ever rewritten, and
/// the build emits no guard.
fn entry_guard_reason(modules: &[relift_guest::Module]) -> Option<String> {
    relift_switch::codemem::rewrites_text(modules)
}

/// The build log line of the entry guard decision, given what makes new
/// code at run time (`makes`, [`relift_switch::codemem::makes_code`], when
/// the NPDM grants it: `grants`).
fn guard_line(why: Option<&str>, makes: Option<&str>, grants: Option<&str>) -> String {
    let guard = match why {
        Some(w) => format!("entry guard: on every lifted function ({w})"),
        None => "entry guard: none (Horizon keeps every module's text read and execute: no module calls svcSetProcessMemoryPermission, or the NPDM does not grant it)".into(),
    };
    match makes {
        Some(m) => format!(
            "{guard}; run-time code engine: linked for the code pages it creates ({m}; the NPDM grants {})",
            grants.unwrap_or("it")
        ),
        None if grants.is_none() => format!(
            "{guard}; run-time code engine: not needed (the NPDM grants no code memory call and no jit:u)"
        ),
        None => format!(
            "{guard}; run-time code engine: not needed (no module calls code memory or names jit:u)"
        ),
    }
}

#[cfg(test)]
mod guard_tests {
    use super::*;

    fn module(code: &[u32]) -> relift_guest::Module {
        let image: Vec<u8> = code.iter().flat_map(|w| w.to_le_bytes()).collect();
        relift_guest::Module {
            name: "main".into(),
            base: 0x8000_0000,
            sections: vec![relift_guest::Section {
                addr: 0x8000_0000,
                size: image.len() as u64,
                kind: relift_guest::SectionKind::Code,
            }],
            image,
            roots: Vec::new(),
            pads: Vec::new(),
            entry_regs: Default::default(),
        }
    }

    #[test]
    fn undefined_instructions_get_their_own_list_once_each() {
        let mut m = module(&[0xd2800060, 0xe7ffdefe, 0x0000_0000, 0xd65f_03c0]);
        m.roots.push(Root {
            addr: 0x8000_0000,
            kind: RootKind::Symbol,
            name: None,
        });
        m.roots.push(Root {
            addr: 0x8000_0008,
            kind: RootKind::Symbol,
            name: None,
        });
        let fe = Arm64 {
            cpu: relift_switch::cpu::cpu(None, None).expect("the default cpu"),
        };
        let a = relift_analyze::discover(&fe, &m);
        assert!(a.failures() == 0);
        let outlines: Vec<Outline> = a.functions.values().map(|f| Outline::of(f, 4)).collect();
        assert_eq!(
            undefined_lines("main", &fe, &m, outlines.iter().chain(&outlines)),
            "main\t0x80000004\te7ffdefe\tundefined instruction\n\
             main\t0x80000008\t00000000\tundefined instruction\n"
        );
    }

    #[test]
    fn code_memory_needs_the_engine_but_no_guard_and_the_log_says_why() {
        let plain = module(&[0xd400_0161, 0xd65f_03c0]);
        let jit = module(&[0xd400_0961, 0xd65f_03c0]);
        let loader = module(&[0xd400_0e61]);
        let both = [plain.clone(), jit];
        assert_eq!(entry_guard_reason(&both), None);
        let makes = relift_switch::codemem::makes_code(&both);
        assert_eq!(
            guard_line(None, makes.as_deref(), Some("svc 0x4b CreateCodeMemory")),
            "entry guard: none (Horizon keeps every module's text read and execute: no module calls svcSetProcessMemoryPermission, or the NPDM does not grant it); run-time code engine: linked for the code pages it creates (main calls svcCreateCodeMemory at 0x80000000; the NPDM grants svc 0x4b CreateCodeMemory)"
        );
        assert!(
            guard_line(None, None, None)
                .ends_with("(the NPDM grants no code memory call and no jit:u)")
        );
        let why = entry_guard_reason(&[plain, loader]).expect("svcSetProcessMemoryPermission");
        assert!(guard_line(Some(&why), None, None).starts_with(
            "entry guard: on every lifted function (main calls svcSetProcessMemoryPermission at 0x80000000)"
        ));
    }
}

fn emit_modules(
    settings: &Settings,
    cpu: Cpu,
    placed: &[Placed],
    cdir: &Path,
    ui: &mut Ui,
    (hints, grants, text_writes, boot): (&BTreeSet<Hint>, Option<&str>, bool, usize),
    stage: &mut Stage,
) -> Result<Emitted, BoxError> {
    let mut done = Emitted {
        files: Vec::new(),
        units: Vec::new(),
        functions: 0,
        unlifted: 0,
        unlifted_list: String::new(),
        undefined_list: String::new(),
        fpsr: crate::a64::fpflags::Plan::default(),
        fpcr: crate::a64::fpcr::Plan::default(),
        entries: String::new(),
        cold_files: Vec::new(),
        cold_units: Vec::new(),
        code_maps: Vec::new(),
        total: String::new(),
        coverage: Vec::new(),
        native_selected: Vec::new(),
        engine: None,
    };
    let mut census = relift_analyze::total::Census::default();
    let rows: Vec<usize> = placed.iter().map(|p| ui.row(&p.name)).collect();
    let mut fpsr = crate::a64::fpflags::Fpsr::new(placed);
    if settings.emit.fenv_windows {
        fpsr.enable_fenv_windows(placed);
    }
    let mut fpcr = crate::a64::fpcr::Fpcr::default();
    let cpu = Arm64 { cpu };
    let mut bound = program::bound_slots(&placed[..boot]);
    bound.resize_with(placed.len(), BTreeMap::new);
    let guess_ranges: Vec<relift_emit::GuessRange> = placed
        .iter()
        .enumerate()
        .take(HOOKED_MODULES.min(boot))
        .map(|(j, p)| relift_emit::GuessRange {
            lo: p.base,
            hi: p.base + p.nso.image.len() as u64,
            cond: format!("(!rl_switch_hooked[{j}] || rl_indirect(c, $target) == $function)"),
        })
        .collect();
    let hot_list = crate::hot::HotList::load(settings)?;
    let mut analyses = Vec::with_capacity(placed.len());
    for (i, (p, &row)) in placed.iter().zip(&rows).enumerate() {
        let module = module_with_hints(p, hints);
        let mut lifting = false;
        let mine = fpsr.slots_of(p);
        let visit = |f: &relift_analyze::Function| fpsr.visit(&module, &mine, f);
        let original = stage.originals[i].clone().map(|nso| {
            module_with_hints(
                &Placed {
                    name: p.name.clone(),
                    base: p.base,
                    nso,
                },
                hints,
            )
        });
        let analyzed = crate::ui::discover_events(
            ui,
            row,
            "discover",
            "",
            |mut send| {
                stage.analyze(
                    &cpu,
                    i,
                    &Input {
                        module: &module,
                        original: original.as_ref(),
                    },
                    &mut send,
                    &visit,
                )
            },
            |ui, event| match event {
                Progress::Found { entries, .. } => {
                    crate::ui::Discovery::new(entries as u64, "functions found").render(ui, row);
                }
                Progress::Lifted {
                    done,
                    total,
                    unlifted,
                } => {
                    if !lifting {
                        lifting = true;
                        ui.done(row, Line::new().text(noun(total as u64, "function")));
                        ui.begin(row, "lift");
                    }
                    ui.update(
                        row,
                        Metrics {
                            done: done as u64,
                            total: Some(total as u64),
                            unit: "functions",
                            unlifted: Some(unlifted as u64),
                            ..Metrics::default()
                        },
                    );
                }
            },
        )?;
        let Analyzed {
            layout,
            visits,
            found: how,
        } = analyzed;
        if let Found::Incremental { reuse, ms, base_ms } = &how {
            ui.note(&Line::new().text(crate::mods::stage::reuse_line(
                &p.name, reuse, *ms, *base_ms,
            )));
        }
        if !lifting {
            let found = layout.functions.len() as u64;
            crate::ui::Discovery::new(found, "functions found").render(ui, row);
            ui.done(row, Line::new().text(noun(found, "function")));
            ui.begin(row, "lift");
        }
        analyses.push((module, layout, visits));
    }
    let mut plans: Vec<Option<(ModulePlan, Vec<String>)>> = Vec::with_capacity(placed.len());
    for (j, (p, (module, layout, _))) in placed.iter().zip(&analyses).enumerate() {
        plans.push(if stage.needs_plan(j) {
            Some(stage.plan(
                &cpu,
                j,
                module,
                &p.nso.build_id,
                layout,
                settings.emit.cold && settings.emit.exec != "native" && !table_only(),
            )?)
        } else {
            None
        });
    }
    let modules: Vec<relift_guest::Module> = analyses.iter().map(|(m, _, _)| m.clone()).collect();
    let guard = entry_guard_reason(&modules).filter(|_| text_writes);
    let makes = relift_switch::codemem::makes_code(&modules).filter(|_| grants.is_some());
    ui.note(&Line::new().text(guard_line(guard.as_deref(), makes.as_deref(), grants)));
    done.engine = makes;
    let names: Vec<BTreeMap<u64, relift_emit::Override>> = placed
        .iter()
        .zip(&analyses)
        .zip(&plans)
        .map(|((p, (module, layout, _)), plan)| {
            let swapped: BTreeSet<u64> = plan
                .iter()
                .flat_map(|(pl, _)| pl.swaps.iter().map(|s| s.entry))
                .collect();
            cross_module_names(callable(p, module, layout), &swapped)
        })
        .collect();
    for (i, ((p, &row), (module, layout, visits))) in
        placed.iter().zip(&rows).zip(analyses).enumerate()
    {
        let slots = &bound[i];
        let slot_set: BTreeSet<u64> = slots.keys().copied().collect();
        let calls: Vec<relift_emit::Override> = slots
            .values()
            .filter(|&&t| !(p.base..p.base + p.nso.image.len() as u64).contains(&t))
            .filter_map(|t| names.iter().find_map(|n| n.get(t)).map(|o| (*t, o.clone())))
            .collect::<BTreeMap<u64, relift_emit::Override>>()
            .into_values()
            .collect();
        let mut failed = BTreeMap::new();
        for o in layout.functions.values() {
            for (pc, e) in &o.failed {
                failed.insert(*pc, e);
            }
        }
        for (&pc, e) in &failed {
            done.unlifted_list
                .push_str(&unlifted_line(&p.name, pc, e.insn, &e.message));
            ui.detail(
                &Line::new()
                    .text(format!("  {}  {pc:#x}  {:08x}  ", p.name, e.insn))
                    .paint(Paint::Yellow, e.message.clone()),
            );
        }
        done.undefined_list.push_str(&undefined_lines(
            &p.name,
            &cpu,
            &module,
            layout.functions.values(),
        ));
        for o in layout.functions.values() {
            done.entries.push_str(&entries_line(i, o.entry, o.kind));
        }
        done.coverage.push(relift_native::Coverage::new(
            layout
                .functions
                .values()
                .map(|o| o.entry - p.base..o.end - p.base),
        ));
        done.unlifted += failed.len();
        done.functions += layout.functions.len();
        ui.done(row, lift_summary(layout.functions.len(), failed.len()));
        let (plan, notes) = plans[i].take().unwrap_or_default();
        for n in notes {
            ui.note(&Line::new().text(n));
        }
        let mut selected = Vec::new();
        if settings.emit.exec != "lifted" || table_only() {
            for hook in plan.hooks.iter().flatten() {
                if hook.kind != crate::mods::hooks::Kind::Entry {
                    return Err(format!(
                        "{}: native execution only supports RL_HOOK_ENTRY, not {} ({})",
                        hook.at,
                        hook.kind.macro_name(),
                        hook.symbol
                    )
                    .into());
                }
                selected.push(crate::switch::native::Selected {
                    off: hook.addr - p.base,
                    symbol: format!("native_{}", hook.symbol),
                    replace: false,
                });
            }
        }
        if table_only() || settings.emit.exec == "native" {
            done.native_selected.push(selected);
            continue;
        }
        let all: Vec<&Outline> = layout.functions.values().collect();
        let raw = |pc: u64| {
            module.bytes_at(pc).and_then(|b| b.get(..4)).map_or(0, |w| {
                u64::from(u32::from_le_bytes([w[0], w[1], w[2], w[3]]))
            })
        };
        let head = |o: &Outline| relift_emit::Head {
            entry: o.entry,
            name: program::host_name(p, o.name.as_deref(), o.entry),
            guest_name: o.name.clone(),
            span: o.span(),
            pads: o.pads.clone(),
        };
        let swapped: BTreeSet<u64> = plan.swaps.iter().map(|s| s.entry).collect();
        let keep: Vec<usize> = (0..all.len())
            .filter(|&k| !swapped.contains(&all[k].entry))
            .collect();
        let heads: Vec<relift_emit::Head> = keep.iter().map(|&k| head(all[k])).collect();
        let hot_groups = hot_list.as_ref().map_or_else(Vec::new, |list| {
            let candidates: Vec<_> = keep
                .iter()
                .zip(&heads)
                .map(|(&k, h)| crate::hot::Candidate {
                    entry: h.entry,
                    name: &h.name,
                    span: h.span,
                    calls: all[k].calls.iter().map(|c| c.0).collect(),
                })
                .collect();
            list.groups(&p.name, p.base, &candidates, kib(settings.emit.shard_kib))
        });
        let group_slices: Vec<_> = hot_groups.iter().map(Vec::as_slice).collect();
        let mut overrides: Vec<relift_emit::Override> = layout
            .functions
            .keys()
            .filter_map(|&a| {
                let k = program::known(module.bytes_at(a)?)?;
                Some(relift_emit::Override {
                    entry: a,
                    host_fn: k.host_fn.into(),
                    may_unwind: k.may_unwind,
                    resume_point: k.resume_point,
                    declare: false,
                    lifted_code: false,
                })
            })
            .collect();
        if !swapped.is_empty() {
            let known: BTreeMap<u64, EntryKind> = layout
                .functions
                .values()
                .map(|o| (o.entry, o.kind))
                .collect();
            let mut names: BTreeMap<u64, String> =
                heads.iter().map(|h| (h.entry, h.name.clone())).collect();
            for &e in &swapped {
                let sw = crate::mods::alts::switch_name(i, e);
                names.insert(e, sw.clone());
                overrides.retain(|o| o.entry != e);
                overrides.push(relift_emit::Override {
                    entry: e,
                    host_fn: sw,
                    may_unwind: true,
                    resume_point: false,
                    declare: true,
                    lifted_code: true,
                });
            }
            let notes = stage.emit_patched(
                &crate::mods::alts::Variants {
                    fe: &cpu,
                    index: i,
                    module: &module,
                    known: &known,
                    names: &names,
                    overrides: &overrides,
                    list: &stage.bundled.clone(),
                    plan: &plan,
                },
                &cdir.join("mods").join(i.to_string()),
            )?;
            for n in notes {
                ui.note(&Line::new().text(n));
            }
        }
        let flags = fpsr.begin_module(i, &module, &layout, visits, &cpu, &overrides);
        if fpsr.has_linkage() {
            fpcr.add_module(p, &module, &layout, &flags, &overrides, &swapped);
        }
        selected.extend(
            overrides
                .iter()
                // setjmp/longjmp-like routines (may_unwind, resume_point) are not
                // replaced by a host call natively: the machine code runs raw,
                // which keeps their stack and resume semantics.
                .filter(|o| !o.lifted_code && !o.may_unwind && !o.resume_point)
                .map(|o| crate::switch::native::Selected {
                    off: o.entry - p.base,
                    symbol: o.host_fn.clone(),
                    replace: true,
                }),
        );
        done.native_selected.push(selected);
        let replaced: BTreeSet<u64> = overrides.iter().map(|o| o.entry).collect();
        let short: Vec<&Outline> = keep
            .iter()
            .map(|&k| all[k])
            .filter(|o| {
                o.runs.iter().map(|r| r.1 as usize).sum::<usize>() <= INLINE_MAX
                    && !replaced.contains(&o.entry)
            })
            .collect();
        let bodies: BTreeMap<u64, Vec<Arc<relift_ir::Block>>> =
            relift_analyze::each_lifted(&cpu, &module, &short, |o, f| {
                Some((o.entry, relift_analyze::inline_body(f, INLINE_MAX)?))
            })
            .into_iter()
            .flatten()
            .collect();
        let summaries = std::sync::Mutex::new(Vec::new());
        let summarized: Vec<std::sync::atomic::AtomicBool> = heads
            .iter()
            .map(|_| std::sync::atomic::AtomicBool::new(false))
            .collect();
        let fpsr_now = &fpsr;
        let lend = |ks: &[usize], sink: &mut dyn FnMut(usize, &relift_emit::Function<'_>)| {
            let group: Vec<&Outline> = ks.iter().map(|&k| all[keep[k]]).collect();
            let mut n = 0;
            relift_analyze::lift_each(&cpu, &module, &group, &mut |_, f| {
                let k = ks[n];
                n += 1;
                let inlined = relift_analyze::inline_transfers(f, &bodies);
                let body = inlined.as_ref().unwrap_or(f);
                let mut e = emit_function(body, &heads[k], &raw);
                e.guesses = guesses(body, slots, &slot_set);
                let first = !summarized[k].swap(true, std::sync::atomic::Ordering::Relaxed);
                if first && let Some(s) = fpsr_now.function(&flags, &module, all[keep[k]], f) {
                    summaries
                        .lock()
                        .unwrap_or_else(std::sync::PoisonError::into_inner)
                        .push((keep[k], s));
                }
                sink(k, &e);
            });
        };
        let parts = fpsr.parts();
        let unit = format!("rl_unit_{i}_{}", c_ident(&p.name));
        ui.begin(row, "emit");
        let dir = cdir.join(format!("{i}_{}", c_ident(&p.name)));
        std::fs::create_dir_all(&dir)?;
        let mut files: Vec<relift_emit::File> = Vec::new();
        let window = (kib(settings.emit.shard_kib) / WINDOW_RATIO).max(1) as u64;
        let store = relift_liftcache::EmitStore::open(
            &cdir.with_file_name("emit").join(i.to_string()),
            stage.tool,
            p.base,
            window,
        )?;
        let from = relift_emit::Stream {
            heads: &heads,
            lend: &lend,
            store: Some(&store),
        };
        let (undefined, written) = with_writers(&mut |write| {
            relift_emit::emit_reusing_grouped(
                &cpu,
                &from,
                &overrides,
                &relift_emit::Options {
                    shard_bytes: kib(settings.emit.shard_kib),
                    piece_bytes: kib(settings.emit.piece_kib),
                    unit_name: p.name.clone(),
                    unit_symbol: unit.clone(),
                    module_base: p.base,
                    parts,
                    test_fault: test_fault(),
                    window,
                    calls: calls.clone(),
                    guess_ranges: guess_ranges.clone(),
                    guess_decl: GUESS_DECL.into(),
                    regions: true,
                    trampoline: settings.emit.trampoline,
                    write_marks: relift_switch::WRITE_MARKS,
                    entry_guard: guard.is_some(),
                    ..relift_emit::Options::default()
                },
                &group_slices,
                &mut |d, total| {
                    ui.update(
                        row,
                        Metrics {
                            done: d as u64,
                            total: Some(total as u64),
                            unit: "functions",
                            ..Metrics::default()
                        },
                    );
                },
                &mut |f| {
                    let relift_emit::File { name, text, fns } = f;
                    write(dir.join(&name), text);
                    files.push(relift_emit::File {
                        name,
                        text: String::new(),
                        fns,
                    });
                },
            )
        });
        written?;
        let inner: BTreeSet<u64> = files
            .iter()
            .filter(|f| f.name == "unit.c")
            .flat_map(|f| f.fns.iter().map(|(pc, _)| *pc))
            .collect();
        let counts = store.finish()?;
        remove_stale_shards(&dir, &files)?;
        let mut summaries = summaries
            .into_inner()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        if parts {
            let mut seen = vec![false; all.len()];
            for (k, _) in &summaries {
                seen[*k] = true;
            }
            let rest: Vec<usize> = (0..all.len()).filter(|&k| !seen[k]).collect();
            let outlines: Vec<&Outline> = rest.iter().map(|&k| all[k]).collect();
            let more = relift_analyze::each_lifted(&cpu, &module, &outlines, |o, f| {
                fpsr.function(&flags, &module, o, f)
            });
            summaries.extend(
                rest.into_iter()
                    .zip(more)
                    .filter_map(|(k, s)| Some((k, s?))),
            );
        }
        summaries.sort_unstable_by_key(|s| s.0);
        fpsr.end_module(flags, summaries.into_iter().map(|s| s.1).collect());
        let out = relift_emit::Output { files, undefined };
        let shards = out.files.iter().filter(|f| is_shard(&f.name)).count();
        fpsr.add_files(&dir, &out.files);
        for f in &out.files {
            let path = dir.join(&f.name);
            if f.name.ends_with(".c") {
                done.files.push(path);
            }
        }
        ui.done(
            row,
            Line::new().text(format!(
                "{}, {}, {} of {} reused",
                noun(shards as u64, "shard"),
                noun(overrides.len() as u64, "override"),
                count(counts.reused as u64),
                count(counts.total as u64)
            )),
        );
        if settings.emit.cold {
            let heads_by: BTreeMap<u64, &relift_emit::Head> =
                heads.iter().map(|h| (h.entry, h)).collect();
            let cold = ColdModule {
                cpu: &cpu,
                index: i,
                p,
                module: &module,
                layout: &layout,
                heads: &heads_by,
                overrides: &overrides,
                hot_unit: &unit,
                plan: &plan,
                dir: &dir,
                window,
                shard_bytes: kib(settings.emit.shard_kib),
                piece_bytes: kib(settings.emit.cold_piece_kib),
                first: settings.emit.cold_first,
                trampoline: settings.emit.trampoline,
                entry_guard: guard.is_some(),
                inner: &inner,
            };
            let made = emit_cold(&cold, stage, ui, row)?;
            census.add(&made.census);
            done.total
                .push_str(&format!("{} {}\n", p.name, made.census.line()));
            done.cold_files.extend(made.files);
            done.cold_units.push(made.unit);
            done.code_maps.push(made.map);
        }
        done.units.push(unit);
    }
    if settings.emit.cold {
        done.total.push_str(&format!("all {}\n", census.line()));
    }
    done.fpcr = fpcr.finish(&cpu.cpu, &fpsr.linkage(), settings.emit.fpcr_guards);
    drop(fpcr);
    done.fpsr = fpsr.finish()?;
    Ok(done)
}

/// The functions of a module another module's calls may name directly
/// (`callable`): all but those a bundled mod swaps, whose lifted name is
/// not the function a call reaches (the swap's switch picks the variant at
/// start), so calls to them stay computed. A mod then changes the C of the
/// shards that call a swapped function and of no other.
fn cross_module_names(
    mut names: BTreeMap<u64, relift_emit::Override>,
    swapped: &BTreeSet<u64>,
) -> BTreeMap<u64, relift_emit::Override> {
    names.retain(|e, _| !swapped.contains(e));
    names
}

/// The functions of module `p` (outlined as `layout`) by entry, as its own
/// emit names them for a call from another module: the host override the
/// frontend declares for it, or its lifted function.
fn callable(
    p: &Placed,
    module: &relift_guest::Module,
    layout: &relift_analyze::Layout,
) -> BTreeMap<u64, relift_emit::Override> {
    layout
        .functions
        .values()
        .map(|o| {
            let ov = match module.bytes_at(o.entry).and_then(program::known) {
                Some(k) => relift_emit::Override {
                    entry: o.entry,
                    host_fn: k.host_fn.into(),
                    may_unwind: k.may_unwind,
                    resume_point: k.resume_point,
                    declare: false,
                    lifted_code: false,
                },
                None => relift_emit::Override {
                    entry: o.entry,
                    host_fn: program::host_name(p, o.name.as_deref(), o.entry),
                    may_unwind: true,
                    resume_point: false,
                    declare: true,
                    lifted_code: true,
                },
            };
            (o.entry, ov)
        })
        .collect()
}

/// The modules whose hooked flag lifted code reads
/// (`RL_SWITCH_HOOKED_MODULES`, `runtime/guests/switch/loader.h`).
const HOOKED_MODULES: usize = 32;

/// The most instructions of a function that runs in place at the calls and
/// jumps to it ([`relift_analyze::inline_transfers`]).
const INLINE_MAX: usize = 8;

/// The declaration of the flags [`HOOKED_MODULES`] counts.
const GUESS_DECL: &str = "RL_RUNTIME_API extern uint8_t rl_switch_hooked[];\n";

/// The computed transfers of `f` through a slot of `slots` (each slot with
/// the function its symbol is bound to), with that function as the guess.
fn guesses(
    f: &relift_analyze::Function,
    slots: &BTreeMap<u64, u64>,
    set: &BTreeSet<u64>,
) -> BTreeMap<u64, u64> {
    if set.is_empty() {
        return BTreeMap::new();
    }
    relift_analyze::slot_uses(f, set, 8)
        .transfers
        .into_iter()
        .filter_map(|(at, slot)| Some((at, *slots.get(&slot)?)))
        .collect()
}

/// The C function of the lifted function `f`, under the name and span of
/// `head`; `raw` gives the raw instruction at an address.
fn emit_function<'a>(
    f: &'a relift_analyze::Function,
    head: &relift_emit::Head,
    raw: &dyn Fn(u64) -> u64,
) -> relift_emit::Function<'a> {
    relift_emit::Function {
        entry: f.entry,
        name: head.name.clone(),
        guest_name: f.name.clone(),
        span: head.span,
        insts: f
            .insts
            .iter()
            .map(|(&pc, i)| {
                let e = match i {
                    Insn::Lifted(b) => relift_emit::Insn::Lifted {
                        block: b,
                        raw: raw(pc),
                    },
                    Insn::Failed(e) => relift_emit::Insn::Failed(e),
                };
                (pc, e)
            })
            .collect::<BTreeMap<_, _>>(),
        tables: f.tables.clone(),
        pads: f.pads.clone(),
        guesses: BTreeMap::new(),
        entries: BTreeMap::new(),
    }
}

/// Whether the cold copy is built with the large code model and linked after
/// `.bss` ([`COLD_SCRIPT`]): on x86-64 ELF, where hot code reaches its data
/// and the runtime's only within 2 GiB, so the cold copy must not sit
/// between them.
pub(crate) const COLD_FAR: bool =
    cfg!(target_arch = "x86_64") && !cfg!(windows) && !cfg!(target_vendor = "apple");

/// What [`emit_cold`] takes of one module.
struct ColdModule<'a> {
    cpu: &'a Arm64,
    index: usize,
    p: &'a Placed,
    module: &'a relift_guest::Module,
    /// The module's hot functions.
    layout: &'a relift_analyze::Layout,
    /// The hot functions emitted, by entry.
    heads: &'a BTreeMap<u64, &'a relift_emit::Head>,
    /// The hot unit's overrides.
    overrides: &'a [relift_emit::Override],
    hot_unit: &'a str,
    plan: &'a ModulePlan,
    /// The module's C directory; the cold copy goes in its `cold`.
    dir: &'a Path,
    window: u64,
    shard_bytes: usize,
    piece_bytes: usize,
    /// The cold copy runs every function: it calls only itself.
    first: bool,
    /// Whether the cold copy is emitted in trampoline mode, as the hot code is.
    trampoline: bool,
    /// Whether the cold copy has the entry guard, as the hot code has.
    entry_guard: bool,
    /// The entries inside the hot functions that the hot unit lists.
    inner: &'a BTreeSet<u64>,
}

/// What [`emit_cold`] made of one module.
struct ColdMade {
    files: Vec<PathBuf>,
    unit: String,
    map: String,
    census: relift_analyze::total::Census,
}

/// Emits the cold copy of a module: every function of its hot layout and
/// its superset functions as small pieces dispatch enters at any
/// instruction, calling the hot functions by name, in shards of their own,
/// with the module's code map, checked to be total.
fn emit_cold(
    m: &ColdModule<'_>,
    stage: &Stage,
    ui: &mut Ui,
    row: usize,
) -> Result<ColdMade, BoxError> {
    let ColdModule { cpu, p, module, .. } = *m;
    let i = m.index;
    ui.begin(row, "cold");
    let (sup, cached) = stage.superset(cpu, i, module, m.layout)?;
    let mut hot: BTreeSet<u64> = m.overrides.iter().map(|o| o.entry).collect();
    hot.extend(m.inner.iter().copied());
    for h in m.heads.values() {
        hot.insert(h.entry);
        hot.extend(h.pads.iter().copied());
    }
    let mut all: Vec<&Outline> = m
        .layout
        .functions
        .values()
        .chain(sup.layout.functions.values())
        .filter(|o| {
            m.first
                || o.runs
                    .iter()
                    .any(|(first, n)| (0..u64::from(n)).any(|k| !hot.contains(&(first + 4 * k))))
        })
        .collect();
    all.sort_by_key(|o| o.entry);
    let heads: Vec<relift_emit::Head> = all
        .iter()
        .map(|o| relift_emit::Head {
            entry: o.entry,
            name: format!("{}_cold", program::host_name(p, o.name.as_deref(), o.entry)),
            guest_name: o.name.clone(),
            span: o.span(),
            pads: o.pads.clone(),
        })
        .collect();
    let mut calls: Vec<relift_emit::Override> = m.overrides.to_vec();
    calls.extend(
        m.heads
            .values()
            .filter(|_| !m.first)
            .map(|h| relift_emit::Override {
                entry: h.entry,
                host_fn: h.name.clone(),
                may_unwind: true,
                resume_point: false,
                declare: true,
                lifted_code: true,
            }),
    );
    let raw = |pc: u64| {
        module.bytes_at(pc).and_then(|b| b.get(..4)).map_or(0, |w| {
            u64::from(u32::from_le_bytes([w[0], w[1], w[2], w[3]]))
        })
    };
    let lend = |ks: &[usize], sink: &mut dyn FnMut(usize, &relift_emit::Function<'_>)| {
        let group: Vec<&Outline> = ks.iter().map(|&k| all[k]).collect();
        let mut n = 0;
        relift_analyze::lift_each(cpu, module, &group, &mut |_, f| {
            let k = ks[n];
            n += 1;
            let mut body = emit_function(f, &heads[k], &raw);
            m.plan.cold.apply(&mut body);
            sink(k, &body);
        });
    };
    let unit = format!("rl_cold_{i}_{}", c_ident(&p.name));
    let dir = m.dir.join("cold");
    std::fs::create_dir_all(&dir)?;
    let store = relift_liftcache::EmitStore::open(
        &m.dir
            .parent()
            .unwrap_or(m.dir)
            .with_file_name("emit")
            .join(format!("{i}c")),
        stage.tool,
        p.base,
        m.window,
    )?;
    let from = relift_emit::Stream {
        heads: &heads,
        lend: &lend,
        store: Some(&store),
    };
    let mut files: Vec<relift_emit::File> = Vec::new();
    let (_, written) = with_writers(&mut |write| {
        relift_emit::emit_reusing(
            cpu,
            &from,
            &[],
            &relift_emit::Options {
                shard_bytes: m.shard_bytes,
                piece_bytes: m.piece_bytes,
                unit_name: format!("{} (cold)", p.name),
                unit_symbol: unit.clone(),
                module_base: p.base,
                window: m.window,
                enter_anywhere: Some(u64::MAX),
                hooks: m.plan.cold.hooks.clone(),
                alternatives: m.plan.cold.alternatives.clone(),
                calls: calls.clone(),
                entry_ranges: true,
                piece_syms: false,
                trampoline: m.trampoline,
                write_marks: relift_switch::WRITE_MARKS,
                entry_guard: m.entry_guard,
                ..relift_emit::Options::default()
            },
            &mut |d, total| {
                ui.update(
                    row,
                    Metrics {
                        done: d as u64,
                        total: Some(total as u64),
                        unit: "functions",
                        ..Metrics::default()
                    },
                );
            },
            &mut |f| {
                let relift_emit::File { name, text, fns } = f;
                write(dir.join(&name), text);
                files.push(relift_emit::File {
                    name,
                    text: String::new(),
                    fns,
                });
            },
        )
    });
    written?;
    store.finish()?;
    remove_stale_shards(&dir, &files)?;
    let map = relift_analyze::total::code_map(cpu, module, &hot, &all)?;
    let sym = format!("rl_code_{i}_{}", c_ident(&p.name));
    let map_c = dir.join("codemap.c");
    relift_cache::write_if_changed(
        &map_c,
        relift_analyze::total::code_map_c(
            cpu.abi_headers(),
            &map,
            &sym,
            m.hot_unit,
            &unit,
            &p.name,
        )
        .as_bytes(),
    )?;
    let mut out: Vec<PathBuf> = files
        .iter()
        .filter(|f| f.name.ends_with(".c"))
        .map(|f| dir.join(&f.name))
        .collect();
    out.push(map_c);
    let shards = files.iter().filter(|f| is_shard(&f.name)).count();
    ui.done(
        row,
        Line::new().text(format!(
            "{}, {} superset functions{}",
            noun(shards as u64, "cold shard"),
            count(sup.layout.functions.len() as u64),
            if cached || sup.roots == 0 {
                String::new()
            } else {
                format!(" from {}", noun(sup.roots as u64, "root"))
            }
        )),
    );
    ui.note(&Line::new().text(format!("{}: {}", p.name, map.census.line())));
    Ok(ColdMade {
        files: out,
        unit,
        map: sym,
        census: map.census,
    })
}

/// The guest bytes of a shard window per byte of the shard budget: lifted
/// AArch64 takes about a hundred bytes of C per guest byte, so a window
/// of the budget over this fills most of a shard.
const WINDOW_RATIO: usize = 64;

/// Runs `emit` with a `write` that writes files on threads of their own
/// (each only when changed); returns what `emit` gave and the first
/// error writing.
fn with_writers<R>(emit: &mut dyn FnMut(&mut Write<'_>) -> R) -> (R, std::io::Result<()>) {
    let (tx, rx) = std::sync::mpsc::sync_channel::<(PathBuf, String)>(WRITERS * 2);
    let shared = std::sync::Mutex::new(rx);
    let rx = &shared;
    std::thread::scope(move |sc| {
        let mut workers = Vec::new();
        for _ in 0..relift_proc::workers::jobs().clamp(1, WRITERS) {
            let spawned = std::thread::Builder::new().spawn_scoped(sc, move || {
                let mut r = Ok(());
                loop {
                    let next = rx
                        .lock()
                        .unwrap_or_else(std::sync::PoisonError::into_inner)
                        .recv();
                    let Ok((path, text)) = next else { break };
                    if r.is_ok() {
                        r = relift_cache::write_if_changed(&path, text.as_bytes()).map(|_| ());
                    }
                }
                r
            });
            match spawned {
                Ok(h) => workers.push(h),
                Err(_) => break,
            }
        }
        let inline = workers.is_empty();
        let mut r = Ok(());
        let out = emit(&mut |path, text| {
            if !inline {
                let _ = tx.send((path, text));
            } else if r.is_ok() {
                r = relift_cache::write_if_changed(&path, text.as_bytes()).map(|_| ());
            }
        });
        drop(tx);
        for w in workers {
            let done = w
                .join()
                .unwrap_or_else(|_| Err(std::io::Error::other("a file writer panicked")));
            if r.is_ok() {
                r = done;
            }
        }
        (out, r)
    })
}

/// Writes one file: its path and its text.
type Write<'w> = dyn FnMut(PathBuf, String) + 'w;

/// How many threads write emitted files.
const WRITERS: usize = 4;

fn is_shard(name: &str) -> bool {
    name.ends_with(".c") && (name.starts_with("shard") || name.starts_with("hot"))
}

/// Removes the shards of `dir` that the emit just done did not write.
fn remove_stale_shards(dir: &Path, files: &[relift_emit::File]) -> Result<(), BoxError> {
    let kept: BTreeSet<&str> = files.iter().map(|f| f.name.as_str()).collect();
    for e in std::fs::read_dir(dir)?.flatten() {
        let name = e.file_name().to_string_lossy().into_owned();
        if is_shard(&name) && !kept.contains(name.as_str()) {
            std::fs::remove_file(e.path())?;
        }
    }
    Ok(())
}

#[test]
fn stale_shards_include_hot_groups_and_their_overflow_files() {
    let dir = std::env::temp_dir().join(format!("relift-shards-{}", std::process::id()));
    std::fs::create_dir(&dir).unwrap();
    let file = |name: &str| relift_emit::File {
        name: name.into(),
        text: String::new(),
        fns: Vec::new(),
    };
    let kept = [file("hot0000.c"), file("shard0001.c")];
    let stale = ["hot0000_1.c", "hot0001.c", "shard0002.c"];
    let untouched = ["unit.c", "hot0000.h", "shard0002.o"];
    for name in stale
        .into_iter()
        .chain(untouched)
        .chain(kept.iter().map(|f| f.name.as_str()))
    {
        relift_cache::write_if_changed(&dir.join(name), b"").unwrap();
    }
    remove_stale_shards(&dir, &kept).unwrap();
    let remaining: BTreeSet<_> = std::fs::read_dir(&dir)
        .unwrap()
        .map(|e| e.unwrap().file_name().into_string().unwrap())
        .collect();
    std::fs::remove_dir_all(dir).unwrap();
    assert_eq!(
        remaining,
        untouched
            .into_iter()
            .map(String::from)
            .chain(kept.map(|f| f.name))
            .collect()
    );
}

/// The guest address in `RELIFT_EMIT_TEST_FAULT`, the emitter's test hook.
fn test_fault() -> Option<u64> {
    let v = std::env::var("RELIFT_EMIT_TEST_FAULT").ok()?;
    u64::from_str_radix(v.trim_start_matches("0x"), 16).ok()
}

fn kib(n: u32) -> usize {
    (n as usize).max(1) << 10
}

fn lift_summary(functions: usize, unlifted: usize) -> Line {
    let paint = if unlifted > 0 {
        Paint::Yellow
    } else {
        Paint::Plain
    };
    Line::new()
        .text(format!("{}, ", noun(functions as u64, "function")))
        .paint(paint, format!("{} unlifted", count(unlifted as u64)))
}

/// Bounds the compilers' memory, with the budget at three fifths of the
/// memory available now: light compiles run first, the rest in stages of
/// similar size, each in a pool sized so its members fit together
/// ([`relift_build::schedule`]). Sorts `compiles` largest source first
/// within a stage, so the long compiles start early. Returns the pools.
pub(crate) fn memory_pools(compiles: &mut [Compile], jobs: u32) -> Vec<(String, u32)> {
    let size = |c: &Compile| std::fs::metadata(&c.src).map_or(0, |m| m.len());
    compiles.sort_by_cached_key(|c| std::cmp::Reverse(size(c)));
    let Some(avail) = relift_build::available_memory() else {
        return Vec::new();
    };
    let needs: Vec<u64> = compiles
        .iter()
        .map(|c| relift_build::compile_memory(size(c)))
        .collect();
    let s = relift_build::schedule(&needs, jobs, avail / 5 * 3);
    let mut pools = Vec::new();
    for (k, st) in s.stages.iter().enumerate() {
        let name = format!("mem{}", k + 1);
        for &i in &st.members {
            compiles[i].pool = Some(name.clone());
            compiles[i].stage = u32::try_from(k + 1).unwrap_or(u32::MAX);
        }
        pools.push((name, st.depth));
    }
    pools
}

pub(crate) fn c_compiler(t: &crate::settings::Toolchain) -> Result<Vec<String>, BoxError> {
    if !t.clang.as_os_str().is_empty() {
        return Ok(vec![relift_build::compiler_path(&t.clang)?]);
    }
    if let Some(zig) = tool(&t.zig, "zig") {
        let mut cc = vec![relift_build::compiler_path(&zig)?, "cc".into()];
        if cfg!(target_os = "macos") {
            cc.extend(macos_sdk_flags().into_iter().flatten());
        }
        return Ok(cc);
    }
    let clang = relift_build::find_tool("clang").ok_or("no clang or zig on PATH")?;
    Ok(vec![relift_build::compiler_path(&clang)?])
}

/// The glibc the pinned SDK was built for (`runtime/tools/linux-sdk.sh`
/// writes it beside its SDL3), when the SDK is there.
pub(crate) fn pinned_glibc(cache_root: &Path) -> Option<String> {
    let arch = std::env::consts::ARCH;
    let file = cache_root
        .join("sdk")
        .join("sdl3")
        .join(format!("{arch}-linux"))
        .join("glibc");
    let v = std::fs::read_to_string(file).ok()?;
    let v = v.trim();
    (!v.is_empty() && v.chars().all(|c| c.is_ascii_digit() || c == '.')).then(|| v.to_string())
}

pub(crate) use relift_build::RELEASE_LIFTED_OPT;

/// The architecture flag that lets the compiler lower the guest's RCpc
/// acquire loads (LDAPR) to the host's LDAPR instead of LDAR, which costs up
/// to seven times more on Cortex cores. It adds only that one feature.
const RCPC_ARCH: &str = "-march=armv8-a+rcpc";

/// The compile flags of RCpc lifted code for an arm64 target, which has a
/// fixed minimum: Android needs a CPU with FEAT_LRCPC (the runtime checks at
/// start, through the `rl_lifted_rcpc` marker the flags define) and iOS
/// devices from the A12 on have it. `RELIFT_RCPC=0` leaves it off, so guest
/// LDAPR stays LDAR, to compare builds.
pub(crate) fn rcpc_flags(target: &str) -> Vec<String> {
    let off = std::env::var("RELIFT_RCPC").is_ok_and(|v| v == "0");
    if target.contains("arm64") && !off {
        vec![RCPC_ARCH.into(), "-DRL_LIFTED_RCPC=1".into()]
    } else {
        Vec::new()
    }
}

/// The architecture flags of a host build: the CPU flags `cpu_flags` of
/// `cpu` ([`crate::cpu`]), with `-mcx16` on x86-64; on arm64, when the CPU
/// has FEAT_LRCPC, the define that runs guest LDAPR as the host's LDAPR
/// (`RELIFT_RCPC=0` leaves it off, so guest LDAPR stays LDAR).
pub(crate) fn host_arch_flags(
    cpu: Option<&crate::cpu::Target>,
    cpu_flags: &[String],
) -> Vec<String> {
    let mut v = cpu_flags.to_vec();
    if cfg!(target_arch = "x86_64") {
        v.push("-mcx16".into());
    } else if cpu.is_some_and(|t| t.has("rcpc"))
        && !std::env::var("RELIFT_RCPC").is_ok_and(|v| v == "0")
    {
        v.push("-DRL_LIFTED_RCPC=1".into());
    }
    v
}

/// The optimization of a guest's lifted C: [`RELEASE_LIFTED_OPT`] in a
/// release build, else the guest's dev choice `dev`.
pub(crate) fn lifted_opt(release: bool, dev: &'static str) -> &'static str {
    if release { RELEASE_LIFTED_OPT } else { dev }
}

/// The compiler of a release build. On Linux, with the pinned SDK in the
/// cache and zig on `PATH`, `zig cc` targeting that SDK's glibc, so the
/// program asks no newer glibc than the libraries it ships with (a host
/// compiler binds the host's newest symbol versions). Elsewhere, and
/// whenever `toolchain.clang` is set, [`c_compiler`].
pub(crate) fn release_compiler(settings: &Settings) -> Result<Vec<String>, BoxError> {
    if cfg!(target_os = "linux")
        && settings.toolchain.clang.as_os_str().is_empty()
        && settings.package.appimage != "never"
        && let (Some(v), Some(zig)) = (
            pinned_glibc(&cache_root(settings)?),
            tool(&settings.toolchain.zig, "zig"),
        )
    {
        return Ok(vec![
            relift_build::compiler_path(&zig)?,
            "cc".into(),
            "-target".into(),
            format!("{}-linux-gnu.{v}", std::env::consts::ARCH),
        ]);
    }
    c_compiler(&settings.toolchain)
}

fn cc_name(cc: &[String]) -> String {
    let stem = |s: &String| {
        Path::new(s)
            .file_stem()
            .map_or_else(|| s.clone(), |f| f.to_string_lossy().into_owned())
    };
    cc.iter().map(stem).collect::<Vec<_>>().join(" ")
}

pub(crate) fn managed_tool(name: &str) -> Option<PathBuf> {
    let key = match name {
        "llvm-profdata" => "RELIFT_LLVM_PROFDATA",
        "zig" => "RELIFT_ZIG",
        "ninja" => "RELIFT_NINJA",
        "appimagetool" => "RELIFT_APPIMAGETOOL",
        _ => return None,
    };
    std::env::var_os(key)
        .map(PathBuf::from)
        .filter(|p| p.is_absolute())
}

fn macos_sdk_flags() -> Option<[String; 3]> {
    let out = relift_proc::command("xcrun")
        .args(["--sdk", "macosx", "--show-sdk-path"])
        .output()
        .ok()?;
    if !out.status.success() {
        return None;
    }
    let path = std::str::from_utf8(&out.stdout).ok()?.trim();
    let sdk = Path::new(path);
    let frameworks = sdk.join("System/Library/Frameworks");
    (sdk.is_absolute() && frameworks.is_dir()).then(|| {
        [
            "-isysroot".into(),
            path.into(),
            format!("-F{}", frameworks.display()),
        ]
    })
}

pub(crate) fn tool(setting: &Path, name: &str) -> Option<PathBuf> {
    if setting.as_os_str().is_empty() {
        managed_tool(name).or_else(|| relift_build::find_tool(name))
    } else {
        Some(setting.to_path_buf())
    }
}

/// Why `emit.fp-mxcsr-entry` cannot be on for a project of `guest` (`None`
/// for a Switch project): only the Switch guest's runtime entries from
/// lifted code (`rl_svc`, its scheduler's preemption hook) give host code
/// the host's mode (docs/abi.md section 10.1). The Linux guest's
/// `rl_svc` does not, and the other guests lift no A64 code.
fn fp_mxcsr_refusal(guest: Option<&crate::guests::Guest>) -> Option<String> {
    let g = guest.filter(|g| !g.a64_tuning)?;
    Some(if g.key == "linux" {
        "emit.fp-mxcsr-entry is for Switch projects: the Linux guest's system calls do not run on the host's MXCSR yet; turn the setting off".to_string()
    } else {
        format!(
            "emit.fp-mxcsr-entry is for Switch projects: a {} project has no A64 code; turn the setting off",
            g.label
        )
    })
}

/// Why `emit.fp-mxcsr-entry` cannot be on for a program that runs on `os`
/// (`std::env::consts::OS` names): on Windows the runtime's vectored
/// exception handlers may run on the faulting thread's MXCSR, which in
/// lifted code is the guest's, and that is not tested yet (docs/abi.md
/// section 10.1).
fn fp_mxcsr_os_refusal(os: &str) -> Option<&'static str> {
    (os == "windows").then_some(
        "emit.fp-mxcsr-entry is not supported on Windows yet: the runtime's exception handlers are not tested to run on the host's MXCSR; turn the setting off",
    )
}

/// Refuses `emit.fp-mxcsr-entry` for a project of `guest` that cannot keep
/// the mode ([`fp_mxcsr_refusal`]).
///
/// # Errors
///
/// The setting is on and the project cannot have it.
fn check_fp_mxcsr(
    settings: &Settings,
    guest: Option<&crate::guests::Guest>,
) -> Result<(), BoxError> {
    match fp_mxcsr_refusal(guest) {
        Some(why) if settings.emit.fp_mxcsr_entry => Err(why.into()),
        _ => Ok(()),
    }
}

/// Checks the tools that `toolchain.*` names: a bare name must be on `PATH`,
/// a path must be a file. A tool named wrongly would otherwise surface as a
/// shell or OS error from deep in the build.
///
/// # Errors
///
/// The first configured tool that cannot be found.
pub fn check_toolchain(settings: &Settings) -> Result<(), BoxError> {
    let t = &settings.toolchain;
    for (key, setting) in [
        ("clang", &t.clang),
        ("zig", &t.zig),
        ("ninja", &t.ninja),
        ("appimagetool", &t.appimagetool),
    ] {
        if setting.as_os_str().is_empty() {
            continue;
        }
        let bare = setting.components().count() == 1;
        let found = if bare {
            relift_build::find_tool(&setting.to_string_lossy()).is_some()
        } else {
            setting.is_file()
        };
        if !found {
            let where_ = if bare {
                "is not on PATH"
            } else {
                "is not a file"
            };
            return Err(format!(
                "toolchain.{key}: {} {where_}; fix the setting (relift.toml, RELIFT_TOOLCHAIN_{}, --toolchain.{key}) or clear it to search PATH",
                setting.display(),
                key.to_ascii_uppercase(),
            )
            .into());
        }
    }
    Ok(())
}

/// The environment variable that turns a `relift build` or `relift run`
/// into the lifting child: it lifts and emits, writes the record of what it
/// emitted to the named file and exits. Not a setting (no `RELIFT_` prefix).
const EMIT_RECORD: &str = "_RELIFT_EMIT_RECORD";
const EMIT_DAV1D_ASM: &str = "_RELIFT_EMIT_DAV1D_ASM";

/// The entry list the lifting child writes into the build directory
/// ([`entries_line`]).
pub(crate) const ENTRIES: &str = "entries.txt";

/// What the lifting child emitted, as the parent reads it back.
struct EmitRecord {
    modules: Vec<String>,
    lifted: Vec<PathBuf>,
    prog: Vec<PathBuf>,
    functions: usize,
    unlifted: usize,
    /// Whether every lifted file is built with FPSR flags.
    fp_program_wide: bool,
    /// The files built a second time with FPSR flags (`RL_PART=1`).
    fp_part1: Vec<PathBuf>,
    /// Whether any function produces FPSR flags.
    fp_flags: bool,
    /// Whether lifted code is built without FPCR guards (`RL_FPCR_CONST`).
    fpcr_const: bool,
    /// The C files of the cold copies, built for size rather than speed.
    cold: Vec<PathBuf>,
    /// Whether the build links the run-time code engine.
    engine: bool,
}

impl EmitRecord {
    fn to_text(&self) -> String {
        let mut t = format!("functions {}\nunlifted {}\n", self.functions, self.unlifted);
        for m in &self.modules {
            t.push_str(&format!("module {m}\n"));
        }
        for p in &self.lifted {
            t.push_str(&format!("lifted {}\n", p.display()));
        }
        for p in &self.prog {
            t.push_str(&format!("prog {}\n", p.display()));
        }
        if self.fp_program_wide {
            t.push_str("fp_program_wide 1\n");
        }
        if self.fp_flags {
            t.push_str("fp_flags 1\n");
        }
        if self.fpcr_const {
            t.push_str("fpcr_const 1\n");
        }
        for p in &self.fp_part1 {
            t.push_str(&format!("fp_part1 {}\n", p.display()));
        }
        for p in &self.cold {
            t.push_str(&format!("cold {}\n", p.display()));
        }
        if self.engine {
            t.push_str("engine 1\n");
        }
        t
    }

    fn parse(t: &str) -> Result<EmitRecord, BoxError> {
        let mut r = EmitRecord {
            modules: Vec::new(),
            lifted: Vec::new(),
            prog: Vec::new(),
            functions: 0,
            unlifted: 0,
            fp_program_wide: false,
            fp_part1: Vec::new(),
            fp_flags: false,
            fpcr_const: false,
            cold: Vec::new(),
            engine: false,
        };
        for line in t.lines() {
            let (k, v) = line.split_once(' ').ok_or("a bad emit record line")?;
            match k {
                "functions" => r.functions = v.parse()?,
                "unlifted" => r.unlifted = v.parse()?,
                "module" => r.modules.push(v.into()),
                "lifted" => r.lifted.push(v.into()),
                "prog" => r.prog.push(v.into()),
                "fp_program_wide" => r.fp_program_wide = v == "1",
                "fp_part1" => r.fp_part1.push(v.into()),
                "fp_flags" => r.fp_flags = v == "1",
                "fpcr_const" => r.fpcr_const = v == "1",
                "cold" => r.cold.push(v.into()),
                "engine" => r.engine = v == "1",
                _ => return Err(format!("unknown emit record key {k}").into()),
            }
        }
        Ok(r)
    }
}

/// Makes a build without `--cpu` use the CPU the project last built for
/// ([`crate::cpu::sticky`]), and returns a note when the choice changes.
/// A folder that is no project yet is left alone.
pub fn keep_cpu(settings: &mut Settings, explicit: bool) -> Result<Option<String>, BoxError> {
    let Ok((_, out)) = project_out(settings) else {
        return Ok(None);
    };
    if !out.parent().is_some_and(Path::exists) {
        return Ok(None);
    }
    let (cpu, note) = crate::cpu::sticky(&out, &settings.cpu, explicit)?;
    settings.cpu = cpu;
    Ok(note)
}

/// The project's name and its host build directory.
pub(crate) fn project_out(settings: &Settings) -> Result<(String, PathBuf), BoxError> {
    let name =
        crate::import::cache_project_name(Path::new("."))?.unwrap_or_else(|| "project".into());
    let root = cache_root(settings)?;
    std::fs::create_dir_all(&root)?;
    let root = crate::paths::canonical(root)?;
    check_project_dir(&root, &name)?;
    let slot = crate::import::project_cache_slot(&root, Path::new("."), &name, true)?;
    let out = root.join(slot).join("build/host");
    Ok((name, out))
}

/// Refuses a project that would start cold beside a cache that holds exactly one other project: the
/// folder name is the project name, so a copy of a built project in a folder with another name finds
/// nothing of its build and would lift, emit and compile everything again. The error names that
/// other project and the two ways out.
pub(crate) fn check_project_dir(root: &Path, name: &str) -> Result<(), BoxError> {
    let projects = root.join("projects");
    if projects.join(name).exists() {
        return Ok(());
    }
    let others: Vec<String> = match std::fs::read_dir(&projects) {
        Ok(rd) => rd
            .filter_map(Result::ok)
            .filter(|e| {
                let project = e.path();
                let import = project.join("import");
                project.join("build").is_dir()
                    || std::fs::read_dir(&import)
                        .map_or_else(|_| import.is_dir(), |mut files| files.next().is_some())
            })
            .map(|e| e.file_name().to_string_lossy().into_owned())
            .collect(),
        Err(_) => return Ok(()),
    };
    match others.as_slice() {
        [one] => Err(format!(
            "the project folder is named `{name}`, but the cache holds a project `{one}` and none of that name, \
             so this would build everything again from nothing; rename the folder to `{one}` to use that build, \
             or run `relift import` here to start `{name}` on purpose"
        )
        .into()),
        _ => Ok(()),
    }
}

/// Whether `nso` names the shared font service pl:u in its read-only data,
/// as nn::pl does when it is linked in; a program without it never asks for a
/// shared font, so its build needs no fallback.
fn uses_shared_fonts(nso: &Nso) -> bool {
    let ro = nso.segments[1];
    let start = ro.memory_offset as usize;
    nso.image
        .get(start..start.saturating_add(ro.size as usize))
        .is_some_and(|b| b.windows(5).any(|w| w == b"pl:u\0"))
}

/// Puts the runtime's standard JIS subset beside the program in `dir/fonts`.
/// Older runtimes lack this asset, so keep the pinned source builder for them.
///
/// # Errors
///
/// The font cannot be fetched or made: a build without it could not show a
/// game's name from its own data.
pub fn menu_font(settings: &Settings, dir: &Path) -> Result<PathBuf, BoxError> {
    use sha2::Digest;
    let asset = runtime_dir(settings)?.join("assets/settings/0.ttf");
    if asset.try_exists()? {
        let font = std::fs::read(&asset)?;
        let digest = sha2::Sha256::digest(&font);
        let hex: String = digest.iter().map(|b| format!("{b:02x}")).collect();
        if hex != "21f20ea20182aafa34f1f0e454b6d613e8170cc38dd15f7543774718e4b5647c" {
            return Err(format!("{}: wrong settings font SHA-256", asset.display()).into());
        }
        let out = dir.join(crate::switch::fonts::DIR);
        std::fs::create_dir_all(&out)?;
        relift_cache::write_if_changed(&out.join("0.ttf"), &font)?;
        return Ok(out);
    }
    crate::switch::fonts::menu_font(&cache_root(settings)?, dir).map_err(|e| {
        format!(
            "the settings screen's font (Noto Sans CJK JP, fetched once into the cache by its pinned hash): {e}"
        )
        .into()
    })
}

/// Makes the open fallback for each shared font the player has not imported
/// (`relift import --system-data`), and says which fonts a run gets from where.
/// A fallback that cannot be made is a warning: the run stops by name only if
/// the game asks for that font.
fn fallback_fonts(
    settings: &Settings,
    import: &Path,
    out: &Path,
    ui: &mut Ui,
) -> Result<(), BoxError> {
    use relift_switch_formats::bfttf::FontType;
    let own = crate::switch::fonts::dir(import);
    let missing: Vec<FontType> = FontType::ALL
        .into_iter()
        .filter(|t| {
            own.as_ref()
                .is_none_or(|d| !d.join(format!("{}.ttf", t.index())).is_file())
        })
        .collect();
    if missing.is_empty() {
        return Ok(());
    }
    let names = |v: &[FontType]| v.iter().map(|t| t.name()).collect::<Vec<_>>().join(", ");
    match crate::switch::fonts::fallback(&cache_root(settings)?, &out.join(crate::switch::fonts::DIR), &missing) {
        Ok(made) => {
            let none: Vec<FontType> = missing.iter().copied().filter(|t| !made.contains(t)).collect();
            ui.note(&Line::new().text(format!(
                "fonts: open fallback (Noto Sans CJK) for {}{}",
                names(&made),
                if none.is_empty() {
                    String::new()
                } else {
                    format!("; none yet for {}", names(&none))
                }
            )));
        }
        Err(e) => ui.note(&Line::new().paint(Paint::Yellow, "warning").text(format!(
            ": fonts: no open fallback for {} ({e}); import the console's fonts with relift import --system-data",
            names(&missing)
        ))),
    }
    Ok(())
}

/// Makes the button prompts the `[prompts]` table of relift.toml asks for (crate::prompts), from the game's RomFS
/// in `import`, into `out/prompts/`; removes an old `prompts/` when the table is gone.
fn button_prompts(
    game: &toml::Table,
    ports: &relift_input::PortSet,
    import: &Path,
    out: &Path,
    ui: &mut Ui,
) -> Result<(), BoxError> {
    let Some(table) = relift_prompts::table::Table::from_manifest(game)? else {
        let old = out.join(crate::prompts::DIR);
        if old.is_dir() {
            std::fs::remove_dir_all(&old)?;
        }
        return Ok(());
    };
    let fs = crate::switch::prompts::RomfsFiles::open(import, table.guest.get("switch"))?;
    let made = crate::prompts::make(&table, ports, &fs, out)?;
    ui.note(&Line::new().text(format!(
        "prompts: {} files, {} glyphs drawn for other controllers, {} pictures",
        made.files, made.glyphs, made.pictures
    )));
    Ok(())
}

/// `RELIFT_NATIVE_TABLE_ONLY=1` (a dev knob): analyse and make the native patch table, emit no lifted C.
fn table_only() -> bool {
    std::env::var("RELIFT_NATIVE_TABLE_ONLY").is_ok_and(|v| v == "1")
}

/// The build's one line for a module's native table.
fn native_report_line(module: &str, r: &relift_native::Report) -> String {
    format!(
        "native: {module}: {} patched ({}), {} outside the discovered functions",
        r.patched.iter().map(|(_, n)| n).sum::<u64>(),
        r.patched
            .iter()
            .map(|(k, n)| format!("{n} {k}"))
            .collect::<Vec<_>>()
            .join(", "),
        r.uncovered.len()
    )
}

/// Lifts and emits the project (the lifting child's whole job): the C of
/// every module, the unlifted list and the program files.
fn lift_and_emit(
    settings: &Settings,
    name: &str,
    out: &Path,
    mods: &[PathBuf],
    touchpad: bool,
    ui: &mut Ui,
) -> Result<EmitRecord, BoxError> {
    let exec = crate::switch::native::exec_mode(&settings.emit.exec)?;
    let import = import_dir(settings)?;
    if let Some((map, file)) = crate::gamedata::missing_source(&import)? {
        return Err(format!(
            "{}: the file it reads the game data from, {}, is missing; restore it or import the game again",
            map.display(),
            file.display()
        )
        .into());
    }
    let (mut loaded, npdm) = load_slots(&import)?;
    let (closed, catalog) = crate::switch::closed::check(npdm.as_ref(), &import)?;
    let boot = loaded.len();
    if !catalog.nros.is_empty() && (exec.native() || table_only() || !settings.emit.cold) {
        return Err("ldr:ro modules require --emit.exec lifted and --emit.cold=true".into());
    }
    let mut nro_paths = Vec::new();
    let nrr_hashes: Vec<_> = catalog.nrrs.into_iter().map(|(_, hash, _)| hash).collect();
    for (path, hash, nro) in catalog.nros {
        let nso = Nso::try_from(nro).map_err(|e| format!("{path}: {e}"))?;
        if relift_switch_formats::sha256(&nso.image) != hash {
            return Err(format!("{path}: NRR must identify the exact loadable NRO image").into());
        }
        let name = format!("nro_{}", loaded.len());
        if loaded.iter().any(|m| m.name == name) {
            return Err(format!("duplicate module name {name}").into());
        }
        loaded.push(crate::mods::user::Loaded {
            slot: name.clone(),
            name,
            nso,
        });
        nro_paths.push(path);
    }
    if let Some(n) = closed {
        ui.note(&Line::new().text(n));
    }
    let game = crate::projectfile::merged(Path::new("relift.toml"))?;
    let target_cpu = program_cpu(npdm.as_ref(), &game)?;
    let display_version = crate::display_version::resolve(&import, &game)?;
    let title_id = npdm
        .as_ref()
        .map(|n| format!("{:016x}", n.program_id))
        .unwrap_or_default();
    let mut stage = Stage::new(
        mods,
        &game,
        Path::new("."),
        &title_id,
        &mut loaded,
        out.join("analysis"),
    )?;
    if stage.writes[boot..].iter().any(|w| !w.is_empty()) {
        return Err("a code mod changed an NRR-authorized module".into());
    }
    for n in &stage.notes {
        ui.note(&Line::new().text(n.clone()));
    }
    let placed = program::place(loaded.into_iter().map(|m| (m.name, m.nso)).collect());
    ui.title(&format!(
        "relift build: {name} ({} module{}, {}-{})",
        placed.len(),
        if placed.len() == 1 { "" } else { "s" },
        std::env::consts::OS,
        std::env::consts::ARCH
    ));
    let cdir = out.join("c");
    let hints = crate::hints::read_flat(Path::new("relift.toml"))?;
    let mut game_settings = crate::game_settings::read(Path::new("relift.toml"))?;
    game_settings.extend(stage.settings());
    crate::game_settings::check_dir(Path::new("overrides"), &game_settings)?;
    stage.check_settings(
        &game_settings,
        &crate::game_settings::switch_section(Vec::new()).runtime,
    )?;
    let grants = crate::switch::closed::grants_code_memory(npdm.as_ref());
    let emitted = emit_modules(
        settings,
        target_cpu,
        &placed,
        &cdir,
        ui,
        (
            &hints,
            grants.as_deref(),
            crate::switch::closed::grants_text_writes(npdm.as_ref()),
            boot,
        ),
        &mut stage,
    )?;
    std::fs::create_dir_all(&cdir)?;

    if table_only() {
        let (entries, hooks) =
            crate::switch::native::entries_from_selected(&emitted.native_selected);
        let n =
            crate::switch::native::native_hooked_c(&placed, &emitted.coverage, &entries, &hooks)?;
        std::fs::create_dir_all(&cdir)?;
        let path = cdir.join("program_native.c");
        relift_cache::write_if_changed(&path, n.c.as_bytes())?;
        for (module, r) in &n.reports {
            ui.note(&Line::new().text(native_report_line(module, r)));
        }
        return Err("native: table only (RELIFT_NATIVE_TABLE_ONLY): analysis and the patch table are made, no lifted C and no program files; the build stops here".into());
    }
    let mut emitted = emitted;
    let cpu = Arm64 { cpu: target_cpu };
    let bases = placed
        .iter()
        .map(|p| (p.name.clone(), p.base))
        .collect::<Vec<_>>();
    let mods_c = stage.mods_c(cpu.abi_headers(), &bases);
    if let Some(text) = &mods_c {
        let path = cdir.join("mods.c");
        relift_cache::write_if_changed(&path, text.as_bytes())?;
        emitted.files.push(path);
        emitted.files.extend(stage.files.iter().cloned());
        emitted.files.extend(stage.write_hook_units(
            &cdir.join("mods"),
            "relift/arm64/mod.h",
            exec,
            &bases,
        )?);
    }
    relift_cache::write_if_changed(&out.join(ENTRIES), emitted.entries.as_bytes())?;
    relift_cache::write_if_changed(&out.join("total.txt"), emitted.total.as_bytes())?;
    let units: Vec<String> = if settings.emit.cold_first {
        emitted
            .cold_units
            .iter()
            .chain(&emitted.units)
            .cloned()
            .collect()
    } else {
        emitted
            .units
            .iter()
            .chain(&emitted.cold_units)
            .cloned()
            .collect()
    };
    let unlifted_file = out.join("unlifted.txt");
    relift_cache::write_if_changed(&unlifted_file, emitted.unlifted_list.as_bytes())?;
    relift_cache::write_if_changed(
        &out.join("undefined.txt"),
        emitted.undefined_list.as_bytes(),
    )?;
    let fpsr = emitted.fpsr;
    let fp_flags = fpsr.flags;
    for l in fpsr.report.lines().chain(emitted.fpcr.report.lines()) {
        ui.note(&Line::new().text(l));
    }
    let fpcr_const = emitted.fpcr.constant;
    let mut prog = Vec::new();
    let game = crate::projectfile::merged(Path::new("relift.toml"))?;
    let mut ports = game_ports(Path::new("relift.toml"))?;
    if touchpad && let Some(t) = relift_input::touchpad_port("switch") {
        ports.add_port(t)?;
    }
    let mut doc = crate::info::switch_document(
        &import,
        &game,
        &placed,
        name,
        game_settings.clone(),
        &ports,
        stage.info(),
    )?;
    if let Some(w) = crate::info::identity_gaps(&import, &game, &doc.identity, name) {
        ui.note(&Line::new().text(w));
    }
    if doc.identity.icon.is_none() {
        doc.identity.icon = Some(crate::icon::generated_icon(name));
    }
    let defaults =
        crate::game_settings::take_defaults(Path::new("relift.toml"), &mut doc.settings.runtime)?;
    crate::kind::stamp(&mut doc)?;
    crate::cpu::stamp(&mut doc, settings, !touchpad)?;
    if let Ok(mode) = std::env::var(EMIT_DAV1D_ASM) {
        doc.other.insert("dav1d_asm".into(), mode.into());
    }
    let info_c = cdir.join(crate::info::C_FILE);
    relift_cache::write_if_changed(
        &info_c,
        (crate::info::c_file(&doc) + &crate::info::image_id_c(&image_id(&placed))).as_bytes(),
    )?;
    prog.push(info_c);
    prog.extend(crate::winres::write(
        &cdir,
        doc.identity.title(&[]).unwrap_or(name),
        doc.identity.icon.as_ref(),
    )?);
    let settings_c = cdir.join("game_settings.c");
    relift_cache::write_if_changed(
        &settings_c,
        (crate::game_settings::generate_c(&game_settings)
            + &crate::game_settings::defaults_c(&defaults)
            + &crate::game_settings::places_c(&crate::game_settings::read_places(
                Path::new("relift.toml"),
                &doc.settings.runtime,
            )?))
            .as_bytes(),
    )?;
    prog.push(settings_c);
    let ports_c = cdir.join("game_ports.c");
    relift_cache::write_if_changed(&ports_c, game_ports_c(Path::new("relift.toml"))?.as_bytes())?;
    prog.push(ports_c);
    let console = program_console(npdm.as_ref(), &game)?;
    if placed.iter().any(|m| uses_shared_fonts(&m.nso)) {
        fallback_fonts(settings, &import, out, ui)?;
    }
    menu_font(settings, out)?;
    button_prompts(&game, &ports, &import, out, ui)?;
    // The programs of the console's GPU, translated when a run has told the device.
    let jobs = relift_proc::workers::jobs().max(1);
    let arch = crate::switch::shaders::arch_of(console);
    let found = crate::switch::shaders::discover_project(&import, out, arch, &game)?;
    if found.programs > 0 || !found.errors.is_empty() {
        ui.note(&Line::new().text(format!(
            "shaders: {} programs found in the import{}",
            found.programs,
            if found.errors.is_empty() {
                String::new()
            } else {
                format!(
                    "; not read: {}",
                    found
                        .errors
                        .iter()
                        .map(|(k, n)| format!("{n} {k}"))
                        .collect::<Vec<_>>()
                        .join(", ")
                )
            }
        )));
    }
    let built = crate::switch::shaders::build(
        out,
        jobs as usize,
        &crate::switch::shaders::host_modes(&settings.shader_math, false),
    )?;
    crate::switch::shaders::write_pack(out)?;
    if built.programs > 0 {
        let refused: Vec<String> = built
            .refused
            .iter()
            .map(|(k, n)| format!("{n} {k}"))
            .collect();
        ui.note(&Line::new().text(format!(
            "shaders: {} of {} translated{}",
            built.translated,
            built.programs,
            if refused.is_empty() {
                String::new()
            } else {
                format!("; refused: {}", refused.join(", "))
            }
        )));
    }
    if let Some((c, d)) = crate::switch::nvndriver::write(&placed, cpu, &cdir)? {
        if let Err(e) = &d.layout {
            ui.note(&Line::new().text(format!(
                "nvn driver: NVN{} {}, no device layout ({e})",
                if d.generation == crate::switch::nvndriver::Generation::Nvn1 {
                    1
                } else {
                    2
                },
                d.sdk.as_deref().unwrap_or("of unknown SDK"),
            )));
        }
        prog.push(c);
    }
    if exec.native() {
        let (entries, hooks) =
            crate::switch::native::entries_from_selected(&emitted.native_selected);
        let n =
            crate::switch::native::native_hooked_c(&placed, &emitted.coverage, &entries, &hooks)?;
        let path = cdir.join("program_native.c");
        relift_cache::write_if_changed(&path, n.c.as_bytes())?;
        prog.push(path);
        for (module, r) in &n.reports {
            ui.note(&Line::new().text(native_report_line(module, r)));
        }
        ui.note(&Line::new().text(if exec.lifted() {
            "native: program_native.c is linked; the program still runs lifted unless RELIFT_CPU_EXEC=native"
        } else {
            "native: program_native.c is linked; native execution required (no lifted fallback)"
        }));
    }
    let engine = emitted.engine.is_some();
    if engine {
        let glue = cdir.join("rtcode.c");
        relift_cache::write_if_changed(&glue, relift_rtcode::glue::c_glue(&cpu, &[]).as_bytes())?;
        prog.push(glue);
    }
    for f in program::program_files(
        &placed,
        program::Process {
            npdm: npdm.as_ref(),
            console,
            display_version: display_version.as_deref(),
            application_memory_mib: application_memory_mib(&game)?,
            nro_paths: &nro_paths,
            nrr_hashes: &nrr_hashes,
            mod_memory_mib: &stage
                .bundled
                .iter()
                .map(|b| b.extra_memory_mib.clone())
                .collect::<Vec<_>>(),
        },
        &units,
        &emitted.code_maps,
        program::Fp {
            flags: fp_flags,
            fpcr_const,
            trampoline: settings.emit.trampoline,
            mxcsr_entry: settings.emit.fp_mxcsr_entry,
            engine,
            exec,
        },
        mods_c.as_ref().map(|_| crate::mods::bundled::SYMBOL),
        true,
    ) {
        let path = cdir.join(&f.name);
        relift_cache::write_if_changed(&path, &f.bytes)?;
        if f.is_c() {
            prog.push(path);
        }
    }
    Ok(EmitRecord {
        modules: placed.iter().map(|p| p.name.clone()).collect(),
        lifted: emitted.files,
        prog,
        functions: emitted.functions,
        unlifted: emitted.unlifted,
        fp_program_wide: fpsr.program_wide,
        fp_part1: fpsr.part1,
        fp_flags: fp_flags || fpsr.program_wide,
        fpcr_const,
        cold: emitted.cold_files,
        engine,
    })
}

// Reopening the resolved path can run a newer build or fail with ENOENT
// after an updater replaces the executable. Procfs keeps the running image.
#[cfg(any(target_os = "linux", target_os = "android"))]
fn lift_executable() -> std::io::Result<PathBuf> {
    Ok(PathBuf::from("/proc/self/exe"))
}

#[cfg(not(any(target_os = "linux", target_os = "android")))]
use std::env::current_exe as lift_executable;

/// Runs the lift and emit in a child relift (this executable, the same
/// arguments, [`EMIT_RECORD`] set), so the memory they use is gone before
/// the compilers start, and reads back what it emitted.
fn lift_in_child(out: &Path, dav1d_asm: &str) -> Result<EmitRecord, BoxError> {
    std::fs::create_dir_all(out)?;
    let rec = out.join("emit.txt");
    let _ = std::fs::remove_file(&rec);
    let status = relift_proc::command(lift_executable()?)
        .args(std::env::args_os().skip(1))
        .env(EMIT_RECORD, &rec)
        .env(EMIT_DAV1D_ASM, dav1d_asm)
        .status()?;
    if !status.success() {
        return Err(format!("lifting failed ({status})").into());
    }
    EmitRecord::parse(&std::fs::read_to_string(&rec)?)
}

/// The package a cross build always makes.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum Packager {
    Android,
    Ios,
}

/// Whether the runtime's GDB server (runtime/core/gdbstub.c) is built in. A
/// player's package never has it: an iOS app, an APK signed with the
/// project's own key (`package.android-keystore`), and a desktop build that
/// makes an AppImage or a signed .app. Dev builds, desktop builds with
/// `package.appimage = "never"` (lane and development builds) and APKs with
/// the debug key keep it; it listens only when `debug.gdb` names a port.
pub(crate) fn debug_stub_built(
    dev: bool,
    cross: Option<Packager>,
    appimage: &str,
    android_keystore: &Path,
) -> bool {
    match cross {
        Some(Packager::Ios) => false,
        Some(Packager::Android) => android_keystore.as_os_str().is_empty(),
        None => dev || appimage == "never",
    }
}

/// How the program is built: shipped, with the runtime linked in and no
/// code loaded at run time, or dev (`relift run`), with the runtime as a
/// shared library and the miss path that hot-loads code
/// (`-DRL_HOTLOAD`, docs/abi.md section 6).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum Mode {
    Shipped,
    Dev,
}

/// The link flags that make a shared library on this host.
fn shlib_flags(name: &str) -> Vec<String> {
    if cfg!(windows) {
        vec!["-shared".into()]
    } else if cfg!(target_os = "macos") {
        vec![
            "-dynamiclib".into(),
            format!("-Wl,-install_name,@rpath/{name}"),
        ]
    } else {
        vec![
            "-shared".into(),
            "-Wl,--no-undefined".into(),
            format!("-Wl,-soname,{name}"),
        ]
    }
}

/// Give native Linux executables a stable ID for crash and stop reports,
/// including when the linker does not issue one by default.
pub(crate) fn program_build_id(native: bool) -> Option<String> {
    (cfg!(target_os = "linux") && native).then(|| "-Wl,--build-id=sha1".into())
}

/// The link flag that finds the shared library in `dir` beside the program,
/// wherever the pair lives.
pub(crate) fn rpath_here(dir: &str) -> Option<String> {
    if cfg!(windows) {
        None
    } else if cfg!(target_os = "macos") {
        Some(format!("-Wl,-rpath,@loader_path/{dir}"))
    } else {
        Some(format!("-Wl,-rpath,$ORIGIN/{dir}"))
    }
}

/// The file name of the runtime library on this host.
pub(crate) fn runtime_lib_name() -> &'static str {
    if cfg!(windows) {
        "relift_rt.dll"
    } else if cfg!(target_os = "macos") {
        "librelift_rt.dylib"
    } else {
        "librelift_rt.so"
    }
}

/// How to compile and link code for this build, kept for the dev server.
#[derive(Clone, Debug)]
pub struct BuildTools {
    /// The C compiler command: clang, or `zig cc`.
    pub cc: Vec<String>,
    /// Ninja, when found.
    pub ninja: Option<PathBuf>,
    /// Compile jobs.
    pub jobs: u32,
    /// The flags of hot-loaded code: those of lifted code with FPSR flags
    /// when any function produces them, as position-independent code with
    /// hidden symbols.
    pub hot_flags: Vec<String>,
    /// The link flags of a hot-loaded library.
    pub hot_link: Vec<String>,
}

/// What one build produced.
pub(crate) struct Built {
    pub(crate) exe: PathBuf,
    pub(crate) out: PathBuf,
    pub(crate) toolchain: BuildTools,
    pub(crate) cross: Option<crate::cross::Build>,
    pub(crate) screenfx_llvm: bool,
}

pub(crate) struct Compiler {
    pub(crate) args: Vec<String>,
    pub(crate) env: Vec<(String, String)>,
}

impl Compiler {
    pub(crate) fn plain(args: Vec<String>) -> Self {
        Self {
            args,
            env: Vec::new(),
        }
    }
}

/// Builds `plans` in order, each in its own directory, showing progress
/// on `row`; returns how many steps ran.
pub(crate) fn build_plans(
    ui: &mut Ui,
    row: usize,
    plans: &[(Plan, PathBuf)],
    (ninja, options): (Option<&Path>, BuildOptions<'_>),
    jobs: u32,
    note: &str,
) -> Result<usize, BoxError> {
    let compile = Metrics {
        unit: "files",
        note: Some(note.to_string()),
        elapsed: true,
        ..Metrics::default()
    };
    ui.update(row, compile.clone());
    let verbose = ui.verbosity() == Verbosity::Verbose;
    let mut finished = 0;
    for (plan, dir) in plans {
        std::fs::create_dir_all(dir)?;
        let base = finished;
        relift_build::build_with_env(plan, dir, ninja, jobs, options, &mut |e| match e {
            Event::Tick => ui.tick(),
            Event::Step { done, total, what } => {
                finished = base + done;
                ui.update(
                    row,
                    Metrics {
                        done: done as u64,
                        total: Some(total as u64),
                        ..compile.clone()
                    },
                );
                if verbose {
                    ui.detail(&Line::new().text(format!("  {what}")));
                }
            }
        })?;
    }
    Ok(finished)
}

/// A local `cargo build --release` can use live sources without recording
/// an absolute build path. Only recognize the workspace's own target layout.
fn release_checkout(exe: &Path) -> Option<PathBuf> {
    let profile = exe.parent()?;
    let target = profile.parent()?;
    let root = target.parent()?;
    (exe.is_absolute()
        && profile.ends_with("release")
        && target.ends_with("target")
        && root.join("Cargo.toml").is_file()
        && root.join("relift/Cargo.toml").is_file()
        && root
            .join("runtime/core/include/relift/abi_core.h")
            .is_file())
    .then(|| root.join("runtime"))
}

/// Distribution builds embed dependency notices and use only the pack by
/// default. Debug builds also support custom Cargo target directories.
pub(crate) fn checkout_runtime() -> Option<PathBuf> {
    if HAS_EMBEDDED_RUST_NOTICES {
        return None;
    }
    if cfg!(debug_assertions) {
        let rt = Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime");
        return rt.join("core").is_dir().then_some(rt);
    }
    release_checkout(&std::env::current_exe().ok()?)
}

/// An explicit runtime takes priority over local sources, then the pack.
/// Propagate cache errors rather than looking in the working directory.
pub(crate) fn runtime_dir(settings: &Settings) -> Result<PathBuf, BoxError> {
    if !settings.runtime_dir.as_os_str().is_empty() {
        return Ok(settings.runtime_dir.clone());
    }
    if let Some(rt) = checkout_runtime() {
        return Ok(rt);
    }
    packed_runtime(&cache_root(settings)?)
}

/// [`RUNTIME_PACK`] unpacked under the cache root `cache`.
fn packed_runtime(cache: &Path) -> Result<PathBuf, BoxError> {
    use sha2::Digest;
    let hash = sha2::Sha256::digest(RUNTIME_PACK);
    let hex: String = hash[..8].iter().map(|b| format!("{b:02x}")).collect();
    let dst = cache.join("runtime").join(hex);
    crate::runtime_pack::unpack(RUNTIME_PACK, &dst)?;
    Ok(crate::paths::canonical(dst.join("runtime"))?)
}

#[cfg(test)]
mod runtime_dir_tests {
    use super::*;

    #[cfg(not(debug_assertions))]
    #[test]
    fn a_relocated_release_uses_the_pack_even_when_the_checkout_exists() {
        let mut settings = configulator::Configulator::<Settings>::new()
            .load()
            .unwrap();
        let cache = std::env::temp_dir().join(format!("relift-release-{}", std::process::id()));
        settings.cache_dir = cache.clone();
        settings.runtime_dir.clear();
        let rt = runtime_dir(&settings).unwrap();
        assert!(rt.starts_with(crate::paths::canonical(&cache).unwrap()));
        assert!(rt.join("tools/gdb/relift_diff.py").is_file());
        std::fs::remove_dir_all(cache).unwrap();
    }

    #[test]
    fn without_a_source_tree_the_packed_runtime_is_unpacked_into_the_cache() {
        let cache =
            std::env::temp_dir().join(format!("relift-packed-runtime-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&cache);
        let rt = packed_runtime(&cache).unwrap();
        let packed_root = crate::paths::canonical(cache.join("runtime")).unwrap();
        assert!(rt.starts_with(packed_root), "{}", rt.display());
        assert!(rt.join("core/include/relift/abi_core.h").is_file());
        assert!(rt.join("guests/windows/callbacks.txt").is_file());
        let manifest = rt.join("../cpus/rtcode/Cargo.toml");
        assert!(manifest.is_file(), "{} is missing", manifest.display());
        assert!(rt.join("../cpus/rtcode/Cargo.lock").is_file());
        assert!(rt.join("../LICENSE").is_file());
        assert!(rt.join("../cpus/arm64/NOTICE-sail-arm").is_file());
        assert!(rt.join("../cpus/arm64/NOTICE-AARCHMRS").is_file());
        assert!(rt.join("../cpus/x86/NOTICE-sail-x86").is_file());
        let result = relift_proc::command(env!("CARGO"))
            .current_dir(manifest.parent().unwrap())
            .args([
                "metadata",
                "--offline",
                "--locked",
                "--all-features",
                "--format-version=1",
            ])
            .output()
            .unwrap();
        assert!(
            result.status.success(),
            "{}",
            String::from_utf8_lossy(&result.stderr)
        );
        // The same folder again, already complete.
        assert_eq!(packed_runtime(&cache).unwrap(), rt);
        std::fs::remove_dir_all(&cache).unwrap();
    }

    fn mtime(p: &Path) -> std::time::SystemTime {
        std::fs::metadata(p).and_then(|m| m.modified()).unwrap()
    }

    #[test]
    fn a_second_runtime_refresh_keeps_every_mtime_and_a_changed_file_is_updated() {
        let top = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("..")
            .join("target")
            .join(format!("relift-mirror-runtime-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&top);
        let (src, dst) = (top.join("src"), top.join("dst"));
        let put = |rel: &str, body: &str| {
            let f = src.join(rel);
            std::fs::create_dir_all(f.parent().unwrap()).unwrap();
            relift_cache::write_if_changed(&f, body.as_bytes()).unwrap();
        };
        put("cpus/arm64/include/relift/arm64/abi.h", "#pragma once");
        put("cpus/arm64/a.c", "int a;");
        put("cpus/arm64/gone.c", "int gone;");
        put("cpus/arm64/tests/t.c", "skip");
        let layers = ["cpus"];
        mirror_runtime(&src, &dst, &layers).unwrap();
        let abi = dst.join("cpus/arm64/include/relift/arm64/abi.h");
        let a = dst.join("cpus/arm64/a.c");
        let (abi_before, a_before) = (mtime(&abi), mtime(&a));
        assert!(!dst.join("cpus/arm64/tests").exists());
        std::thread::sleep(std::time::Duration::from_millis(50));
        mirror_runtime(&src, &dst, &layers).unwrap();
        assert_eq!(mtime(&abi), abi_before);
        assert_eq!(mtime(&a), a_before);
        put("cpus/arm64/a.c", "int a2;");
        std::fs::remove_file(src.join("cpus/arm64/gone.c")).unwrap();
        mirror_runtime(&src, &dst, &layers).unwrap();
        assert_eq!(std::fs::read_to_string(&a).unwrap(), "int a2;");
        assert!(!dst.join("cpus/arm64/gone.c").exists());
        assert_eq!(mtime(&abi), abi_before);
        std::fs::remove_dir_all(&top).unwrap();
    }

    #[cfg(unix)]
    fn add_symlink_fixtures(top: &Path, src: &Path) {
        let outside = top.join("outside");
        std::fs::create_dir(&outside).unwrap();
        relift_cache::write_if_changed(&outside.join("secret.h"), b"not in the runtime").unwrap();
        std::os::unix::fs::symlink(outside.join("secret.h"), src.join("core/leak.h")).unwrap();
        std::os::unix::fs::symlink(&outside, src.join("core/leak-dir")).unwrap();
        std::os::unix::fs::symlink(&outside, src.join("untrusted-layer")).unwrap();
    }

    #[cfg(not(unix))]
    fn add_symlink_fixtures(_: &Path, _: &Path) {}

    #[test]
    fn pack_and_staging_share_safe_runtime_membership() {
        let top = std::env::temp_dir().join(format!("relift-membership-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&top);
        let src = top.join("runtime");
        let dst = top.join("staged");
        std::fs::create_dir_all(src.join("core")).unwrap();
        std::fs::create_dir_all(dst.join("core")).unwrap();
        relift_cache::write_if_changed(&dst.join("core/private.key"), b"stale staged entry")
            .unwrap();
        for name in [
            "source.c",
            "table.def",
            "piece.inc",
            "private.key",
            "stray.o",
        ] {
            relift_cache::write_if_changed(&src.join("core").join(name), b"placeholder").unwrap();
        }
        add_symlink_fixtures(&top, &src);
        mirror_runtime(&src, &dst, &["core", "untrusted-layer"]).unwrap();
        assert!(!dst.join("untrusted-layer").exists());
        let mut staged: Vec<_> = std::fs::read_dir(dst.join("core"))
            .unwrap()
            .map(|entry| entry.unwrap().file_name().into_string().unwrap())
            .collect();
        staged.sort();
        let packed = crate::runtime_pack::pack(&top, &["runtime".to_string()], Vec::new()).unwrap();
        let packed: Vec<_> = crate::runtime_pack::files(&packed)
            .unwrap()
            .into_iter()
            .map(|(name, _)| name)
            .collect();
        std::fs::remove_dir_all(&top).unwrap();
        assert_eq!(
            (staged, packed),
            (
                ["piece.inc", "source.c", "table.def"]
                    .map(str::to_owned)
                    .to_vec(),
                [
                    "runtime/core/piece.inc",
                    "runtime/core/source.c",
                    "runtime/core/table.def"
                ]
                .map(str::to_owned)
                .to_vec(),
            )
        );
    }

    #[test]
    fn the_nvn_hook_test_names_the_header_beside_its_production_includer() {
        let dir = Path::new(concat!(env!("CARGO_MANIFEST_DIR"), "/../runtime"))
            .join("guests/switch/nvn/tests");
        let test = std::fs::read_to_string(dir.join("test_nvn_obj.c")).unwrap();
        let include = test
            .lines()
            .filter_map(|line| line.strip_prefix("#include \""))
            .find_map(|line| {
                line.strip_suffix('"')
                    .filter(|p| p.ends_with("nvn_obj_test_hook.h"))
            })
            .unwrap();
        assert!(
            dir.join(include).is_file(),
            "{include} does not resolve from the test's directory"
        );
    }

    #[test]
    fn native_switch_staging_does_not_carry_the_browser_host() {
        let src = Path::new(concat!(env!("CARGO_MANIFEST_DIR"), "/../runtime"));
        let dst = std::env::temp_dir().join(format!("relift-switch-stage-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dst);
        std::fs::create_dir_all(&dst).unwrap();
        crate::switch::nvndriver::write_stamp(&dst, "test translator").unwrap();
        let stamp = dst.join("nvn_stamp.h");
        let before = mtime(&stamp);
        mirror_runtime(src, &dst, SWITCH_LAYERS.mirror).unwrap();
        let found = dst.join("host/wasm/gb.c").is_file();
        let stamp_after = std::fs::metadata(&stamp).and_then(|meta| meta.modified());
        std::fs::remove_dir_all(&dst).unwrap();
        assert_eq!(
            stamp_after.unwrap(),
            before,
            "a refresh changed the generated translator stamp"
        );
        assert!(
            !found,
            "Switch stages a browser TU without its guest headers"
        );
    }

    #[test]
    fn runtime_mirror_keeps_included_c_fragments() {
        let root = std::env::temp_dir().join(format!("relift-mirror-inc-{}", std::process::id()));
        let src = Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime");
        let fragment = Path::new("guests/switch/nvn/nvn_rec_diff.inc");
        let expected = std::fs::read(src.join(fragment)).unwrap();
        mirror_runtime(&src, &root, &["guests/switch/nvn"]).unwrap();
        let mirrored = std::fs::read(root.join(fragment));
        std::fs::remove_dir_all(&root).unwrap();
        assert_eq!(
            mirrored.expect("the C include must survive mirroring"),
            expected
        );
    }

    #[test]
    fn the_source_tree_and_the_setting_come_first() {
        let root = Path::new(env!("CARGO_MANIFEST_DIR")).parent().unwrap();
        let exe = root.join("target/release/relift");
        assert_eq!(release_checkout(&exe), Some(root.join("runtime")));
        assert_eq!(release_checkout(&root.join("bin/relift")), None);
        assert_eq!(release_checkout(Path::new("target/release/relift")), None);
        let mut settings = configulator::Configulator::<Settings>::new()
            .load()
            .unwrap();
        settings.runtime_dir = root.join("custom");
        assert_eq!(runtime_dir(&settings).unwrap(), settings.runtime_dir);
        if cfg!(debug_assertions) && !HAS_EMBEDDED_RUST_NOTICES {
            settings.runtime_dir.clear();
            assert_eq!(
                runtime_dir(&settings).unwrap().canonicalize().unwrap(),
                root.join("runtime").canonicalize().unwrap()
            );
        }
    }

    #[test]
    fn unpack_failure_does_not_select_a_relative_runtime() {
        let file = std::env::current_exe().unwrap();
        assert!(packed_runtime(&file).is_err());
    }
}

/// The runtime sources a build compiles, copied under the project's build
/// directory (`layers` of `src` into `dst`), so the compile commands name
/// files inside the cache and read the same wherever the cache or relift
/// lives. Only what changed is written, so a copy of another version of
/// the runtime rebuilds only what differs. C, headers, included fragments
/// and assembly are copied (`.asm` covers dav1d's NASM configuration).
pub(crate) fn mirror_runtime(src: &Path, dst: &Path, layers: &[&str]) -> Result<PathBuf, BoxError> {
    const NOT_NATIVE_INPUTS: &[&str] = &[
        "core/shaders",
        "core/embed",
        "cpus/arm64/embed",
        "gpuapi/vk/gen/i386",
        "gpuapi/vk/gen/win64",
        "guests/switch/nvn/tools",
        "guests/switch/vk/demo",
    ];
    let generated: &[&str] = if layers.contains(&"guests/switch") {
        &["nvn_stamp.h"]
    } else {
        &[]
    };
    relift_cache::sync_tree_preserving(src, dst, generated, &|rel, kind| {
        if NOT_NATIVE_INPUTS.iter().any(|p| rel.starts_with(p))
            || !layers.iter().any(|layer| {
                let layer = Path::new(layer);
                rel.starts_with(layer) || layer.starts_with(rel)
            })
        {
            return false;
        }
        rel.file_name()
            .and_then(|n| n.to_str())
            .is_some_and(crate::runtime_pack::kept)
            && (kind.is_dir() || (kind.is_file() && crate::runtime_pack::native_source(rel)))
    })
    .map_err(|e| format!("{}: {e}", src.display()))?;
    Ok(dst.to_path_buf())
}

pub(crate) fn build_project(
    settings: &Settings,
    targets: &[String],
    mods: &[PathBuf],
    mode: Mode,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    if let [target, _, ..] = targets {
        return Err(format!("target {target}: only one target builds at a time").into());
    }
    if !Path::new("relift.toml").is_file() {
        return Err(
            "relift.toml: not found in this folder; run `relift import <dump>` here first, or change to the project folder"
                .into(),
        );
    }
    let (name, out) = project_out(settings)?;
    let target = targets.first();
    let cross_target = target
        .map(|t| crate::cross::target(t))
        .transpose()?
        .flatten();
    if let Some(t) = target
        && cross_target.is_some()
        && mode == Mode::Dev
    {
        return Err(format!("relift run does not run on {t} yet").into());
    }
    let croot = crate::paths::canonical(cache_root(settings)?)?;
    let emit_record = std::env::var_os(EMIT_RECORD);
    if emit_record.is_none() {
        crate::runtime_link::ensure_video_sources(&croot)?;
    }
    let cross = cross_target
        .map(|c| {
            crate::cross::Build::prepare(settings, c, &name, crate::switch::build::RESERVATION)
        })
        .transpose()?;
    let os = match &cross {
        None => std::env::consts::OS,
        Some(crate::cross::Build::Android(_)) => "android",
        Some(crate::cross::Build::Ios(i)) if i.target.sdk == "macosx" => "macos",
        Some(crate::cross::Build::Ios(_)) => "ios",
    };
    if let Some(why) = fp_mxcsr_os_refusal(os).filter(|_| settings.emit.fp_mxcsr_entry) {
        return Err(why.into());
    }
    if let Some(rec) = emit_record {
        let r = lift_and_emit(settings, &name, &out, mods, cross.is_some(), ui)?;
        relift_cache::write_if_changed(Path::new(&rec), r.to_text().as_bytes())?;
        std::process::exit(0);
    }
    let rt = mirror_runtime(
        &runtime_dir(settings)?,
        &out.join("runtime"),
        SWITCH_LAYERS.mirror,
    )?;
    let mut extras = match &cross {
        Some(c) => c.extras(&rt, true)?,
        None => crate::runtime_link::extras(&rt, &croot)?,
    };
    let emitted = lift_in_child(&out, &extras.dav1d_asm_mode())?;
    // The child printed the module rows; registering them again keeps the
    // compile row's columns in line with them.
    for m in &emitted.modules {
        ui.row(m);
    }
    let compile_row = ui.row("");
    let cdir = out.join("c");
    let unlifted_file = out.join("unlifted.txt");
    let (lifted, prog) = (emitted.lifted, emitted.prog);
    crate::switch::nvndriver::write_stamp(&rt, crate::switch::shaders::STAMP)?;
    let dev = mode == Mode::Dev;
    let stub = debug_stub_built(
        dev,
        cross.as_ref().map(|c| match c {
            crate::cross::Build::Android(_) => Packager::Android,
            crate::cross::Build::Ios(_) => Packager::Ios,
        }),
        &settings.package.appimage,
        &settings.package.android_keystore,
    );
    let hotload: Vec<String> = if dev {
        vec!["-DRL_HOTLOAD".into()]
    } else if cfg!(windows) {
        vec!["-DRL_STATIC_RUNTIME".into()]
    } else {
        Vec::new()
    };
    let inc = |p: &str| format!("-I{}", rt.join(p).display());
    let cc = match &cross {
        Some(c) => c.cc()?,
        None if dev => c_compiler(&settings.toolchain)?,
        None => release_compiler(settings)?,
    };
    let cpu_target = match &cross {
        None => Some(crate::cpu::host(settings)?),
        Some(_) => None,
    };
    let cpu_flags: Vec<String> = match &cpu_target {
        Some(t) => {
            let (flags, note) = t.build_flags(&cc, &croot)?;
            if let Some(n) = note {
                ui.note(
                    &Line::new()
                        .paint(Paint::Yellow, "warning")
                        .text(format!(": {n}")),
                );
            }
            flags
        }
        None => Vec::new(),
    };
    let arch: Vec<String> = match &cross {
        Some(c) => rcpc_flags(c.name()),
        None => host_arch_flags(cpu_target.as_ref(), &cpu_flags),
    };
    let pgo = if dev {
        crate::pgo::Pgo::Off
    } else {
        crate::pgo::Pgo::prepare(settings, &out, &cc)?
    };
    if pgo.is_generate() && cross.is_some() {
        return Err("--profile-generate needs a native host build".into());
    }
    let zig = cross.is_none() && cc.len() > 1;
    let base: Vec<String> = ["-std=c11", "-O2", "-g", "-ffp-contract=off"]
        .iter()
        .map(|s| s.to_string())
        .chain(arch)
        .chain(pgo.compile_flags())
        .chain(zig.then_some("-fno-sanitize=undefined".to_string()))
        .chain(
            cross
                .as_ref()
                .filter(|c| c.pic())
                .map(|_| "-fPIC".to_string()),
        )
        .collect();
    // Lifted code gets line tables only: full -g makes clang track every
    // local of functions with tens of thousands of them, which made one
    // large shard take minutes instead of seconds. Crash mapping needs only
    // the function maps and line tables (docs/abi.md section 11).
    let lifted_flags: Vec<String> = base
        .iter()
        .map(|f| {
            if f != "-g" {
                f.clone()
            } else if settings.emit.line_tables {
                "-gline-tables-only".to_string()
            } else {
                "-g0".to_string()
            }
        })
        .chain(["-fno-omit-frame-pointer", "-mno-omit-leaf-frame-pointer"].map(String::from))
        .chain(SWITCH_LAYERS.lifted_inc.iter().map(|p| inc(p)))
        .chain(hotload.iter().cloned())
        .collect();
    // Code that produces FPSR flags gets them from host FP operations,
    // which the compiler must then neither fold nor reorder.
    let lifted_flags: Vec<String> = lifted_flags
        .into_iter()
        .chain(emitted.fpcr_const.then(|| "-DRL_FPCR_CONST".to_string()))
        .chain(
            settings
                .emit
                .fp_mxcsr_entry
                .then(|| "-DRL_FP_MXCSR_ENTRY".to_string()),
        )
        .collect();
    // Strict FP leaves the SLP vectorizer nothing to vectorize in lifted code but
    // the integer checks of the FP fast paths, on which it spent most of the
    // compile of FP-heavy functions (minutes per file).
    let strict = [
        "-DRL_FP_FLAGS",
        "-ffp-exception-behavior=strict",
        "-fno-slp-vectorize",
    ]
    .map(String::from);
    let flag_flags: Vec<String> = lifted_flags.iter().cloned().chain(strict).collect();
    let pic: Vec<String> = if cfg!(windows) && cross.is_none() {
        Vec::new()
    } else {
        ["-fPIC", "-fvisibility=hidden"].map(String::from).into()
    };
    let hot_flags: Vec<String> = if emitted.fp_flags {
        flag_flags.clone()
    } else {
        lifted_flags.clone()
    }
    .into_iter()
    .chain(pic.iter().cloned())
    .collect();
    let cold_flags: Vec<String> = if emitted.fp_flags {
        &flag_flags
    } else {
        &lifted_flags
    }
    .iter()
    .filter_map(|f| match f.as_str() {
        "-O2" => Some("-Os".into()),
        "-gline-tables-only" => None,
        _ => Some(f.clone()),
    })
    .chain(
        [
            "-g0",
            "-fno-asynchronous-unwind-tables",
            "-fno-unwind-tables",
            "-DRL_COLD_TEXT",
        ]
        .map(String::from),
    )
    .chain(pic.iter().cloned())
    .chain((COLD_FAR && cross.is_none()).then(|| "-mcmodel=large".to_string()))
    .collect();
    let lifted_flags = if emitted.fp_program_wide {
        flag_flags.clone()
    } else {
        lifted_flags
    };
    extras.with_screenfx(&croot, cross.as_ref())?;
    if crate::switch::shaders::has_programs(&out) {
        extras.with_xlate(crate::xlate::library(
            &croot,
            &runtime_dir(settings)?,
            cross.as_ref(),
        )?);
        ui.note(&Line::new().text(
            "shaders: the program makes its shader tables on the device when they do not fit it",
        ));
    }
    // a game's own look of the settings screen: RmlUi compiled in, the theme beside the program
    let theme = crate::menu_theme::of(&crate::projectfile::merged(Path::new("relift.toml"))?)?;
    if theme.is_some() {
        crate::runtime_link::ensure_rmlui_source(&croot)?;
        extras.rmlui = crate::runtime_link::find_rmlui(&croot);
        ui.note(&Line::new().text(match &extras.rmlui {
            Some(d) => format!("menu: the theme's look, with RmlUi ({})", d.display()),
            None => "menu: RmlUi is off (RELIFT_RMLUI_DIR=off), the theme is not used".into(),
        }));
    }
    ui.note(&Line::new().text(extras.note()));
    let rt_flags: Vec<String> = base
        .iter()
        .cloned()
        .chain(
            [
                "-fno-omit-frame-pointer",
                "-D_GNU_SOURCE",
                "-D_DARWIN_C_SOURCE",
                "-DRL_BUILDING_RUNTIME",
                "-DRL_CHECKS",
            ]
            .map(String::from),
        )
        .chain(SWITCH_LAYERS.rt_inc.iter().map(|p| inc(p)))
        .chain(extras.defines())
        .chain(hotload.iter().cloned())
        .chain(
            pgo.is_generate()
                .then(|| crate::pgo::GENERATE_DEFINE.to_string()),
        )
        .chain(
            (!stub)
                .then(|| ["-DRL_NO_DEBUG_STUB", "-DRL_NO_NATIVE_EXEC"].map(String::from))
                .into_iter()
                .flatten(),
        )
        .collect();
    let lib_flags: Vec<String> = if dev || cross.as_ref().is_some_and(crate::cross::Build::pic) {
        rt_flags
            .iter()
            .cloned()
            .chain(pic.iter().cloned())
            .collect()
    } else {
        rt_flags.clone()
    };
    let bdir = match &cross {
        Some(c) => out.join(c.name()),
        None if dev => out.join("dev"),
        None => out.clone(),
    };
    let obj = |src: &Path, tag: &str| {
        let stem = src
            .strip_prefix(&cdir)
            .or_else(|_| src.strip_prefix(&rt))
            .unwrap_or(src);
        bdir.join("obj")
            .join(pgo.obj_tag(tag))
            .join(stem)
            .with_extension("o")
    };
    let mut compiles: Vec<Compile> = lifted
        .iter()
        .map(|s| Compile {
            src: s.clone(),
            obj: obj(s, "lifted"),
            flags: lifted_flags.clone(),
            pool: None,
            stage: 0,
        })
        .collect();
    for s in &emitted.cold {
        compiles.push(Compile {
            src: s.clone(),
            obj: obj(s, "lifted"),
            flags: cold_flags.clone(),
            pool: None,
            stage: 0,
        });
    }
    for s in &emitted.fp_part1 {
        compiles.push(Compile {
            src: s.clone(),
            obj: obj(s, "lifted").with_extension("p1.o"),
            flags: flag_flags
                .iter()
                .cloned()
                .chain(["-DRL_PART=1".to_string()])
                .collect(),
            pool: None,
            stage: 0,
        });
    }
    let prog_flags: Vec<String> = rt_flags
        .iter()
        .filter(|f| !dev || *f != "-DRL_BUILDING_RUNTIME")
        .cloned()
        .collect();
    let (prog, resources) = crate::winres::split(&prog);
    for s in &prog {
        compiles.push(Compile {
            src: s.clone(),
            obj: obj(s, "lifted"),
            flags: prog_flags
                .iter()
                .cloned()
                .chain([build_dir_flag(&out)])
                .collect(),
            pool: None,
            stage: 0,
        });
    }
    if settings.build.profile_scope == "hot" && pgo != crate::pgo::Pgo::Off {
        let own = pgo.compile_flags();
        for compile in &mut compiles {
            if crate::hot::is_hot_shard(&compile.src) {
                continue;
            }
            if let Some(at) = compile
                .flags
                .windows(own.len())
                .position(|flags| flags == own)
            {
                compile.flags.drain(at..at + own.len());
            }
            compile.flags.retain(|f| f != crate::pgo::GENERATE_DEFINE);
            let tagged = bdir.join("obj").join(pgo.obj_tag("lifted"));
            if let Ok(rest) = compile.obj.strip_prefix(tagged) {
                compile.obj = bdir.join("obj").join("lifted").join(rest);
            }
        }
    }
    let mut rt_compiles: Vec<Compile> = crate::layers::runtime_sources(&rt, &SWITCH_LAYERS)?
        .into_iter()
        .map(|s| Compile {
            obj: obj(&s, "rt"),
            flags: lib_flags.clone(),
            src: s,
            pool: None,
            stage: 0,
        })
        .collect();
    rt_compiles.extend(extras.compiles(&rt, &lib_flags, &|s| obj(s, "rt")));
    crate::cpu::apply_runtime_cpu(&mut rt_compiles, &cpu_flags, !dev);
    let exe = match &cross {
        Some(c) => bdir.join(c.program(&crate::progname::stem())),
        None => bdir.join(crate::progname::program()),
    };
    let ninja = tool(&settings.toolchain.ninja, "ninja");
    let jobs = relift_build::job_count(settings.jobs);
    let mut libs: Vec<String> = if let Some(c) = &cross {
        c.libs(&crate::progname::stem())
    } else if cfg!(windows) {
        ["-lpthread", "-lm", "-lws2_32"].map(String::from).into()
    } else {
        ["-lpthread", "-lm"].map(String::from).into()
    };
    let engine = emitted
        .engine
        .then(|| {
            crate::rtcode::library(
                settings,
                &runtime_dir(settings)?,
                cross.as_ref().map(crate::cross::Build::triple),
                "arm64",
            )
        })
        .transpose()?;
    if let Some(lib) = &engine {
        libs.push(lib.display().to_string());
    }
    let link_cpu = crate::cpu::zig_link_flags(&cc, &cpu_flags);
    libs.extend(link_cpu.iter().cloned());
    libs.extend(pgo.link_flags());
    if COLD_FAR && cross.is_none() && !emitted.cold.is_empty() {
        let script = out.join("cold.ld");
        relift_cache::write_if_changed(&script, COLD_SCRIPT.as_bytes())?;
        libs.push("-T".into());
        libs.push(script.display().to_string());
    }
    if let (Some(t), Some(_)) = (&theme, &extras.rmlui) {
        crate::menu_theme::install(t, &import_dir(settings)?, &bdir)?;
        // RmlUi is C++: its standard library, as the C++ layers link it (layers.rs)
        libs.extend(
            match &cross {
                Some(crate::cross::Build::Android(_)) => {
                    &["-static-libstdc++", "-lc++_static", "-lc++abi"][..]
                }
                Some(crate::cross::Build::Ios(_)) => &[][..],
                None if cc.first().is_some_and(|c| c.ends_with("zig"))
                    || cfg!(target_vendor = "apple") =>
                {
                    &["-lc++"][..]
                }
                None => &["-lstdc++"][..],
            }
            .iter()
            .map(|l| (*l).to_string()),
        );
    }
    let rt_lib = if cfg!(windows) {
        bdir.join(runtime_lib_name())
    } else {
        bdir.join("rt").join(runtime_lib_name())
    };
    let mut plans = Vec::new();
    let archived = zig.then(|| rt_compiles.iter().map(|c| c.obj.clone()).collect());
    if dev {
        let pools = memory_pools(&mut rt_compiles, jobs);
        plans.push((
            Plan {
                cc: cc.clone(),
                asm: extras.assembler(),
                compiles: rt_compiles,
                output: rt_lib.clone(),
                link_inputs: engine.iter().cloned().collect(),
                link_flags: shlib_flags(runtime_lib_name())
                    .into_iter()
                    .chain(libs.iter().cloned())
                    .chain(extras.libs())
                    .collect(),
                pools,
                root: Some(croot.clone()),
            },
            bdir.join("rt"),
        ));
        let pools = memory_pools(&mut compiles, jobs);
        plans.push((
            Plan {
                cc: cc.clone(),
                asm: extras.assembler(),
                compiles,
                output: exe.clone(),
                link_inputs: engine.iter().cloned().collect(),
                link_flags: [rt_lib.display().to_string()]
                    .into_iter()
                    .chain(resources.iter().cloned())
                    .chain(rpath_here("rt"))
                    .chain(libs.iter().cloned())
                    .chain(program_build_id(cross.is_none()))
                    .collect(),
                pools,
                root: Some(croot.clone()),
            },
            bdir.clone(),
        ));
    } else {
        compiles.extend(rt_compiles);
        let pools = memory_pools(&mut compiles, jobs);
        plans.push((
            Plan {
                cc: cc.clone(),
                asm: extras.assembler(),
                compiles,
                output: exe.clone(),
                link_inputs: engine
                    .into_iter()
                    .chain(pgo.link_input().cloned())
                    .collect(),
                link_flags: resources
                    .iter()
                    .cloned()
                    .chain(libs.iter().cloned())
                    .chain(extras.libs())
                    .chain(program_build_id(cross.is_none()))
                    .collect(),
                pools,
                root: Some(croot.clone()),
            },
            bdir.clone(),
        ));
    }
    let note = format!(
        "{} {}{}, -j{jobs}",
        cc_name(&cc),
        lifted_flags
            .iter()
            .find(|f| f.starts_with("-O"))
            .map_or("", String::as_str),
        pgo.note().map_or_else(String::new, |n| format!(", {n}"))
    );
    ui.begin(compile_row, "compile");
    let finished = build_plans(
        ui,
        compile_row,
        &plans,
        (
            ninja.as_deref(),
            BuildOptions {
                env: &[],
                archived: archived.as_ref(),
            },
        ),
        jobs,
        &note,
    )?;
    ui.done(
        compile_row,
        if finished == 0 {
            Line::new().text(format!("up to date, {note}"))
        } else {
            Line::new().text(format!("{}, {note}", noun(finished as u64, "file")))
        },
    );
    summarize(
        ui,
        emitted.functions,
        emitted.unlifted,
        &unlifted_file,
        &exe,
    );
    let screenfx_llvm = crate::runtime_notices::screenfx_llvm(
        extras.screenfx.is_some() || extras.xlate.is_some(),
        cross
            .as_ref()
            .map_or(env!("RELIFT_TARGET"), crate::cross::Build::triple),
        zig,
    );
    if cross.is_none() {
        crate::mods::data::install(Path::new("data-mods"), &bdir)?;
        crate::runtime_notices::beside(&exe, screenfx_llvm)?;
    }
    Ok(Built {
        exe,
        out,
        cross,
        screenfx_llvm,
        toolchain: BuildTools {
            cc,
            ninja,
            jobs,
            hot_flags,
            hot_link: shlib_flags("unit")
                .into_iter()
                .filter(|f| !f.contains("soname") && !f.contains("install_name"))
                .chain(link_cpu)
                .chain([rt_lib.display().to_string()])
                .collect(),
        },
    })
}

fn summarize(ui: &mut Ui, functions: usize, unlifted: usize, list: &Path, exe: &Path) {
    let paint = if unlifted > 0 {
        Paint::Yellow
    } else {
        Paint::Plain
    };
    ui.summary(
        &Line::new()
            .paint(Paint::Green, "built")
            .text(format!(" {}, ", noun(functions as u64, "function")))
            .paint(
                paint,
                format!("{} instructions not lifted", count(unlifted as u64)),
            )
            .text(", ")
            .text(duration(ui.elapsed()))
            .text(" in all"),
    );
    if unlifted > 0 {
        ui.summary(&Line::new().text(format!("  not lifted, with addresses: {}", list.display())));
    }
    ui.summary(&Line::new().text(format!("  output: {}", exe.display())));
}

/// `relift info`.
///
/// # Errors
///
/// No binary to read, or it holds no self-description.
pub fn run_info(settings: &Settings, binary: Option<&Path>) -> Result<(), BoxError> {
    let exes = match project_out(settings) {
        Ok((_, out)) => {
            let exe = crate::progname::program();
            vec![out.join(&exe), out.join("dev").join(&exe)]
        }
        Err(_) => Vec::new(),
    };
    crate::info::run(binary, &exes)
}

/// `relift build`.
///
/// # Errors
///
/// No relift.toml or import, a module that does not parse, or a failed
/// compile or link.
pub fn run_build(
    settings: &Settings,
    targets: &[String],
    mods: &[PathBuf],
    dev: bool,
    ui: &mut Ui,
) -> Result<(), BoxError> {
    let guest = crate::guests::of_project()?;
    if targets == ["wasm32-wasip1"] {
        if (dev || !mods.is_empty()) && !guest.has_wasi() {
            return Err("--dev and --mods require a cartridge project for wasm32-wasip1".into());
        }
        match () {
            () if !Path::new("relift.toml").exists() && Path::new("input.wasm").is_file() => {
                crate::wasm_command::build(settings, ui)?;
            }
            () if guest.builds_wasi() => {
                guest.build_wasi(settings, mods, !dev, ui)?;
            }
            () => {
                let cartridges = crate::guests::GUESTS
                    .iter()
                    .filter(|g| g.has_wasi())
                    .map(|g| g.label)
                    .collect::<Vec<_>>()
                    .join(", ");
                return Err(format!(
                    "wasm32-wasip1 needs a cartridge project ({cartridges}), a static x86_64 Linux project or input.wasm"
                )
                .into());
            }
        }
        // The native CLI leaves a linked module here. The WASI CLI emits C
        // for a separate linker; keep the same notices available to it.
        crate::runtime_notices::stage_dir(Path::new("licenses"))?;
        if guest.has_wasi() {
            web::stage_viewer(Path::new("."))?;
        }
        return Ok(());
    }
    check_fp_mxcsr(settings, Some(guest))?;
    check_toolchain(settings)?;
    for (name, dir) in
        crate::sdkfetch::ensure_project(Path::new(crate::projectfile::FILE), &settings.cache_dir)?
    {
        ui.note(&Line::new().text(format!("sdk {name}: {}", dir.display())));
    }
    if dev && !guest.dev_build {
        return Err(
            "--dev is for a cartridge ROM project; `relift run` makes the dev build of others"
                .into(),
        );
    }
    if let Some(whole) = guest.whole() {
        return (whole.build)(settings, targets, mods, dev, ui);
    }
    if targets.len() > 1 {
        return Err(format!("one target at a time for a {} build", guest.label).into());
    }
    if guest.builds_commands()
        && let Some(name) = targets.first().filter(|n| *n != "host")
    {
        return guest
            .build_command(settings, mods, !dev, name, ui)
            .map(drop);
    }
    let target = match targets.first() {
        Some(t) => crate::cross::target(t)?,
        None => None,
    };
    let built = guest.build(settings, mods, !dev, target, ui)?;
    if built.cross.is_none() {
        let dir = built.exe.parent().ok_or("the program has no folder")?;
        crate::mods::data::install(Path::new("data-mods"), dir)?;
    }
    let packaged = match guest.package {
        crate::guests::Package::Always => true,
        crate::guests::Package::Cross => built.cross.is_some(),
        crate::guests::Package::Never => false,
    };
    let fonts = menu_font(
        settings,
        built.exe.parent().ok_or("the program has no folder")?,
    )?;
    if !packaged {
        if cfg!(windows) && !dev && built.cross.is_none() && guest.key != "windows" {
            crate::runtime_notices::finish_beside(&built.exe, built.screenfx_llvm)?;
        }
        return Ok(());
    }
    let name = crate::progname::project_name();
    let request = PackageRequest {
        name: &name,
        label: &built.title,
        exe: &built.exe,
        screenfx_llvm: built.screenfx_llvm,
        import: None,
        fonts: Some(&fonts),
        android: match &built.cross {
            Some(crate::cross::Build::Android(a)) => Some(a.as_ref()),
            _ => None,
        },
        ios: match &built.cross {
            Some(crate::cross::Build::Ios(i)) => Some(i.as_ref()),
            _ => None,
        },
    };
    package(settings, &request, ui)
}

/// `relift build` of a dump project: the release program for the targets,
/// with the mods, packaged with the dump's data.
///
/// # Errors
///
/// As [`build_project`], or the packaging fails.
pub(crate) fn build_dump(
    settings: &Settings,
    targets: &[String],
    mods: &[PathBuf],
    _: bool,
    ui: &mut Ui,
) -> Result<(), BoxError> {
    let built = build_project(settings, targets, mods, Mode::Shipped, ui)?;
    if let Some(c) = &built.cross {
        target_shaders(settings, c.name(), ui)?;
    }
    let name = crate::progname::project_name();
    let import = import_dir(settings)?;
    let request = PackageRequest {
        name: &name,
        label: "",
        exe: &built.exe,
        screenfx_llvm: built.screenfx_llvm,
        import: Some(&import),
        fonts: None,
        android: match &built.cross {
            Some(crate::cross::Build::Android(a)) => Some(a.as_ref()),
            _ => None,
        },
        ios: match &built.cross {
            Some(crate::cross::Build::Ios(i)) => Some(i.as_ref()),
            _ => None,
        },
    };
    package(settings, &request, ui)
}

/// What the packaging step of a release build works from.
struct PackageRequest<'a> {
    /// The project's name ([`crate::progname::project_name`]); its
    /// [`crate::progname::slug`] names every file the packaging writes.
    name: &'a str,
    /// The title the game goes by; empty to use `name`.
    label: &'a str,
    exe: &'a Path,
    screenfx_llvm: bool,
    /// The import directory of a Switch game, whose `romfs/` and `dlc/` go
    /// with the program.
    import: Option<&'a Path>,
    /// The fonts folder of a build with no import (crate::switch::fonts::menu_font).
    fonts: Option<&'a Path>,
    /// The Android build, when the target is one.
    android: Option<&'a crate::android::AndroidBuild>,
    /// The iOS build, when the target is one.
    ios: Option<&'a crate::ios::IosBuild>,
}

/// Translates a Switch 2 game's GPU programs for the device of a phone
/// target (crate::switch::shaders::build_target): the build machine's table is made
/// for its own GPU and never goes to another device. Without the target's
/// device file the app carries no table, and the note says where the file
/// goes: the app writes it at its first start, and `relift push` fetches it.
fn target_shaders(settings: &Settings, target: &str, ui: &mut Ui) -> Result<(), BoxError> {
    let (_, out) = project_out(settings)?;
    let jobs = relift_proc::workers::jobs().max(1) as usize;
    match crate::switch::shaders::build_target(&out, target, jobs)? {
        crate::switch::shaders::TargetBuilt::NoPrograms => {}
        crate::switch::shaders::TargetBuilt::NoDevice(want) => {
            ui.note(&Line::new().paint(
                Paint::Yellow,
                format!(
                    "shaders: no table for {target}: the app makes its tables on the device at its first \
                     start, from the program pack relift push copies; to ship them made instead, start \
                     the app once (it writes its shaders/device.json), copy that file to {} (relift push \
                     does it for Android), and build again",
                    want.display()
                ),
            ));
        }
        crate::switch::shaders::TargetBuilt::Built(b) => {
            ui.note(&Line::new().text(format!(
                "shaders: {} of {} translated for the {target} device",
                b.translated, b.programs
            )));
        }
    }
    Ok(())
}

/// The release output of the target: an APK for Android, an app bundle for
/// iOS, a signed `.app` on macOS, on Linux an AppImage of the program.
fn package(settings: &Settings, req: &PackageRequest<'_>, ui: &mut Ui) -> Result<(), BoxError> {
    let label = if req.label.is_empty() {
        req.name
    } else {
        req.label
    };
    let stem = crate::progname::slug(req.name);
    let target = req
        .android
        .map(|a| a.target.name)
        .or(req.ios.map(|i| i.target.name));
    let shaders = match (req.import, project_out(settings)) {
        (Some(_), Ok((_, out))) => {
            if target.is_none() {
                crate::switch::shaders::ensure_native(
                    &out,
                    relift_proc::workers::jobs().max(1) as usize,
                )?;
            }
            crate::switch::shaders::packaged(&out, target)
        }
        _ => Vec::new(),
    };
    let fonts = match (req.import, project_out(settings)) {
        (Some(_), Ok((_, out))) => crate::switch::fonts::packaged(&out),
        _ => req.fonts.map(Path::to_path_buf),
    };
    let data_manifest = match (req.import, req.ios.is_some() || req.android.is_some()) {
        (Some(import), true) => {
            let work = req.exe.parent().ok_or("the program has no folder")?;
            let e = crate::datamanifest::entries(import, work)?;
            (!e.is_empty()).then(|| crate::datamanifest::text(&e).into_bytes())
        }
        _ => None,
    };
    let mac = req.ios.filter(|i| i.target.sdk == "macosx");
    if let Some(i) = req.ios.filter(|i| i.target.sdk != "macosx") {
        let home = crate::ios::home(req.exe, req.name, label)?;
        let data = req.import.filter(|_| settings.package.ios_data == "bundle");
        let app = crate::ios::package(
            i,
            &crate::ios::Contents {
                exe: req.exe,
                name: &stem,
                home: &home,
                data_manifest: data_manifest.as_deref(),
                data,
                shaders: &shaders,
                fonts: fonts.as_deref(),
            },
            ui,
        )?;
        ui.summary(&Line::new().text(format!("  app: {}", app.display())));
        if let crate::ios::Signing::Unsigned(why) = &i.signing {
            ui.summary(&Line::new().paint(
                Paint::Yellow,
                format!("  not signed: {why}; a device installs only a signed app"),
            ));
        }
        return Ok(());
    }
    if let Some(a) = req.android {
        let l = crate::android::launcher(req.exe, req.name, label)?;
        let apk = crate::android::package(
            a,
            req.exe,
            &stem,
            &l,
            data_manifest.as_deref(),
            (fonts.as_deref(), req.screenfx_llvm),
            ui,
        )?;
        ui.summary(&Line::new().text(format!("  apk: {}", apk.display())));
        return Ok(());
    }
    if cfg!(windows) && mac.is_none() {
        crate::runtime_notices::finish_beside(req.exe, req.screenfx_llvm)?;
        return Ok(());
    }
    let request = crate::appimage::Request {
        name: req.name,
        exe: req.exe,
        screenfx_llvm: req.screenfx_llvm,
        import: req.import,
        shaders: &shaders,
        fonts: fonts.as_deref(),
    };
    if let Some(p) = crate::macapp::package(settings, &request, mac, ui)? {
        ui.summary(&Line::new().text(format!("  app: {}", p.path.display())));
        ui.summary(&Line::new().text(format!(
            "  bundled: {}; {}",
            if p.bundled.is_empty() {
                "no libraries".to_string()
            } else {
                p.bundled.join(", ")
            },
            match (&p.signed_with, p.notarized) {
                (None, _) => "ad-hoc signature".to_string(),
                (Some(_), false) => "Developer ID signature".to_string(),
                (Some(_), true) => "Developer ID signature, notarized and stapled".to_string(),
            }
        )));
    }
    if mac.is_some() {
        return Ok(());
    }
    if let Some(p) = crate::appimage::package(settings, &request, ui)? {
        let libs: Vec<&str> = p.bundled.iter().map(|b| b.soname.as_str()).collect();
        ui.summary(&Line::new().text(format!("  appimage: {}", p.path.display())));
        ui.summary(&Line::new().text(format!(
            "  bundled: {}; needs glibc {} or newer",
            if libs.is_empty() {
                "no libraries".to_string()
            } else {
                libs.join(", ")
            },
            p.glibc.map_or("(none)".to_string(), |(a, b)| format!("{a}.{b}"))
        )));
    }
    Ok(())
}

/// The environment variable of the runtime's `debug.trace_fn` setting.
const TRACE_FN_ENV: &str = "RELIFT_TRACE_FN";

/// The value of `debug.trace_fn` for the `--trace` globs of `relift run`:
/// the globs, comma separated (a `--trace` may itself hold commas), or none
/// when no glob was given.
#[must_use]
pub fn trace_globs(trace: &[String]) -> Option<String> {
    let globs: Vec<&str> = trace
        .iter()
        .flat_map(|g| g.split(','))
        .map(str::trim)
        .filter(|g| !g.is_empty())
        .collect();
    (!globs.is_empty()).then(|| globs.join(","))
}

/// `relift run`: a dev build, then the program in the working directory,
/// with the SD card in `sdmc/` there and the import's `romfs/` and `dlc/`
/// as its data storage and add-on content, and the dev server
/// ([`crate::dev`]) on `RELIFT_DEV_SOCKET`, which hot-loads the code the
/// program misses. Returns the program's exit code.
///
/// # Errors
///
/// As [`run_build`], or the program cannot start.
pub fn run_run(
    settings: &Settings,
    target: Option<&str>,
    trace_os: bool,
    trace: &[String],
    args: &[String],
    ui: &mut Ui,
) -> Result<i32, BoxError> {
    let guest = crate::guests::of_project()?;
    check_fp_mxcsr(settings, Some(guest))?;
    check_toolchain(settings)?;
    if let Some(whole) = guest.whole() {
        return (whole.run)(settings, target, (trace_os, trace), args, ui);
    }
    if target.is_some_and(|t| t != "host") {
        return Err("only the host target runs so far".into());
    }
    guest.run(settings, args, ui)
}

/// `relift run` of a dump project: builds the dev program for the target
/// and runs it under the dev server with the traces; its exit code.
///
/// # Errors
///
/// As [`build_project`], or the program cannot start.
pub(crate) fn run_dump(
    settings: &Settings,
    target: Option<&str>,
    (trace_os, trace): (bool, &[String]),
    _: &[String],
    ui: &mut Ui,
) -> Result<i32, BoxError> {
    let targets: Vec<String> = target.map(String::from).into_iter().collect();
    let built = build_project(settings, &targets, &[], Mode::Dev, ui)?;
    let import = import_dir(settings)?;
    let (mods, _) = load(&import)?;
    let placed = program::place(mods);
    let known = parse_entries(&std::fs::read_to_string(built.out.join(ENTRIES))?)?;
    let rt = runtime_dir(settings)?;
    let abi = crate::dev::abi_version(&rt.join("core/include/relift/abi_core.h"))?;
    let hot = built.out.join("dev").join("hot");
    let _ = std::fs::remove_dir_all(&hot);
    let static_only = known.len() > placed.len();
    let mut server = crate::dev::Server::new(
        project_cpu(settings)?,
        placed,
        known,
        abi,
        built.toolchain.clone(),
        hot,
        crate::paths::canonical("relift.toml")?,
    );
    server.trampoline = settings.emit.trampoline;
    let sock = crate::dev::socket_path(&built.out);
    let _ = std::fs::remove_file(&sock);
    let listener =
        crate::devsock::bind(&sock).map_err(|e| format!("dev socket {}: {e}", sock.display()))?;
    let mut cmd = relift_proc::command(&built.exe);
    if static_only {
        cmd.env_remove(crate::dev::SOCKET_ENV);
    } else {
        cmd.env(crate::dev::SOCKET_ENV, &sock);
    }
    crate::gamedata::set_env(&mut cmd, &import);
    crate::switch::shaders::set_env(&mut cmd, &built.out);
    if trace_os {
        cmd.env("RELIFT_TRACE_OS", "1");
    }
    if let Some(globs) = trace_globs(trace) {
        cmd.env(TRACE_FN_ENV, globs);
    }
    let stop = std::sync::atomic::AtomicBool::new(false);
    let quiet = ui.verbosity() == Verbosity::Quiet;
    let (status, loads) = std::thread::scope(|sc| {
        let server = &mut server;
        let stop = &stop;
        let listener = &listener;
        let worker = sc.spawn(move || {
            crate::dev::accept_loop(
                listener,
                server,
                stop,
                &mut |l| {
                    if !quiet {
                        eprintln!(
                            "relift run: hot-loaded {:#x} ({}): {}, {} unlifted, lift {:.0} ms, compile {:.0} ms",
                            l.target,
                            l.hint.text(),
                            noun(l.functions as u64, "function"),
                            l.unlifted,
                            l.lift_ms,
                            l.compile_ms
                        );
                    }
                },
                &mut |e| eprintln!("relift run: dev server: {e}"),
            );
            server.loads.clone()
        });
        let status = cmd.status();
        stop.store(true, std::sync::atomic::Ordering::Release);
        let _ = crate::devsock::connect(&sock);
        let loads = worker.join().unwrap_or_default();
        (status, loads)
    });
    let _ = std::fs::remove_file(&sock);
    let status = status?;
    if !loads.is_empty() {
        ui.summary(&Line::new().text(format!(
            "hot-loaded {}; added to the hints in relift.toml, so the next relift build lifts them",
            noun(loads.len() as u64, "target")
        )));
    }
    Ok(status.code().unwrap_or(128))
}

/// The C that declares the extra input ports of a game to the runtime: the
/// `[input.port.*]` tables of `relift.toml` on top of the Switch's native ports.
fn game_ports(game_toml: &Path) -> Result<relift_input::PortSet, BoxError> {
    let mut set = relift_input::native_ports("switch")?;
    match std::fs::read_to_string(game_toml) {
        Ok(text) => set.extend_from_toml("relift.toml", relift_input::Origin::Game, &text)?,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
        Err(e) => return Err(format!("{}: {e}", game_toml.display()).into()),
    }
    Ok(set)
}

fn game_ports_c(game_toml: &Path) -> Result<String, BoxError> {
    Ok(relift_input::extras_c_file(&game_ports(game_toml)?))
}

#[cfg(test)]
mod project_tests {
    use super::trace_globs;

    #[test]
    fn application_memory_is_an_optional_positive_whole_mib_count() {
        let parse = |s: &str| super::application_memory_mib(&toml::from_str(s).unwrap());
        assert_eq!(parse("").unwrap(), 0);
        assert_eq!(parse("game.application-memory-mib = 4096").unwrap(), 4096);
        for value in ["0", "-1", "1.5", "true", "4294967296"] {
            assert!(parse(&format!("game.application-memory-mib = {value}")).is_err());
        }
    }

    #[test]
    fn trace_globs_join_every_glob_and_split_commas() {
        assert_eq!(trace_globs(&[]), None);
        assert_eq!(trace_globs(&[" ".into(), ",".into()]), None);
        let g = |v: &[&str]| trace_globs(&v.iter().map(|s| (*s).to_string()).collect::<Vec<_>>());
        assert_eq!(g(&["fn_00824*"]).as_deref(), Some("fn_00824*"));
        assert_eq!(
            g(&["fn_00824*,fn_0083*", "tenpex+0x1000"]).as_deref(),
            Some("fn_00824*,fn_0083*,tenpex+0x1000")
        );
    }
}

#[cfg(test)]
mod ports_tests {
    use super::game_ports_c;

    #[test]
    fn a_missing_game_toml_declares_no_extras() {
        let c = game_ports_c(std::path::Path::new("/nonexistent/relift.toml")).unwrap();
        assert!(c.contains("rl_game_ports_count = 0;"));
    }

    #[test]
    fn game_toml_extras_reach_the_c() {
        let dir = std::env::temp_dir().join(format!("relift-ports-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("relift.toml");
        relift_cache::write_if_changed(
            &path,
            b"[input.port.dial]\nkind = \"Dial\"\n[input.port.dial.control.turn]\nkind = \"axis\"\n[input.port.p2.control.turbo]\n",
        )
        .unwrap();
        let c = game_ports_c(&path).unwrap();
        assert!(c.contains("{ \"dial\", \"Dial\", 1,"));
        assert!(c.contains("{ \"p2\", \"Switch Pro Controller\", 1,"));
        assert!(c.contains("\"turbo\""));
        assert!(!c.contains("\"lstick_x\""));
        std::fs::remove_dir_all(&dir).unwrap();
    }
}

#[cfg(test)]
mod font_tests {
    use super::*;
    use relift_switch_formats::nso::{NsoSpec, build};

    fn module(rodata: &[u8], data: &[u8]) -> Nso {
        Nso::parse(&build(&NsoSpec {
            text: vec![0; 4],
            rodata: rodata.to_vec(),
            data: data.to_vec(),
            bss: 0,
            build_id: [0; 32],
            dyn_extents: [(0, 0), (0, 0)],
            compress: false,
        }))
        .unwrap()
    }

    #[test]
    fn only_a_program_naming_pl_u_in_its_read_only_data_uses_shared_fonts() {
        assert!(uses_shared_fonts(&module(b"sm:\0pl:u\0fsp-srv\0", b"")));
        assert!(!uses_shared_fonts(&module(b"pl:user\0", b"")));
        assert!(!uses_shared_fonts(&module(b"fsp-srv\0", b"pl:u\0")));
    }
}

#[cfg(test)]
mod debug_stub_tests {
    use super::{Packager, debug_stub_built};
    use std::path::Path;

    #[test]
    fn player_packages_have_no_debug_stub() {
        let none = Path::new("");
        assert!(!debug_stub_built(false, None, "auto", none));
        assert!(debug_stub_built(true, None, "auto", none));
        assert!(debug_stub_built(false, None, "never", none));
        assert!(!debug_stub_built(true, Some(Packager::Ios), "never", none));
        assert!(debug_stub_built(
            false,
            Some(Packager::Android),
            "auto",
            none
        ));
        assert!(!debug_stub_built(
            false,
            Some(Packager::Android),
            "never",
            Path::new("release.jks")
        ));
    }
}

#[cfg(test)]
mod project_dir_tests {
    use super::check_project_dir;

    fn scratch(tag: &str) -> std::path::PathBuf {
        let d = std::env::temp_dir().join(format!("relift-projdir-{tag}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(d.join("projects")).unwrap();
        d
    }

    #[test]
    fn a_folder_named_otherwise_than_the_one_cached_project_is_refused_with_both_names() {
        let root = scratch("one");
        std::fs::create_dir_all(root.join("projects/clockwork-harbor/build/host")).unwrap();
        let e = check_project_dir(&root, "relink").unwrap_err().to_string();
        assert!(
            e.contains("`relink`")
                && e.contains("`clockwork-harbor`")
                && e.contains("rename the folder"),
            "{e}"
        );
        assert!(check_project_dir(&root, "clockwork-harbor").is_ok());
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn an_empty_import_or_staging_directory_is_not_a_cached_project() {
        let root = scratch("staging");
        std::fs::create_dir_all(root.join("projects/incomplete/import")).unwrap();
        assert!(check_project_dir(&root, "new").is_ok());
        std::fs::remove_dir_all(root.join("projects/incomplete")).unwrap();
        std::fs::create_dir_all(root.join("projects/.relift-import-stage-0/next")).unwrap();
        assert!(check_project_dir(&root, "new").is_ok());
        std::fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn a_first_project_or_one_of_several_starts_without_a_refusal() {
        let root = scratch("many");
        assert!(check_project_dir(&root, "new").is_ok());
        std::fs::create_dir_all(root.join("projects/a/build/host")).unwrap();
        std::fs::create_dir_all(root.join("projects/b/import")).unwrap();
        relift_cache::write_if_changed(&root.join("projects/b/import/rom"), b"rom").unwrap();
        assert!(check_project_dir(&root, "c").is_ok());
        let _ = std::fs::remove_dir_all(&root);
    }
}

#[cfg(test)]
mod fp_mxcsr_tests {
    use super::{fp_mxcsr_os_refusal, fp_mxcsr_refusal};
    use crate::guests::{GUESTS, by_key};

    #[test]
    fn only_a_switch_project_takes_the_mxcsr_mode() {
        assert_eq!(fp_mxcsr_refusal(None), None);
        assert!(
            GUESTS
                .iter()
                .filter(|g| g.a64_tuning)
                .all(|g| fp_mxcsr_refusal(Some(g)).is_none())
        );
        let linux = fp_mxcsr_refusal(by_key("linux")).expect("linux refuses");
        assert!(linux.contains("Linux guest's system calls"), "{linux}");
        for g in GUESTS.iter().filter(|g| !g.a64_tuning) {
            let why = fp_mxcsr_refusal(Some(g)).expect("every other guest refuses");
            assert!(
                why.starts_with("emit.fp-mxcsr-entry is for Switch projects"),
                "{why}"
            );
        }
    }

    #[test]
    fn a_windows_program_refuses_the_mxcsr_mode() {
        let why = fp_mxcsr_os_refusal("windows").expect("windows refuses");
        assert!(why.contains("not supported on Windows"), "{why}");
        for os in ["linux", "macos", "android", "ios"] {
            assert_eq!(fp_mxcsr_os_refusal(os), None, "{os}");
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[cfg(unix)]
    #[test]
    fn compiler_path_refuses_a_lossy_substitution() {
        use std::os::unix::ffi::OsStrExt;

        let mut tools = configulator::Configulator::<Settings>::new()
            .load()
            .unwrap()
            .toolchain;
        tools.clang = std::ffi::OsStr::from_bytes(b"sdk-\xff/clang").into();
        let error = c_compiler(&tools).unwrap_err().to_string();
        assert!(error.contains("not valid UTF-8"), "{error}");
        assert!(error.contains(r"sdk-\xFF/clang"), "{error}");
        let literal = "sdk-\u{fffd}/clang";
        tools.clang = literal.into();
        assert_eq!(c_compiler(&tools).unwrap(), [literal]);
    }

    #[cfg(unix)]
    #[test]
    fn path_zig_precedes_unconfigured_clang() {
        const CHILD: &str = "RELIFT_TEST_PATH_ZIG";
        let exe = std::env::current_exe().unwrap();
        if let Some(zig) = std::env::var_os(CHILD) {
            let settings = configulator::Configulator::<Settings>::new()
                .load()
                .unwrap();
            assert_eq!(
                c_compiler(&settings.toolchain).unwrap(),
                [Path::new(&zig).display().to_string(), "cc".into()]
            );
            return;
        }
        let dir = std::env::temp_dir().join(format!("relift-test-path-zig-{}", std::process::id()));
        std::fs::create_dir(&dir).unwrap();
        let zig = dir.join("zig");
        std::os::unix::fs::symlink(&exe, &zig).unwrap();
        std::os::unix::fs::symlink(&exe, dir.join("clang")).unwrap();
        let out = relift_proc::command(&exe)
            .args([
                "--exact",
                "build::tests::path_zig_precedes_unconfigured_clang",
            ])
            .current_dir(&dir)
            .env(CHILD, &zig)
            .env("PATH", &dir)
            .env_remove("RELIFT_ZIG")
            .env_remove("RELIFT_TOOLCHAIN_CLANG")
            .env_remove("RELIFT_TOOLCHAIN_ZIG")
            .output()
            .unwrap();
        std::fs::remove_dir_all(&dir).unwrap();
        assert!(
            out.status.success(),
            "{}{}",
            String::from_utf8_lossy(&out.stdout),
            String::from_utf8_lossy(&out.stderr)
        );
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn macos_zig_uses_xcrun_sdk_flags() {
        use std::os::unix::fs::{PermissionsExt, symlink};

        const SDK: &str = "RELIFT_TEST_MACOS_ZIG_SDK";
        const TEST: &str = "build::tests::macos_zig_uses_xcrun_sdk_flags";
        let exe = std::env::current_exe().unwrap();
        if let Some(sdk) = std::env::var_os(SDK) {
            let settings = configulator::Configulator::<Settings>::new()
                .load()
                .unwrap();
            let cc = c_compiler(&settings.toolchain).unwrap();
            let sdk = Path::new(&sdk);
            assert_eq!(
                cc,
                [
                    sdk.with_file_name("zig").display().to_string(),
                    "cc".into(),
                    "-isysroot".into(),
                    sdk.display().to_string(),
                    format!("-F{}", sdk.join("System/Library/Frameworks").display()),
                ],
            );
            return;
        }

        let dir =
            std::env::temp_dir().join(format!("relift-test-macos-zig-{}", std::process::id()));
        let sdk = dir.join("MacOSX test.sdk");
        std::fs::create_dir_all(sdk.join("System/Library/Frameworks")).unwrap();
        symlink(&exe, dir.join("zig")).unwrap();
        let xcrun = dir.join("xcrun");
        relift_cache::write_if_changed(
            &xcrun,
            b"#!/bin/sh\n[ \"$*\" = '--sdk macosx --show-sdk-path' ] || exit 1\nprintf '%s\\n' \"$RELIFT_TEST_MACOS_ZIG_SDK\"\n",
        )
        .unwrap();
        std::fs::set_permissions(&xcrun, std::fs::Permissions::from_mode(0o700)).unwrap();
        let out = relift_proc::command(&exe)
            .args(["--exact", TEST])
            .current_dir(&dir)
            .env(SDK, &sdk)
            .env("PATH", &dir)
            .env_remove("RELIFT_ZIG")
            .env_remove("RELIFT_TOOLCHAIN_CLANG")
            .env_remove("RELIFT_TOOLCHAIN_ZIG")
            .output()
            .unwrap();
        std::fs::remove_dir_all(&dir).unwrap();
        assert!(
            out.status.success(),
            "{}{}",
            String::from_utf8_lossy(&out.stdout),
            String::from_utf8_lossy(&out.stderr)
        );
    }

    #[test]
    fn managed_tools_precede_path_and_preserve_explicit_configuration() {
        let exe = std::env::current_exe().unwrap();
        if std::env::var_os("RELIFT_TEST_MANAGED_TOOLS").is_none() {
            let result = relift_proc::command(&exe)
                .args([
                    "--exact",
                    "build::tests::managed_tools_precede_path_and_preserve_explicit_configuration",
                ])
                .env("RELIFT_TEST_MANAGED_TOOLS", "yes")
                .env("RELIFT_ZIG", &exe)
                .env("RELIFT_NINJA", &exe)
                .env("RELIFT_APPIMAGETOOL", &exe)
                .output()
                .unwrap();
            assert!(
                result.status.success(),
                "{}{}",
                String::from_utf8_lossy(&result.stdout),
                String::from_utf8_lossy(&result.stderr)
            );
            return;
        }
        let mut t = crate::settings::Toolchain {
            clang: PathBuf::new(),
            zig: PathBuf::new(),
            ninja: PathBuf::new(),
            appimagetool: PathBuf::new(),
            android_sdk: PathBuf::new(),
            android_ndk: PathBuf::new(),
            codesign_identity: String::new(),
            codesign_keychain: PathBuf::new(),
            llvm_profdata: PathBuf::new(),
        };
        assert_eq!(tool(&t.zig, "zig"), Some(exe.clone()));
        assert_eq!(tool(&t.ninja, "ninja"), Some(exe.clone()));
        assert_eq!(tool(&t.appimagetool, "appimagetool"), Some(exe.clone()));
        assert_eq!(
            c_compiler(&t).unwrap(),
            [exe.display().to_string(), "cc".into()]
        );
        t.clang = PathBuf::from("my-clang");
        t.ninja = PathBuf::from("my-ninja");
        t.appimagetool = PathBuf::from("my-appimagetool");
        assert_eq!(c_compiler(&t).unwrap(), ["my-clang"]);
        assert_eq!(tool(&t.ninja, "ninja"), Some(t.ninja));
        assert_eq!(tool(&t.appimagetool, "appimagetool"), Some(t.appimagetool));
    }

    #[cfg(unix)]
    fn spawn_when_not_busy(
        cmd: &mut std::process::Command,
    ) -> std::io::Result<std::process::Child> {
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(30);
        loop {
            match cmd.spawn() {
                Err(e)
                    if e.kind() == std::io::ErrorKind::ExecutableFileBusy
                        && std::time::Instant::now() < deadline =>
                {
                    std::thread::sleep(std::time::Duration::from_millis(1));
                }
                other => return other,
            }
        }
    }

    #[cfg(unix)]
    #[test]
    fn an_executable_still_open_for_writing_spawns_once_it_is_closed() {
        let dir = std::env::temp_dir().join(format!("relift-busy-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let exe = std::env::current_exe().unwrap();
        let bin = dir.join("copy");
        relift_cache::write_if_changed(&bin, &std::fs::read(&exe).unwrap()).unwrap();
        std::fs::set_permissions(&bin, std::fs::metadata(&exe).unwrap().permissions()).unwrap();
        let writer = relift_cache::lock_file(&bin).unwrap();
        let closer = std::thread::spawn(move || {
            std::thread::sleep(std::time::Duration::from_millis(100));
            drop(writer);
        });
        let mut child =
            spawn_when_not_busy(relift_proc::command(&bin).args(["--exact", "no::such::test"]))
                .unwrap();
        assert!(child.wait().unwrap().success());
        closer.join().unwrap();
        std::fs::remove_dir_all(dir).unwrap();
    }

    /// A compiler or updater may replace the executable between startup and the lift.
    #[cfg(target_os = "linux")]
    #[test]
    fn lift_child_survives_binary_replacement() {
        use std::fs;
        use std::io::Read as _;
        use std::process::Stdio;

        const CHILD: &str = "_RELIFT_TEST_REPLACED";
        if std::env::var_os(CHILD).is_some() {
            if let Some(record) = std::env::var_os(EMIT_RECORD) {
                relift_cache::write_if_changed(Path::new(&record), b"module original\n").unwrap();
                return;
            }
            // The parent closes the pipe only after replacing our executable.
            assert_eq!(std::io::stdin().read(&mut [0]).unwrap(), 0);
            let record = lift_in_child(Path::new("out"), "disabled").unwrap();
            assert_eq!(record.modules, ["original"]);
            return;
        }
        let dir = std::env::temp_dir().join(format!("relift-reexec-{}", std::process::id()));
        fs::create_dir(&dir).unwrap();
        let bin = dir.join("test");
        let exe = std::env::current_exe().unwrap();
        relift_cache::write_if_changed(&bin, &fs::read(&exe).unwrap()).unwrap();
        fs::set_permissions(&bin, fs::metadata(exe).unwrap().permissions()).unwrap();
        relift_cache::write_if_changed(&dir.join("relift.toml"), b"# test\n").unwrap();
        relift_cache::write_if_changed(&dir.join("replacement"), b"not the original").unwrap();
        let mut child = spawn_when_not_busy(
            relift_proc::command(&bin)
                .args([
                    "--exact",
                    "build::tests::lift_child_survives_binary_replacement",
                ])
                .env(CHILD, "1")
                .env_remove(EMIT_RECORD)
                .current_dir(&dir)
                .stdin(Stdio::piped()),
        )
        .unwrap();
        fs::rename(dir.join("replacement"), bin).unwrap();
        drop(child.stdin.take());
        let status = child.wait().unwrap();
        let ran = dir.join("out/emit.txt").is_file();
        fs::remove_dir_all(dir).unwrap();
        assert!(status.success() && ran);
    }

    fn lifted(entry: u64) -> relift_emit::Override {
        relift_emit::Override {
            entry,
            host_fn: format!("F_{entry:x}"),
            may_unwind: true,
            resume_point: false,
            declare: true,
            lifted_code: true,
        }
    }

    /// A bundled mod that swaps one function of a module takes only that
    /// function out of the names other modules call directly: the rest stay,
    /// so the shards that call them emit the same C as without the mod and
    /// are reused, where before every module lost all of its names whenever
    /// any bundled mod was declared (2,017 of 5,805 shards of a Switch 2 game
    /// emitted again for one hook in main).
    #[test]
    fn a_swapped_function_is_the_only_name_other_modules_lose() {
        let all: BTreeMap<u64, relift_emit::Override> = [0x1000, 0x2000, 0x3000]
            .into_iter()
            .map(|e| (e, lifted(e)))
            .collect();
        let none = cross_module_names(all.clone(), &BTreeSet::new());
        assert_eq!(
            none.keys().copied().collect::<Vec<_>>(),
            vec![0x1000, 0x2000, 0x3000]
        );
        let one = cross_module_names(all, &BTreeSet::from([0x2000]));
        assert_eq!(
            one.keys().copied().collect::<Vec<_>>(),
            vec![0x1000, 0x3000]
        );
        assert_eq!(one[&0x1000].host_fn, "F_1000");
    }
}
