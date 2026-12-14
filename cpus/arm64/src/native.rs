//! The A64 patch table for native execution on an arm64 host (`relift-native`, `runtime/cpus/arm64/native.h`).
//!
//! A linear sweep of a module's text, limited to the coverage (discovered functions and the compiler's FDEs),
//! turns each site into a branch to a stub in the island after the module's bss:
//!
//! - `SVC #n`, `MRS` of CNTPCT/CNTVCT, CNTFRQ, CTR, and any other system register move: a trap stub that pushes
//!   x16/x17 on the guest stack, puts its return label in x17 and branches to the trap entry the slot block names;
//!   the label pops x16/x17 and branches back to pc + 4.
//! - `MRS` of TPIDR_EL0/TPIDRRO_EL0 and `MSR` TPIDR_EL0: an inline stub that reaches the guest context through the
//!   host thread pointer and the slot block's offset, or a native trap if the offset is zero.
//!
//! FPCR, FPSR, NZCV and DCZID_EL0 run natively. Instructions naming x18 run as they are on Linux and Android
//! hosts, which save and restore x18 at the guest-host boundary; Apple and Windows hosts need them rewritten,
//! which this table does not do yet ([`Host::Linux`] only).

use relift_native::{Coverage, Island, Label, Module, Report, SiteKind};

/// The host OS family the table is built for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Host {
    /// Linux and Android: the host keeps x18 across kernel entries; the thread pointer is TPIDR_EL0.
    Linux,
}

/// Offset of the guest's TPIDR_EL0 in `rl_ctx` (`relift/arm64/abi.h`).
pub const CTX_TPIDR: u32 = 792;
/// Offset of the guest's TPIDRRO_EL0 in `rl_ctx`.
pub const CTX_TPIDRRO: u32 = 800;

const SCRATCH: [u32; 9] = [16, 17, 15, 14, 13, 12, 11, 10, 9];
const SP: u32 = 31;
const NOP: u32 = 0xD503_201F;

enum Sys {
    Native,
    Tpidr { field: u32, write: bool },
    Trap(SiteKind),
    Undefined,
}

fn sysreg(w: u32) -> Option<Sys> {
    if w & 0xFFF0_0000 != 0xD530_0000 && w & 0xFFF0_0000 != 0xD510_0000 {
        return None;
    }
    let read = w & 0x0020_0000 != 0;
    Some(match ((w >> 5) & 0x7FFF, read) {
        (0x5A20 | 0x5A21 | 0x5A10 | 0x5807, _) => Sys::Native,
        (0x5E82, _) => Sys::Tpidr {
            field: CTX_TPIDR,
            write: !read,
        },
        (0x5E83, true) => Sys::Tpidr {
            field: CTX_TPIDRRO,
            write: false,
        },
        (0x5F01 | 0x5F02, true) => Sys::Trap(SiteKind::Counter),
        (0x5F00, true) => Sys::Trap(SiteKind::CounterFrequency),
        (0x5801, true) => Sys::Trap(SiteKind::CacheType),
        _ => Sys::Undefined,
    })
}

fn stp_pre(a: u32, b: u32) -> u32 {
    0xA980_0000 | (0x7E << 15) | (b << 10) | (SP << 5) | a
}

fn ldp_post(a: u32, b: u32) -> u32 {
    0xA8C0_0000 | (2 << 15) | (b << 10) | (SP << 5) | a
}

fn ldr_imm(t: u32, n: u32, off: u32) -> u32 {
    0xF940_0000 | ((off / 8) << 10) | (n << 5) | t
}

fn str_imm(t: u32, n: u32, off: u32) -> u32 {
    0xF900_0000 | ((off / 8) << 10) | (n << 5) | t
}

fn ldr_reg(t: u32, n: u32, m: u32) -> u32 {
    0xF860_6800 | (m << 16) | (n << 5) | t
}

fn mrs_tpidr(t: u32) -> u32 {
    0xD53B_D040 | t
}

fn br(n: u32) -> u32 {
    0xD61F_0000 | (n << 5)
}

fn adr_imm(w: u32, imm: i64) -> u32 {
    let imm = imm as u32;
    w | ((imm & 3) << 29) | (((imm >> 2) & 0x7FFFF) << 5)
}

