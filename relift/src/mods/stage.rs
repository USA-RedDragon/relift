//! The code mods' part of one `relift build`: the user mods applied to the
//! loaded modules, the incremental analysis of each patched module, the
//! conflict checks, and the bundled mods' plan, patched functions and `mods.c`.

use std::collections::BTreeMap;
use std::ops::Range;
use std::path::{Path, PathBuf};
use std::time::Instant;

use relift_analyze::{Function, Layout, Progress, Reuse};
use relift_guest::{Frontend, Module};
use relift_switch_formats::nso::Nso;

use super::alts::{self, ModulePlan, PlannedHook, Variants};
use super::bundled::{self, Bundled, SwapC};
use super::conflicts::{self, ModWrites};
use super::user::{self, Loaded, UserMod};
use super::{cache, hash_files, hooks};
use crate::import::BoxError;

/// The mods of a build and what they did.
pub struct Stage {
    /// The user mods, in order.
    pub user: Vec<UserMod>,
    /// The bundled mods, in declared order.
    pub bundled: Vec<Bundled>,
    /// Per module: the module before the user mods, when a patch changed it.
    pub originals: Vec<Option<Nso>>,
    /// Per module: whether a user mod replaced it.
    pub replaced: Vec<bool>,
    /// Per module: each user mod's image ranges.
    pub writes: Vec<Vec<ModWrites>>,
    /// Notes to show.
    pub notes: Vec<String>,
    /// Where analyses are cached.
    pub cache_dir: PathBuf,
    /// This relift's hash.
    pub tool: [u8; 32],
    /// The swapped functions of every module.
    pub swaps: Vec<SwapC>,
    /// Per bundled mod: its data writes (guest address, bytes).
    pub data: Vec<Vec<(u64, Vec<u8>)>>,
    /// The patched functions' C files.
    pub files: Vec<PathBuf>,
}

/// How the analysis of one module was found.
#[derive(Clone, Debug)]
pub enum Found {
    /// Discovery from scratch.
    Full,
    /// The module is unchanged since a build that kept its outlines.
    Cached,
    /// Only the functions a user mod changed were lifted again.
    Incremental {
        /// What was reused.
        reuse: Reuse,
        /// Milliseconds the incremental analysis took.
        ms: f64,
        /// Milliseconds reading the cached stock analysis took (or finding
        /// it, when there was none).
        base_ms: f64,
    },
}

/// The module to analyze.
#[derive(Clone, Copy)]
pub struct Input<'a> {
    /// The module with the user mods applied.
    pub module: &'a Module,
    /// The module before them, when they changed it.
    pub original: Option<&'a Module>,
}

/// The analysis of one module.
pub struct Analyzed<T> {
    /// Its functions without their code.
    pub layout: Layout,
    /// `visit` of each function, in entry order.
    pub visits: Vec<T>,
    /// How it was found.
    pub found: Found,
}

impl Stage {
    /// Reads `mods` and the bundled mods of `game`, and applies the user
    /// mods to `modules` in order.
    ///
    /// # Errors
    ///
    /// A mod does not read, or the user mods conflict (see [`user::apply`]).
    pub fn new(
        mods: &[PathBuf],
        game: &toml::Table,
        game_dir: &Path,
        title_id: &str,
        modules: &mut [Loaded],
        cache_dir: PathBuf,
    ) -> Result<Stage, BoxError> {
        let user: Vec<UserMod> = mods
            .iter()
            .map(|m| user::read(m, title_id))
            .collect::<Result<_, _>>()?;
        let bundled = bundled::read(game, game_dir, title_id)?;
        bundled::check_targets(&bundled, modules)?;
        let before: Vec<Nso> = modules.iter().map(|m| m.nso.clone()).collect();
        let applied = user::apply(&user, modules)?;
        let n = modules.len();
        let mut s = Stage {
            originals: vec![None; n],
            replaced: vec![false; n],
            writes: vec![Vec::new(); n],
            notes: applied.notes,
            data: vec![Vec::new(); bundled.len()],
            user,
            bundled,
            cache_dir,
            tool: cache::tool_hash()?,
            swaps: Vec::new(),
            files: Vec::new(),
        };
        for w in &applied.writes {
            if w.replaced {
                s.replaced[w.module] = true;
            }
            s.writes[w.module].push(ModWrites {
                name: s.user[w.user_mod].name.clone(),
                ranges: w.ranges.clone(),
                replaced: w.replaced,
            });
        }
        for (i, b) in before.into_iter().enumerate() {
            if !s.replaced[i] && !s.writes[i].is_empty() {
                s.originals[i] = Some(b);
            }
        }
        Ok(s)
    }

