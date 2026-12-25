//! The lifted register machine on the IR interpreter against the host JVM:
//! each case of `tests/fixtures/cases.jsonl` is a method of
//! `tests/fixtures/java/ops/Ops.java`, its arguments and its result as
//! the JVM computed them (`tests/fixtures/build.sh`). The method's code
//! (`methods.tsv`, from `ops.dex`) runs instruction by instruction from
//! the lifted blocks, and the result must be bit-exact; any NaN matches
//! Java's canonical NaN, whose payload Java does not define.

use std::collections::HashMap;

use relift_cpu_dalvik::{TRAP_DIV_ZERO, lift, regs};
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};
use relift_ir::{Block, Flow};

const BASE: u64 = 0x1000;

struct Host;

impl Intrinsics for Host {
    fn call(&mut self, name: &'static str, a: &[u128]) -> Result<u128, Error> {
        match name {
            "rl_j_frem" => Ok(u128::from(
                (f32::from_bits(a[0] as u32) % f32::from_bits(a[1] as u32)).to_bits(),
            )),
            "rl_j_drem" => Ok(u128::from(
                (f64::from_bits(a[0] as u64) % f64::from_bits(a[1] as u64)).to_bits(),
            )),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

struct Method {
    registers: u16,
    ins: u16,
    code: Vec<u16>,
    blocks: HashMap<u64, Block>,
}

enum End {
    Value(u128),
    DivZero,
}

impl Method {
    fn run(&mut self, name: &str, args: &[String]) -> End {
        let file = regs::frame(self.registers);
        let mut st = State::new(file.len());
        let mut r = (self.registers - self.ins) as usize;
        for a in args {
            let v = u64::from_str_radix(a, 16).unwrap();
            st.regs[r] = u128::from(v as u32);
            r += 1;
            if a.len() == 16 {
                st.regs[r] = u128::from((v >> 32) as u32);
                r += 1;
            }
        }
        assert_eq!(r, self.registers as usize, "argument words");
        let mut mem = FlatMemory {
            base: 0,
            bytes: Vec::new(),
        };
        let mut pc = BASE;
        for _ in 0..1_000_000 {
            if !self.blocks.contains_key(&pc) {
                let at = ((pc - BASE) / 2) as usize;
                let l = lift(&self.code, at, pc, self.registers)
                    .unwrap_or_else(|e| panic!("lift at {at:#06x}: {e}"));
                self.blocks.insert(pc, l.block);
            }
            let out = interp::run(&self.blocks[&pc], &mut st, &mut mem, &mut Host)
                .unwrap_or_else(|e| panic!("run at {pc:#x}: {e}"));
            match out.flow {
                Flow::Return => return End::Value(st.regs[regs::res(self.registers).index()]),
                Flow::Trap(TRAP_DIV_ZERO) => return End::DivZero,
                Flow::Trap(c) => panic!("trap {c} at {pc:#x}"),
                _ => pc = out.next,
            }
        }
        panic!(
            "{name}({}): no return after a million blocks, at {pc:#x}",
            args.join(", ")
        );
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
fn lifted_ops_match_the_jvm() {
    let root = concat!(env!("CARGO_MANIFEST_DIR"), "/tests/fixtures");
    let tsv = std::fs::read_to_string(format!("{root}/methods.tsv")).unwrap();
    let mut methods: HashMap<String, Method> = HashMap::new();
    for l in tsv.lines() {
        let f: Vec<&str> = l.split('\t').collect();
        let code = f[3]
            .split(' ')
            .map(|w| u16::from_str_radix(w, 16).unwrap())
            .collect();
        methods.insert(
            f[0].to_string(),
            Method {
                registers: f[1].parse().unwrap(),
                ins: f[2].parse().unwrap(),
                code,
                blocks: HashMap::new(),
            },
        );
    }
    let cases = std::fs::read_to_string(format!("{root}/cases.jsonl")).unwrap();
    let (mut n, mut bad) = (0usize, Vec::new());
    let mut seen = std::collections::BTreeSet::new();
    for line in cases.lines() {
        let name = field(line, "m");
        let args: Vec<String> = field(line, "a")
            .split(',')
            .filter(|s| !s.is_empty())
            .map(|s| s.trim_matches('"').to_string())
            .collect();
        let want = field(line, "r");
        let m = methods
            .get_mut(name)
            .unwrap_or_else(|| panic!("{name} is not in methods.tsv"));
        n += 1;
        seen.insert(name.to_string());
        let got = match m.run(name, &args) {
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
                "{name}({}) = {got}, the JVM {want}",
                args.join(", ")
            ));
        }
    }
    eprintln!("{n} cases over {} methods", seen.len());
    assert!(
        n > 2000 && seen.len() > 100,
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
