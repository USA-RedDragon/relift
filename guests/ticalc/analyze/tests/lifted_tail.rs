use std::path::Path;

use relift_cpu_z80::{Options, SyncPolicy, Z80, lift_bytes, regs};
use relift_emit::{Function, Insn, Options as EmitOptions, emit};
use relift_ir::IoMap;
use relift_ir::interp::{FlatMemory, NoDevices, NoIntrinsics, State, run_verified};
use relift_ticalc_analyze::analyze;
use relift_ticalc_formats::Model;

const MACHINE: &str = r#"
#include <stdio.h>
#include <stdlib.h>
#include <relift/z80/abi.h>
#include <z80.h>
extern const rl_unit tail_unit;
static rl_ctx *ctx;
static uint8_t memory[0x10000];
static uint8_t pending(void *opaque) { (void)opaque; return 0; }
static void port_out(void *opaque, uint16_t port, uint8_t value)
{
    (void)opaque;
    if ((port & 255) != 0x42) exit(30);
    printf("%04x %02x %02x %02x\n", ctx->sp, value, memory[0xffee], memory[0xffef]);
    exit(0);
}
int main(void)
{
    static const rl_guest_desc guest = {.name = "synthetic", .page_size = 0x1000, .address_bits = 18, .tick_hz = 6000000};
    static const rl_z80_ints ints = {.pending = pending, .out = port_out};
    if (rl_core_init(&guest, rl_z80_cpu()) != 0) return 10;
    rl_units_reset();
    const rl_unit *units[] = {&tail_unit};
    if (rl_units_register(units, 1) != 0) return 11;
    struct rl_thread *thread = rl_thread_alloc();
    rl_sched *sched = rl_sched_create(NULL);
    rl_sched_cpu *cpu = rl_sched_add_cpu(sched, 1);
    if (!thread || !cpu || rl_z80_attach(cpu, thread, &ints) != 0) return 12;
    ctx = thread->ctx;
    rl_sched_run(cpu);
    rl_z80_run(ctx, memory, 0);
    return 13;
}
"#;

#[test]
fn emitted_return_dispatches_to_the_guest_stack_word() {
    if cfg!(windows) || cfg!(target_arch = "wasm32") {
        return;
    }
    let mut rom = vec![0xff; 0x8000];
    rom[..9].copy_from_slice(&[0x31, 0xf0, 0xff, 0xcd, 0x10, 0, 0x00, 0x18, 0xfe]);
    rom[0x10..0x17].copy_from_slice(&[0x01, 0x50, 0, 0xc5, 0xc3, 0x40, 0]);
    rom[0x40] = 0xc9;
    rom[0x50..0x56].copy_from_slice(&[0x3e, 0x5a, 0xd3, 0x42, 0x18, 0xfe]);
    let report = analyze(&rom, Model::Ti84pse);
    assert!(!report.stats.truncated);
    let mut cpu = Options::new(IoMap::memory());
    cpu.sync = SyncPolicy::Every;
    let blocks: Vec<_> = report
        .encodings
        .iter()
        .map(|(loc, encodings)| {
            assert_eq!(encodings.len(), 1, "this fixture has one encoding per PC");
            let bytes = encodings.first().expect("discovered encoding");
            let pc = u64::from(loc.addr);
            let raw = bytes.iter().fold(0, |raw, &b| (raw << 8) | u64::from(b));
            (pc, raw, lift_bytes(bytes, pc, &cpu).expect("lift").block)
        })
        .collect();

    let mut state = State::new(regs::DECLS.len());
    let mut memory = FlatMemory {
        base: 0,
        bytes: vec![0; 0x10000],
    };
    let mut pc = 0;
    for expected in [3, 0x10, 0x13, 0x14, 0x40, 0x50, 0x52] {
        let b = &blocks
            .iter()
            .find(|(at, _, _)| *at == pc)
            .expect("discovered")
            .2;
        pc = run_verified(
            b,
            &mut state,
            &mut memory,
            &mut NoIntrinsics,
            &mut NoDevices,
        )
        .expect("execute")
        .next;
        assert_eq!(pc, expected);
    }
    let expected = format!(
        "{:04x} {:02x} {:02x} {:02x}",
        state.regs[regs::SP.index()],
        state.regs[regs::A.index()],
        memory.bytes[0xffee],
        memory.bytes[0xffef]
    );
    assert_eq!(expected, "ffee 5a 06 00");

    let functions: Vec<_> = blocks
        .iter()
        .map(|(pc, raw, block)| Function {
            entry: *pc,
            name: format!("tail_{pc:04x}"),
            guest_name: None,
            span: u64::from(block.len),
            insts: [(*pc, Insn::Lifted { block, raw: *raw })].into(),
            tables: Default::default(),
            pads: Default::default(),
            guesses: Default::default(),
            entries: Default::default(),
        })
        .collect();
    let mut frontend = Z80::new(IoMap::memory());
    frontend.sync = SyncPolicy::Every;
    let out = emit(
        &frontend,
        &functions,
        &[],
        &EmitOptions {
            io_map: IoMap::memory(),
            unit_symbol: "tail_unit".into(),
            trampoline: true,
            ..EmitOptions::default()
        },
    );
    assert_eq!(out.undefined, 0);
    let rt = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../runtime");
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR")).join("ticalc-tail");
    std::fs::create_dir_all(&dir).expect("scratch");
    let mut sources = vec![dir.join("machine.c"), rt.join("cpus/z80/z80.c")];
    relift_cache::write_if_changed(&sources[0], MACHINE.as_bytes()).expect("fixture");
    for f in out.files {
        let path = dir.join(f.name);
        relift_cache::write_if_changed(&path, f.text.as_bytes()).expect("write C");
        if path.extension().is_some_and(|ext| ext == "c") {
            sources.push(path);
        }
    }
    for entry in std::fs::read_dir(rt.join("core")).expect("runtime core") {
        let path = entry.expect("entry").path();
        if matches!(
            path.extension().and_then(|ext| ext.to_str()),
            Some("c" | "S")
        ) {
            sources.push(path);
        }
    }
    let executable = dir.join("tail");
    let mut cc = relift_proc::command("clang");
    cc.args([
        "-std=gnu11",
        "-O1",
        "-D_GNU_SOURCE",
        "-DRL_BUILDING_RUNTIME",
    ]);
    if cfg!(target_arch = "x86_64") {
        cc.arg("-mcx16");
    }
    for path in [
        rt.join("core/include"),
        rt.join("core"),
        rt.join("cpus/z80/include"),
        rt.join("cpus/z80"),
        dir,
    ] {
        cc.arg("-I").arg(path);
    }
    let compiled = cc
        .args(sources)
        .args(["-lm", "-lpthread", "-o"])
        .arg(&executable)
        .output()
        .expect("clang");
    assert!(
        compiled.status.success(),
        "{}",
        String::from_utf8_lossy(&compiled.stderr)
    );
    let result = relift_proc::command(executable).output().expect("run");
    assert!(
        result.status.success(),
        "{}: {}",
        result.status,
        String::from_utf8_lossy(&result.stderr)
    );
    assert_eq!(String::from_utf8_lossy(&result.stdout).trim(), expected);
}
