#[test]
fn mips_o32_big_endian_starts_and_issues_syscalls() {
    check_program(
        "mips",
        4001,
        include_bytes!("mips_start.S"),
        b"mips linux\n",
        12,
    );
}

#[test]
fn mips_o32_little_endian_starts_and_issues_syscalls() {
    check_program(
        "mipsel",
        4246,
        include_bytes!("mips_start.S"),
        b"mips linux\n",
        12,
    );
}

#[test]
fn mips_o32_big_endian_aligned_memory() {
    check_program(
        "mips",
        4001,
        include_bytes!("mips_memory.S"),
        b"mips memory\n",
        13,
    );
}

#[test]
fn mips_o32_little_endian_aligned_memory() {
    check_program(
        "mipsel",
        4246,
        include_bytes!("mips_memory.S"),
        b"mips memory\n",
        13,
    );
}

#[test]
fn mips_o32_big_endian_unaligned_memory() {
    unaligned("mips", false);
}

#[test]
fn mips_o32_little_endian_unaligned_memory() {
    unaligned("mipsel", true);
}

fn unaligned(arch: &str, little: bool) {
    let seed = [
        0xfd, 0x8e, 0x7b, 0x0c, 0x11, 0x83, 0x25, 0xe7, 0x49, 0xdb, 0x6d, 0xff, 0xab, 0x5c, 0xcf,
        0x70,
    ];
    let sentinel = [0x91, 0xa2, 0xb3, 0xc4];
    let mut stdout = Vec::new();
    let mut record = |mut reg: [u8; 4], mem: [u8; 16]| {
        if little {
            reg.reverse();
        }
        stdout.extend(reg);
        stdout.extend(mem);
    };
    for (store, left) in [(false, true), (false, false), (true, true), (true, false)] {
        for address in 4..12 {
            let word = address & !3;
            let pivot = if little { 3 - address % 4 } else { address % 4 };
            let mut reg = sentinel;
            let mut mem = seed;
            let (first, last, reg_start) = if left {
                (pivot, 4, 0)
            } else {
                (0, pivot + 1, 3 - pivot)
            };
            for (r, m) in (reg_start..).zip(first..last) {
                let m = word + if little { 3 - m } else { m };
                if store {
                    mem[m] = reg[r];
                } else {
                    reg[r] = mem[m];
                }
            }
            record(reg, mem);
        }
    }
    for store in [false, false, true, true] {
        for address in 4..8 {
            let mut reg = sentinel;
            let mut mem = seed;
            if store {
                let mut bytes = reg;
                if little {
                    bytes.reverse();
                }
                mem[address..address + 4].copy_from_slice(&bytes);
            } else {
                reg.copy_from_slice(&mem[address..address + 4]);
                if little {
                    reg.reverse();
                }
            }
            record(reg, mem);
        }
    }
    check_program(arch, 4001, include_bytes!("mips_unaligned.S"), &stdout, 0);
}

#[test]
fn mips_o32_big_endian_shifts_and_rotates() {
    check_program(
        "mips",
        4001,
        include_bytes!("mips_shift.S"),
        b"mips shift\n",
        15,
    );
}

#[test]
fn mips_o32_little_endian_shifts_and_rotates() {
    check_program(
        "mipsel",
        4246,
        include_bytes!("mips_shift.S"),
        b"mips shift\n",
        15,
    );
}

#[test]
fn mips_o32_big_endian_conditional_moves() {
    conditional_moves("mips", u32::to_be_bytes);
}

#[test]
fn mips_o32_little_endian_conditional_moves() {
    conditional_moves("mipsel", u32::to_le_bytes);
}

fn conditional_moves(arch: &str, encode: fn(u32) -> [u8; 4]) {
    let source = 0x89ab_4567;
    let mut stdout = Vec::new();
    for zero in [false, true] {
        for dest in [2, 0, 1, 3] {
            for predicate in [0, u32::MAX] {
                let mut row = [source, predicate, 42, 0];
                if dest != 3 && (predicate == 0) == zero {
                    row[dest] = source;
                }
                stdout.extend(row.into_iter().flat_map(encode));
            }
        }
    }
    check_program(arch, 4001, include_bytes!("mips_movcond.S"), &stdout, 0);
}

