//! A locked instruction is one atomic read-modify-write: its memory access
//! is a sequentially consistent compare-and-swap, no plain store is left,
//! and when another thread writes the word between the instruction's read
//! and its swap, the swap fails, no register changes and the instruction
//! runs again (the block exits to its own address).

use relift_cpu_x86::lift::lift_bytes;
use relift_cpu_x86::regs;
use relift_ir::interp::{Error, Fault, GuestMemory, Intrinsics, State, run};
use relift_ir::{Next, Op, Order};

const CODE: u32 = 0x2000_0000;
const WORD: u32 = 0x1000_0008;

struct NoCalls;

impl Intrinsics for NoCalls {
    fn call(&mut self, name: &'static str, _args: &[u128]) -> Result<u128, Error> {
        Err(Error::UnknownIntrinsic(name))
    }
}

/// One 32-bit word at [`WORD`] whose first read gives `stale` while the
/// word holds `value`: another thread wrote it after the guess was read.
struct Raced {
    value: u32,
    stale: Option<u32>,
}

impl GuestMemory for Raced {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        assert_eq!(addr, u64::from(WORD));
        let v = self.stale.take().unwrap_or(self.value);
        buf.copy_from_slice(&v.to_le_bytes()[..buf.len()]);
        Ok(())
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        assert_eq!(addr, u64::from(WORD));
        let mut b = self.value.to_le_bytes();
        b[..data.len()].copy_from_slice(data);
        self.value = u32::from_le_bytes(b);
        Ok(())
    }
}

/// The instruction `code` with its 32-bit memory operand at [`WORD`].
fn at_word(code: &[u8]) -> Vec<u8> {
    let mut c = code.to_vec();
    c.extend_from_slice(&WORD.to_le_bytes());
    c
}

/// Runs `code` once with EAX = `eax`, EDX = `edx` on `mem`; gives EAX,
/// EDX and the next address.
fn step(code: &[u8], eax: u32, edx: u32, mem: &mut Raced) -> (u32, u32, u64) {
    let l = lift_bytes(code, CODE).expect("lifts");
    let mut st = State::new(regs::regs().len());
    st.regs[regs::gpr(0).index()] = u128::from(eax);
    st.regs[regs::gpr(2).index()] = u128::from(edx);
    let out = run(&l.block, &mut st, mem, &mut NoCalls).expect("runs");
    (
        st.regs[regs::gpr(0).index()] as u32,
        st.regs[regs::gpr(2).index()] as u32,
        out.next,
    )
}

/// LOCK XADD, LOCK CMPXCHG, LOCK ADD, LOCK INC, LOCK BTS and XCHG with
/// memory (locked without the prefix).
const LOCKED: &[&[u8]] = &[
    &[0xF0, 0x0F, 0xC1, 0x05],
    &[0xF0, 0x0F, 0xB1, 0x15],
    &[0xF0, 0x01, 0x05],
    &[0xF0, 0xFF, 0x05],
    &[0xF0, 0x0F, 0xAB, 0x15],
    &[0x87, 0x05],
    &[0xF0, 0x86, 0x05],
];

#[test]
fn a_locked_instruction_is_one_compare_and_swap() {
    for code in LOCKED {
        let code = at_word(code);
        let b = lift_bytes(&code, CODE).expect("lifts").block;
        let swaps = b
            .insts
            .iter()
            .filter(|i| {
                matches!(
                    i.op,
                    Op::CompareSwap {
                        order: Order::SeqCst,
                        ..
                    }
                )
            })
            .count();
        let stores = b
            .insts
            .iter()
            .filter(|i| matches!(i.op, Op::Store { .. }))
            .count();
        assert_eq!((swaps, stores), (1, 0), "{code:02x?}");
        let retry =
            matches!(b.exit.next, Next::Select { not_taken, .. } if not_taken == u64::from(CODE));
        assert!(retry, "{code:02x?}: {:?}", b.exit.next);
    }
    let plain = lift_bytes(&at_word(&[0x01, 0x05]), CODE)
        .expect("lifts")
        .block;
    assert!(
        !plain
            .insts
            .iter()
            .any(|i| matches!(i.op, Op::CompareSwap { .. })),
        "ADD without LOCK stays a plain read and write"
    );
}

#[test]
fn a_raced_locked_instruction_changes_nothing_and_runs_again() {
    let xadd = at_word(&[0xF0, 0x0F, 0xC1, 0x05]);
    let after = u64::from(CODE) + xadd.len() as u64;
    let mut mem = Raced {
        value: 10,
        stale: Some(7),
    };
    assert_eq!(step(&xadd, 1, 0, &mut mem), (1, 0, u64::from(CODE)));
    assert_eq!(mem.value, 10, "the failed swap wrote nothing");
    assert_eq!(step(&xadd, 1, 0, &mut mem), (10, 0, after));
    assert_eq!(mem.value, 11);

    let cmpxchg = at_word(&[0xF0, 0x0F, 0xB1, 0x15]);
    let mut mem = Raced {
        value: 5,
        stale: Some(4),
    };
    assert_eq!(step(&cmpxchg, 4, 9, &mut mem).2, u64::from(CODE));
    assert_eq!(mem.value, 5);
    assert_eq!(step(&cmpxchg, 4, 9, &mut mem), (5, 9, after));
    assert_eq!(mem.value, 5, "a compare that fails leaves the word");
    assert_eq!(step(&cmpxchg, 5, 9, &mut mem).2, after);
    assert_eq!(mem.value, 9);
}

#[test]
fn locked_inc_and_dec_in_long_mode_swap_at_the_instruction_width() {
    use relift_cpu_x86::lift::lift_bytes64;
    let cases: [(&[u8], u32); 6] = [
        (&[0xF0, 0xFF, 0x00], 32),
        (&[0xF0, 0x48, 0xFF, 0x00], 64),
        (&[0xF0, 0x66, 0xFF, 0x00], 16),
        (&[0xF0, 0xFE, 0x00], 8),
        (&[0xF0, 0xFF, 0x05, 0x51, 0x22, 0, 0], 32),
        (&[0xF0, 0x41, 0xFF, 0x46, 0x08], 32),
    ];
    for (code, bits) in cases {
        let b = lift_bytes64(code, 0x1000)
            .unwrap_or_else(|e| panic!("{code:02x?}: {e:?}"))
            .block;
        let swaps: Vec<u32> = b
            .insts
            .iter()
            .filter(|i| matches!(i.op, Op::CompareSwap { .. }))
            .map(|i| i.width.expect("a swap has a width").bits())
            .collect();
        assert_eq!(swaps, [bits], "{code:02x?}");
        assert!(
            !b.insts.iter().any(|i| matches!(i.op, Op::Store { .. })),
            "{code:02x?}: no plain store is left"
        );
    }
}
