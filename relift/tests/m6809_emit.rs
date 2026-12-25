//! A hand-assembled 6809 program, found by recursive descent, lifted with the
//! 6809 frontend together with the interrupt entry blocks, emitted as C,
//! linked with the runtime's core, its 6809 layer (`runtime/cpus/m6809`) and a
//! mock machine, and run natively.
//!
//! The program boots through the RESET vector, sets S, enables IRQ and FIRQ,
//! and runs a sample of every addressing mode (immediate, direct, extended,
//! indexed with constant, accumulator, auto-increment, 8-bit, indirect,
//! extended-indirect and PC-relative offsets), 16-bit arithmetic, PSHS and
//! PULS, MUL, DAA, a long branch, JSR and RTS, and SWI with its handler. It
//! then runs a counting loop during which the machine asserts NMI, waits in
//! CWAI for IRQ, and waits in SYNC while FIRQ is masked, after which it
//! unmasks F and takes the FIRQ. The handlers record a counter, a sequence
//! number and the stacked CC and return address, clobber registers and RTI.
//! The program ends in CWAI with nothing left that could wake it, which the
//! runtime reports and stops.
//!
//! The expected values come from the Motorola MC6809/MC6809E 8-bit
//! Microprocessor Programming Manual: an interrupt other than FIRQ pushes PC
//! (low byte first, so the high byte sits at the lower address), U, Y, X, DP,
//! B, A, CC with E set, the stack growing down; FIRQ pushes PC and CC only
//! with E clear; RTI pulls CC first and then, when the pulled E is set, the
//! rest, so an RTI after FIRQ leaves A, B, DP, X, Y and U as the handler left
//! them; SWI, IRQ, NMI and CWAI set E; the vectors are 0xFFF6 FIRQ, 0xFFF8
//! IRQ, 0xFFFA SWI, 0xFFFC NMI and 0xFFFE RESET; MUL sets D to A times B; DAA
//! adjusts A after a BCD add; LEA, ABX and the indexed modes follow the
//! postbyte table. Skipped with a note when neither clang nor zig is on
//! `PATH`.

use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::path::{Path, PathBuf};

use relift_cpu_m6809::{ENTRY, Entry, HALF, M6809, OTHER, Options, SyncPolicy, lift_bytes};
use relift_emit::{Function, Insn, Options as EmitOptions, Output, emit};
use relift_ir::{Block, Flow, IoMap, Next};

const SEQ: u16 = 0x3F;
const IRQ_SEQ: u16 = 0x21;
const FIRQ_SEQ: u16 = 0x22;
const NMI_SEQ: u16 = 0x23;
const SWI_SEQ: u16 = 0x24;
const IRQ_COUNT: u16 = 0x28;
const FIRQ_COUNT: u16 = 0x29;
const NMI_COUNT: u16 = 0x2A;
const SWI_COUNT: u16 = 0x2B;
const IRQ_FRAME: u16 = 0x30;
const FIRQ_FRAME: u16 = 0x33;
const NMI_FRAME: u16 = 0x38;
const SWI_FRAME: u16 = 0x3B;

const MAIN: u16 = 0x0400;
const IRQ_AT: u16 = 0x0A00;
const FIRQ_AT: u16 = 0x0A40;
const NMI_AT: u16 = 0x0A80;
const SWI_AT: u16 = 0x0AC0;
const SUB_AT: u16 = 0x0900;
const DATA_AT: u16 = 0x0800;

const NMI_CYCLE: u64 = 1500;
const IRQ_CYCLE: u64 = 6000;
const FIRQ_CYCLE: u64 = 9000;

/// The registers an interrupt handler leaves changed (A, DP, B, X, Y, U).
const CLOBBER: &[u8] = &[
    0x86, 0x55, 0x1F, 0x8B, 0xC6, 0x77, 0x8E, 0x12, 0x34, 0x10, 0x8E, 0x56, 0x78, 0xCE, 0x9A, 0xBC,
];

