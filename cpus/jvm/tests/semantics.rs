//! The lifted stack machine on the IR interpreter against the host JVM:
//! each case of `tests/fixtures/cases.jsonl` is a public static method of
//! `ops.Ops` or `ops.Objs`, its arguments and its result as OpenJDK 21
//! computed them (`tests/fixtures/build.sh`). The method runs block by
//! block from the lifted instructions of both class versions (45 and 48),
//! with calls, objects, fields and arrays going through a test runtime of
//! the `rl_j_*` calls the lifter emits and a fake resolver; the result
//! must be bit-exact, and any NaN matches any NaN, since Java leaves the
//! NaN payload open.

use std::cell::RefCell;
use std::collections::HashMap;
use std::rc::Rc;

use relift_cpu_jvm::{CONT, Frame, TRAP_DIV_ZERO, depths, lift, regs};
use relift_cpu_jvm_testkit::{Classes, Fake, Ids, LIBRARY, method_addr};
use relift_ir::interp::{self, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{Block, Flow};

const HEAP: u64 = 0x1_0000;
const MEM: usize = 1 << 22;

#[derive(Clone)]
struct Mem(Rc<RefCell<Vec<u8>>>);

impl GuestMemory for Mem {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        let m = self.0.borrow();
        let a = addr as usize;
        match m.get(a..a + buf.len()) {
            Some(s) => {
                buf.copy_from_slice(s);
                Ok(())
            }
            None => Err(Fault {
                addr,
                size: buf.len() as u32,
                write: false,
            }),
        }
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut m = self.0.borrow_mut();
        let a = addr as usize;
        match m.get_mut(a..a + data.len()) {
            Some(s) => {
                s.copy_from_slice(data);
                Ok(())
            }
            None => Err(Fault {
                addr,
                size: data.len() as u32,
                write: true,
            }),
        }
    }
}

struct Host<'a> {
    ids: &'a Ids,
    mem: Mem,
    next: u64,
}

impl Host<'_> {
    fn rd(&self, at: u64, n: usize) -> u64 {
        let m = self.mem.0.borrow();
        let mut b = [0u8; 8];
        b[..n].copy_from_slice(&m[at as usize..at as usize + n]);
        u64::from_le_bytes(b)
    }

    fn wr(&self, at: u64, n: usize, v: u64) {
        let mut m = self.mem.0.borrow_mut();
        m[at as usize..at as usize + n].copy_from_slice(&v.to_le_bytes()[..n]);
    }

    fn alloc(&mut self, bytes: u64) -> Result<u64, Error> {
        let r = self.next;
        self.next += bytes.div_ceil(8) * 8;
        if self.next as usize > MEM {
            return Err(Error::UnknownIntrinsic("the test heap is full"));
        }
        Ok(r)
    }

    fn array(&mut self, len: u128) -> Result<u128, Error> {
        let n = len as u32 as i32;
        if !(0..0x1_0000).contains(&n) {
            return Err(Error::UnknownIntrinsic("an array length out of range"));
        }
        let r = self.alloc(8 + 8 * n as u64)?;
        self.wr(r, 4, n as u64);
        Ok(u128::from(r))
    }

    fn multi(&mut self, name: &str, lens: &[u128]) -> Result<u128, Error> {
        let a = self.array(lens[0])?;
        if lens.len() > 1 && name.len() > 1 {
            for i in 0..lens[0] as u64 {
                let inner = self.multi(&name[1..], &lens[1..])?;
                self.wr(a as u64 + 8 + 4 * i, 4, inner as u64);
            }
        }
        Ok(a)
    }
}

