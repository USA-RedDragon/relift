//! Proof-only recognition of the inline copies in the Calico bootstubs.
//! The MOD descriptors describe later autoloads, not these initial copies.

use super::*;

fn word(bytes: &[u8], off: usize) -> Option<u32> {
    Some(u32::from_le_bytes(
        bytes.get(off..off.checked_add(4)?)?.try_into().ok()?,
    ))
}

fn matches(bytes: &[u8], off: usize, words: &[u32]) -> bool {
    words
        .iter()
        .enumerate()
        .all(|(i, w)| word(bytes, off + 4 * i) == Some(*w))
}

struct Arm9<'a> {
    boot: &'a [u8],
    crt0: &'a [u8],
    trampoline: u32,
    startup: u32,
    relocated: bool,
}

fn arm9(entry: u32, base: u32, image: &[u8]) -> Option<Arm9<'_>> {
    let off = entry.checked_sub(base)? as usize;
    let boot = image.get(off..off.checked_add(0x198)?)?;
    if !matches(boot, 0, &[0xea00_0009, 0x3944_4f4d, 0x0028_0001])
        || !matches(
            boot,
            0x94,
            &[
                0xe28f_005c,
                0xe59f_10e4,
                0xe3a0_2074,
                0xe490_3004,
                0xe481_3004,
                0xe252_2004,
                0x1aff_fffb,
            ],
        )
        || !matches(
            boot,
            0xb4,
            &[
                0xe59f_00c8,
                0xe59f_50cc,
                0xe12f_ff30,
                0xe28f_c024,
                0xe89c_0007,
                0xe8b0_5ae8,
                0xe8a1_5ae8,
                0xe151_0002,
                0x1aff_fffb,
            ],
        )
        || !matches(boot, 0xe4, &[0xe59f_e0a4, 0xe59f_f0a4])
        || word(boot, 0x184)? != ARM9_LOW_IRQ_MIRROR - ARM9_LOW_IRQ
    {
        return None;
    }
    let src = word(boot, 0xec)?;
    let dst = word(boot, 0xf0)?;
    let end = word(boot, 0xf4)?;
    let trampoline = word(boot, 0x190)?;
    let startup = word(boot, 0x194)?;
    let inline = entry.checked_add(0x198)?;
    if (startup | trampoline) & 3 != 0 {
        return None;
    }
    let (origin, size, relocated) = if src == inline && dst == 0x0200_1000 && trampoline == dst {
        let size = end.checked_sub(dst)?;
        if !(dst..end).contains(&startup) || size > 0x1000 || size & 31 != 0 {
            return None;
        }
        (src, size, true)
    } else {
        let dtcm = word(boot, 0x170)?;
        if trampoline != inline
            || src != dtcm
            || dst != dtcm
            || dtcm & 0x3fff != 0
            || dtcm >> 24 != 0x02
            || end != dtcm.checked_add(32)?
            || !matches(boot, 0x48, &[0xe59f_0120, 0xe380_000a, 0xee09_0f11])
        {
            return None;
        }
        let size = startup.checked_sub(inline)?.checked_add(4)?;
        if size > 0x1000 {
            return None;
        }
        (inline, size, false)
    };
    let off = origin.checked_sub(base)? as usize;
    let crt0 = image.get(off..off.checked_add(size as usize)?)?;
    let report = early_report(entry, boot, false);
    let reset = report.functions.get(&at_copy(entry, 0))?;
    if ![0x94, 0xa4, 0xb4, 0xcc, 0xe8].into_iter().all(|off| {
        entry
            .checked_add(off)
            .is_some_and(|addr| reset.instructions.contains_key(&at_copy(addr, 0)))
    }) {
        return None;
    }
    Some(Arm9 {
        boot,
        crt0,
        trampoline,
        startup,
        relocated,
    })
}

pub(super) fn arm9_crt0(s: &StaticUnit<'_>) -> Option<(u32, Vec<u8>)> {
    if s.cpu != Cpu::Arm9 || s.compressed {
        return None;
    }
    let b = arm9(s.entry, s.base, &s.image)?;
    b.relocated.then(|| (b.trampoline, b.crt0.to_vec()))
}

pub(super) fn arm9_roots(u: &Unit, platform: &Nds<'_>) -> Option<Vec<Loc>> {
    let entry = u.roots.first()?.addr;
    let b = arm9(entry, u.base, &u.bytes)?;
    if platform.image(b.trampoline, b.crt0.len() as u32)? != b.crt0 {
        return None;
    }
    Some(vec![
        Loc::rom(b.trampoline, false),
        Loc::rom(b.startup, false),
    ])
}

fn copy(entry: u32, src: u32, dst: u32, bytes: &[u8]) -> RamCopy {
    RamCopy {
        site: Loc::rom(entry, false),
        kind: CopyKind::Load,
        src: Some(src),
        dst,
        bytes: std::sync::Arc::from(bytes),
    }
}