/// What the program must leave behind, and where it passes through.
struct Program {
    mem: Vec<u8>,
    expects: Vec<(u16, Vec<u8>, &'static str)>,
    swi_return: u16,
    loop_start: u16,
    loop_end: u16,
    cwai_return: u16,
    firq_return: u16,
    stop_at: u16,
}

struct Asm {
    code: Vec<u8>,
    res: u8,
    expects: Vec<(u16, Vec<u8>, &'static str)>,
}

impl Asm {
    fn at(&self) -> u16 {
        MAIN + self.code.len() as u16
    }

    fn op(&mut self, bytes: &[u8]) {
        self.code.extend_from_slice(bytes);
    }

    fn store(&mut self, op: &[u8], want: &[u8], name: &'static str) {
        self.code.extend_from_slice(op);
        self.code.push(self.res);
        self.expects
            .push((u16::from(self.res), want.to_vec(), name));
        self.res += want.len() as u8;
    }

    fn sta(&mut self, want: u8, name: &'static str) {
        self.store(&[0x97], &[want], name);
    }

    fn stb(&mut self, want: u8, name: &'static str) {
        self.store(&[0xD7], &[want], name);
    }

    fn std(&mut self, want: u16, name: &'static str) {
        self.store(&[0xDD], &want.to_be_bytes(), name);
    }

    fn stx(&mut self, want: u16, name: &'static str) {
        self.store(&[0x9F], &want.to_be_bytes(), name);
    }

    fn sty(&mut self, want: u16, name: &'static str) {
        self.store(&[0x10, 0x9F], &want.to_be_bytes(), name);
    }

    fn stu(&mut self, want: u16, name: &'static str) {
        self.store(&[0xDF], &want.to_be_bytes(), name);
    }

