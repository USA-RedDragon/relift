use std::sync::LazyLock;

use relift_ir::{Reg, RegDecl, RegFile, Width};

pub const HI: Reg = Reg(32);
pub const LO: Reg = Reg(33);
pub const USER_LOCAL: Reg = Reg(34);

static DECLS: LazyLock<[RegDecl; 35]> = LazyLock::new(|| {
    NAMES.map(|name| RegDecl {
        name,
        width: Width::W32,
    })
});

static NAMES: [&str; 35] = [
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
    "HI",
    "LO",
    "CP0UserLocal",
];

static FILE: LazyLock<RegFile> = LazyLock::new(|| RegFile::new("mips32r2", &*DECLS));

pub fn file() -> &'static RegFile {
    &FILE
}

pub fn gpr(n: u8) -> Reg {
    Reg(u16::from(n))
}