    /// Whether module `i`'s bundled mods or user mods need [`Stage::plan`].
    pub fn needs_plan(&self, i: usize) -> bool {
        !self.bundled.is_empty() || !self.writes[i].is_empty()
    }

    /// The outlines of module `i` (`module`, at `base`) with `visit` of
    /// each function: incremental from the cached outlines of `original`
    /// (the module before the user mods) when a patch changed it, taken
    /// from the cache when the module is unchanged since a build that kept
    /// them, else from scratch, and then kept for later builds.
    ///
    /// # Errors
    ///
    /// The cache cannot be written.
    pub fn analyze<T: Send>(
        &self,
        fe: &(dyn Frontend + Sync),
        i: usize,
        input: &Input<'_>,
        on: &mut dyn FnMut(Progress),
        visit: &(dyn Fn(&Function) -> T + Sync),
    ) -> Result<Analyzed<T>, BoxError> {
        let Input { module, original } = *input;
        let path = self.cache_dir.join(format!("{i}.zst"));
        if let Some(orig) = original {
            let key = cache::key(&self.tool, orig);
            let t0 = Instant::now();
            let base = match cache::read(&path, &key) {
                Some(l) => l,
                None => {
                    let l = relift_analyze::outline_with(fe, orig, &mut |_| {});
                    cache::write(&path, &key, &l)?;
                    l
                }
            };
            let changed: Vec<Range<u64>> = self.writes[i]
                .iter()
                .flat_map(|w| w.ranges.iter())
                .map(|r| module.base + r.start..module.base + r.end)
                .collect();
            let base_ms = t0.elapsed().as_secs_f64() * 1e3;
            let t0 = Instant::now();
            let (layout, visits, reuse) =
                relift_analyze::rediscover(fe, module, orig, &base, &changed, on, visit);
            let ms = t0.elapsed().as_secs_f64() * 1e3;
            return Ok(Analyzed {
                layout,
                visits,
                found: Found::Incremental { reuse, ms, base_ms },
            });
        }
        let key = cache::key(&self.tool, module);
        if let Some(l) = cache::read(&path, &key) {
            let (layout, visits, _) =
                relift_analyze::rediscover(fe, module, module, &l, &[], on, visit);
            return Ok(Analyzed {
                layout,
                visits,
                found: Found::Cached,
            });
        }
        let (layout, visits) = relift_analyze::outline_visit(fe, module, on, visit);
        cache::write(&path, &key, &layout)?;
        Ok(Analyzed {
            layout,
            visits,
            found: Found::Full,
        })
    }

    /// The superset functions of module `i` over its outlines `hot`
    /// ([`relift_analyze::total::superset`]), from the cache when the module and
    /// `hot` are unchanged since a build that kept them; gives whether they
    /// came from the cache.
    ///
    /// # Errors
    ///
    /// The cache cannot be written.
    pub(crate) fn superset(
        &self,
        fe: &(dyn Frontend + Sync),
        i: usize,
        module: &Module,
        hot: &Layout,
    ) -> Result<(relift_analyze::total::Superset, bool), BoxError> {
        let path = self.cache_dir.join(format!("{i}.cold.zst"));
        let key = cache::superset_key(&cache::key(&self.tool, module), hot);
        if let Some(layout) = cache::read(&path, &key) {
            return Ok((relift_analyze::total::Superset { layout, roots: 0 }, true));
        }
        let s = relift_analyze::total::superset(fe, module, hot);
        cache::write(&path, &key, &s.layout)?;
        Ok((s, false))
    }

