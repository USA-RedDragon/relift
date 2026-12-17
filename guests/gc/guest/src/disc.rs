//! Lift the boot programs of an imported GameCube disc.

use crate::{frontend::Gekko, program};
use relift_gc_formats::disc::Apploader;
use relift_guest::{Module, Root, RootKind, Section, SectionKind};
use relift_liftcache::{BoxError, Counts, EmitStore};
use std::{
    collections::{BTreeMap, BTreeSet},
    fs,
    io::Read,
    path::Path,
};

const LOADER: u32 = 0x8120_0000;

/// BS2 calls the entry with three out-pointers. Trace just that call at
/// build time: the returned functions need not have a single direct caller.
fn callbacks(entry: u32, payload: &[u8], header: &[u8; 32]) -> Result<[u32; 3], BoxError> {
    use relift_analyze::trace::{BootMachine, boot_trace_with_traps};
    use relift_cpu_ppc::regs;
    use relift_ir::interp::{Error, FlatMemory, Intrinsics, NoDevices, State};

    /// The apploader's cache maintenance (icbi, ICFI) does nothing to the
    /// trace's flat memory; any other supervisor operation stops it.
    struct Caches;
    impl Intrinsics for Caches {
        fn call(&mut self, name: &'static str, a: &[u128]) -> Result<u128, Error> {
            match (name, a.first()) {
                (relift_cpu_ppc::lift::SUP, Some(7 | 8)) => Ok(0),
                _ => Err(Error::UnknownIntrinsic(name)),
            }
        }
    }

    const TABLE: usize = 0x3100;
    let mut mem = FlatMemory {
        base: crate::frontend::MEM1_CACHED,
        bytes: vec![0; crate::boot::MEM1_SIZE],
    };
    let start = (u64::from(LOADER) - mem.base) as usize;
    mem.bytes[start..][..payload.len()].copy_from_slice(payload);
    let mut state = State::new(regs::regs().len());
    mem.bytes[..32].copy_from_slice(header);
    let pal = b"PDFISXUY".contains(&header[3]);
    state.regs[regs::gpr(1).index()] = if pal { 0x815e_dca8 } else { 0x8156_6550 };
    state.regs[regs::gpr(2).index()] = if pal { 0x814b_5b20 } else { 0x8146_5cc0 };
    state.regs[regs::gpr(13).index()] = if pal { 0x814b_4fc0 } else { 0x8146_5320 };
    for i in 0..3 {
        state.regs[regs::gpr(3 + i).index()] =
            u128::from(mem.base) + TABLE as u128 + 4 * u128::from(i);
    }
    boot_trace_with_traps(
        &profile(header),
        u64::from(entry),
        BootMachine {
            state: &mut state,
            mem: &mut mem,
            intrinsics: &mut Caches,
            devices: &mut NoDevices,
        },
        &[],
        &mut |_, block, state| {
            block.exit.flow == relift_ir::Flow::Return && state.regs[regs::LR.index()] == 0
        },
        65536,
        // A Wii apploader ends each cache flush in `sc`: the system's handler
        // at 0xC00 syncs and returns to the next instruction, changing no
        // register the apploader sees.
        &mut |pc, code, _| (code == 0x100).then_some(pc + 4),
    )?;
    let mut result = [0; 3];
    for (pc, word) in result.iter_mut().zip(mem.bytes[TABLE..].as_chunks::<4>().0) {
        *pc = u32::from_be_bytes(*word);
    }
    Ok(result)
}

fn app_module(bytes: &[u8], header: &[u8; 32]) -> Result<Module, BoxError> {
    let app = Apploader::parse(bytes)?;
    let payload = &bytes[32..];
    if payload.len() > 0x10_0000
        || app.body_size.checked_add(app.trailer_size) != Some(payload.len())
    {
        return Err("invalid apploader.img payload size".into());
    }
    let root = |pc: u32| {
        if !pc.is_multiple_of(4) || (pc.wrapping_sub(LOADER) as usize) >= (app.body_size & !3) {
            return Err(format!(
                "apploader address {pc:#010x} outside its body or unaligned"
            ));
        }
        Ok(Root {
            addr: u64::from(pc),
            kind: RootKind::Entry,
            name: None,
        })
    };
    let mut roots = vec![root(app.entry)?];
    for pc in callbacks(app.entry, payload, header)? {
        roots.push(root(pc)?);
    }
    let base = u64::from(LOADER);
    Ok(Module {
        name: "apploader".into(),
        base,
        image: payload.to_vec(),
        roots,
        pads: Vec::new(),
        sections: vec![Section {
            addr: base,
            size: app.body_size as u64,
            kind: SectionKind::Code,
        }],
    })
}