#[test]
fn mips_o32_big_endian_bitfield_and_shuffle() {
    check_program(
        "mips",
        4001,
        include_bytes!("mips_bitfield.S"),
        b"mips bitfield\n",
        17,
    );
}

#[test]
fn mips_o32_little_endian_bitfield_and_shuffle() {
    check_program(
        "mipsel",
        4246,
        include_bytes!("mips_bitfield.S"),
        b"mips bitfield\n",
        17,
    );
}

#[test]
fn mips_o32_big_endian_hilo() {
    check_program(
        "mips",
        4001,
        include_bytes!("mips_hilo.S"),
        b"mips hilo\n",
        14,
    );
}

#[test]
fn mips_o32_little_endian_hilo() {
    check_program(
        "mipsel",
        4246,
        include_bytes!("mips_hilo.S"),
        b"mips hilo\n",
        14,
    );
}

#[test]
fn mips_o32_big_endian_conditional_traps() {
    check_program(
        "mips",
        4001,
        include_bytes!("mips_trap.S"),
        b"mips trap\n",
        18,
    );
}

#[test]
fn mips_o32_little_endian_conditional_traps() {
    check_program(
        "mipsel",
        4246,
        include_bytes!("mips_trap.S"),
        b"mips trap\n",
        18,
    );
}

#[test]
fn mips_o32_big_endian_branch_likely() {
    check_program(
        "mips",
        4001,
        include_bytes!("mips_likely.S"),
        b"mips likely\n",
        19,
    );
}

#[test]
fn mips_o32_little_endian_branch_likely() {
    check_program(
        "mipsel",
        4246,
        include_bytes!("mips_likely.S"),
        b"mips likely\n",
        19,
    );
}

#[test]
fn mips_o32_big_endian_full_sync() {
    check_program(
        "mips",
        4001,
        include_bytes!("mips_sync.S"),
        b"mips sync\n",
        20,
    );
}

#[test]
fn mips_o32_little_endian_full_sync() {
    check_program(
        "mipsel",
        4246,
        include_bytes!("mips_sync.S"),
        b"mips sync\n",
        20,
    );
}

#[test]
fn mips_o32_big_endian_linked_word() {
    check_program(
        "mips",
        4001,
        include_bytes!("mips_llsc.S"),
        b"mips llsc\n",
        21,
    );
}

#[test]
fn mips_o32_little_endian_linked_word() {
    check_program(
        "mipsel",
        4246,
        include_bytes!("mips_llsc.S"),
        b"mips llsc\n",
        21,
    );
}

#[test]
fn mips_o32_big_endian_integer_alu() {
    check_program(
        "mips",
        4001,
        include_bytes!("mips_alu.S"),
        b"mips alu\n",
        22,
    );
}

#[test]
fn mips_o32_little_endian_integer_alu() {
    check_program(
        "mipsel",
        4246,
        include_bytes!("mips_alu.S"),
        b"mips alu\n",
        22,
    );
}

#[test]
fn mips_o32_big_endian_direct_and_indirect_control() {
    check_program(
        "mips",
        4001,
        include_bytes!("mips_control.S"),
        b"mips control\n",
        23,
    );
}

#[test]
fn mips_o32_little_endian_direct_and_indirect_control() {
    check_program(
        "mipsel",
        4246,
        include_bytes!("mips_control.S"),
        b"mips control\n",
        23,
    );
}

#[test]
fn mips_o32_big_endian_fault_signal() {
    fault_signal("mips");
}

#[test]
fn mips_o32_little_endian_fault_signal() {
    fault_signal("mipsel");
}

#[test]
fn mips_o32_retry_fault() {
    for arch in ["mips", "mipsel"] {
        check_program(arch, 4001, include_bytes!("mips_retry.S"), b"R", 59);
    }
}

fn fault_signal(arch: &str) {
    for exit_nr in [4001, 4246] {
        check_program(
            arch,
            exit_nr,
            include_bytes!("mips_fault_signal.S"),
            b"X",
            48,
        );
    }
}

