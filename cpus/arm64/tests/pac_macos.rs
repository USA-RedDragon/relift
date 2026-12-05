//! Pointer authentication on the macOS layout ([`Va::BITS47_TBID`]), lifted
//! from the `_va47d` templates and run in the `relift-ir` interpreter with
//! the check keys: the code goes where an M2 puts it (data keys bits 54:47,
//! instruction keys bits 63:56 and 54:47), a signed pointer authenticates
//! back to itself, and the signed values are the golden values the macOS
//! loader's own signing (`runtime/guests/macos/start.c`, `pac_sign`) is
//! tested against in `runtime/guests/macos/tests/test_macos.c`.

use relift_cpu_arm64::cpu::{Cpu, Va};
use relift_cpu_arm64::decode::Features;
use relift_cpu_arm64::lift::lift;
use relift_cpu_arm64::regs::{self, CHECK_PAC_KEYS, PacKey};
use relift_ir::interp::{self, FlatMemory, NoIntrinsics, State};

const PC: u64 = 0x4000;

const M2: Cpu = Cpu::new(Features::APPLE_M2, Va::BITS47_TBID);

/// PACIA x1, x2 and PACDA x1, x2; AUTIA and AUTDA the same.
const PACIA: u32 = 0xdac1_0000 | (2 << 5) | 1;
const PACDA: u32 = 0xdac1_0800 | (2 << 5) | 1;
const AUTIA: u32 = 0xdac1_1000 | (2 << 5) | 1;
const AUTDA: u32 = 0xdac1_1800 | (2 << 5) | 1;

/// (pointer, modifier, PACIA result, PACDA result), from the templates.
pub const GOLDEN: [(u64, u64, u64, u64); 3] = [
    (
        0x0000_0001_8012_3450,
        0x0000_0000_0000_1234,
        0x8124_0001_8012_3450,
        0x001a_0001_8012_3450,
    ),
    (
        0x0000_0001_6fff_d8f0,
        0x9e37_79b9_7f4a_7c15,
        0xa448_8001_6fff_d8f0,
        0x0022_8001_6fff_d8f0,
    ),
    (
        0x0000_0003_000a_4030,
        0x0000_0001_ec2f_99a0,
        0x5a46_8003_000a_4030,
        0x003e_0003_000a_4030,
    ),
];

fn run(word: u32, ptr: u64, modifier: u64) -> u64 {
    let mut s = State::new(regs::regs().len());
    for (k, key) in PacKey::ALL.into_iter().enumerate() {
        s.regs[key.reg(true).index()] = u128::from(CHECK_PAC_KEYS[2 * k]);
        s.regs[key.reg(false).index()] = u128::from(CHECK_PAC_KEYS[2 * k + 1]);
    }
    s.regs[regs::x(1).index()] = u128::from(ptr);
    s.regs[regs::x(2).index()] = u128::from(modifier);
    let b = lift(word, PC, &M2).expect("lifts on the macOS layout");
    let mut m = FlatMemory {
        base: PC,
        bytes: vec![0; 16],
    };
    interp::run(&b, &mut s, &mut m, &mut NoIntrinsics).expect("runs");
    s.regs[regs::x(1).index()] as u64
}

#[test]
fn codes_go_where_an_m2_puts_them_and_authenticate_back() {
    let low = (1u64 << 47) - 1;
    for (p, m, ..) in GOLDEN {
        let i = run(PACIA, p, m);
        let d = run(PACDA, p, m);
        assert_eq!(i & low, p, "PACIA keeps the address bits");
        assert_eq!(d & low, p, "PACDA keeps the address bits");
        assert_eq!(i >> 55 & 1, 0, "PACIA: bit 55 is the sign");
        assert_eq!(d >> 55 & 1, 0, "PACDA: bit 55 is the sign");
        assert_eq!(
            d >> 56,
            0,
            "PACDA leaves the top byte (data top-byte ignore)"
        );
        assert_ne!(d & !low, 0, "PACDA puts a code in 54:47");
        assert_eq!(run(AUTIA, i, m), p);
        assert_eq!(run(AUTDA, d, m), p);
        assert_ne!(run(AUTDA, d, m ^ 1), p, "a wrong modifier fails");
    }
}

#[test]
fn signed_values_match_the_golden_table() {
    for (p, m, gi, gd) in GOLDEN {
        assert_eq!(run(PACIA, p, m), gi, "PACIA {p:#x}");
        assert_eq!(run(PACDA, p, m), gd, "PACDA {p:#x}");
    }
}