impl Intrinsics for Host<'_> {
    fn call(&mut self, name: &'static str, a: &[u128]) -> Result<u128, Error> {
        match name {
            "rl_j_frem" => Ok(u128::from(
                (f32::from_bits(a[0] as u32) % f32::from_bits(a[1] as u32)).to_bits(),
            )),
            "rl_j_drem" => Ok(u128::from(
                (f64::from_bits(a[0] as u64) % f64::from_bits(a[1] as u64)).to_bits(),
            )),
            "rl_j_new" => Ok(u128::from(self.alloc(8 + 8 * 64)?)),
            "rl_j_class_init" | "rl_j_pending" => Ok(0),
            "rl_j_array_new" => self.array(a[1]),
            "rl_j_array_new_multi" => {
                let name = self.ids.class_name(a[0] as u32);
                self.multi(&name, &a[2..2 + a[1] as usize])
            }
            "rl_j_array_length" => Ok(u128::from(self.rd(a[0] as u64, 4))),
            "rl_j_element" => {
                let n = self.rd(a[0] as u64, 4);
                if a[0] == 0 || a[1] as u64 >= n {
                    return Err(Error::UnknownIntrinsic("an element out of bounds"));
                }
                Ok(a[0] + 8 + a[1] * a[2])
            }
            "rl_j_astore_ref" => {
                let n = self.rd(a[0] as u64, 4);
                if a[1] as u64 >= n {
                    return Err(Error::UnknownIntrinsic("an element out of bounds"));
                }
                self.wr(a[0] as u64 + 8 + 4 * a[1] as u64, 4, a[2] as u64);
                Ok(0)
            }
            "rl_j_vcall_target" => Ok(u128::from(method_addr(a[1] as usize))),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

struct Ctx<'a> {
    classes: &'a Classes,
    ids: &'a Ids,
    blocks: HashMap<u64, Block>,
    meta: HashMap<usize, relift_cpu_jvm::Depths>,
}

enum End {
    Value(u128),
    DivZero,
}

impl Ctx<'_> {
    fn method_at(&self, pc: u64) -> usize {
        (((pc & !CONT) / 0x10_0000) - 1) as usize
    }

    fn block(&mut self, pc: u64) -> &Block {
        if !self.blocks.contains_key(&pc) {
            let i = self.method_at(pc);
            let m = &self.classes.methods[i];
            let fake = Fake::new(self.classes, self.ids, &m.file);
            let d = self.meta.entry(i).or_insert_with(|| {
                depths(&m.code, m.max_stack, &fake, &m.handlers, None)
                    .unwrap_or_else(|e| panic!("{} {}{}: {e}", m.file, m.name, m.desc))
            });
            let at = ((pc & !CONT) - method_addr(i)) as usize;
            let depth = d
                .get(at)
                .unwrap_or_else(|| panic!("{}: no depth at {at}", m.name));
            let frame = Frame {
                locals: m.max_locals,
                stack: m.max_stack,
            };
            let l = lift(&m.code, at, pc, frame, depth, &fake)
                .unwrap_or_else(|e| panic!("{} {} at {at}: {e}", m.file, m.name));
            if let (Some(c), Flow::Call { ret }) = (l.cont, l.block.exit.flow) {
                self.blocks.insert(ret, c);
            }
            self.blocks.insert(pc, l.block);
        }
        &self.blocks[&pc]
    }

    fn state(&self, i: usize) -> State {
        let m = &self.classes.methods[i];
        State::new(regs::frame(m.max_locals, m.max_stack).len())
    }

    fn run(&mut self, entry: usize, args: &[String]) -> End {
        let mut st = self.state(entry);
        let mut r = 0;
        for a in args {
            let v = u64::from_str_radix(a, 16).unwrap();
            st.regs[r] = u128::from(v as u32);
            r += 1;
            if a.len() == 16 {
                st.regs[r] = u128::from((v >> 32) as u32);
                r += 1;
            }
        }
        let mem = Mem(Rc::new(RefCell::new(vec![0; MEM])));
        let mut host = Host {
            ids: self.ids,
            mem: mem.clone(),
            next: HEAP,
        };
        let mut frames: Vec<(usize, State, u64)> = Vec::new();
        let mut cur = entry;
        let mut pc = method_addr(entry);
        for _ in 0..2_000_000 {
            let block = self.block(pc).clone();
            let out = interp::run(&block, &mut st, &mut mem.clone(), &mut host)
                .unwrap_or_else(|e| panic!("run at {pc:#x}: {e}"));
            match out.flow {
                Flow::Return => {
                    let m = &self.classes.methods[cur];
                    let v = st.regs[regs::res(m.max_locals, m.max_stack).index()];
                    let Some((c, mut s, ret)) = frames.pop() else {
                        return End::Value(v);
                    };
                    let cm = &self.classes.methods[c];
                    s.regs[regs::res(cm.max_locals, cm.max_stack).index()] = v;
                    cur = c;
                    st = s;
                    pc = ret;
                }
                Flow::Trap(TRAP_DIV_ZERO) => return End::DivZero,
                Flow::Trap(c) => panic!("trap {c} at {pc:#x}"),
                Flow::Call { ret } => {
                    let call = {
                        let m = &self.classes.methods[cur];
                        let fake = Fake::new(self.classes, self.ids, &m.file);
                        let at = (pc - method_addr(cur)) as usize;
                        let d = self.meta[&cur].get(at).unwrap();
                        let frame = Frame {
                            locals: m.max_locals,
                            stack: m.max_stack,
                        };
                        lift(&m.code, at, pc, frame, d, &fake)
                            .unwrap()
                            .call
                            .unwrap()
                    };
                    let m = &self.classes.methods[cur];
                    let base = m.max_locals as usize + call.args_at as usize;
                    let argv: Vec<u128> = st.regs[base..base + call.args as usize].to_vec();
                    if out.next == LIBRARY {
                        pc = ret;
                        if ret & CONT != 0 {
                            panic!("a library call with a result at {pc:#x}");
                        }
                        continue;
                    }
                    let callee = self.method_at(out.next);
                    let mut s = self.state(callee);
                    s.regs[..argv.len()].copy_from_slice(&argv);
                    frames.push((cur, std::mem::replace(&mut st, s), ret));
                    cur = callee;
                    pc = out.next;
                }
                Flow::Jump => pc = out.next,
            }
        }
        panic!("no return after two million blocks, at {pc:#x}");
    }
}

