//! Every lifter with a conditional return: discovery reaches the instruction
//! after it, so the fall-through is lifted. PowerPC, SM83 and Z80 go through
//! core/analyze's successors; ARM32 conditions every instruction with a
//! `COND_FAIL` guard and has its own discovery, which the test runs on a
//! tiny image.

use std::collections::BTreeSet;
use std::sync::Arc;

use relift_analyze::{Insn, successors};
use relift_guest::{Module, Section, SectionKind};
use relift_ir::{Block, IoMap};

fn module(base: u64, size: u64) -> Module {
    Module {
        name: "t".into(),
        base,
        image: vec![0; usize::try_from(size).expect("size")],
        sections: vec![Section {
            addr: base,
            size,
            kind: SectionKind::Code,
        }],
        roots: Vec::new(),
        pads: Vec::new(),
        entry_regs: Default::default(),
    }
}

fn falls_through(what: &str, block: Block, at: u64, next: u64) {
    let m = module(at, 0x100);
    let insn = Insn::Lifted(Arc::new(block));
    let succ = successors(&m, &BTreeSet::from([at]), at, &insn);
    assert!(
        succ.contains(&next),
        "{what}: successors {succ:x?}, not {next:#x}"
    );
}

#[test]
fn powerpc_beqlr() {
    let opts = relift_cpu_ppc::Options::new(relift_cpu_ppc::Profile::Gekko);
    let b = relift_cpu_ppc::lift_word(0x4D82_0020, 0x1000, &opts)
        .expect("lifts")
        .block;
    falls_through("beqlr", b, 0x1000, 0x1004);
}

struct Arm32Image(Vec<u8>);

const ARM_BASE: u32 = 0x0200_0000;

impl relift_cpu_arm32_analyze::Platform for Arm32Image {
    fn profile(&self) -> relift_cpu_arm32_analyze::Profile {
        relift_cpu_arm32_analyze::Profile::V4t
    }
    fn kind(&self, addr: u32) -> relift_cpu_arm32_analyze::Kind {
        if self.image(addr, 1).is_some() {
            relift_cpu_arm32_analyze::Kind::Image
        } else {
            relift_cpu_arm32_analyze::Kind::Other
        }
    }
    fn image(&self, addr: u32, n: u32) -> Option<&[u8]> {
        let o = addr.checked_sub(ARM_BASE)? as usize;
        self.0.get(o..o + n as usize)
    }
    fn code_addr(&self, addr: u32) -> bool {
        self.image(addr, 1).is_some()
    }
    fn irq_entry(&self) -> Option<(u32, u32)> {
        None
    }
    fn irq_vector(&self, _: u32) -> bool {
        false
    }
    fn bios_call(&self, _: u8) -> relift_cpu_arm32_analyze::BiosCall {
        relift_cpu_arm32_analyze::BiosCall::Returns
    }
    fn dma(&self, _: &relift_cpu_arm32_analyze::Dma) -> Option<(u32, u32, u32)> {
        None
    }
    fn segments(&self) -> Vec<(u32, &[u8])> {
        vec![(ARM_BASE, self.0.as_slice())]
    }
    fn image_writable(&self) -> bool {
        false
    }
    fn external(&self, _: u32) -> bool {
        false
    }
}

fn arm32_finds_next(ret: u32) -> bool {
    let words = [0xE350_0002, ret, 0xE3A0_0001, 0xE12F_FF1E];
    let image = Arm32Image(words.iter().flat_map(|w| w.to_le_bytes()).collect());
    let config = relift_cpu_arm32_analyze::Config {
        roots: vec![relift_cpu_arm32_analyze::Loc::rom(ARM_BASE, false)],
        ..relift_cpu_arm32_analyze::Config::default()
    };
    let r = relift_cpu_arm32_analyze::discover(&image, &config);
    let next = relift_cpu_arm32_analyze::Loc::rom(ARM_BASE + 8, false);
    r.instructions().contains_key(&next)
}

fn arm32_falls_through(what: &str, ret: u32) {
    assert!(
        arm32_finds_next(ret),
        "{what}: the instruction after it is not found"
    );
}

#[test]
fn arm32_bxeq_lr_and_ldmeq_pc() {
    arm32_falls_through("bxeq lr", 0x012F_FF1E);
    arm32_falls_through("ldmeqfd sp!, {r4, pc}", 0x08BD_8010);
    assert!(
        !arm32_finds_next(0xE12F_FF1E),
        "bx lr: the code after an unconditional return is found"
    );
}

#[test]
fn sm83_ret_z() {
    let opts = relift_cpu_sm83::lift::Options::new(IoMap::default());
    let b = relift_cpu_sm83::lift::lift_bytes(&[0xC8], 0x1000, &opts).expect("lifts");
    falls_through("ret z", b, 0x1000, 0x1001);
}

#[test]
fn z80_ret_z() {
    let opts = relift_cpu_z80::Options::new(IoMap::memory());
    let b = relift_cpu_z80::lift_bytes(&[0xC8], 0x1000, &opts)
        .expect("lifts")
        .block;
    falls_through("ret z", b, 0x1000, 0x1001);
}