#[test]
fn mips_o32_big_endian_rt_signal() {
    check_program(
        "mips",
        4001,
        include_bytes!("mips_signal.S"),
        b"mips signal\n",
        26,
    );
}

#[test]
fn mips_o32_little_endian_rt_signal() {
    check_program(
        "mipsel",
        4246,
        include_bytes!("mips_signal.S"),
        b"mips signal\n",
        26,
    );
}

#[test]
fn mips_o32_big_endian_userlocal() {
    check_program(
        "mips",
        4001,
        include_bytes!("mips_tls.S"),
        b"mips tls\n",
        25,
    );
}

#[test]
fn mips_o32_little_endian_userlocal() {
    check_program(
        "mipsel",
        4246,
        include_bytes!("mips_tls.S"),
        b"mips tls\n",
        25,
    );
}

#[test]
fn mips_o32_big_endian_fstat64() {
    check_program(
        "mips",
        4001,
        include_bytes!("mips_stat64.S"),
        b"mips stat64\n",
        24,
    );
}

#[test]
fn mips_o32_little_endian_fstat64() {
    check_program(
        "mipsel",
        4246,
        include_bytes!("mips_stat64.S"),
        b"mips stat64\n",
        24,
    );
}

#[test]
fn mips_o32_big_endian_memory_syscalls() {
    check_memory_syscalls("mips", 4001);
}

#[test]
fn mips_o32_little_endian_memory_syscalls() {
    check_memory_syscalls("mipsel", 4246);
}

pub(super) fn memory_input() -> [u8; 8192] {
    let mut input = [0; 8192];
    input[4096] = b'Z';
    input
}

fn check_memory_syscalls(arch: &str, exit_nr: u32) {
    check_source(
        arch,
        exit_nr,
        include_bytes!("mips_memory_syscalls.S"),
        b"Z",
        38,
        None,
        Some(&memory_input()),
    );
}

#[test]
fn mips_o32_big_endian_open_syscalls() {
    check_open_syscalls("mips", 4001);
}

#[test]
fn mips_o32_little_endian_open_syscalls() {
    check_open_syscalls("mipsel", 4246);
}

fn check_open_syscalls(arch: &str, exit_nr: u32) {
    check_source(
        arch,
        exit_nr,
        include_bytes!("mips_open_syscalls.S"),
        b"file",
        39,
        None,
        Some(b"file"),
    );
}

#[test]
fn mips_o32_big_endian_seek_syscalls() {
    check_seek_syscalls("mips", 4001);
}

#[test]
fn mips_o32_little_endian_seek_syscalls() {
    check_seek_syscalls("mipsel", 4246);
}

fn check_seek_syscalls(arch: &str, exit_nr: u32) {
    check_source(
        arch,
        exit_nr,
        include_bytes!("mips_seek_syscalls.S"),
        b"le",
        40,
        None,
        Some(b"file"),
    );
}

mod file_ioctl {
    fn check(arch: &str, exit_nr: u32) {
        super::check_source(
            arch,
            exit_nr,
            include_bytes!("mips_ioctl.S"),
            b"I",
            43,
            None,
            Some(b"file"),
        );
    }

    #[test]
    fn o32_be() {
        check("mips", 4001);
    }

    #[test]
    fn o32_le() {
        check("mipsel", 4246);
    }
}

mod file_pos {
    fn check(arch: &str, exit_nr: u32) {
        super::check_source(
            arch,
            exit_nr,
            include_bytes!("mips_pos.S"),
            b"Y",
            51,
            None,
            Some(b"file"),
        );
    }

    #[test]
    fn o32_be() {
        check("mips", 4001);
    }

    #[test]
    fn o32_le() {
        check("mipsel", 4246);
    }
}

mod file_dir {
    fn check(arch: &str, exit_nr: u32) {
        super::check_source(
            arch,
            exit_nr,
            include_bytes!("mips_dir.S"),
            b"Y",
            52,
            None,
            Some(b"file"),
        );
    }

    #[test]
    fn o32_be() {
        check("mips", 4001);
    }