fn write_unit(
    dir: &Path,
    tool: [u8; 32],
    fe: &Gekko,
    analyses: &program::Analyses<'_>,
    prefix: &str,
    name: &str,
    traced: String,
) -> Result<Counts, BoxError> {
    let mut opts = program::options(analyses[0].0.base, prefix, name);
    opts.window = 64 << 10;
    let functions = program::functions(analyses, prefix);
    let heads: Vec<_> = functions.iter().map(relift_emit::Head::of).collect();
    let store = EmitStore::open(&dir.join("emit"), tool, opts.module_base, opts.window)?;
    let from = relift_emit::Stream {
        heads: &heads,
        lend: &|indices, take| {
            for &k in indices {
                take(k, &functions[k]);
            }
        },
        store: Some(&store),
    };
    let mut current = BTreeSet::new();
    let mut wrote = Ok(false);
    relift_emit::emit_reusing(fe, &from, &[], &opts, &mut |_, _| {}, &mut |file| {
        if wrote.is_ok() {
            wrote = relift_cache::write_if_changed(&dir.join(&file.name), file.text.as_bytes());
            current.insert(file.name);
        }
    });
    let counts = store.finish()?;
    wrote?;
    relift_cache::write_if_changed(&dir.join("traced.c"), traced.as_bytes())?;
    prune_shards(dir, &current)?;
    Ok(counts)
}

fn prune_shards(dir: &Path, current: &BTreeSet<String>) -> Result<(), BoxError> {
    for entry in fs::read_dir(dir)? {
        let entry = entry?;
        if let Some(name) = entry.file_name().to_str()
            && (name.starts_with("shard") || name.starts_with("hot"))
            && name.ends_with(".c")
            && !current.contains(name)
            && entry.file_type()?.is_file()
        {
            fs::remove_file(entry.path())?;
        }
    }
    Ok(())
}

/// Write the DOL (`rl_gc_unit`) and the apploader (`rl_gc_app_unit`) to
/// `dol/` and `app/` under `cdir`, keyed by the lifting code hash `tool`.
/// Each owns its prelude, emit store and `shard*.c` / `hot*.c` namespace. The disc
/// itself stays on disk for BS2.
///
/// # Errors
/// An input is invalid, the apploader cannot supply its three callbacks,
/// or a file cannot be read or written.
pub fn emit(import: &Path, cdir: &Path, tool: [u8; 32]) -> Result<(), BoxError> {
    emit_units(import, cdir, tool, &BTreeMap::new()).map(|_| ())
}

/// Emit disc units with REL registration and the referenced DOL entry points.
///
/// # Errors
/// Invalid boot images, REL modules or unwritable output.
pub fn emit_with_rels(
    import: &Path,
    cdir: &Path,
    tool: [u8; 32],
    modules: &BTreeMap<u32, Vec<u8>>,
) -> Result<(), BoxError> {
    emit_units(import, cdir, tool, modules).map(|_| ())
}

fn profile(header: &[u8; 32]) -> Gekko {
    if relift_gc_formats::disc::is_wii(header) {
        Gekko::broadway()
    } else {
        Gekko::default()
    }
}