fn field<'a>(line: &'a str, key: &str) -> &'a str {
    let k = format!("\"{key}\":");
    let at = line.find(&k).unwrap() + k.len();
    let rest = &line[at..];
    if rest.starts_with('[') {
        &rest[1..rest.find(']').unwrap()]
    } else {
        rest[1..].split('"').next().unwrap()
    }
}

fn is_nan(bits: u128, hex: usize) -> bool {
    if hex == 8 {
        f32::from_bits(bits as u32).is_nan()
    } else {
        f64::from_bits(bits as u64).is_nan()
    }
}

#[test]
fn lifted_methods_match_the_jvm() {
    let classes = relift_cpu_jvm_testkit::classes();
    let ids = Ids::default();
    let mut ctx = Ctx {
        classes: &classes,
        ids: &ids,
        blocks: HashMap::new(),
        meta: HashMap::new(),
    };
    let cases =
        std::fs::read_to_string(format!("{}/cases.jsonl", relift_cpu_jvm_testkit::root())).unwrap();
    let (mut n, mut bad) = (0usize, Vec::new());
    let mut seen = std::collections::BTreeSet::new();
    for version in ["v1.1", "v1.4"] {
        for line in cases.lines() {
            let cls = field(line, "c");
            let name = field(line, "m");
            let args: Vec<String> = field(line, "a")
                .split(',')
                .filter(|s| !s.is_empty())
                .map(|s| s.trim_matches('"').to_string())
                .collect();
            let want = field(line, "r");
            let file = format!("{version}/{cls}");
            let entry = classes
                .methods
                .iter()
                .position(|m| m.file == file && m.name == name)
                .unwrap_or_else(|| panic!("{file}.{name} is not in classes.tsv"));
            n += 1;
            seen.insert(format!("{cls}.{name}"));
            let got = match ctx.run(entry, &args) {
                End::DivZero => "div0".to_string(),
                End::Value(v) if want.len() == 8 => format!("{:08x}", v as u32),
                End::Value(v) => format!("{:016x}", v as u64),
            };
            let nan_ok = want != "div0"
                && got != "div0"
                && is_nan(u128::from_str_radix(want, 16).unwrap(), want.len())
                && is_nan(u128::from_str_radix(&got, 16).unwrap(), want.len());
            if got != want && !nan_ok {
                bad.push(format!(
                    "{file}.{name}({}) = {got}, the JVM {want}",
                    args.join(", ")
                ));
            }
        }
    }
    eprintln!("{n} cases over {} methods", seen.len());
    assert!(
        n > 18000 && seen.len() >= 108,
        "control: {n} cases, {} methods",
        seen.len()
    );
    assert!(
        bad.is_empty(),
        "{} of {n} differ:\n{}",
        bad.len(),
        bad[..bad.len().min(40)].join("\n")
    );
}