    /// Checks module `i`'s user mods against its overrides and its bundled
    /// mods, and plans its bundled mods: their swapped functions and data
    /// writes. Returns the plan and the notes to show.
    ///
    /// # Errors
    ///
    /// A conflict the build refuses.
    pub fn plan(
        &mut self,
        fe: &(dyn Frontend + Sync),
        i: usize,
        module: &Module,
        build_id: &[u8; 32],
        layout: &Layout,
        cold: bool,
    ) -> Result<(ModulePlan, Vec<String>), BoxError> {
        let name = &module.name;
        let granule = fe.granule();
        let per_mod = bundled::per_mod(&self.bundled, build_id, &module.image)?;
        let guest = |r: &Range<u64>| module.base + r.start..module.base + r.end;
        let hooked: Vec<(usize, &bundled::ModSource, &hooks::Hook, u64)> = self
            .bundled
            .iter()
            .enumerate()
            .filter_map(|(k, b)| b.source.as_ref().map(|s| (k, s)))
            .flat_map(|(k, s)| s.scanned.hooks.iter().map(move |h| (k, s, h)))
            .filter(|(_, _, h)| h.module == *name)
            .map(|(k, s, h)| (k, s, h, module.base.wrapping_add(h.offset)))
            .collect();
        let ranges: Vec<Range<u64>> = self.writes[i]
            .iter()
            .flat_map(|w| w.ranges.iter())
            .chain(per_mod.iter().flatten().flat_map(|m| m.ranges.iter()))
            .map(guest)
            .chain(hooked.iter().map(|&(.., addr)| addr..addr + granule))
            .collect();
        let mut analysis = relift_analyze::touching(fe, module, layout, &ranges);
        if cold && (!hooked.is_empty() || per_mod.iter().any(Option::is_some)) {
            let (sup, _) = self.superset(fe, i, module, layout)?;
            let more = relift_analyze::touching(fe, module, &sup.layout, &ranges);
            analysis.functions.extend(more.functions);
        }
        let a = &analysis;
        let touched = alts::touched_by_mods(a, granule, module.base, &per_mod);
        let mut hook_touched: BTreeMap<u64, Vec<usize>> = BTreeMap::new();
        let mut planned: Vec<Vec<PlannedHook>> = vec![Vec::new(); self.bundled.len()];
        for &(k, s, h, addr) in &hooked {
            let at = format!("{}:{}", s.file, h.line);
            let fail = |why: &str| -> BoxError {
                format!(
                    "mods.bundled {}: {at}: {} at {name}+{:#x} ({addr:#x}) {why}",
                    self.bundled[k].name,
                    h.kind.macro_name(),
                    h.offset
                )
                .into()
            };
            let fns: Vec<u64> = match h.kind {
                hooks::Kind::At => {
                    conflicts::touched(a, granule, std::slice::from_ref(&(addr..addr + granule)))
                        .into_iter()
                        .filter(|e| {
                            a.functions
                                .get(e)
                                .is_some_and(|f| f.insts.contains_key(&addr))
                        })
                        .collect()
                }
                _ => a
                    .functions
                    .get(&addr)
                    .map(|f| f.entry)
                    .into_iter()
                    .collect(),
            };
            if fns.is_empty() {
                return Err(fail(if h.kind == hooks::Kind::At {
                    "is not the start of an instruction of a function the analysis found"
                } else {
                    "is not the entry of a function the analysis found"
                }));
            }
            if h.kind == hooks::Kind::Return
                && !a.functions[&addr].insts.values().any(|i| {
                    matches!(i, relift_analyze::Insn::Lifted(b) if b.exit.flow == relift_ir::Flow::Return)
                })
            {
                return Err(fail("names a function with no return"));
            }
            for &e in &fns {
                let ks = hook_touched.entry(e).or_default();
                if !ks.contains(&k) {
                    ks.push(k);
                    ks.sort_unstable();
                }
            }
            planned[k].push(PlannedHook {
                kind: h.kind,
                addr,
                symbol: h.symbol(k),
                fns,
                at,
            });
        }
        let label = |e: u64| conflicts::label(name, a.functions.get(&e), e);
        let swaps = bundled::swaps(&self.bundled, &touched, &hook_touched, &label)?;
        let by_fn: BTreeMap<u64, Vec<String>> = swaps
            .iter()
            .map(|s| {
                let mut ks: Vec<usize> = s.mods.iter().chain(&s.hooked).copied().collect();
                ks.sort_unstable();
                (
                    s.entry,
                    ks.iter().map(|&k| self.bundled[k].name.clone()).collect(),
                )
            })
            .collect();
        let guest_writes: Vec<ModWrites> = self.writes[i]
            .iter()
            .map(|w| ModWrites {
                name: w.name.clone(),
                ranges: w.ranges.iter().map(guest).collect(),
                replaced: w.replaced,
            })
            .collect();
        let overrides = layout
            .functions
            .keys()
            .filter_map(|&addr| {
                let host = relift_switch::program::known(module.bytes_at(addr)?)?.host_fn;
                Some((addr, host.to_string()))
            })
            .collect();
        let notes = conflicts::check(name, a, granule, &guest_writes, &overrides, &by_fn)?;

        for (k, m) in per_mod.iter().enumerate() {
            let Some(m) = m else { continue };
            for r in &m.ranges {
                let g = guest(r);
                if conflicts::touched(a, granule, std::slice::from_ref(&g)).is_empty() {
                    let bytes = m.image[r.start as usize..r.end as usize].to_vec();
                    self.data[k].push((g.start, bytes));
                }
            }
        }
        let mut plan = ModulePlan {
            per_mod,
            swaps,
            hooks: planned,
            cold: alts::Cold::default(),
        };
        if cold {
            plan.cold = plan.cold_copy(fe, module, a, &self.bundled)?;
            plan.swaps
                .retain(|s| layout.functions.contains_key(&s.entry));
        }
        Ok((plan, notes))
    }