    #[test]
    fn o32_le() {
        check("mipsel", 4246);
    }
}

pub(super) fn lifted_command(exe: &std::path::Path, source: &[u8]) -> std::process::Command {
    if source == include_bytes!("mips_mlock_refused.S") {
        let mut command = relift_proc::command("prlimit");
        command.args(["--memlock=0:", "--"]).arg(exe);
        command
    } else {
        relift_proc::command(exe)
    }
}

#[cfg(target_os = "linux")]
mod mlock_refused {
    fn check(arch: &str, exit_nr: u32) {
        super::check_source(
            arch,
            exit_nr,
            include_bytes!("mips_mlock_refused.S"),
            b"Y",
            53,
            None,
            None,
        );
    }

    #[test]
    fn o32_be() {
        check("mips", 4001);
    }

    #[test]
    fn o32_le() {
        check("mipsel", 4246);
    }
}

mod file_vm {
    fn check(arch: &str, exit_nr: u32) {
        super::check_source(
            arch,
            exit_nr,
            include_bytes!("mips_vm.S"),
            b"Y",
            53,
            None,
            Some(&super::memory_input()),
        );
    }

    #[test]
    fn o32_be() {
        check("mips", 4001);
    }

    #[test]
    fn o32_le() {
        check("mipsel", 4246);
    }
}

mod file_poll {
    fn check(arch: &str, exit_nr: u32) {
        super::check_source(
            arch,
            exit_nr,
            include_bytes!("mips_poll.S"),
            b"Y",
            54,
            None,
            Some(b"file"),
        );
    }

    #[test]
    fn o32_be() {
        check("mips", 4001);
    }

    #[test]
    fn o32_le() {
        check("mipsel", 4246);
    }
}

mod file_proc {
    fn check(arch: &str, exit_nr: u32) {
        super::check_source(
            arch,
            exit_nr,
            include_bytes!("mips_proc.S"),
            b"Y",
            55,
            None,
            Some(b"file"),
        );
    }

    #[test]
    fn o32_be() {
        check("mips", 4001);
    }

    #[test]
    fn o32_le() {
        check("mipsel", 4246);
    }
}

mod hard_float {
    #[test]
    fn o32_be() {
        super::check_program("mips", 4001, include_bytes!("mips_fp.S"), b"F", 57);
    }

    #[test]
    fn o32_le() {
        super::check_program("mipsel", 4246, include_bytes!("mips_fp.S"), b"F", 57);
    }
}

mod fpe_signal {
    #[test]
    fn o32_be() {
        super::check_program("mips", 4001, include_bytes!("mips_fpe.S"), b"E", 60);
    }

    #[test]
    fn o32_le() {
        super::check_program("mipsel", 4246, include_bytes!("mips_fpe.S"), b"E", 60);
    }
}

mod process_wait {
    #[test]
    fn o32_be() {
        super::check_program("mips", 4001, include_bytes!("mips_wait.S"), b"W", 61);
    }

    #[test]
    fn o32_le() {
        super::check_program("mipsel", 4246, include_bytes!("mips_wait.S"), b"W", 61);
    }
}

mod socket_io {
    #[test]
    fn o32_be() {
        super::check_program("mips", 4001, include_bytes!("mips_socket.S"), b"S", 62);
    }

    #[test]
    fn o32_le() {
        super::check_program("mipsel", 4246, include_bytes!("mips_socket.S"), b"S", 62);
    }
}

mod file_extra {
    #[test]
    fn o32_be() {
        super::check_program("mips", 4001, include_bytes!("mips_extra.S"), b"Y", 58);
    }

    #[test]
    fn o32_le() {
        super::check_program("mipsel", 4246, include_bytes!("mips_extra.S"), b"Y", 58);
    }
}

mod file_threads {
    #[test]
    fn o32_be() {
        super::check_program("mips", 4001, include_bytes!("mips_threads.S"), b"Y", 56);
    }

    #[test]
    fn o32_le() {
        super::check_program("mipsel", 4246, include_bytes!("mips_threads.S"), b"Y", 56);
    }
}

