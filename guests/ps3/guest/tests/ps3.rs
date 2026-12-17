//! The first PlayStation 3 program end to end: the SDK sample
//! `hello-spu-simd` (a PPU program that starts an SPU thread, which fills a
//! results block by DMA, and prints it), built by `tests/ps3/build.sh`,
//! lifted one instruction at a time (the Cell PPE profile for the PPU, the
//! SPU model for the SPU) and run on the IR interpreter from its entry
//! descriptor to `sys_process_exit`, under a small LV2: the kernel
//! syscalls and the `sysPrxForUser` imports the program reaches, and the
//! SPU's MFC channels. The text it writes to `/dev_hdd0/tmp/hello_spu_simd.txt`
//! must equal `tests/ps3/expected.txt` (the sample's own announced values;
//! a console recording replaces it).

use std::collections::HashMap;

use relift_cpu_ppc::lift::{Options, SC_TRAP, lift_word};
use relift_cpu_ppc::{Profile, fpcore, regs};
use relift_cpu_spu::fpcore::{FDBL, FEXT};
use relift_cpu_spu::lift::STOP;
use relift_ir::interp::{self, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{Block, Flow};

const PPU_ELF: &[u8] = include_bytes!("ps3/hello_spu_simd.elf");
const SPU_ELF_SYMBOL: &str = "hello_spu_simd_bin";
const IMPORTS: &str = include_str!("ps3/imports.txt");

/// Guest memory in 4 KiB pages; reading or writing an unmapped page faults.
#[derive(Default)]
struct Mem {
    pages: HashMap<u64, Box<[u8; 4096]>>,
}

impl Mem {
    fn map(&mut self, addr: u64, len: u64) {
        for p in (addr >> 12)..=((addr + len.max(1) - 1) >> 12) {
            self.pages.entry(p).or_insert_with(|| Box::new([0; 4096]));
        }
    }

    fn u32(&mut self, addr: u64) -> u32 {
        let mut b = [0; 4];
        self.read(addr, &mut b).expect("mapped");
        u32::from_be_bytes(b)
    }

    fn u64(&mut self, addr: u64) -> u64 {
        let mut b = [0; 8];
        self.read(addr, &mut b).expect("mapped");
        u64::from_be_bytes(b)
    }

    fn put32(&mut self, addr: u64, v: u32) {
        self.write(addr, &v.to_be_bytes()).expect("mapped");
    }

    fn put64(&mut self, addr: u64, v: u64) {
        self.write(addr, &v.to_be_bytes()).expect("mapped");
    }

    fn bytes(&mut self, addr: u64, n: usize) -> Vec<u8> {
        let mut v = vec![0; n];
        self.read(addr, &mut v).expect("mapped");
        v
    }

    fn cstr(&mut self, addr: u64) -> String {
        let mut s = Vec::new();
        loop {
            let b = self.bytes(addr + s.len() as u64, 1)[0];
            if b == 0 {
                return String::from_utf8(s).expect("text");
            }
            s.push(b);
        }
    }
}

impl GuestMemory for Mem {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        for (i, b) in buf.iter_mut().enumerate() {
            let a = addr + i as u64;
            match self.pages.get(&(a >> 12)) {
                Some(p) => *b = p[(a & 0xFFF) as usize],
                None => {
                    return Err(Fault {
                        addr,
                        size: buf.len() as u32,
                        write: false,
                    });
                }
            }
        }
        Ok(())
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        for (i, b) in data.iter().enumerate() {
            let a = addr + i as u64;
            match self.pages.get_mut(&(a >> 12)) {
                Some(p) => p[(a & 0xFFF) as usize] = *b,
                None => {
                    return Err(Fault {
                        addr,
                        size: data.len() as u32,
                        write: true,
                    });
                }
            }
        }
        Ok(())
    }
}

struct PpuRt;

