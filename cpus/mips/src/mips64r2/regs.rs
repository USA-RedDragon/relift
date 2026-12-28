use std::sync::LazyLock;

use relift_ir::{Reg, RegDecl, RegFile, Width};

pub const FCR31: Reg = Reg(65);
pub const USER_LOCAL: Reg = Reg(32);

const NAMES: [&str; 66] = [
    "r0",
    "r1",
    "r2",
    "r3",
    "r4",
    "r5",
    "r6",
    "r7",
    "r8",
    "r9",
    "r10",
    "r11",
    "r12",
    "r13",
    "r14",
    "r15",
    "r16",
    "r17",
    "r18",
    "r19",
    "r20",
    "r21",
    "r22",
    "r23",
    "r24",
    "r25",
    "r26",
    "r27",
    "r28",
    "r29",
    "r30",
    "r31",
    "CP0UserLocal",
    "f0",
    "f1",
    "f2",
    "f3",
    "f4",
    "f5",
    "f6",
    "f7",
    "f8",
    "f9",
    "f10",
    "f11",
    "f12",
    "f13",
    "f14",
    "f15",
    "f16",
    "f17",
    "f18",
    "f19",
    "f20",
    "f21",
    "f22",
    "f23",
    "f24",
    "f25",
    "f26",
    "f27",
    "f28",
    "f29",
    "f30",
    "f31",
    "FCR31",
];

static DECLS: LazyLock<[RegDecl; 66]> = LazyLock::new(|| {
    NAMES.map(|name| RegDecl {
        name,
        width: if name == "FCR31" {
            Width::W32
        } else {
            Width::W64
        },
    })
});
static FILE: LazyLock<RegFile> = LazyLock::new(|| RegFile::new("mips64r2", &*DECLS));

pub fn file() -> &'static RegFile {
    &FILE
}

pub fn gpr(n: u8) -> Reg {
    Reg(u16::from(n))
}
pub const FPR_BASE: usize = 33;

pub fn fpr(n: u8) -> Reg {
    Reg(FPR_BASE as u16 + u16::from(n))
}