fn adr_fix(w: u32, at: u64, target: u64) -> u32 {
    adr_imm(w, target as i64 - at as i64)
}

fn adrp_fix(w: u32, at: u64, target: u64) -> u32 {
    adr_imm(w, ((target & !0xFFF) as i64 - (at & !0xFFF) as i64) >> 12)
}

fn lo12_fix(w: u32, _at: u64, target: u64) -> u32 {
    w | ((((target & 0xFFF) as u32) / 8) << 10)
}

/// The unconditional branch from `at` to `target`, or None out of range (±128 MiB).
pub fn branch(at: u64, target: u64) -> Option<u32> {
    let d = target as i64 - at as i64;
    ((-(1 << 27)..(1 << 27)).contains(&d) && d % 4 == 0)
        .then_some(0x1400_0000 | (((d >> 2) as u32) & 0x03FF_FFFF))
}

fn b_fix(w: u32, at: u64, target: u64) -> u32 {
    w | (branch(at, target).expect("island in branch range") & 0x03FF_FFFF)
}

struct Builder {
    island: Island,
    slots: Label,
    slots_tp: Label,
}

impl Builder {
    fn load_slot(&mut self, reg: u32, tp: bool) {
        let l = if tp { self.slots_tp } else { self.slots };
        self.island.word_to(0x9000_0000 | reg, l, adrp_fix);
        self.island.word_to(ldr_imm(reg, reg, 0), l, lo12_fix);
    }

    fn back(&mut self, pc: u64) {
        let next = self.island.label_at(pc + 4);
        self.island.word_to(0x1400_0000, next, b_fix);
    }

    fn trap_call(&mut self, ret: Label) {
        self.island.word(stp_pre(16, 17));
        self.island.word_to(0x1000_0000 | 17, ret, adr_fix);
        self.load_slot(16, false);
        self.island.word(br(16));
        self.island.place(ret);
    }

    fn exit_stub(&mut self) {
        let stub = self.island.label();
        let ret = self.island.label();
        self.island.place(stub);
        self.island.set_exit(stub);
        self.trap_call(ret);
        self.island.word(0xD420_0000 | (0xDEAD << 5));
        self.island.site(SiteKind::Exit, 0, None, ret);
    }

    fn trap(&mut self, kind: SiteKind, arg: u32, pc: u64) -> Label {
        let stub = self.island.label();
        let ret = self.island.label();
        self.island.place(stub);
        self.trap_call(ret);
        self.island.word(ldp_post(16, 17));
        self.back(pc);
        self.island.site(kind, arg, Some(pc), ret);
        stub
    }

    fn tpidr(&mut self, field: u32, word: u32, write: bool, pc: u64) -> Label {
        let reg = word & 31;
        let mut free = SCRATCH.iter().copied().filter(|&s| s != reg);
        let (a, b) = (free.next().unwrap(), free.next().unwrap());
        let stub = self.island.label();
        self.island.place(stub);
        self.island.word(stp_pre(a, b));
        self.island.word(mrs_tpidr(a));
        self.load_slot(b, true);
        // A dlopened Android library has no fixed TLS offset. CBZ preserves guest NZCV.
        let slow = self.island.label();
        self.island.word_to(0xb400_0000 | b, slow, |w, at, to| {
            w | (((to - at) / 4) as u32) << 5
        });
        self.island.word(ldr_reg(a, a, b));
        self.island.word(ldr_imm(a, a, 0));
        if write {
            self.island.word(str_imm(reg, a, field));
        } else if reg != 31 {
            self.island.word(ldr_imm(reg, a, field));
        }
        self.island.word(ldp_post(a, b));
        self.back(pc);
        self.island.place(slow);
        self.island.word(ldp_post(a, b));
        self.trap(SiteKind::ThreadRegister, word, pc);
        stub
    }
}

/// A function entry the build patches to a host call (design stage 6): a replaced export (`replace`: the stub
/// returns to the caller after the hook) or an entry hook (the displaced first word runs, then the function
/// continues at its second word).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Entry {
    /// Module offset of the function's first word.
    pub off: u64,
    /// The hook's index in the build's hook table (the site's `arg`).
    pub index: u32,
    /// Replacement (true) or entry hook (false).
    pub replace: bool,
}

