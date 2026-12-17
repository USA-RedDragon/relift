//! The build-time boot trace (`relift_gc::trace`) of the libogc hello
//! (`formats/tests/prog/hello.dol`, libogc 3.x from devkitPro): its
//! start-up copies libogc's exception entry (`PPCExcptEntryGeneral`, its
//! length in the word before it) to each vector from 0x100 and the FPU
//! entry (`PPCExcptEntryFpu`) to 0x800, ORs each general vector's number
//! (its address over 0x100) into the copy's `li r11, 0` at +0x2C, and then
//! enables interrupts in `KIrqInit`.
//! The build lifts those bytes at their destination.

use relift_analyze::Insn;

const HELLO: &[u8] = include_bytes!("../../formats/tests/prog/hello.dol");
const UART: &[u8] = include_bytes!("../../formats/tests/prog/uart.dol");

/// Addresses in hello.dol (`powerpc-eabi-nm hello.elf`).
const ENTRY_GENERAL: u32 = 0x8000_6D70;
const ENTRY_FPU: u32 = 0x8000_6DD0;
const ENTRY_FPU_LEN_AT: u32 = ENTRY_FPU - 4;
const KIRQINIT_MTMSR: u32 = 0x8000_72B0;

#[test]
fn boot_trace_enters_the_installed_system_call_vector_then_returns() {
    let code: [u32; 7] = [
        0x3c60_4c00, // lis r3,0x4c00
        0x6063_0064, // ori r3,r3,0x64 (rfi)
        0x9060_0c00, // stw r3,0xc00(0)
        0x4400_0002, // sc; save the following instruction in SRR0
        0x7c80_00a6, // mfmsr r4
        0x9080_0100, // stw r4,0x100(0)
        0x4800_0000, // b .
    ];
    let mut dol = vec![0u8; 0x100];
    for (off, value) in [
        (0, 0x100),
        (0x48, 0x8000_3100),
        (0x90, 28),
        (0xe0, 0x8000_3100u32),
    ] {
        dol[off..off + 4].copy_from_slice(&value.to_be_bytes());
    }
    dol.extend(code.into_iter().flat_map(u32::to_be_bytes));
    let trace = relift_gc::trace::trace(&dol).unwrap();
    assert_eq!(trace.steps, 8);
    assert_eq!(trace.stop, 0x8000_3118);
    assert_eq!(trace.code[&0x100], 0x2032u32.to_be_bytes());
    assert_eq!(trace.code[&0xc00], 0x4c00_0064u32.to_be_bytes());
}

/// A Wii SDK switches floating point off (lazy FP context switching) and
/// relies on its FP-unavailable handler at 0x800 to switch it back on: the
/// trace enters the installed handler with SRR0 at the faulting
/// instruction, and the handler's rfi runs that instruction again.
#[test]
fn boot_trace_enters_the_installed_fp_unavailable_vector_and_retries() {
    let code: [u32; 16] = [
        // 0x800: mfsrr1 r5; ori r5,r5,0x2000 (FP); mtsrr1 r5; rfi
        0x3c60_7cbb, // lis r3,0x7cbb
        0x6063_02a6, // ori r3,r3,0x02a6 (mfspr r5,SRR1)
        0x9060_0800, // stw r3,0x800(0)
        0x3c60_60a5, // lis r3,0x60a5
        0x6063_2000, // ori r3,r3,0x2000 (ori r5,r5,0x2000)
        0x9060_0804, // stw r3,0x804(0)
        0x3c60_7cbb, // lis r3,0x7cbb
        0x6063_03a6, // ori r3,r3,0x03a6 (mtspr SRR1,r5)
        0x9060_0808, // stw r3,0x808(0)
        0x3c60_4c00, // lis r3,0x4c00
        0x6063_0064, // ori r3,r3,0x64 (rfi)
        0x9060_080c, // stw r3,0x80c(0)
        0x3880_0032, // li r4,0x32: MSR without FP
        0x7c80_0124, // mtmsr r4
        0xfc20_0890, // fmr f1,f1: FP unavailable
        0x4800_0000, // b .
    ];
    let mut dol = vec![0u8; 0x100];
    for (off, value) in [
        (0, 0x100),
        (0x48, 0x8000_3100),
        (0x90, 64),
        (0xe0, 0x8000_3100u32),
    ] {
        dol[off..off + 4].copy_from_slice(&value.to_be_bytes());
    }
    dol.extend(code.into_iter().flat_map(u32::to_be_bytes));
    let trace = relift_gc::trace::trace(&dol).unwrap();
    assert_eq!(trace.stop, 0x8000_313c);
    assert_eq!(trace.code[&0x800][12..16], 0x4c00_0064u32.to_be_bytes());
}

#[test]
fn first_sc_return_after_irq_installation_is_a_vector_snapshot() {
    // Once the system-call, external and decrementer handlers are in use,
    // startup can wait for devices the neutral build-time bus cannot drive.
    let code = [
        0x3c60_4c00u32,
        0x6063_0064,
        0x9060_0c00,
        0x9060_0500,
        0x9060_0900,
        0x4400_0002,
        0xffff_ffff,
    ];
    let mut dol = vec![0u8; 0x100];
    for (off, value) in [
        (0, 0x100),
        (0x48, 0x8000_3100),
        (0x90, 28),
        (0xe0, 0x8000_3100u32),
    ] {
        dol[off..off + 4].copy_from_slice(&value.to_be_bytes());
    }
    dol.extend(code.into_iter().flat_map(u32::to_be_bytes));
    let trace = relift_gc::trace::trace(&dol).unwrap();
    assert_eq!(trace.stop, 0xc00);
    assert_eq!(trace.code.len(), 3);
}