fn at_copy(addr: u32, copy: u16) -> Loc {
    Loc {
        copy: Some(copy),
        ..Loc::rom(addr, false)
    }
}

fn early_report(entry: u32, boot: &[u8], sync_root: bool) -> Report {
    let sync = ARM9_LOW_IRQ_MIRROR - ARM9_LOW_IRQ;
    let early = Nds {
        cpu: Cpu::Arm9,
        segments: Vec::new(),
        irq_vector: 0,
        external: Vec::new(),
        owns: None,
        reset: None,
        dynamic_mode: false,
    };
    let mut roots = vec![at_copy(entry, 0)];
    if sync_root {
        roots.push(at_copy(sync, 1));
    }
    discover(
        &early,
        &Config {
            options: Options::default(),
            roots,
            loads: vec![
                copy(entry, entry, entry, boot),
                copy(entry + 0x94, entry + 0xf8, sync, &boot[0xf8..0x16c]),
            ],
            ..Config::default()
        },
    )
}

pub(super) fn arm9_early(u: &Unit) -> Option<UnitReport> {
    let entry = u.roots.first()?.addr;
    let b = arm9(entry, u.base, &u.bytes)?;
    let start = Instant::now();
    let report = early_report(entry, b.boot, true);
    Some(UnitReport {
        id: u.id,
        sha256: None,
        range: u.range(),
        seeds: BTreeSet::new(),
        runs: 1,
        elapsed: start.elapsed(),
        report,
        resumes: BTreeMap::new(),
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn put(image: &mut [u8], offset: usize, words: &[u32]) {
        for (slot, word) in image[offset..].as_chunks_mut::<4>().0.iter_mut().zip(words) {
            *slot = word.to_le_bytes();
        }
    }

    fn boot_image(entry: u32) -> Vec<u8> {
        let trampoline = 0x0200_1000;
        let mut image: Vec<_> = (0..0x78)
            .flat_map(|_| 0xE1A0_0000u32.to_le_bytes())
            .collect();
        put(&mut image, 0, &[0xea00_0009, 0x3944_4f4d, 0x0028_0001]);
        put(
            &mut image,
            0x94,
            &[
                0xe28f_005c,
                0xe59f_10e4,
                0xe3a0_2074,
                0xe490_3004,
                0xe481_3004,
                0xe252_2004,
                0x1aff_fffb,
            ],
        );
        put(
            &mut image,
            0xb4,
            &[
                0xe59f_00c8,
                0xe59f_50cc,
                0xe12f_ff30,
                0xe28f_c024,
                0xe89c_0007,
                0xe8b0_5ae8,
                0xe8a1_5ae8,
                0xe151_0002,
                0x1aff_fffb,
            ],
        );
        put(
            &mut image,
            0xe4,
            &[
                0xe59f_e0a4,
                0xe59f_f0a4,
                entry + 0x198,
                trampoline,
                trampoline + 0x20,
                0xe12f_ff1e,
            ],
        );
        put(
            &mut image,
            0x180,
            &[
                0xe12f_ff1e,
                ARM9_LOW_IRQ_MIRROR - ARM9_LOW_IRQ,
                0,
                0,
                trampoline,
                trampoline,
            ],
        );
        image
    }

    #[test]
    fn startup_copy_windows_must_be_reachable_from_reset() {
        let entry = 0x0201_2000;
        let mut image = boot_image(entry);
        assert!(arm9(entry, entry, &image).is_some());
        put(&mut image, 0x2c, &[0xea00_0053]);
        assert!(arm9(entry, entry, &image).is_none());
    }

    #[test]
    fn in_place_crt0_retains_early_itcm_code_identity() {
        let entry = 0x0200_0000;
        let mut image = boot_image(entry);
        let dtcm = 0x02ff_0000;
        let startup = entry + 0x1c0;
        let sync = ARM9_LOW_IRQ_MIRROR - ARM9_LOW_IRQ;
        put(&mut image, 0x48, &[0xe59f_0120, 0xe380_000a, 0xee09_0f11]);
        put(&mut image, 0xec, &[dtcm, dtcm, dtcm + 0x20]);
        put(&mut image, 0xf8, &[0xe3a0_006d, 0xe12f_ff1e]);
        put(&mut image, 0x170, &[dtcm]);
        put(&mut image, 0x190, &[entry + 0x198, startup]);
        put(&mut image, 0x1c0, &[0xe12f_ff1e]);
        let boot = arm9(entry, entry, &image).expect("recognize in-place CRT0 after the sync copy");
        let report = early_report(entry, boot.boot, true);
        assert!(report.functions.contains_key(&at_copy(sync, 1)));
        put(&mut image, 0xec, &[dtcm + 4, dtcm, dtcm + 0x20]);
        assert!(arm9(entry, entry, &image).is_none());
    }
}