mod handlers {
    #[test]
    fn o32_be() {
        super::check_program("mips", 4001, include_bytes!("mips_handlers.S"), b"H", 62);
    }

    #[test]
    fn o32_le() {
        super::check_program("mipsel", 4246, include_bytes!("mips_handlers.S"), b"H", 62);
    }
}

mod file_aio {
    #[test]
    fn o32_be() {
        super::check_program("mips", 4001, include_bytes!("mips_aio.S"), b"A", 63);
    }

    #[test]
    fn o32_le() {
        super::check_program("mipsel", 4246, include_bytes!("mips_aio.S"), b"A", 63);
    }
}

mod file_fcntl {
    fn check(arch: &str, exit_nr: u32) {
        super::check_source(
            arch,
            exit_nr,
            include_bytes!("mips_fcntl.S"),
            b"J",
            44,
            None,
            Some(b"file"),
        );
    }

    #[test]
    fn o32_be() {
        check("mips", 4001);
    }

    #[test]
    fn o32_le() {
        check("mipsel", 4246);
    }
}

mod file_stat {
    fn check(arch: &str, exit_nr: u32) {
        super::check_source(
            arch,
            exit_nr,
            include_bytes!("mips_stat.S"),
            b"K",
            45,
            None,
            Some(b"file"),
        );
    }

    #[test]
    fn o32_be() {
        check("mips", 4001);
    }

    #[test]
    fn o32_le() {
        check("mipsel", 4246);
    }
}

mod file_clock {
    fn check(arch: &str, exit_nr: u32) {
        super::check_source(
            arch,
            exit_nr,
            include_bytes!("mips_clock.S"),
            b"L",
            46,
            None,
            Some(b"file"),
        );
    }

    #[test]
    fn o32_be() {
        check("mips", 4001);
    }

    #[test]
    fn o32_le() {
        check("mipsel", 4246);
    }
}

mod file_program {
    fn check(arch: &str, exit_nr: u32) {
        super::check_source(
            arch,
            exit_nr,
            include_bytes!("mips_file.c"),
            b"read: file",
            47,
            Some("-O2"),
            Some(b"file"),
        );
    }

    #[test]
    fn o32_be() {
        check("mips", 4001);
    }

    #[test]
    fn o32_le() {
        check("mipsel", 4246);
    }
}

mod vectors {
    fn check(arch: &str, exit_nr: u32) {
        super::check_source(
            arch,
            exit_nr,
            include_bytes!("mips_vectors.S"),
            b"cdab",
            42,
            None,
            Some(b"abcd"),
        );
    }

    #[test]
    fn o32_be() {
        check("mips", 4001);
    }

    #[test]
    fn o32_le() {
        check("mipsel", 4246);
    }
}

#[test]
fn mips_o32_big_endian_read() {
    check_read("mips", 4001);
}

#[test]
fn mips_o32_little_endian_read() {
    check_read("mipsel", 4246);
}

fn check_read(arch: &str, exit_nr: u32) {
    let input = b"\x80\0\xff\n";
    check_source(
        arch,
        exit_nr,
        include_bytes!("mips_read.S"),
        input,
        37,
        None,
        Some(input),
    );
}

#[test]
fn mips_o32_big_endian_compiled_c() {
    compiled_c("mips", 4001);
}

#[test]
fn mips_o32_little_endian_compiled_c() {
    compiled_c("mipsel", 4246);
}

fn compiled_c(arch: &str, exit_nr: u32) {
    for optimization in ["-O0", "-O2"] {
        check_source(
            arch,
            exit_nr,
            include_bytes!("mips_compiled.c"),
            b"mips compiled C\n",
            17,
            Some(optimization),
            None,
        );
    }
}

fn check_program(arch: &str, exit_nr: u32, assembly: &[u8], stdout: &[u8], code: i32) {
    check_source(arch, exit_nr, assembly, stdout, code, None, None);
}