/// True when moving `w` to another address changes what it does (branches, PC-relative address and literal loads).
fn pc_relative(w: u32) -> bool {
    w & 0x7C00_0000 == 0x1400_0000 // b, bl
        || w & 0x1F00_0000 == 0x1000_0000 // adr, adrp
        || w & 0x3B00_0000 == 0x1800_0000 // ldr literal, prfm literal
        || w & 0x7E00_0000 == 0x3400_0000 // cbz, cbnz
        || w & 0x7E00_0000 == 0x3600_0000 // tbz, tbnz
        || w & 0xFF00_0010 == 0x5400_0000 // b.cond
}

/// Builds the native module: `image` holds the module from its base (text at `text`), `end` is the end of its bss
/// (the island goes on the next 16 KiB boundary), and only words inside `coverage` are patched. Errors when a stub
/// would be out of branch range of its site.
pub fn build(
    image: &[u8],
    text: std::ops::Range<u64>,
    end: u64,
    coverage: &Coverage,
    host: Host,
) -> Result<Module, String> {
    build_hooked(image, text, end, coverage, host, &[])
}

/// [`build`] plus entry patches for `entries`.
pub fn build_hooked(
    image: &[u8],
    text: std::ops::Range<u64>,
    end: u64,
    coverage: &Coverage,
    host: Host,
    entries: &[Entry],
) -> Result<Module, String> {
    let Host::Linux = host;
    let start = relift_native::island_offset(end);
    let mut island = Island::new(start);
    let slots = island.label();
    let slots_tp = island.label();
    let mut b = Builder {
        island,
        slots,
        slots_tp,
    };
    b.exit_stub();
    let mut report = Report::default();
    for off in (text.start..text.end.saturating_sub(3)).step_by(4) {
        let w = u32::from_le_bytes(image[off as usize..off as usize + 4].try_into().unwrap());
        report.words += 1;
        let inside = coverage.contains(off);
        report.covered += u64::from(inside);
        let site = if w & 0xFFE0_001F == 0xD400_0001 {
            Some(("svc", Sys::Trap(SiteKind::Svc)))
        } else {
            sysreg(w).map(|s| {
                (
                    if matches!(s, Sys::Tpidr { .. }) {
                        "tpidr"
                    } else {
                        "sysreg"
                    },
                    s,
                )
            })
        };
        let Some((class, sys)) = site else { continue };
        if matches!(sys, Sys::Native) {
            continue;
        }
        if !inside {
            report.uncovered.push((off, class.to_string()));
            continue;
        }
        let rt = w & 31;
        let stub = match sys {
            Sys::Trap(SiteKind::Svc) => {
                report.count("svc");
                b.trap(SiteKind::Svc, (w >> 5) & 0xFFFF, off)
            }
            Sys::Trap(kind) => {
                report.count(if kind == SiteKind::CacheType {
                    "ctr"
                } else {
                    "counter"
                });
                b.trap(kind, rt, off)
            }
            Sys::Undefined => {
                report.count("undefined");
                b.trap(SiteKind::Undefined, w, off)
            }
            Sys::Tpidr { field, write } => {
                report.count("tpidr");
                b.tpidr(field, w, write, off)
            }
            Sys::Native => unreachable!(),
        };
        b.island.patch(off, stub);
    }
    for e in entries {
        let w = u32::from_le_bytes(
            image[e.off as usize..e.off as usize + 4]
                .try_into()
                .unwrap(),
        );
        if !e.replace && pc_relative(w) {
            return Err(format!(
                "the entry hook at 0x{:x} starts with a pc-relative word (0x{w:08x})",
                e.off
            ));
        }
        report.count("entry");
        let stub = b.island.label();
        let ret = b.island.label();
        b.island.place(stub);
        b.trap_call(ret);
        b.island.word(ldp_post(16, 17));
        if e.replace {
            b.island.word(0xD65F_03C0);
        } else {
            b.island.word(w);
            b.back(e.off);
        }
        b.island.site(SiteKind::Entry, e.index, Some(e.off), ret);
        b.island.patch(e.off, stub);
    }
    let slots_at = b.island.slots();
    b.island.place_at(b.slots, slots_at);
    b.island.place_at(b.slots_tp, slots_at + 8);
    let (island, patches, layout) = b.island.finish(NOP);
    let mut out = image[text.start as usize..text.end as usize].to_vec();
    for (pc, target) in patches {
        let w = branch(pc, target)
            .ok_or_else(|| format!("the stub for 0x{pc:x} is out of branch range"))?;
        let o = (pc - text.start) as usize;
        out[o..o + 4].copy_from_slice(&w.to_le_bytes());
    }
    Ok(Module {
        text: out,
        island,
        layout,
        report,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn words(b: &[u8]) -> Vec<u32> {
        b.chunks(4)
            .map(|c| u32::from_le_bytes(c.try_into().unwrap()))
            .collect()
    }

    fn module(text: &[u32]) -> Vec<u8> {
        text.iter().flat_map(|w| w.to_le_bytes()).collect()
    }

    fn sites(m: &Module) -> Vec<(u32, u32, u64, u64)> {
        m.layout
            .sites
            .iter()
            .map(|s| (s.kind as u32, s.arg, s.pc, s.ret))
            .collect()
    }

    const EXIT: [u32; 6] = [
        0xA9BF47F0, 0x10000091, 0x90000030, 0xF9400210, 0xD61F0200, 0xD43BD5A0,
    ];

    /// Builds a module of `text`, all of it covered, and checks it against the island, text and sites the spike's
    /// patcher (nxnative.py, assembled with GNU as 2.45) made for the same words (tools/fixture.py in the lane).
    fn check(
        text: &[u32],
        island: &[u32],
        patched: &[u32],
        want: &[(u32, u32, u64, u64)],
    ) -> Module {
        let img = module(text);
        let n = img.len() as u64;
        let m = build(
            &img,
            0..n,
            n,
            &Coverage::new(std::iter::once(0..n)),
            Host::Linux,
        )
        .unwrap();
        let isl = words(&m.island);
        assert_eq!(&isl[..6], &EXIT);
        assert_eq!(&isl[6..6 + island.len()], island);
        assert!(isl[6 + island.len()..0x1000].iter().all(|&w| w == NOP));
        assert!(m.island[0x4000..].iter().all(|&b| b == 0));
        assert_eq!(words(&m.text), patched);
        assert_eq!(sites(&m), want);
        assert_eq!(
            (
                m.layout.island_off,
                m.layout.code_size,
                m.layout.size,
                m.layout.slots_off,
                m.layout.exit_off
            ),
            (0x4000, 0x4000, 0x8000, 0x4000, 0)
        );
        m
    }

    #[test]
    fn a_svc_becomes_a_trap_stub_that_returns_after_the_svc() {
        let m = check(
            &[0xD503201F, 0xD4000541, 0xD65F03C0],
            &[
                0xA9BF47F0, 0x10000091, 0x90000030, 0xF9400210, 0xD61F0200, 0xA8C147F0, 0x17FFEFF6,
            ],
            &[0xD503201F, 0x14001005, 0xD65F03C0],
            &[(1, 0x2a, 0x4, 0x402c), (6, 0, 0x4000, 0x4014)],
        );
        assert_eq!(m.report.patched_of("svc"), 1);
    }

    #[test]
    fn zero_tp_offset_routes_each_thread_register_move_to_a_native_trap() {
        let text = [0xD53BD060, 0xD51BD050, 0xD53BD07F, 0xD51BD05F];
        let m = build(
            &module(&text),
            0..16,
            16,
            &Coverage::new(std::iter::once(0..16)),
            Host::Linux,
        )
        .unwrap();
        let code = words(&m.island);
        for (i, w) in text.iter().enumerate() {
            let start = (words(&m.text)[i] & 0x03ff_ffff) as usize + i - 0x1000;
            let cbz = code[start + 4];
            assert_eq!(cbz & 0xff00_001f, 0xb400_0000 | (code[start + 3] & 31));
            let slow = start + 4 + ((cbz >> 5) & 0x7ffff) as usize;
            assert_eq!(code[slow], code[slow - 2]); // restore scratch pair on both paths
            assert_eq!(code[slow + 1], EXIT[0]);
            assert!(sites(&m).contains(&(8, *w, i as u64 * 4, 0x4000 + (slow as u64 + 6) * 4)));
        }
    }

    #[test]
    fn tpidrro_reads_go_through_the_context_without_a_trap() {
        let m = check(
            &[0xD53BD060],
            &[
                0xA9BF47F0, 0xD53BD050, 0x90000031, 0xF9400631, 0xB40000D1, 0xF8716A10, 0xF9400210,
                0xF9419200, 0xA8C147F0, 0x17FFEFF2, 0xA8C147F0, 0xA9BF47F0, 0x10000091, 0x90000030,
                0xF9400210, 0xD61F0200, 0xA8C147F0, 0x17FFEFEA,
            ],
            &[0x14001006],
            &[(6, 0, 0x4000, 0x4014), (8, 0xd53bd060, 0, 0x4058)],
        );
        assert_eq!(m.report.patched_of("tpidr"), 1);
    }

    #[test]
    fn the_scratch_pair_avoids_the_instructions_own_register() {
        check(
            &[0xD51BD050],
            &[
                0xA9BF3FF1, 0xD53BD051, 0x9000002F, 0xF94005EF, 0xB40000CF, 0xF86F6A31, 0xF9400231,
                0xF9018E30, 0xA8C13FF1, 0x17FFEFF2, 0xA8C13FF1, 0xA9BF47F0, 0x10000091, 0x90000030,
                0xF9400210, 0xD61F0200, 0xA8C147F0, 0x17FFEFEA,
            ],
            &[0x14001006],
            &[(6, 0, 0x4000, 0x4014), (8, 0xd51bd050, 0, 0x4058)],
        );
    }

    #[test]
    fn a_tpidr_read_into_xzr_loads_nothing_and_a_write_of_xzr_stores_zero() {
        check(
            &[0xD53BD07F, 0xD51BD05F],
            &[
                0xA9BF47F0, 0xD53BD050, 0x90000031, 0xF9400631, 0xB40000B1, 0xF8716A10, 0xF9400210,
                0xA8C147F0, 0x17FFEFF3, 0xA8C147F0, 0xA9BF47F0, 0x10000091, 0x90000030, 0xF9400210,
                0xD61F0200, 0xA8C147F0, 0x17FFEFEB, 0xA9BF47F0, 0xD53BD050, 0x90000031, 0xF9400631,
                0xB40000D1, 0xF8716A10, 0xF9400210, 0xF9018E1F, 0xA8C147F0, 0x17FFEFE2, 0xA8C147F0,
                0xA9BF47F0, 0x10000091, 0x90000030, 0xF9400210, 0xD61F0200, 0xA8C147F0, 0x17FFEFDA,
            ],
            &[0x14001006, 0x14001016],
            &[
                (6, 0, 0x4000, 0x4014),
                (8, 0xd51bd05f, 4, 0x409c),
                (8, 0xd53bd07f, 0, 0x4054),
            ],
        );
    }

    #[test]
    fn counters_and_unknown_system_registers_trap_and_fpcr_runs_natively() {
        let trap = |back: u32| {
            [
                0xA9BF47F0, 0x10000091, 0x90000030, 0xF9400210, 0xD61F0200, 0xA8C147F0, back,
            ]
        };
        let island: Vec<u32> = [0x17FFEFF5, 0x17FFEFEF, 0x17FFEFE9, 0x17FFEFE4]
            .into_iter()
            .flat_map(trap)
            .collect();
        check(
            &[0xD53BE023, 0xD53BE005, 0xD53B0021, 0xD53B4400, 0xD5380000],
            &island,
            &[0x14001006, 0x1400100C, 0x14001012, 0xD53B4400, 0x14001017],
            &[
                (2, 3, 0, 0x402c),
                (3, 5, 4, 0x4048),
                (4, 1, 8, 0x4064),
                (5, 0xd5380000, 0x10, 0x4080),
                (6, 0, 0x4000, 0x4014),
            ],
        );
    }

    #[test]
    fn sites_outside_the_coverage_are_reported_and_left_alone() {
        let img = module(&[0xD4000001, 0xD4000001]);
        let m = build(
            &img,
            0..8,
            8,
            &Coverage::new(std::iter::once(0..4)),
            Host::Linux,
        )
        .unwrap();
        assert_eq!(words(&m.text)[1], 0xD4000001);
        assert_eq!(m.report.uncovered, vec![(4, "svc".to_string())]);
        assert_eq!(m.report.covered, 1);
    }

    #[test]
    fn branches_reach_128_mib_and_no_further() {
        assert_eq!(branch(0x100, 0x4000), Some(0x14000FC0));
        assert_eq!(branch(0, (1 << 27) - 4), Some(0x15FFFFFF));
        assert_eq!(branch(1 << 27, 0), Some(0x16000000));
        assert_eq!(branch(0, 1 << 27), None);
    }

    /// The guest program of the runtime's native-execution KAT (`runtime/guests/switch/tests/test_native.c`),
    /// assembled with GNU as 2.45 from the source in that test: x18 across a system call, TPIDRRO and TPIDR,
    /// CNTFRQ, CNTPCT around a spin ("INFO still" when no tick passed, else "INFO moved"), CTR, a native FPCR write, then "PASS native" or "FAIL native" and ExitProcess.
    /// Its rodata page holds the three strings, its data page the measured tick count.
    const KAT_TEXT: [u32; 57] = [
        0x14000002, 0x00000000, 0xD28B4B52, 0xF2A24692, 0x10007F80, 0xD2800161, 0xD40004E1,
        0xD28B4B49, 0xF2A24689, 0xEB09025F, 0x54000541, 0xD53BD062, 0xB4000502, 0xD297DDE3,
        0xD51BD043, 0xD53BD044, 0xEB03009F, 0x54000461, 0xD53BE005, 0xD29F0006, 0xF2A02486,
        0xEB0600BF, 0x540003C1, 0xD53BE027, 0xD2A0020C, 0xF100058C, 0x54FFFFE1, 0xD53BE028,
        0xCB07010D, 0x1000FC60, 0xF900000D, 0x10007DA0, 0xB400004D, 0x10007DE0, 0xD2800141,
        0xD40004E1, 0xD53B002A, 0xD298008B, 0xF2B0888B, 0xEB0B015F, 0x54000181, 0xD53B440E,
        0xB26801CF, 0xD51B440F, 0xD53B4410, 0xEB0F021F, 0x540000C1, 0xD51B440E, 0x10007A80,
        0xD2800161, 0xD40004E1, 0x14000004, 0x10007A80, 0xD2800161, 0xD40004E1, 0xD40000E1,
        0x17FFFFFF,
    ];

    /// The guest program of the runtime's native preemption KAT: the main thread (priority 44) starts a worker of
    /// priority 40 on its own core, which sleeps 10 ms; the main thread spins on a flag with no system call, so
    /// only a preemption lets the woken worker set it; then it checks its x18 survived; "PASS spin" or "FAIL spin", then ExitProcess. Rodata holds the strings, data the flag, the bss
    /// (0x4000 bytes) the worker's stack.
    const SPIN_TEXT: [u32; 37] = [
        0x14000002, 0x00000000, 0xD28EEEF2, 0x10000321, 0xD2800002, 0x10037F63, 0x52800504,
        0x52800005, 0xD4000101, 0x350001C0, 0x2A0103E0, 0xD4000121, 0x35000160, 0x1000FE69,
        0xF940012A, 0xB4FFFFEA, 0xD28EEEEB, 0xEB0B025F, 0x540000A1, 0x10007DA0, 0xD2800121,
        0xD40004E1, 0x14000004, 0x10007DA0, 0xD2800121, 0xD40004E1, 0xD40000E1, 0x17FFFFFF,
        0xD292D000, 0xF2A01300, 0xD4000161, 0xD2822232, 0x1000FC09, 0xD280002A, 0xF900012A,
        0xD4000141, 0x17FFFFF8,
    ];

    /// The stray-syscall KAT: `mov x8, #172; svc #0` (getpid) at 0x8 and 0xc, the `svc #0` left outside the
    /// coverage as discovery could miss it; then "PASS stray!" and ExitProcess. A run must stop at that svc.
    const STRAY_TEXT: [u32; 9] = [
        0x14000002, 0x00000000, 0xD2801588, 0xD4000001, 0x10007F80, 0xD2800161, 0xD40004E1,
        0xD40000E1, 0x17FFFFFF,
    ];

    /// The write-fault x18 KAT: x18 = 0xf00dcafedeadbeef, a store to the data page (0x2000, host 0x1008002000), which the test arms as a
    /// write-stamped page so the store faults first; it first waits for a flag at 0x3000 (bss) that the test sets once the page is armed, and after the store for a flag at 0x3008 that the test sets once it has seen the page's stamp, reads the stored word back, then x18 is compared with EXPECT (0xf00d... in WF_TEXT; 0xf00e... in
    /// WF_BAD_TEXT, the negative control, which must report FAIL); "PASS wfault" or "FAIL wfault", then ExitProcess.
    const WF_TEXT: [u32; 34] = [
        0x14000002, 0x00000000, 0xD297DDF2, 0xF2BBD5B2, 0xF2D95FD2, 0xF2FE01B2, 0xD2A10000,
        0xF2C00200, 0x91400800, 0xD2824681, 0x91400404, 0xF9400083, 0xB4FFFFE3, 0xF9000001,
        0xF9400483, 0xB4FFFFE3, 0xF9400002, 0xEB02003F, 0x54000161, 0xD297DDE9, 0xF2BBD5A9,
        0xF2D95FC9, 0xF2FE01A9, 0xEB09025F, 0x540000A1, 0x10007CE0, 0xD2800161, 0xD40004E1,
        0x14000004, 0x10007CE0, 0xD2800161, 0xD40004E1, 0xD40000E1, 0x17FFFFFF,
    ];
    const WF_BAD_TEXT: [u32; 34] = [
        0x14000002, 0x00000000, 0xD297DDF2, 0xF2BBD5B2, 0xF2D95FD2, 0xF2FE01B2, 0xD2A10000,
        0xF2C00200, 0x91400800, 0xD2824681, 0x91400404, 0xF9400083, 0xB4FFFFE3, 0xF9000001,
        0xF9400483, 0xB4FFFFE3, 0xF9400002, 0xEB02003F, 0x54000161, 0xD297DDE9, 0xF2BBD5A9,
        0xF2D95FC9, 0xF2FE01C9, 0xEB09025F, 0x540000A1, 0x10007CE0, 0xD2800161, 0xD40004E1,
        0x14000004, 0x10007CE0, 0xD2800161, 0xD40004E1, 0xD40000E1, 0x17FFFFFF,
    ];

    const KAT_HEADER: &str = "../../runtime/guests/switch/tests/native_kat.h";

    fn kat_module(
        out: &mut String,
        name: &str,
        text: &[u32],
        strings: &[(usize, &str)],
        bss: u64,
        coverage: &Coverage,
    ) {
        let mut image = vec![0u8; 0x3000];
        for (i, w) in text.iter().enumerate() {
            image[4 * i..4 * i + 4].copy_from_slice(&w.to_le_bytes());
        }
        for i in text.len()..0x400 {
            image[4 * i..4 * i + 4].copy_from_slice(&NOP.to_le_bytes());
        }
        for &(off, s) in strings {
            image[off..off + s.len()].copy_from_slice(s.as_bytes());
        }
        let m = build(&image, 0..0x1000, 0x3000 + bss, coverage, Host::Linux).unwrap();
        out.push_str(&format!(
            "static const uint8_t {name}_image[] __attribute__((aligned(16))) = {{\n"
        ));
        for (i, c) in image.chunks(32).enumerate() {
            let row: Vec<String> = c.iter().map(u8::to_string).collect();
            out.push_str(&row.join(", "));
            out.push_str(if (i + 1) * 32 < image.len() {
                ",\n"
            } else {
                "\n"
            });
        }
        out.push_str("};\n");
        let c = relift_native::emit_c(
            std::slice::from_ref(&m),
            &format!("{name}_native"),
            relift_native::CTypes {
                site: "rl_arm64_native_site",
                module: "rl_switch_native_module",
            },
        );
        out.push_str(
            &c.replace("native_text0", &format!("{name}_text"))
                .replace("native_island0", &format!("{name}_island"))
                .replace("native_sites0", &format!("{name}_sites")),
        );
    }

    fn kat_header() -> String {
        let mut out = String::from(
            "/* Generated by relift-cpu-arm64's native tests (RELIFT_UPDATE_NATIVE_KAT=1 cargo test -p relift-cpu-arm64 native_kat); do not edit. */\n",
        );
        kat_module(
            &mut out,
            "kat",
            &KAT_TEXT,
            &[
                (0x1000, "INFO native"),
                (0x1010, "PASS native"),
                (0x1020, "FAIL native"),
                (0x1030, "INFO still"),
                (0x1040, "INFO moved"),
            ],
            0,
            &Coverage::new(std::iter::once(0..0x1000)),
        );
        kat_module(
            &mut out,
            "spin",
            &SPIN_TEXT,
            &[(0x1000, "PASS spin"), (0x1010, "FAIL spin")],
            0x4000,
            &Coverage::new(std::iter::once(0..0x1000)),
        );
        kat_module(
            &mut out,
            "stray",
            &STRAY_TEXT,
            &[(0x1000, "PASS stray!")],
            0,
            &Coverage::new([0..0xc, 0x10..0x1000]),
        );
        for (name, text) in [("wf", &WF_TEXT), ("wfbad", &WF_BAD_TEXT)] {
            kat_module(
                &mut out,
                name,
                text,
                &[(0x1000, "PASS wfault"), (0x1010, "FAIL wfault")],
                0x1000,
                &Coverage::new(std::iter::once(0..0x1000)),
            );
        }
        out
    }

    #[test]
    fn the_runtime_native_kat_table_is_current() {
        let want = kat_header();
        let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join(KAT_HEADER);
        if std::env::var_os("RELIFT_UPDATE_NATIVE_KAT").is_some() {
            relift_cache::write_if_changed(&path, want.as_bytes()).unwrap();
        }
        let have = std::fs::read_to_string(&path).unwrap_or_default();
        assert!(
            have == want,
            "{} is stale: run RELIFT_UPDATE_NATIVE_KAT=1 cargo test -p relift-cpu-arm64 native_kat",
            path.display()
        );
    }

    #[test]
    fn a_replaced_export_gets_an_entry_stub_that_traps_and_returns_to_the_caller() {
        let img = module(&[0xD503237F, 0xD503201F, 0xD65F03C0]);
        let n = img.len() as u64;
        let m = build_hooked(
            &img,
            0..n,
            n,
            &Coverage::new(std::iter::once(0..n)),
            Host::Linux,
            &[Entry {
                off: 0,
                index: 7,
                replace: true,
            }],
        )
        .unwrap();
        let isl = words(&m.island);
        // exit stub (6 words), then: save x16/x17, trap, restore, ret to x30 (the replacement's result is in x0)
        assert_eq!(
            &isl[6..12],
            &[
                0xA9BF47F0, 0x10000091, 0x90000030, 0xF9400210, 0xD61F0200, 0xA8C147F0
            ]
        );
        assert_eq!(isl[12], 0xD65F03C0);
        assert_eq!(
            words(&m.text),
            vec![branch(0, 0x4018).unwrap(), 0xD503201F, 0xD65F03C0]
        );
        assert_eq!(sites(&m)[1], (SiteKind::Entry as u32, 7, 0, 0x402c));
        assert_eq!(m.report.patched_of("entry"), 1);
    }

    #[test]
    fn an_entry_hook_runs_the_displaced_first_word_then_continues_at_the_second() {
        let img = module(&[0xD503237F, 0xD503201F, 0xD65F03C0]);
        let n = img.len() as u64;
        let m = build_hooked(
            &img,
            0..n,
            n,
            &Coverage::new(std::iter::once(0..n)),
            Host::Linux,
            &[Entry {
                off: 0,
                index: 3,
                replace: false,
            }],
        )
        .unwrap();
        let isl = words(&m.island);
        assert_eq!(isl[11], 0xA8C147F0);
        assert_eq!(isl[12], 0xD503237F, "the displaced pacibsp");
        assert_eq!(isl[13], branch(0x4034, 4).unwrap());
        assert_eq!(sites(&m)[1], (SiteKind::Entry as u32, 3, 0, 0x402c));
    }

    #[test]
    fn an_entry_hook_refuses_a_pc_relative_first_word() {
        let img = module(&[0x10000000, 0xD65F03C0]); // adr x0, .
        let n = img.len() as u64;
        let e = build_hooked(
            &img,
            0..n,
            n,
            &Coverage::new(std::iter::once(0..n)),
            Host::Linux,
            &[Entry {
                off: 0,
                index: 1,
                replace: false,
            }],
        );
        assert!(e.unwrap_err().contains("pc-relative"));
    }
}