    /// Lifts and emits a module's patched functions, each with its mods'
    /// alternatives, into `dir`.
    ///
    /// # Errors
    ///
    /// As [`alts::emit`].
    /// Returns the notes to show.
    pub fn emit_patched(&mut self, v: &Variants<'_>, dir: &Path) -> Result<Vec<String>, BoxError> {
        let (files, swaps) = alts::emit(v, dir)?;
        let mut notes = Vec::new();
        for sw in swaps.iter().filter(|sw| sw.mixed_tables > 0) {
            notes.push(format!(
                "{}: the function at {:#x} has {} computed jumps whose tables differ between its mods' combinations; each is read under every combination",
                v.module.name, sw.entry, sw.mixed_tables
            ));
        }
        self.files.extend(files);
        self.swaps.extend(swaps);
        Ok(notes)
    }

    /// `mods.c` for the bundled mods, when there are any.
    pub fn mods_c(&self, headers: &[&str], bases: &[(String, u64)]) -> Option<String> {
        (!self.bundled.is_empty())
            .then(|| bundled::mods_c(headers, &self.bundled, &self.data, bases))
    }

    /// Checks the settings reads of the bundled mods' sources against the
    /// game's settings and relift's own `relift` (the guest's run-time
    /// settings), as an override's are checked.
    ///
    /// # Errors
    ///
    /// Every misspelled, undeclared or mistyped key, and every choice of
    /// `relift_setting_is` its enum lacks, each `file:line`.
    pub fn check_settings(
        &self,
        settings: &[relift_info::Setting],
        relift: &[relift_info::Setting],
    ) -> Result<(), BoxError> {
        let errors: Vec<String> = self
            .bundled
            .iter()
            .flat_map(|b| b.units().map(move |s| (b, s)))
            .flat_map(|(b, s)| {
                crate::game_settings::check_source_with(&s.file, &s.text, settings, relift)
                    .into_iter()
                    .map(move |e| format!("mods.bundled {}: {e}", b.name))
            })
            .collect();
        if errors.is_empty() {
            Ok(())
        } else {
            Err(errors.join("\n").into())
        }
    }

