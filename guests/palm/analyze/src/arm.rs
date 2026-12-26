//! ARM native code (`ARMC`, `armc`): each resource is one image, entered
//! in ARM state at offset 0 (the `PceNativeCall` entry, a PNOlet), and
//! walked by `relift-cpu-arm32-analyze`.

pub use relift_cpu_arm32_analyze::Profile;
use relift_cpu_arm32_analyze::{
    BiosCall, Config, Dma, Kind, Loc, Options, Platform, Report as ArmReport, discover,
};

use crate::report::{Bank, Origin, Report, Unresolved};

/// The address an ARM resource is walked at.
pub const ARM_BASE: u32 = 0x1000_0000;

/// One ARM resource at [`ARM_BASE`].
pub struct Pnolet<'a> {
    /// The CPU profile.
    pub profile: Profile,
    /// The resource bytes.
    pub bytes: &'a [u8],
}

impl Platform for Pnolet<'_> {
    fn profile(&self) -> Profile {
        self.profile
    }

    fn kind(&self, addr: u32) -> Kind {
        if self.image(addr, 1).is_some() {
            Kind::Image
        } else {
            Kind::Other
        }
    }

    fn image(&self, addr: u32, n: u32) -> Option<&[u8]> {
        let off = addr.checked_sub(ARM_BASE)? as usize;
        self.bytes.get(off..off.checked_add(n as usize)?)
    }

    fn code_addr(&self, addr: u32) -> bool {
        self.image(addr & !1, 2).is_some()
    }

    fn irq_vector(&self, _addr: u32) -> bool {
        false
    }

    fn bios_call(&self, _number: u8) -> BiosCall {
        BiosCall::Returns
    }

    fn dma(&self, _d: &Dma) -> Option<(u32, u32, u32)> {
        None
    }
}

/// The discovery rules of an ARM resource: switches, and ARM-state code
/// pointers on ARMv5TE (`BLX` with a register).
#[must_use]
pub fn options(profile: Profile) -> Options {
    Options {
        arm_pointers: profile != Profile::V4t,
        switches: true,
        ..Options::default()
    }
}

/// Walks ARM resource `bank` and adds what it finds to `report`.
pub fn walk(bank: Bank, bytes: &[u8], profile: Profile, report: &mut Report) -> ArmReport {
    report.banks.insert(bank, bytes.len() as u32);
    let p = Pnolet { profile, bytes };
    let r = discover(
        &p,
        &Config {
            options: options(profile),
            roots: vec![Loc::rom(ARM_BASE, false)],
            ..Config::default()
        },
    );
    for (loc, f) in &r.functions {
        let Some(off) = loc.addr.checked_sub(ARM_BASE) else {
            continue;
        };
        let origin = if off == 0 && !loc.thumb {
            Origin::ArmEntry
        } else {
            Origin::Arm
        };
        let size: u32 = f.instructions.keys().map(|l| l.size()).sum();
        let e = report.functions.entry((bank, off)).or_default();
        e.origins.insert(origin);
        e.size = size;
        e.thumb = loc.thumb;
        for l in f.instructions.keys() {
            if let Some(o) = l.addr.checked_sub(ARM_BASE) {
                report.instructions.insert((bank, o), l.size() as u8);
            }
        }
    }
    for u in &r.unresolved {
        report.unresolved.insert(Unresolved {
            bank,
            offset: u.at.addr.wrapping_sub(ARM_BASE),
            shape: format!(
                "{} {:?}: {} (calls back to 68k go through call68KFuncP, an argument)",
                if u.at.thumb { "Thumb" } else { "ARM" },
                u.kind,
                u.detail
            ),
        });
    }
    r
}