fn emit_units(
    import: &Path,
    cdir: &Path,
    tool: [u8; 32],
    modules: &BTreeMap<u32, Vec<u8>>,
) -> Result<[Counts; 2], BoxError> {
    let mut header = [0; 32];
    fs::File::open(import.join("disc.iso"))?.read_exact(&mut header)?;
    let app = app_module(&fs::read(import.join("apploader.img"))?, &header)?;
    let dol = fs::read(import.join("main.dol"))?;
    let fe = profile(&header);
    let (roots, registry) = program::registry(modules)?;
    fs::create_dir_all(cdir.join("dol"))?;
    relift_cache::write_if_changed(&cdir.join("dol/rels.h"), registry.as_bytes())?;
    for (id, bytes) in modules {
        let dir = cdir.join(format!("rel{id}"));
        fs::create_dir_all(&dir)?;
        let lifted = program::rel::lift_profile(bytes, fe)?;
        let mut current = BTreeSet::new();
        for file in lifted.output.files {
            relift_cache::write_if_changed(&dir.join(&file.name), file.text.as_bytes())?;
            current.insert(file.name);
        }
        prune_shards(&dir, &current)?;
    }
    let main = program::with_dol(&dol, &roots, fe, |fe, analyses, traced, _| {
        write_unit(
            &cdir.join("dol"),
            tool,
            fe,
            analyses,
            "gc",
            "dol",
            program::traced_c(&traced, "gc"),
        )
    })??;
    let analysis = relift_analyze::discover(&fe, &app);
    let loader = write_unit(
        &cdir.join("app"),
        tool,
        &fe,
        &[(&app, analysis)],
        "gc_app",
        "apploader",
        program::traced_c(&Default::default(), "gc_app"),
    )?;
    Ok([main, loader])
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn prunes_stale_hot_shards() -> Result<(), BoxError> {
        let root = std::env::temp_dir().join(format!("gc-prune-{}", std::process::id()));
        fs::create_dir(&root)?;
        let live = "hot0000.c";
        let stale = "hot9999_1.c";
        for name in [live, stale, "hot-not-c.h", "glue.c"] {
            relift_cache::write_if_changed(&root.join(name), b"contents")?;
        }
        prune_shards(&root, &BTreeSet::from([live.to_owned()]))?;
        let (kept_live, kept_stale, kept_header, kept_glue) = (
            root.join(live).is_file(),
            root.join(stale).exists(),
            root.join("hot-not-c.h").is_file(),
            root.join("glue.c").is_file(),
        );
        fs::remove_dir_all(root)?;
        assert!(!kept_stale, "stale hot shard was not pruned");
        assert!(kept_live && kept_header && kept_glue);
        Ok(())
    }

    /// Three unreferenced blrs, then an entry computing their addresses
    /// in reverse order with lis/addi and storing them through r3..r5.
    fn loader() -> Vec<u8> {
        [
            0x4e80_0020u32,
            0x4e80_0020,
            0x4e80_0020,
            0x3cc0_8120,
            0x38e6_0008,
            0x90e3_0000,
            0x38e6_0004,
            0x90e4_0000,
            0x90c5_0000,
            0x4e80_0020,
        ]
        .into_iter()
        .flat_map(u32::to_be_bytes)
        .collect()
    }

    fn image() -> Vec<u8> {
        let mut bytes = vec![0; 32];
        bytes[16..20].copy_from_slice(&(LOADER + 12).to_be_bytes());
        bytes[20..24].copy_from_slice(&(loader().len() as u32).to_be_bytes());
        bytes[24..28].copy_from_slice(&4u32.to_be_bytes());
        bytes.extend(loader());
        bytes.extend(LOADER.to_be_bytes());
        bytes
    }

    #[test]
    fn disc_writes_two_independently_compilable_units() -> Result<(), BoxError> {
        let root = std::env::temp_dir().join(format!("gc-emit-{}", std::process::id()));
        fs::create_dir(&root)?;
        let out = root.join("c");
        relift_cache::write_if_changed(
            &root.join("main.dol"),
            include_bytes!("../../formats/tests/prog/uart.dol"),
        )?;
        relift_cache::write_if_changed(&root.join("disc.iso"), &[0; 32])?;
        relift_cache::write_if_changed(&root.join("apploader.img"), &image())?;
        emit(&root, &out, [1; 32])?;
        let path = out.join("app/shard0000.c");
        let stamp = fs::metadata(&path)?.modified()?;
        for dir in ["dol", "app"] {
            relift_cache::write_if_changed(&out.join(dir).join("shard9999_1.c"), b"stale")?;
            relift_cache::write_if_changed(&out.join(dir).join("glue.c"), b"keep")?;
        }
        let warm = emit_units(&root, &out, [1; 32], &BTreeMap::new())?;
        assert_eq!(fs::metadata(&path)?.modified()?, stamp);
        for dir in ["dol", "app"] {
            assert!(!out.join(dir).join("shard9999_1.c").exists());
            assert!(out.join(dir).join("glue.c").exists());
        }
        for counts in warm {
            assert!(counts.reused > 0);
            assert_eq!(counts.reused, counts.total);
        }
        let mut changed = image();
        changed[32..36].copy_from_slice(&0x4800_0000u32.to_be_bytes());
        relift_cache::write_if_changed(&root.join("apploader.img"), &changed)?;
        let [dol, app] = emit_units(&root, &out, [1; 32], &BTreeMap::new())?;
        assert_eq!(dol.reused, dol.total);
        assert_eq!((app.reused, app.total), (3, 4));
        let incremental = fs::read(&path)?;
        for counts in emit_units(&root, &out, [2; 32], &BTreeMap::new())? {
            assert_eq!(counts.reused, 0);
            assert!(counts.total > 0);
        }
        assert_eq!(incremental, fs::read(&path)?);
        for (dir, symbol) in [("dol", "rl_gc_unit"), ("app", "rl_gc_app_unit")] {
            let unit = out.join(dir);
            assert!(fs::read_to_string(unit.join("unit.c"))?.contains(symbol));
            assert!(unit.join(relift_emit::PRELUDE_NAME).is_file());
            assert!(unit.join("shard0000.c").is_file());
        }
        assert!(fs::read_to_string(out.join("dol/traced.c"))?.contains("rl_gc_traced_count"));
        let shard = fs::read_to_string(out.join("app/shard0000.c"))?;
        for pc in [LOADER, LOADER + 4, LOADER + 8, LOADER + 12] {
            assert!(shard.contains(&format!("gc_app_{pc:08x}")));
        }
        fs::remove_dir_all(root)?;
        Ok(())
    }

    #[test]
    fn rejects_missing_trailers_and_callbacks_into_the_trailer() {
        let mut app = image();
        assert!(app_module(&app[..app.len() - 1], &[0; 32]).is_err());
        app[32 + 16..32 + 20].copy_from_slice(&0x38e6_0028u32.to_be_bytes());
        assert!(app_module(&app, &[0; 32]).is_err());
    }

    #[test]
    fn entry_supplies_all_three_callbacks() -> Result<(), BoxError> {
        assert_eq!(
            callbacks(LOADER + 12, &loader(), &[0; 32])?,
            [LOADER + 8, LOADER + 4, LOADER]
        );
        Ok(())
    }

    /// A Wii apploader ends its cache flush in `sc`, which the system's
    /// handler at 0xC00 answers with a sync and an rfi to the next
    /// instruction, and invalidates the instruction cache with `icbi`: the
    /// entry goes on to store its callbacks.
    #[test]
    fn an_entry_that_flushes_through_sc_supplies_its_callbacks() -> Result<(), BoxError> {
        let code: Vec<u8> = [
            0x4e80_0020u32, // three callbacks
            0x4e80_0020,
            0x4e80_0020,
            0x7c08_02a6, // entry: mflr r0
            0x4800_0025, // bl flush (+36)
            0x3cc0_8120,
            0x38e6_0008,
            0x90e3_0000,
            0x38e6_0004,
            0x90e4_0000,
            0x90c5_0000,
            0x7c08_03a6, // mtlr r0
            0x4e80_0020,
            0x7c00_186c, // flush: dcbst 0,r0
            0x4400_0002, // sc
            0x7c00_1fac, // icbi 0,r3
            0x4c00_012c, // isync
            0x4e80_0020,
        ]
        .into_iter()
        .flat_map(u32::to_be_bytes)
        .collect();
        assert_eq!(
            callbacks(LOADER + 12, &code, &[0; 32])?,
            [LOADER + 8, LOADER + 4, LOADER]
        );
        Ok(())
    }
}
