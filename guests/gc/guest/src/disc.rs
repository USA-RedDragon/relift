//! Lift the boot programs of an imported GameCube disc.

use crate::{frontend::Gekko, program};
use relift_gc_formats::disc::Apploader;
use relift_guest::{Module, Root, RootKind, Section, SectionKind};
use std::{fs, io::Read, path::Path};

const LOADER: u32 = 0x8120_0000;
type BoxError = Box<dyn std::error::Error + Send + Sync>;

/// BS2 calls the entry with three out-pointers. Trace just that call at
/// build time: the returned functions need not have a single direct caller.
fn callbacks(entry: u32, payload: &[u8], header: &[u8; 32]) -> Result<[u32; 3], BoxError> {
    use relift_analyze::trace::{BootMachine, boot_trace};
    use relift_cpu_ppc::regs;
    use relift_ir::interp::{FlatMemory, NoDevices, NoIntrinsics, State};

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
    boot_trace(
        &Gekko::default(),
        u64::from(entry),
        BootMachine {
            state: &mut state,
            mem: &mut mem,
            intrinsics: &mut NoIntrinsics,
            devices: &mut NoDevices,
        },
        &[],
        &mut |_, block, state| {
            block.exit.flow == relift_ir::Flow::Return && state.regs[regs::LR.index()] == 0
        },
        65536,
    )?;
    let mut result = [0; 3];
    for (pc, word) in result.iter_mut().zip(mem.bytes[TABLE..].as_chunks::<4>().0) {
        *pc = u32::from_be_bytes(*word);
    }
    Ok(result)
}

fn lift_app(bytes: &[u8], header: &[u8; 32]) -> Result<program::Lifted, BoxError> {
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
    let module = Module {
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
    };
    let fe = Gekko::default();
    let analysis = relift_analyze::discover(&fe, &module);
    let gaps = program::uncovered(&module, &analysis);
    Ok(program::emit(
        &fe,
        &[(&module, analysis)],
        "gc_m1",
        "apploader",
        Default::default(),
        None,
        gaps,
    ))
}

fn write_unit(dir: &Path, unit: program::Lifted) -> std::io::Result<()> {
    fs::create_dir_all(dir)?;
    for file in unit.output.files {
        relift_cache::write_if_changed(&dir.join(file.name), file.text.as_bytes())?;
    }
    Ok(())
}

/// Write the DOL (`rl_gc_unit`) and the apploader (`rl_gc_m1_unit`) to
/// `dol/` and `app/` under a fresh output directory. Each uses its own
/// prelude and shard namespace. The disc itself stays on disk for BS2.
///
/// # Errors
/// An input is invalid, the apploader cannot supply its three callbacks,
/// or a file cannot be read or written.
pub fn emit(import: &Path, cdir: &Path) -> Result<(), BoxError> {
    let mut header = [0; 32];
    fs::File::open(import.join("disc.iso"))?.read_exact(&mut header)?;
    let app = lift_app(&fs::read(import.join("apploader.img"))?, &header)?;
    let dol = fs::read(import.join("main.dol"))?;
    write_unit(&cdir.join("dol"), program::lift(&dol)?)?;
    write_unit(&cdir.join("app"), app)?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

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
    fn emits_the_entry_and_callbacks_in_a_distinct_unit() -> Result<(), BoxError> {
        let app = lift_app(&image(), &[0; 32])?;
        assert_eq!(app.functions, 4);
        assert!(app.failures.is_empty());
        let files = app.output.files;
        assert!(
            files
                .iter()
                .any(|f| f.name == "unit.c" && f.text.contains("rl_gc_m1_unit"))
        );
        let shard = files
            .iter()
            .find(|f| f.name == "shard0000.c")
            .expect("an app shard");
        for pc in [LOADER, LOADER + 4, LOADER + 8, LOADER + 12] {
            assert!(shard.text.contains(&format!("gc_m1_{pc:08x}")));
        }
        Ok(())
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
        emit(&root, &out)?;
        for (dir, symbol) in [("dol", "rl_gc_unit"), ("app", "rl_gc_m1_unit")] {
            let unit = out.join(dir);
            assert!(fs::read_to_string(unit.join("unit.c"))?.contains(symbol));
            assert!(unit.join(relift_emit::PRELUDE_NAME).is_file());
            assert!(unit.join("shard0000.c").is_file());
        }
        assert!(fs::read_to_string(out.join("dol/traced.c"))?.contains("rl_gc_traced_count"));
        fs::remove_dir_all(root)?;
        Ok(())
    }

    #[test]
    fn rejects_missing_trailers_and_callbacks_into_the_trailer() {
        let mut app = image();
        assert!(lift_app(&app[..app.len() - 1], &[0; 32]).is_err());
        app[32 + 16..32 + 20].copy_from_slice(&0x38e6_0028u32.to_be_bytes());
        assert!(lift_app(&app, &[0; 32]).is_err());
    }

    #[test]
    fn entry_supplies_all_three_callbacks() -> Result<(), BoxError> {
        assert_eq!(
            callbacks(LOADER + 12, &loader(), &[0; 32])?,
            [LOADER + 8, LOADER + 4, LOADER]
        );
        Ok(())
    }
}