    /// Writes the C unit of each bundled mod's source into `dir`, for the
    /// CPU's mod header `cpu_header` and the modules' load addresses
    /// `bases` (name, address); returns the files.
    ///
    /// # Errors
    ///
    /// A file cannot be written.
    pub fn write_hook_units(
        &self,
        dir: &Path,
        cpu_header: &str,
        exec: relift_native::Exec,
        bases: &[(String, u64)],
    ) -> Result<Vec<PathBuf>, BoxError> {
        let mut out = Vec::new();
        for (k, b) in self.bundled.iter().enumerate() {
            for (index, s) in b.units().enumerate() {
                std::fs::create_dir_all(dir)?;
                let path = dir.join(b.unit_name(index));
                let text = hooks::unit_c(
                    k,
                    cpu_header,
                    relift_switch::WRITE_MARKS,
                    bases,
                    &s.file,
                    &s.scanned.c,
                );
                if exec != relift_native::Exec::Native {
                    relift_cache::write_if_changed(&path, text.as_bytes())?;
                    out.push(path);
                }
                if exec.native() && (index == 0 || exec == relift_native::Exec::Native) {
                    // RL_ADDR can appear in a static initializer. Compile a second unit for
                    // `both`, with relocated constants and distinct hook symbols.
                    let native_bases: Vec<_> = bases
                        .iter()
                        .map(|(name, base)| {
                            (name.clone(), base + relift_switch::program::NATIVE_ORIGIN)
                        })
                        .collect();
                    let mut native = String::new();
                    for h in &s.scanned.hooks {
                        let sym = h.symbol(k);
                        native.push_str(&format!("#define {sym} native_{sym}\n"));
                    }
                    native.push_str(&hooks::unit_c(
                        k,
                        cpu_header,
                        false, // Identity-mapped native memory has no lifted mark table below mem.
                        &native_bases,
                        &s.file,
                        &s.scanned.c,
                    ));
                    let path = dir.join(format!("native_{}", b.unit_name(index)));
                    relift_cache::write_if_changed(&path, native.as_bytes())?;
                    out.push(path);
                }
            }
        }
        Ok(out)
    }

    /// The bundled mods' bool settings.
    pub fn settings(&self) -> Vec<relift_info::Setting> {
        super::info_section(&self.user, &self.bundled).1
    }

    /// The self-description's `mods` section.
    pub fn info(&self) -> relift_info::Mods {
        super::info_section(&self.user, &self.bundled).0
    }

    /// The hash of the whole mod set, for the build's image id.
    pub fn hash(&self) -> String {
        let mut all = BTreeMap::new();
        for (k, m) in self.user.iter().enumerate() {
            all.insert(format!("user/{k}/{}", m.name), m.hash.as_bytes().to_vec());
        }
        for (k, b) in self.bundled.iter().enumerate() {
            all.insert(
                format!("bundled/{k}/{}", b.name),
                b.hash.as_bytes().to_vec(),
            );
        }
        hash_files(&all)
    }
}

/// The text of a reuse for the build log.
pub fn reuse_line(module: &str, reuse: &Reuse, ms: f64, base_ms: f64) -> String {
    format!(
        "{module}: code mods changed {} function{}; {} reused from the stock analysis ({ms:.0} ms, stock analysis read in {base_ms:.0} ms)",
        reuse.lifted.len(),
        if reuse.lifted.len() == 1 { "" } else { "s" },
        reuse.reused.len()
    )
}