fn check_source(
    arch: &str,
    exit_nr: u32,
    source_bytes: &[u8],
    stdout: &[u8],
    code: i32,
    optimization: Option<&str>,
    input: Option<&[u8]>,
) {
    let (Some(clang), Some(lld)) = (
        relift_build::find_tool("clang"),
        relift_build::find_tool("ld.lld"),
    ) else {
        assert!(std::env::var_os("RELIFT_TEST_MIPS_REQUIRE_QEMU").is_none());
        relift_build::skip_test("no clang with ld.lld on PATH");
        return;
    };
    static NEXT_FIXTURE: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
    let id = NEXT_FIXTURE.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    let root = super::tiny::scratch(&format!("{arch}-{code}-{id}"));
    let stdin_path = root.join("stdin");
    if let Some(input) = input {
        relift_cache::write_if_changed(&stdin_path, input).unwrap();
    }
    let run = |command: &mut std::process::Command| {
        if input.is_some() {
            command.stdin(std::fs::File::open(&stdin_path).unwrap());
        }
        command.output().unwrap()
    };
    let source = root.join(if optimization.is_some() {
        "start.c"
    } else {
        "start.S"
    });
    let image = root.join("start");
    relift_cache::write_if_changed(&source, source_bytes).unwrap();
    let hard = source_bytes == include_bytes!("mips_fp.S")
        || source_bytes == include_bytes!("mips_fpe.S")
        || source_bytes == include_bytes!("mips_signal.S");
    let target = format!("--target={arch}-linux-gnu");
    let define = format!("-DEXIT_NR={exit_nr}");
    let mut compile_args = vec![
        target.as_str(),
        define.as_str(),
        "-march=mips32r2",
        "-mabi=32",
        if hard { "-mhard-float" } else { "-msoft-float" },
        "-mno-abicalls",
    ];
    if let Some(optimization) = optimization {
        compile_args.extend([optimization, "-ffreestanding", "-G0"]);
    }
    super::link_freestanding(&clang, &lld, &source, &image, &compile_args, &[]);
    let status = Some(code);
    if let Some(qemu) = relift_build::find_tool(&format!("qemu-{arch}")) {
        let aio =
            (source_bytes == include_bytes!("mips_aio.S")).then(|| super::aio_oracle_lock(arch));
        let oracle = run(relift_proc::command("timeout")
            .args(["-k", "10", "10"])
            .arg(qemu)
            .args(["-cpu", if hard { "24Kf" } else { "24Kc" }])
            .current_dir(&root)
            .arg(&image));
        drop(aio);
        let qemu_trap = source_bytes == include_bytes!("mips_fault_signal.S")
            && exit_nr == 4246
            && oracle.stdout == b"Q";
        let qemu_repeat_sc = source_bytes == include_bytes!("mips_llsc.S") && oracle.stdout == b"Q";
        let qemu_sendfile = source_bytes == include_bytes!("mips_poll.S") && oracle.stdout == b"Q";
        if source_bytes == include_bytes!("mips_mlock_refused.S") {
            assert_eq!(oracle.stdout, b"Q", "{oracle:?}");
        } else if source_bytes == include_bytes!("mips_aio.S") && oracle.stdout == b"Q" {
            assert_eq!(stdout, b"A");
        } else if source_bytes == include_bytes!("mips_proc.S") && oracle.stdout == b"Q" {
            assert_eq!(stdout, b"Y");
        } else if !qemu_trap && !qemu_repeat_sc && !qemu_sendfile {
            assert_eq!(oracle.stdout, stdout, "{oracle:?}");
        }
        assert_eq!(oracle.status.code(), status, "{oracle:?}");
    } else {
        assert!(std::env::var_os("RELIFT_TEST_MIPS_REQUIRE_QEMU").is_none());
    }
    let (exe, _) = super::built(
        &root.join("project"),
        &image,
        root.join("cache").to_str().unwrap(),
        (source_bytes == include_bytes!("mips_fpe.S"), false, true),
        None,
    );
    let out = run(lifted_command(&exe, source_bytes)
        .current_dir(&root)
        .env("RELIFT_REPORT_DIR", &root));
    assert_eq!(out.stdout, stdout, "{out:?}");
    assert_eq!(out.status.code(), status, "{out:?}");
    std::fs::remove_dir_all(root).unwrap();
}