fn be(b: &[u8], off: usize) -> u32 {
    u32::from_be_bytes([b[off], b[off + 1], b[off + 2], b[off + 3]])
}

/// The bytes of `n` at guest address `addr` in the DOL's image.
fn dol_bytes(addr: u32, n: usize) -> Vec<u8> {
    let m = relift_gc::program::module(HELLO).expect("a DOL");
    m.bytes_at(u64::from(addr)).expect("in the DOL")[..n].to_vec()
}

#[test]
fn the_trace_stops_where_libogc_first_enables_interrupts() {
    let b = relift_gc::trace::trace(HELLO).expect("the trace reaches its stop");
    assert_eq!(b.stop, KIRQINIT_MTMSR, "mtmsr in KIrqInit");
    // The hardware registers its start-up touched before then that the bus
    // does not model, each answered with the neutral answer: all writes
    // (MI, DSP, AI). PI's interrupt mask is modelled, so it is not here.
    assert_eq!(
        b.touched,
        [
            (0xCC00_401C, true),
            (0xCC00_500A, true),
            (0xCC00_6C00, true)
        ]
    );
}

#[test]
fn the_vectors_are_libogcs_entry_with_each_vectors_number() {
    let b = relift_gc::trace::trace(HELLO).expect("the trace reaches its stop");
    let len = be(&dol_bytes(ENTRY_GENERAL - 4, 4), 0) as usize;
    assert_eq!(len, 0x5C);
    let general = dol_bytes(ENTRY_GENERAL, len);
    let fpu_len = be(&dol_bytes(ENTRY_FPU_LEN_AT, 4), 0) as usize;
    let fpu = dol_bytes(ENTRY_FPU_LEN_AT + 4, fpu_len);
    let mut want = std::collections::BTreeMap::new();
    for k in 1..20u32 {
        let v = 0x100 * k;
        if v == 0x800 {
            want.insert(v, fpu.clone());
            continue;
        }
        let mut c = general.clone();
        let li = be(&c, 0x2C) | v >> 8;
        c[0x2C..0x30].copy_from_slice(&li.to_be_bytes());
        want.insert(v, c);
    }
    // 0x1400 is the last vector libogc fills on the GameCube's 20; the
    // trace finds exactly those runs.
    want.retain(|&v, _| b.code.contains_key(&v));
    assert_eq!(
        want.len(),
        19,
        "19 vectors: {:x?}",
        b.code.keys().collect::<Vec<_>>()
    );
    assert_eq!(b.code, want);
    // The system call vector (0xC00, number 12): li r11, 12 at +0x2C.
    assert_eq!(be(&b.code[&0xC00], 0x2C), 0x3960_000C);
}

#[test]
fn the_same_dol_always_gives_the_same_code() {
    let a = relift_gc::trace::trace(HELLO).expect("a trace");
    let b = relift_gc::trace::trace(HELLO).expect("a trace");
    assert_eq!(a, b);
}

#[test]
fn a_program_that_halts_before_enabling_interrupts_writes_no_code() {
    let b = relift_gc::trace::trace(UART).expect("the trace reaches its halt");
    assert!(b.code.is_empty());
    assert!(b.touched.is_empty());
}

#[test]
fn the_vectors_are_lifted_at_their_destination() {
    let l = relift_gc::program::lift(HELLO).expect("a DOL");
    assert_eq!(l.trace_failure, None);
    assert_eq!(l.failures, []);
    let m = relift_gc::program::traced_module(&l.traced).expect("traced code");
    let fe = relift_gc::frontend::Gekko::default();
    let a = relift_analyze::discover(&fe, &m);
    for &v in l.traced.keys() {
        let f = a
            .functions
            .get(&u64::from(v))
            .unwrap_or_else(|| panic!("a function at {v:#x}"));
        assert!(f.insts.values().all(|i| matches!(i, Insn::Lifted(_))));
    }
    // The system call vector's patched word is what was lifted.
    let sc = &a.functions[&0xC00];
    assert!(sc.insts.contains_key(&0xC2C));
    assert_eq!(
        m.bytes_at(0xC2C).expect("in the module")[..4],
        [0x39, 0x60, 0x00, 0x0C]
    );
    // The unit lists a function at every vector, and traced.c holds the bytes.
    let unit = l
        .output
        .files
        .iter()
        .find(|f| f.name == "unit.c")
        .expect("unit.c");
    for &v in l.traced.keys() {
        assert!(
            unit.text.contains(&format!("0x{v:x}")) || unit.text.contains(&format!("{v:#x}")),
            "{v:#x} in the unit table"
        );
    }
    let traced = l
        .output
        .files
        .iter()
        .find(|f| f.name == "traced.c")
        .expect("traced.c");
    assert!(traced.text.contains("rl_gc_traced_count = 19u"));
}