    fn pcr16(&mut self, post: u8, target: u16) {
        let off = target.wrapping_sub(self.at() + 4);
        self.op(&[0xA6, post, (off >> 8) as u8, off as u8]);
    }
}

/// The handler of an interrupt: counts, takes the next sequence number,
/// records the stacked CC and return address (`pc` are the two LDA offset,S
/// instructions), clobbers registers (`clobber`) and returns with RTI.
fn handler(count: u16, seq: u16, frame: u16, pc: u8, clobber: &[u8]) -> Vec<u8> {
    let ext = |op: u8, a: u16| [op, (a >> 8) as u8, a as u8];
    let mut v = Vec::new();
    v.extend(ext(0x7C, count));
    v.extend(ext(0xB6, SEQ));
    v.push(0x4C);
    v.extend(ext(0xB7, SEQ));
    v.extend(ext(0xB7, seq));
    v.extend([0xA6, 0xE4]);
    v.extend(ext(0xB7, frame));
    v.extend([0xA6, 0xE8, pc]);
    v.extend(ext(0xB7, frame + 1));
    v.extend([0xA6, 0xE8, pc + 1]);
    v.extend(ext(0xB7, frame + 2));
    v.extend(clobber);
    v.push(0x3B);
    v
}

fn program() -> Program {
    let mut a = Asm {
        code: Vec::new(),
        res: 0x50,
        expects: Vec::new(),
    };
    a.op(&[0x10, 0xCE, 0x03, 0x00]);
    a.op(&[0xCE, 0x02, 0x80]);
    a.op(&[0x1C, 0xAF]);
    a.op(&[0x86, 0x12, 0x97, 0x10]);
    a.op(&[0xB6, 0x00, 0x10, 0x8B, 0x0F]);
    a.sta(0x21, "direct and extended load, immediate add");
    a.op(&[0x8E, 0x08, 0x00]);
    a.op(&[0xA6, 0x02]);
    a.sta(0x33, "constant offset 2,X");
    a.op(&[0xC6, 0x03, 0xA6, 0x85]);
    a.sta(0x44, "accumulator offset B,X");
    a.op(&[0xA6, 0x80]);
    a.sta(0x11, "auto-increment ,X+");
    a.op(&[0xA6, 0x82]);
    a.sta(0x11, "auto-decrement ,-X");
    a.op(&[0xEC, 0x81]);
    a.std(0x1122, "double increment ,X++ into D");
    a.op(&[0xA6, 0x88, 0x10]);
    a.sta(0x9A, "8-bit offset 16,X");
    a.op(&[0x8E, 0x08, 0x10, 0xA6, 0x94]);
    a.sta(0x55, "indirect ,X");
    a.op(&[0xA6, 0x9F, 0x08, 0x10]);
    a.sta(0x55, "extended indirect");
    a.pcr16(0x8D, DATA_AT + 6);
    a.sta(0x77, "16-bit PC-relative");
    a.op(&[0xA6, 0x8C, 0x00]);
    a.sta(0x97, "8-bit PC-relative reads the next opcode");
    a.pcr16(0x9D, DATA_AT + 0x10);
    a.sta(0x55, "indirect PC-relative");
    a.op(&[0x8E, 0x08, 0x00, 0x30, 0x89, 0x01, 0x00]);
    a.stx(0x0900, "LEAX 256,X");
    a.op(&[0xCC, 0x12, 0x34, 0xC3, 0x00, 0xFF, 0x83, 0x03, 0x33]);
    a.std(0x1000, "ADDD then SUBD immediate");
    a.op(&[0x10, 0x8E, 0xAB, 0xCD, 0x31, 0x21]);
    a.sty(0xABCE, "LEAY 1,Y");
    a.op(&[0xC6, 0x7F, 0x8E, 0x00, 0x01, 0x3A]);
    a.stx(0x0080, "ABX");
    a.op(&[0x86, 0xAA, 0xC6, 0xBB, 0x10, 0x8E, 0x12, 0x34, 0x34, 0x26]);
    a.op(&[0x4F, 0x5F, 0x10, 0x8E, 0x00, 0x00, 0x35, 0x26]);
    a.sta(0xAA, "PULS A");
    a.stb(0xBB, "PULS B");
    a.sty(0x1234, "PULS Y");
    a.op(&[0x86, 0x0C, 0xC6, 0x0A, 0x3D]);
    a.std(0x0078, "MUL 12 by 10");
    a.op(&[0x86, 0x19, 0x8B, 0x28, 0x19]);
    a.sta(0x47, "ADDA then DAA");
    a.op(&[0x10, 0x26, 0x00, 0x04, 0x86, 0xEE, 0x97, 0xE1]);
    a.op(&[0xBD, (SUB_AT >> 8) as u8, SUB_AT as u8]);
    a.op(&[0x86, 0x5A, 0xC6, 0x6B, 0x8E, 0x11, 0x11]);
    a.op(&[0x10, 0x8E, 0x22, 0x22, 0xCE, 0x33, 0x33, 0x3F]);
    let swi_return = a.at();
    a.sta(0x5A, "A after SWI and RTI");
    a.stb(0x6B, "B after SWI and RTI");
    a.stx(0x1111, "X after SWI and RTI");
    a.sty(0x2222, "Y after SWI and RTI");
    a.stu(0x3333, "U after SWI and RTI");
    a.op(&[0x86, 0x77, 0xCE, 0x33, 0x33, 0x10, 0x8E, 0x44, 0x44]);
    a.op(&[0x8E, 0x00, 0x00, 0xC6, 0xFF]);
    let loop_start = a.at();
    a.op(&[0x30, 0x01, 0x5A, 0x26, 0xFB]);
    let loop_end = a.at();
    a.sta(0x77, "A after the NMI and RTI");
    a.stb(0x00, "B after the NMI and RTI");
    a.stx(0x00FF, "X after the NMI and RTI");
    a.sty(0x4444, "Y after the NMI and RTI");
    a.stu(0x3333, "U after the NMI and RTI");
    a.op(&[0x86, 0x4D, 0xC6, 0x4E, 0x8E, 0x66, 0x66]);
    a.op(&[0x10, 0x8E, 0x77, 0x77, 0x3C, 0xEF]);
    let cwai_return = a.at();
    a.sta(0x4D, "A after the IRQ and RTI");
    a.stb(0x4E, "B after the IRQ and RTI");
    a.stx(0x6666, "X after the IRQ and RTI");
    a.sty(0x7777, "Y after the IRQ and RTI");
    a.op(&[0x1A, 0x40, 0x13, 0x1C, 0xBF]);
    let firq_return = a.at();
    a.stx(0x6666, "X after the FIRQ and RTI");
    a.sty(0x7777, "Y after the FIRQ and RTI");
    a.stu(0x3333, "U after the FIRQ and RTI");
    a.op(&[0x3C, 0xFF]);
    let stop_at = a.at() - 2;
    let Asm {
        code, mut expects, ..
    } = a;

    let mut mem = vec![0u8; 0x10000];
    let mut at = |a: u16, bytes: &[u8]| {
        mem[usize::from(a)..usize::from(a) + bytes.len()].copy_from_slice(bytes);
    };
    at(MAIN, &code);
    at(DATA_AT, &[0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88]);
    at(DATA_AT + 0x10, &[0x08, 0x04, 0x9A]);
    at(SUB_AT, &[0x7C, 0x00, 0xE0, 0x39]);
    at(IRQ_AT, &handler(IRQ_COUNT, IRQ_SEQ, IRQ_FRAME, 10, CLOBBER));
    at(
        FIRQ_AT,
        &handler(FIRQ_COUNT, FIRQ_SEQ, FIRQ_FRAME, 1, &[0xC6, 0xEE]),
    );
    at(NMI_AT, &handler(NMI_COUNT, NMI_SEQ, NMI_FRAME, 10, CLOBBER));
    at(SWI_AT, &handler(SWI_COUNT, SWI_SEQ, SWI_FRAME, 10, CLOBBER));
    for (v, to) in [
        (0xFFF6u16, FIRQ_AT),
        (0xFFF8, IRQ_AT),
        (0xFFFA, SWI_AT),
        (0xFFFC, NMI_AT),
        (0xFFFE, MAIN),
    ] {
        at(v, &to.to_be_bytes());
    }
    expects.push((0xE0, vec![1], "JSR ran the subroutine once"));
    expects.push((0xE1, vec![0], "the long branch was taken"));
    expects.push((0x10, vec![0x12], "direct store"));
    for (n, name) in [
        (IRQ_COUNT, "IRQ taken once"),
        (FIRQ_COUNT, "FIRQ taken once"),
        (NMI_COUNT, "NMI taken once"),
        (SWI_COUNT, "SWI taken once"),
    ] {
        expects.push((n, vec![1], name));
    }
    for (n, seq, name) in [
        (SWI_SEQ, 1, "SWI came first"),
        (NMI_SEQ, 2, "NMI came second"),
        (IRQ_SEQ, 3, "IRQ came third"),
        (FIRQ_SEQ, 4, "FIRQ came last"),
    ] {
        expects.push((n, vec![seq], name));
    }
    expects.push((SEQ, vec![4], "four interrupts in all"));
    Program {
        mem,
        expects,
        swi_return,
        loop_start,
        loop_end,
        cwai_return,
        firq_return,
        stop_at,
    }
}

const MACHINE: &str = r#"
#include <stdio.h>
#include <string.h>
#include <relift/m6809/abi.h>
#include <m6809.h>

extern const rl_unit m6809_unit;

static const rl_guest_desc guest = {.name = "synthetic", .page_size = 0x1000, .address_bits = 26, .tick_hz = 1000000};
static uint8_t mem[0x10000];
static uint8_t level_irq, level_firq, nmi;
static rl_sched *sched;
static int acks_irq, acks_firq, acks_nmi;

static uint8_t pending(void *o)
{
    (void)o;
    return (uint8_t)((level_irq ? RL_M6809_PEND_IRQ : 0u) | (level_firq ? RL_M6809_PEND_FIRQ : 0u) |
                     (nmi ? RL_M6809_PEND_NMI : 0u));
}

static void ack(void *o, uint32_t bit)
{
    (void)o;
    if (bit == RL_M6809_PEND_NMI) {
        acks_nmi++;
        nmi = 0;
        rl_sched_lower(sched, RL_M6809_LINE_NMI);
    } else if (bit == RL_M6809_PEND_FIRQ) {
        acks_firq++;
        level_firq = 0;
        rl_sched_lower(sched, RL_M6809_LINE_FIRQ);
    } else {
        acks_irq++;
        level_irq = 0;
        rl_sched_lower(sched, RL_M6809_LINE_IRQ);
    }
}

static void raise_nmi(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s; (void)e; (void)when;
    nmi = 1;
    rl_sched_raise(sched, RL_M6809_LINE_NMI);
}

static void raise_irq(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s; (void)e; (void)when;
    level_irq = 1;
    rl_sched_raise(sched, RL_M6809_LINE_IRQ);
}

static void raise_firq(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s; (void)e; (void)when;
    level_firq = 1;
    rl_sched_raise(sched, RL_M6809_LINE_FIRQ);
}

int main(void)
{
    if (rl_core_init(&guest, rl_m6809_cpu()) != 0) return 10;
    rl_units_reset();
    const rl_unit *list[] = {&m6809_unit};
    if (rl_units_register(list, 1) != 0) return 11;
    static const rl_m6809_ints ints = {.pending = pending, .ack = ack};
    struct rl_thread *t = rl_thread_alloc();
    sched = rl_sched_create(NULL);
    rl_sched_cpu *k = rl_sched_add_cpu(sched, 1);
    if (!t || !sched || !k || rl_m6809_attach(k, t, &ints) != 0) return 12;
    rl_device dev = {.name = "lines", .line = RL_LINE_NONE};
    rl_sched_add_device(sched, &dev);
    rl_event e_nmi = {.fire = raise_nmi, .dev = &dev};
    rl_event e_irq = {.fire = raise_irq, .dev = &dev};
    rl_event e_firq = {.fire = raise_firq, .dev = &dev};
    rl_sched_post(sched, &e_nmi, AT_NMI);
    rl_sched_post(sched, &e_irq, AT_IRQ);
    rl_sched_post(sched, &e_firq, AT_FIRQ);
    memcpy(mem, IMG, sizeof IMG);
    rl_sched_run(k);
    rl_ctx *c = t->ctx;
    int rc = rl_m6809_run(c, mem, RL_M6809_ENTRY + RL_M6809_ENTRY_RESET);
    printf("rc=%d pend=%u state=%u a=%02x b=%02x dp=%02x x=%04x y=%04x u=%04x s=%04x cc=%02x acks=%d,%d,%d cycles=%llu\n",
           rc, c->pend.kind, c->state, c->a, c->b, c->dp, c->x, c->y, c->u, c->s, rl_m6809_cc(c), acks_irq,
           acks_firq, acks_nmi, (unsigned long long)rl_sched_cycles(k));
    printf("ram=");
    for (int i = 0; i < 0x100; i++) printf("%02x", mem[i]);
    printf("\n");
    return 0;
}
"#;

fn c_array(mem: &[u8]) -> String {
    let body: Vec<String> = mem.iter().map(|b| format!("{b:#04x}")).collect();
    format!(
        "static const uint8_t IMG[{}] = {{{}}};\n",
        mem.len(),
        body.join(",")
    )
}

fn synthetic(a: u64) -> bool {
    a & !0xFFFF != 0
}

fn bytes_at(mem: &[u8], pc: u64) -> [u8; 8] {
    let a = (pc & 0xFFFF) as usize;
    std::array::from_fn(|k| mem[(a + k) & 0xFFFF])
}

/// Every block reachable from `roots` by recursive descent, grouped into
/// functions: call targets and roots are function entries, jumps and
/// fall-through join blocks into one function. The lifted JSR extended reads
/// its operand on the bus, so its exit is computed and its target comes from
/// the instruction bytes. SWI and CWAI go to a handler that ends in RTI, so
/// they are lifted as calls whose return is the address after them, which is
/// where RTI returns, except the CWAI at `stop`, which nothing wakes. The blocks after a decision (RTI, long branches)
/// are the blocks at the address plus HALF and OTHER.
fn discover(
    mem: &[u8],
    roots: &[u64],
    opts: &Options,
    stop: u64,
) -> Vec<(u64, BTreeMap<u64, Block>)> {
    let mut blocks: BTreeMap<u64, Block> = BTreeMap::new();
    let mut jumps: Vec<(u64, u64)> = Vec::new();
    let mut entries: BTreeSet<u64> = roots.iter().copied().collect();
    let mut work = roots.to_vec();
    while let Some(key) = work.pop() {
        if blocks.contains_key(&key) {
            continue;
        }
        let bytes = if key & !0xFFFF == ENTRY {
            [0u8; 8]
        } else {
            bytes_at(mem, key)
        };
        let mut l = lift_bytes(&bytes, key, opts).unwrap_or_else(|e| panic!("{key:#x}: {e}"));
        if !synthetic(key) && key != stop && matches!(bytes[0], 0x3F | 0x3C) {
            l.block.exit.flow = Flow::Call {
                ret: key + u64::from(l.len),
            };
        }
        let targets: Vec<u64> = match l.block.exit.next {
            Next::Const(n) => vec![n],
            Next::Select {
                taken, not_taken, ..
            } => vec![taken, not_taken],
            Next::Dynamic(_) if bytes[0] == 0xBD && !synthetic(key) => {
                vec![u64::from(bytes[1]) << 8 | u64::from(bytes[2])]
            }
            Next::Dynamic(_) => Vec::new(),
        };
        match l.block.exit.flow {
            Flow::Call { ret } => {
                entries.extend(&targets);
                work.extend(&targets);
                jumps.push((key, ret));
                work.push(ret);
            }
            Flow::Return => {}
            _ => {
                for t in targets {
                    jumps.push((key, t));
                    work.push(t);
                }
            }
        }
        blocks.insert(key, l.block);
    }
    let keys: Vec<u64> = blocks.keys().copied().collect();
    let index: HashMap<u64, usize> = keys.iter().enumerate().map(|(i, k)| (*k, i)).collect();
    let mut parent: Vec<usize> = (0..keys.len()).collect();
    fn find(p: &mut [usize], x: usize) -> usize {
        let mut r = x;
        while p[r] != r {
            r = p[r];
        }
        r
    }
    for (a, b) in &jumps {
        if entries.contains(b) {
            continue;
        }
        let (i, j) = (find(&mut parent, index[a]), find(&mut parent, index[b]));
        parent[i.max(j)] = i.min(j);
    }
    let mut groups: BTreeMap<usize, Vec<u64>> = BTreeMap::new();
    for (i, k) in keys.iter().enumerate() {
        groups.entry(find(&mut parent, i)).or_default().push(*k);
    }
    let mut out = Vec::new();
    for members in groups.into_values() {
        let here: Vec<u64> = members
            .iter()
            .copied()
            .filter(|k| entries.contains(k))
            .collect();
        assert_eq!(here.len(), 1, "one entry per function: {here:x?}");
        out.push((
            here[0],
            members.iter().map(|k| (*k, blocks[k].clone())).collect(),
        ));
    }
    out.sort_by_key(|f| f.0);
    out
}

fn functions(found: &[(u64, BTreeMap<u64, Block>)]) -> Vec<Function<'_>> {
    found
        .iter()
        .map(|(entry, blocks)| {
            let last = blocks
                .keys()
                .filter(|k| !synthetic(**k))
                .max()
                .copied()
                .unwrap_or(*entry);
            Function {
                entry: *entry,
                name: format!("F_{entry:x}"),
                guest_name: None,
                span: if synthetic(*entry) {
                    1
                } else {
                    last - entry + 5
                },
                insts: blocks
                    .iter()
                    .map(|(k, b)| (*k, Insn::Lifted { block: b, raw: 0 }))
                    .collect(),
                tables: BTreeMap::new(),
                guesses: BTreeMap::new(),
                entries: BTreeMap::new(),
                pads: Default::default(),
            }
        })
        .collect()
}

fn compiler() -> Option<(PathBuf, Vec<String>)> {
    if let Some(c) = relift_build::find_tool("clang") {
        return Some((c, Vec::new()));
    }
    relift_build::find_tool("zig").map(|z| (z, vec!["cc".to_string()]))
}

fn run_cc(cc: &(PathBuf, Vec<String>), args: &[String]) {
    let out = relift_proc::command(&cc.0)
        .args(&cc.1)
        .args(args)
        .output()
        .expect("the C compiler runs");
    assert!(
        out.status.success(),
        "{} {}:\n{}",
        cc.0.display(),
        args.join(" "),
        String::from_utf8_lossy(&out.stderr)
    );
}

/// Writes the emitted files and `machine` into `dir`, compiles them with the
/// runtime's core and 6809 layer, at most four compiles at once, and links
/// `dir/prog`.
fn build(dir: &Path, out: &Output, machine: &str) -> Option<PathBuf> {
    let Some(cc) = compiler() else {
        relift_build::skip_test("no clang or zig on PATH");
        return None;
    };
    let rt = Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime");
    let mut sources = Vec::new();
    for file in &out.files {
        let p = dir.join(&file.name);
        relift_cache::write_if_changed(&p, file.text.as_bytes()).expect("writes");
        if file.name.ends_with(".c") {
            sources.push(p);
        }
    }
    let m = dir.join("machine.c");
    relift_cache::write_if_changed(&m, machine.as_bytes()).expect("writes");
    sources.push(m);
    for entry in std::fs::read_dir(rt.join("core")).expect("lists the core") {
        let p = entry.expect("entry").path();
        if matches!(p.extension().and_then(|e| e.to_str()), Some("c" | "S")) {
            sources.push(p);
        }
    }
    sources.push(rt.join("cpus/m6809/m6809.c"));
    let mut flags: Vec<String> = vec![
        "-std=gnu11".into(),
        "-O1".into(),
        "-w".into(),
        "-D_GNU_SOURCE".into(),
        "-DRL_BUILDING_RUNTIME".into(),
        format!("-I{}", rt.join("core/include").display()),
        format!("-I{}", rt.join("core").display()),
        format!("-I{}", rt.join("cpus/m6809/include").display()),
        format!("-I{}", rt.join("cpus/m6809").display()),
        format!("-I{}", dir.display()),
    ];
    if cfg!(target_arch = "x86_64") {
        flags.push("-mcx16".into());
    }
    if cc.0.ends_with("zig") {
        flags.push("-fno-sanitize=undefined".into());
    }
    let objs: Vec<PathBuf> = (0..sources.len())
        .map(|i| dir.join(format!("o{i}.o")))
        .collect();
    let next = std::sync::atomic::AtomicUsize::new(0);
    std::thread::scope(|s| {
        for _ in 0..4 {
            s.spawn(|| {
                loop {
                    let i = next.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                    let Some(src) = sources.get(i) else { break };
                    let mut a = flags.clone();
                    a.extend([
                        "-c".into(),
                        src.display().to_string(),
                        "-o".into(),
                        objs[i].display().to_string(),
                    ]);
                    run_cc(&cc, &a);
                }
            });
        }
    });
    let exe = dir.join("prog");
    let mut a: Vec<String> = objs.iter().map(|o| o.display().to_string()).collect();
    a.extend([
        "-lm".into(),
        "-lpthread".into(),
        "-o".into(),
        exe.display().to_string(),
    ]);
    run_cc(&cc, &a);
    Some(exe)
}

fn hex(text: &str, key: &str) -> Vec<u8> {
    let line = text
        .lines()
        .find_map(|l| l.strip_prefix(key))
        .unwrap_or_else(|| panic!("no {key} line in {text}"));
    (0..line.len() / 2)
        .map(|i| u8::from_str_radix(&line[2 * i..2 * i + 2], 16).expect("hex"))
        .collect()
}

#[test]
fn reset_swi_nmi_irq_firq_and_rti_byte_order_in_emitted_c() {
    let p = program();
    let opts = Options {
        map: IoMap::memory(),
        sync: SyncPolicy::Every,
    };
    let mut roots: Vec<u64> = [MAIN, IRQ_AT, FIRQ_AT, NMI_AT, SWI_AT, SUB_AT]
        .map(u64::from)
        .to_vec();
    roots.extend(
        [
            Entry::Irq,
            Entry::Firq,
            Entry::Nmi,
            Entry::Reset,
            Entry::Wake,
        ]
        .map(Entry::addr),
    );
    let started = std::time::Instant::now();
    let found = discover(&p.mem, &roots, &opts, u64::from(p.stop_at));
    assert!(
        found
            .iter()
            .any(|f| f.1.contains_key(&u64::from(p.stop_at)))
    );
    assert!(found.iter().any(|f| {
        f.1.keys()
            .any(|k| k & !0xFFFF == HALF || k & !0xFFFF == OTHER)
    }));
    let mut fe = M6809::new(IoMap::memory());
    fe.sync = SyncPolicy::Every;
    let fns = functions(&found);
    let out = emit(
        &fe,
        &fns,
        &[],
        &EmitOptions {
            io_map: IoMap::memory(),
            unit_symbol: "m6809_unit".into(),
            ..EmitOptions::default()
        },
    );
    assert_eq!(out.undefined, 0, "every instruction is expressed");
    eprintln!(
        "[m6809-emit] {} functions, {} blocks, lifted and emitted in {:.2} s",
        found.len(),
        found.iter().map(|f| f.1.len()).sum::<usize>(),
        started.elapsed().as_secs_f64()
    );

    let dir =
        Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("m6809-emit-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    let machine = MACHINE
        .replace("AT_NMI", &NMI_CYCLE.to_string())
        .replace("AT_IRQ", &IRQ_CYCLE.to_string())
        .replace("AT_FIRQ", &FIRQ_CYCLE.to_string())
        .replacen(
            "extern const rl_unit m6809_unit;",
            &format!("extern const rl_unit m6809_unit;\n{}", c_array(&p.mem)),
            1,
        );
    let build_started = std::time::Instant::now();
    let Some(exe) = build(&dir, &out, &machine) else {
        return;
    };
    eprintln!(
        "[m6809-emit] C compiled in {:.1} s",
        build_started.elapsed().as_secs_f64()
    );
    let run_started = std::time::Instant::now();
    let run = relift_proc::command(&exe).output().expect("runs");
    let text = String::from_utf8_lossy(&run.stdout).to_string();
    let err = String::from_utf8_lossy(&run.stderr).to_string();
    eprintln!(
        "{text}[m6809-emit] ran in {:.3} s",
        run_started.elapsed().as_secs_f64()
    );
    assert!(run.status.success(), "{text}\n{err}");
    assert!(
        err.contains("CWAI with no interrupt that can wake the CPU"),
        "{text}\n{err}"
    );
    let msg = format!("{text}\n{err}");
    let ram = hex(&text, "ram=");
    for (addr, want, name) in &p.expects {
        let a = usize::from(*addr);
        assert_eq!(&ram[a..a + want.len()], &want[..], "{name}\n{msg}");
    }
    let frame = |at: u16| {
        let a = usize::from(at);
        (ram[a], u16::from(ram[a + 1]) << 8 | u16::from(ram[a + 2]))
    };
    let (cc, pc) = frame(SWI_FRAME);
    assert_eq!(cc & 0xD0, 0x80, "SWI pushed CC with E set\n{msg}");
    assert_eq!(pc, p.swi_return, "SWI pushed the address after it\n{msg}");
    let (cc, pc) = frame(NMI_FRAME);
    assert_eq!(cc & 0xD0, 0x80, "NMI pushed CC with E set\n{msg}");
    assert!(
        (p.loop_start..p.loop_end).contains(&pc) && [0, 2, 3].contains(&(pc - p.loop_start)),
        "NMI interrupted the loop at an instruction boundary, pc {pc:#x}\n{msg}"
    );
    let (cc, pc) = frame(IRQ_FRAME);
    assert_eq!(cc & 0xD0, 0x80, "IRQ pushed CC with E set\n{msg}");
    assert_eq!(pc, p.cwai_return, "IRQ returned past CWAI\n{msg}");
    let (cc, pc) = frame(FIRQ_FRAME);
    assert_eq!(cc & 0xD0, 0x00, "FIRQ pushed CC with E clear\n{msg}");
    assert_eq!(pc, p.firq_return, "FIRQ returned after ANDCC\n{msg}");
    assert!(text.contains("acks=1,1,1 "), "each line taken once\n{msg}");
}