impl Intrinsics for PpuRt {
    fn call(&mut self, name: &'static str, a: &[u128]) -> Result<u128, Error> {
        match name {
            fpcore::FCORE => Ok(fpcore::eval(
                a[0] as u8,
                a[1] as u64,
                a[2] as u64,
                a[3] as u64,
                a[4] as u8,
            )),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

fn be(b: &[u8], off: usize, n: usize) -> u64 {
    b[off..off + n]
        .iter()
        .fold(0, |a, x| (a << 8) | u64::from(*x))
}

/// The loadable segments of a big-endian ELF: (vaddr, file bytes, memsz).
fn segments(elf: &[u8]) -> Vec<(u64, &[u8], u64)> {
    assert_eq!(&elf[..4], b"\x7fELF");
    let wide = elf[4] == 2;
    let (phoff, phentsize, phnum) = if wide {
        (be(elf, 32, 8), be(elf, 54, 2), be(elf, 56, 2))
    } else {
        (be(elf, 28, 4), be(elf, 42, 2), be(elf, 44, 2))
    };
    let mut v = Vec::new();
    for i in 0..phnum as usize {
        let p = phoff as usize + i * phentsize as usize;
        if be(elf, p, 4) != 1 {
            continue;
        }
        let (off, vaddr, filesz, memsz) = if wide {
            (
                be(elf, p + 8, 8),
                be(elf, p + 16, 8),
                be(elf, p + 32, 8),
                be(elf, p + 40, 8),
            )
        } else {
            (
                be(elf, p + 4, 4),
                be(elf, p + 8, 4),
                be(elf, p + 16, 4),
                be(elf, p + 20, 4),
            )
        };
        v.push((vaddr, &elf[off as usize..(off + filesz) as usize], memsz));
    }
    v
}

// ---- the SPU ----

const LS: usize = 0x4_0000;

/// The SPU's channels as LV2 gives them: the MFC command registers, the tag
/// registers, and the outbound mailbox.
struct SpuCh {
    lsa: u32,
    eah: u32,
    eal: u32,
    size: u32,
    tag: u32,
    tag_mask: u32,
    out_mbox: Option<u32>,
    dma: Vec<(bool, u32, u64, u32)>,
}

struct SpuRt<'a> {
    ch: &'a mut SpuCh,
}

impl Intrinsics for SpuRt<'_> {
    fn call(&mut self, name: &'static str, a: &[u128]) -> Result<u128, Error> {
        use relift_cpu_spu::lift::{RCHCNT, RDCH, WRCH};
        let word = |v: u128| (v >> 96) as u32;
        match name {
            FDBL => Ok(relift_cpu_spu::fpcore::eval_double(
                a[0] as u8,
                a[1] as u64,
                a[2] as u64,
                a[3] as u64,
                a[4] as u8,
            )),
            FEXT => Ok(relift_cpu_spu::fpcore::eval(
                a[0] as u8,
                a[1] as u32,
                a[2] as u32,
                a[3] as u32,
                a[4] as u8,
            )),
            WRCH => {
                let v = word(a[1]);
                match a[0] {
                    16 => self.ch.lsa = v,
                    17 => self.ch.eah = v,
                    18 => self.ch.eal = v,
                    19 => self.ch.size = v,
                    20 => self.ch.tag = v,
                    21 => {
                        // MFC_PUT (0x20) and MFC_GET (0x40), completed at once.
                        let put = match v {
                            0x20 => true,
                            0x40 => false,
                            c => panic!("MFC command {c:#x}"),
                        };
                        let ea = (u64::from(self.ch.eah) << 32) | u64::from(self.ch.eal);
                        self.ch.dma.push((put, self.ch.lsa, ea, self.ch.size));
                    }
                    22 => self.ch.tag_mask = v,
                    23 => {}
                    28 => self.ch.out_mbox = Some(v),
                    c => panic!("wrch channel {c}"),
                }
                Ok(0)
            }
            RDCH => match a[0] {
                24 => Ok(u128::from(self.ch.tag_mask) << 96),
                c => panic!("rdch channel {c}"),
            },
            RCHCNT => Ok(1u128 << 96),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

/// Runs an SPU ELF (as the PPU program imported it) with the thread
/// arguments in r3 to r6 until it stops; gives the stop code and the
/// outbound mailbox word.
fn run_spu(elf: &[u8], args: [u64; 4], ppu: &mut Mem) -> (u32, Option<u32>) {
    use relift_cpu_spu::{lift_word, regs};
    let mut ls = vec![0u8; LS];
    for (vaddr, data, _) in segments(elf) {
        ls[vaddr as usize..vaddr as usize + data.len()].copy_from_slice(data);
    }
    let entry = be(elf, 24, 4) as u32;
    let mut mem = interp::FlatMemory { base: 0, bytes: ls };
    let mut st = State::new(regs::regs().len());
    for (i, a) in args.iter().enumerate() {
        st.regs[regs::gpr(3 + i as u8).index()] = u128::from(*a) << 64;
    }
    st.regs[regs::gpr(1).index()] = u128::from(0x3FFF0u32) << 96;
    let mut ch = SpuCh {
        lsa: 0,
        eah: 0,
        eal: 0,
        size: 0,
        tag: 0,
        tag_mask: 0,
        out_mbox: None,
        dma: Vec::new(),
    };
    let mut cache: HashMap<u32, Block> = HashMap::new();
    let mut pc = entry;
    for _ in 0..50_000_000u64 {
        let block = cache.entry(pc).or_insert_with(|| {
            let w = u32::from_be_bytes(mem.bytes[pc as usize..pc as usize + 4].try_into().unwrap());
            let l = lift_word(w, pc).unwrap_or_else(|e| panic!("spu {pc:#07x}: {w:#010x}: {e}"));
            l.block.verify().expect("verifies");
            l.block
        });
        let o = interp::run(block, &mut st, &mut mem, &mut SpuRt { ch: &mut ch })
            .unwrap_or_else(|e| panic!("spu {pc:#07x}: {e}"));
        for (put, lsa, ea, size) in ch.dma.drain(..) {
            let (l, n) = (lsa as usize, size as usize);
            if put {
                ppu.write(ea, &mem.bytes[l..l + n])
                    .expect("DMA to mapped memory");
            } else {
                let b = ppu.bytes(ea, n);
                mem.bytes[l..l + n].copy_from_slice(&b);
            }
        }
        match o.flow {
            Flow::Trap(code) if code & STOP != 0 => return (code & !STOP, ch.out_mbox),
            Flow::Trap(code) => panic!("spu trap {code:#x} at {pc:#07x}"),
            _ => pc = o.next as u32,
        }
    }
    panic!("the SPU did not stop");
}

// ---- LV2 and the PPU ----

const HLE_BASE: u64 = 0x7000_0000;
const DESC_BASE: u64 = 0x7000_1000;
const HLE_EXIT: u64 = HLE_BASE + 0xF00;
const STACK_TOP: u64 = 0xD000_0000;
const HEAP: u64 = 0x3000_0000;

struct SpuThread {
    image: u64,
    args: [u64; 4],
}

struct Lv2 {
    mem: Mem,
    names: Vec<&'static str>,
    heap_next: u64,
    next_id: u32,
    groups: HashMap<u32, Vec<SpuThread>>,
    join: HashMap<u32, (u32, u32)>,
    fds: HashMap<u32, (String, Vec<u8>)>,
    files: HashMap<String, Vec<u8>>,
    tty: Vec<u8>,
    exit: Option<u64>,
    used: Vec<u64>,
}

const SYS_OK: u64 = 0;
const CELL_EBADF: u64 = 0x8001_002B;

impl Lv2 {
    fn id(&mut self) -> u32 {
        self.next_id += 1;
        0x0100_0000 + self.next_id
    }

    /// `sc`: the number in r11, the arguments in r3 to r10, the result in r3.
    fn syscall(&mut self, n: u64, a: [u64; 8]) -> u64 {
        self.used.push(n);
        match n {
            3 | 22 => {
                self.exit = Some(a[0]);
                SYS_OK
            }
            141 => SYS_OK, // sys_timer_usleep
            145 => {
                // sys_time_get_current_time: a fixed time.
                self.mem.put64(a[0], 1_700_000_000);
                self.mem.put64(a[1], 0);
                SYS_OK
            }
            169 => SYS_OK, // sys_spu_initialize
            170 => {
                // sys_spu_thread_group_create(id*, num, prio, attr*)
                let id = self.id();
                self.mem.put32(a[0], id);
                self.groups.insert(id, Vec::new());
                SYS_OK
            }
            172 => {
                // sys_spu_thread_initialize(thread*, group, spu, img*, attr*, arg*)
                let id = self.id();
                self.mem.put32(a[0], id);
                let image = u64::from(self.mem.u32(a[3] + 8));
                let args = [
                    self.mem.u64(a[5]),
                    self.mem.u64(a[5] + 8),
                    self.mem.u64(a[5] + 16),
                    self.mem.u64(a[5] + 24),
                ];
                let g = a[1] as u32;
                assert!(self.groups.contains_key(&g), "group {g:#x}");
                self.groups
                    .get_mut(&g)
                    .unwrap()
                    .push(SpuThread { image, args });
                SYS_OK
            }
            173 => {
                // sys_spu_thread_group_start: runs each thread to its stop.
                let g = a[0] as u32;
                let threads = std::mem::take(self.groups.get_mut(&g).expect("group"));
                let mut status = 0;
                for t in threads {
                    let elf = self.spu_elf(t.image);
                    let (stop, mbox) = run_spu(&elf, t.args, &mut self.mem);
                    assert_eq!(stop, 0x102, "the SPU thread's exit stop");
                    status = mbox.expect("the exit status in the outbound mailbox");
                }
                // The join's cause: every thread exited (2; the group's own exit is 1
                // and a terminated group 4, which the FP probes saw).
                self.join.insert(g, (2, status));
                SYS_OK
            }
            178 => {
                // sys_spu_thread_group_join(group, cause*, status*)
                let (cause, status) = self.join[&(a[0] as u32)];
                self.mem.put32(a[1], cause);
                self.mem.put32(a[2], status);
                SYS_OK
            }
            348 => {
                // sys_memory_allocate(size, flags, addr*)
                let size = (a[0] + 0xFFFF) & !0xFFFF;
                let at = self.heap_next;
                self.heap_next += size;
                self.mem.map(at, size);
                self.mem.put32(a[2], at as u32);
                SYS_OK
            }
            352 => {
                // sys_memory_get_user_memory_size(info*): total, available.
                self.mem.put32(a[0], 0x0D50_0000);
                self.mem.put32(a[0] + 4, 0x0D00_0000);
                SYS_OK
            }
            403 => {
                // sys_tty_write(channel, buf, len, written*)
                let b = self.mem.bytes(a[1], a[2] as usize);
                self.tty.extend_from_slice(&b);
                self.mem.put32(a[3], a[2] as u32);
                SYS_OK
            }
            801 => {
                // sys_fs_open(path, flags, fd*, mode, arg, size)
                let path = self.mem.cstr(a[0]);
                let fd = 3 + self.fds.len() as u32 + self.files.len() as u32;
                self.fds.insert(fd, (path, Vec::new()));
                self.mem.put32(a[2], fd);
                SYS_OK
            }
            803 => {
                // sys_fs_write(fd, buf, size, written*)
                let b = self.mem.bytes(a[1], a[2] as usize);
                let open: Vec<u32> = self.fds.keys().copied().collect();
                self.fds
                    .get_mut(&(a[0] as u32))
                    .unwrap_or_else(|| panic!("write to fd {:#x}, open {open:?}", a[0]))
                    .1
                    .extend(b);
                self.mem.put64(a[3], a[2]);
                SYS_OK
            }
            804 => {
                // sys_fs_close(fd): the program's own file; the C library's
                // exit closes the stdio descriptors too, which are not open.
                match self.fds.remove(&(a[0] as u32)) {
                    Some((path, data)) => {
                        self.files.insert(path, data);
                        SYS_OK
                    }
                    None => CELL_EBADF,
                }
            }
            809 => {
                // sys_fs_fstat(fd, stat*): a regular file (S_IFREG | 0666),
                // the packed 52-byte layout: mode at 0, size at 36, block
                // size at 44.
                self.mem.write(a[1], &[0; 52]).expect("stat");
                self.mem.put32(a[1], 0x81B6);
                self.mem.put64(a[1] + 44, 4096);
                SYS_OK
            }
            818 => {
                // sys_fs_lseek(fd, offset, whence, pos*): files here are
                // written once from the start.
                self.mem.put64(a[3], a[1]);
                SYS_OK
            }
            834 => SYS_OK, // sys_fs_chmod
            n => panic!("syscall {n} is not modelled"),
        }
    }

    /// The SPU ELF a `sys_spu_image_t` points at.
    fn spu_elf(&mut self, at: u64) -> Vec<u8> {
        // The image is the ELF itself: size from its section headers.
        let head = self.mem.bytes(at, 64);
        let shoff = be(&head, 32, 4);
        let shentsize = be(&head, 46, 2);
        let shnum = be(&head, 48, 2);
        self.mem.bytes(at, (shoff + shentsize * shnum) as usize)
    }

    /// A `sysPrxForUser` import, by name: arguments r3 to r10, result r3.
    fn import(&mut self, name: &str, a: [u64; 8]) -> u64 {
        match name {
            "_sys_lwmutex_create"
            | "_sys_lwmutex_destroy"
            | "_sys_lwmutex_lock"
            | "_sys_lwmutex_unlock"
            | "_sys_lwmutex_trylock"
            | "sys_lwmutex_create"
            | "sys_lwmutex_destroy"
            | "sys_lwmutex_lock"
            | "sys_lwmutex_unlock"
            | "sys_lwmutex_trylock" => SYS_OK, // one thread: locks are free
            "sys_process_exit" => {
                self.exit = Some(a[0]);
                SYS_OK
            }
            "sys_ppu_thread_get_id" => {
                self.mem.put64(a[0], 0x0100_0000);
                SYS_OK
            }
            "sys_spu_image_import" => {
                // (img*, src, type): type 1 = user; the entry point and the
                // source address in the image block.
                let src = a[1];
                let entry = self.mem.bytes(src, 64);
                self.mem.put32(a[0], 1);
                self.mem.put32(a[0] + 4, be(&entry, 24, 4) as u32);
                self.mem.put32(a[0] + 8, src as u32);
                self.mem.put32(a[0] + 12, 0);
                SYS_OK
            }
            "sys_spu_image_close" => SYS_OK,
            n => panic!("import {n} is not modelled"),
        }
    }
}

/// Runs the PPU ELF; gives the files it wrote, its tty and its exit status.
struct Run {
    files: HashMap<String, Vec<u8>>,
    tty: Vec<u8>,
    status: u64,
    steps: u64,
    used: Vec<u64>,
}

fn run_ppu() -> Run {
    let mut mem = Mem::default();
    for (vaddr, data, memsz) in segments(PPU_ELF) {
        mem.map(vaddr, memsz);
        mem.write(vaddr, data).expect("segment");
    }
    mem.map(STACK_TOP - 0x10_0000, 0x10_0000);
    mem.map(HLE_BASE, 0x1000);
    mem.map(DESC_BASE, 0x1000);
    // Import binding: the PRX parameter segment (type 0x60000002) points at
    // the library stub list; each function stub slot gets the address of a
    // descriptor whose code is the shim address of that import.
    let names: Vec<&'static str> = IMPORTS.lines().collect();
    let phoff = be(PPU_ELF, 32, 8) as usize;
    let phnum = be(PPU_ELF, 56, 2) as usize;
    let mut stubs = None;
    for i in 0..phnum {
        let p = phoff + i * 56;
        if be(PPU_ELF, p, 4) == 0x6000_0002 {
            stubs = Some(be(PPU_ELF, p + 16, 8));
        }
    }
    let param = stubs.expect("PT_PROC_PRX_PARAM");
    let (stub_start, stub_end) = (
        u64::from(mem.u32(param + 24)),
        u64::from(mem.u32(param + 28)),
    );
    let mut slot_names = 0;
    let mut at = stub_start;
    while at < stub_end {
        let size = u64::from(mem.bytes(at, 1)[0]);
        let nfunc = u64::from(mem.u32(at + 4) & 0xFFFF);
        let table = u64::from(mem.u32(at + 24));
        for i in 0..nfunc {
            let desc = DESC_BASE + 8 * (slot_names + i);
            mem.put32(desc, (HLE_BASE + 4 * (slot_names + i)) as u32);
            mem.put32(desc + 4, 0);
            mem.put32(table + 4 * i, desc as u32);
        }
        slot_names += nfunc;
        at += size;
    }
    assert_eq!(slot_names as usize, names.len(), "one name per import");

    let mut st = State::new(regs::regs().len());
    let desc = be(PPU_ELF, 24, 8);
    let mut pc = u64::from(mem.u32(desc));
    st.regs[regs::gpr(2).index()] = u128::from(mem.u32(desc + 4));
    st.regs[regs::gpr(1).index()] = u128::from(STACK_TOP - 0x1000);
    st.regs[regs::LR.index()] = u128::from(HLE_EXIT);
    let opts = Options::new(Profile::CellPpe);
    let mut cache: HashMap<u64, Block> = HashMap::new();
    let mut lv2 = Lv2 {
        mem,
        names,
        heap_next: HEAP,
        next_id: 0,
        groups: HashMap::new(),
        join: HashMap::new(),
        fds: HashMap::new(),
        files: HashMap::new(),
        tty: Vec::new(),
        exit: None,
        used: Vec::new(),
    };
    let reg = |st: &State, n: u8| st.regs[regs::gpr(n).index()] as u64;
    let mut steps = 0u64;
    while lv2.exit.is_none() {
        steps += 1;
        assert!(steps < 400_000_000, "no exit after {steps} instructions");
        if (HLE_BASE..HLE_BASE + 0x1000).contains(&pc) {
            let r3 = if pc == HLE_EXIT {
                lv2.exit = Some(reg(&st, 3));
                break;
            } else {
                let name = lv2.names[((pc - HLE_BASE) / 4) as usize];
                let mut a = [0u64; 8];
                for (i, v) in a.iter_mut().enumerate() {
                    *v = reg(&st, 3 + i as u8);
                }
                lv2.import(name, a)
            };
            st.regs[regs::gpr(3).index()] = u128::from(r3);
            pc = st.regs[regs::LR.index()] as u64;
            continue;
        }
        let block = match cache.get(&pc) {
            Some(b) => b,
            None => {
                let mut w = [0u8; 4];
                lv2.mem
                    .read(pc, &mut w)
                    .unwrap_or_else(|f| panic!("fetch {pc:#x}: {f:?}"));
                let l = lift_word(u32::from_be_bytes(w), pc, &opts)
                    .unwrap_or_else(|e| panic!("{pc:#x}: {e}"));
                l.block.verify().expect("verifies");
                cache.entry(pc).or_insert(l.block)
            }
        };
        let o = interp::run(block, &mut st, &mut lv2.mem, &mut PpuRt)
            .unwrap_or_else(|e| panic!("{pc:#x}: {e}"));
        if o.flow == Flow::Trap(SC_TRAP) {
            let mut a = [0u64; 8];
            for (i, v) in a.iter_mut().enumerate() {
                *v = reg(&st, 3 + i as u8);
            }
            let r = lv2.syscall(reg(&st, 11), a);
            st.regs[regs::gpr(3).index()] = u128::from(r);
        }
        pc = o.next;
    }
    Run {
        files: lv2.files,
        tty: lv2.tty,
        status: lv2.exit.unwrap(),
        steps,
        used: lv2.used,
    }
}

#[test]
fn the_ps3_fixture_does_not_embed_a_home_directory() {
    for prefix in [b"/home/".as_slice(), b"/Users/"] {
        assert!(!PPU_ELF.windows(prefix.len()).any(|window| window == prefix));
    }
}

#[test]
fn hello_spu_simd_writes_what_its_spu_computed() {
    let Run {
        files,
        tty,
        status,
        steps,
        ..
    } = run_ppu();
    let out = files
        .get("/dev_hdd0/tmp/hello_spu_simd.txt")
        .unwrap_or_else(|| panic!("no output file; files {:?}, tty {:?}", files.keys(), tty));
    let text = String::from_utf8(out.clone()).expect("text");
    eprintln!("{text}\nexit {status} after {steps} instructions");
    assert_eq!(status, 0);
    assert_eq!(text, expected());
    let _ = SPU_ELF_SYMBOL;
}

/// The output the sample's own headings announce, from the SDK sample's
/// source (each section says what it expects): the float lanes
/// {1, 1.5, 2, 2.5}, and so on. A recording from a console replaces this
/// when it exists.
fn expected() -> String {
    include_str!("ps3/expected.txt").to_string()
}

/// The syscalls the shim answers: `ps3/lv2-syscalls.md` marks exactly these
/// as modelled.
const MODELLED: &[u64] = &[
    3, 22, 141, 145, 169, 170, 172, 173, 178, 348, 352, 403, 801, 803, 804, 809, 818, 834,
];

#[test]
fn the_syscall_table_lists_what_the_shim_models() {
    let doc = include_str!("ps3/lv2-syscalls.md");
    let rows: Vec<(u64, &str)> = doc
        .lines()
        .filter_map(|l| {
            let c: Vec<&str> = l.split('|').map(str::trim).collect();
            let n = c.get(1)?.parse().ok()?;
            Some((n, *c.get(6)?))
        })
        .collect();
    assert_eq!(rows.len(), 755, "the wiki's 755 numbered syscalls");
    let doc_modelled: Vec<u64> = rows
        .iter()
        .filter(|(_, s)| s.starts_with("modelled"))
        .map(|r| r.0)
        .collect();
    assert_eq!(doc_modelled, MODELLED);
    for n in run_ppu().used {
        assert!(MODELLED.contains(&n), "syscall {n} ran but is not listed");
    }
}
