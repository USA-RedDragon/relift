use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_cpu_x86_v30mz::{BUS, HALF, Options, Profile, lift_bytes_for, regs};
use relift_ir::interp::{self, Error, Fault, GuestMemory, Intrinsics, NoDevices, State};
use relift_ir::{Flow, IoMap, Reg};

const REGS: [Reg; 12] = [
    regs::AX,
    regs::BX,
    regs::CX,
    regs::DX,
    regs::CS,
    regs::SS,
    regs::DS,
    regs::ES,
    regs::SP,
    regs::BP,
    regs::SI,
    regs::DI,
];
const NAMES: [&str; 14] = [
    "AX", "BX", "CX", "DX", "CS", "SS", "DS", "ES", "SP", "BP", "SI", "DI", "IP", "FLAGS",
];
const CS: usize = 4;
const IP: usize = 12;
const FLAGS: usize = 13;
const ADDRESS_MASK: u64 = 0xF_FFFF;
const EMBEDDED: &str = include_str!("data/v30-hardware.tsv");
type Registers = [u16; NAMES.len()];

#[derive(Clone, Default)]
struct Ram(BTreeMap<u64, u8>);

impl GuestMemory for Ram {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        let fault = Fault {
            addr,
            size: u32::try_from(buf.len()).unwrap(),
            write: false,
        };
        if addr > ADDRESS_MASK {
            return Err(fault);
        }
        for (i, byte) in buf.iter_mut().enumerate() {
            let at = (addr + i as u64) & ADDRESS_MASK;
            *byte = *self.0.get(&at).ok_or(fault)?;
        }
        Ok(())
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        if addr > ADDRESS_MASK {
            return Err(Fault {
                addr,
                size: u32::try_from(data.len()).unwrap(),
                write: true,
            });
        }
        for (i, &byte) in data.iter().enumerate() {
            self.0.insert((addr + i as u64) & ADDRESS_MASK, byte);
        }
        Ok(())
    }
}

struct Calls;

impl Intrinsics for Calls {
    fn call(&mut self, name: &'static str, _args: &[u128]) -> Result<u128, Error> {
        if name == BUS {
            Ok(0)
        } else {
            Err(Error::UnknownIntrinsic(name))
        }
    }
}

struct Case<'a> {
    id: &'a str,
    mode: &'a str,
    steps: usize,
    bytes: Vec<u8>,
    initial: Registers,
    expected: Registers,
    mask: Registers,
    ram: Ram,
    final_ram: Ram,
}

fn words(text: &str) -> Registers {
    assert!(text.is_ascii() && text.len() == NAMES.len() * 4);
    std::array::from_fn(|i| u16::from_str_radix(&text[4 * i..4 * i + 4], 16).unwrap())
}

fn memory(text: &str) -> Ram {
    if text == "-" {
        return Ram::default();
    }
    let mut ram = BTreeMap::new();
    for cell in text.split(',') {
        let (addr, byte) = cell.split_once('=').expect("address=value");
        let addr = u64::from_str_radix(addr, 16).unwrap();
        let byte = u8::from_str_radix(byte, 16).unwrap();
        assert!(addr <= ADDRESS_MASK && ram.insert(addr, byte).is_none());
    }
    Ram(ram)
}

fn fixture(text: &str) -> Vec<Case<'_>> {
    let mut lines = text.lines();
    let count: usize = lines
        .next()
        .and_then(|line| line.strip_prefix("v30-sst-1\t"))
        .expect("v30-sst-1 roster header")
        .parse()
        .expect("row count");
    let mut seen = BTreeSet::new();
    let cases: Vec<_> = lines
        .map(|line| {
            let fields: Vec<_> = line.split('\t').collect();
            let [id, mode, steps, bytes, initial, expected, mask, ram, delta] = fields.as_slice()
            else {
                panic!("invalid fixture row: {line}");
            };
            let (archive_index, hash) = id.rsplit_once(':').expect("archive:index:HASH");
            let (archive, index) = archive_index.rsplit_once(':').expect("archive:index");
            assert!(archive.ends_with(".MOO.gz") && index.parse::<usize>().is_ok());
            assert!(hash.len() == 40 && hash.bytes().all(|ch| ch.is_ascii_hexdigit()));
            assert!(seen.insert(*id), "duplicate row: {id}");
            assert!(
                *mode == "run"
                    || mode
                        .split('+')
                        .all(|reason| matches!(reason, "io" | "exception" | "prefetch")),
                "{id}: unknown replay mode {mode}"
            );
            let steps: usize = steps.parse().unwrap();
            assert!(steps > 0 && bytes.is_ascii() && bytes.len().is_multiple_of(2));
            let bytes: Vec<_> = (0..bytes.len())
                .step_by(2)
                .map(|i| u8::from_str_radix(&bytes[i..i + 2], 16).unwrap())
                .collect();
            assert!(bytes.len() >= steps);
            let ram = memory(ram);
            let mut final_ram = ram.clone();
            final_ram.0.extend(memory(delta).0);
            Case {
                id,
                mode,
                steps,
                bytes,
                initial: words(initial),
                expected: words(expected),
                mask: words(mask),
                ram,
                final_ram,
            }
        })
        .collect();
    assert_ne!(count, 0, "empty fixture");
    assert_eq!(cases.len(), count, "incomplete fixture");
    cases
}

fn execute(case: &Case<'_>, options: &Options) -> Result<(), String> {
    let mut state = State::new(Profile::V30.regs().len());
    let mut ram = case.ram.clone();
    for (r, value) in REGS.into_iter().zip(case.initial) {
        state.regs[r.index()] = u128::from(value);
    }
    for (bit, r) in regs::PSW_BITS.into_iter().rev().enumerate() {
        if let Some(r) = r {
            state.regs[r.index()] = u128::from((case.initial[FLAGS] >> bit) & 1);
        }
    }
    let mut pc = (u64::from(case.initial[CS]) << 16) | u64::from(case.initial[IP]);
    let mut bytes = case.bytes.as_slice();
    for _ in 0..case.steps {
        for (offset, byte) in bytes.iter().enumerate() {
            let ip = ((pc & 0xffff) + offset as u64) & 0xffff;
            let addr = (((pc >> 16) << 4) + ip) & ADDRESS_MASK;
            if ram.0.get(&addr) != Some(byte) {
                return Err(format!(
                    "captured code byte {byte:02x} differs from RAM at {addr:05x}"
                ));
            }
        }
        let lift = |at| {
            let lifted = lift_bytes_for(Profile::V30, bytes, at, options)
                .map_err(|err| format!("lift at {at:#x}: {err}"))?;
            lifted
                .block
                .verify()
                .map_err(|err| format!("IR at {at:#x}: {err}"))?;
            Ok::<_, String>(lifted)
        };
        let entry = lift(pc)?;
        let len = usize::try_from(entry.len).unwrap();
        if len == 0 || len > bytes.len() {
            return Err(format!(
                "decoded length {len} from {} remaining bytes",
                bytes.len()
            ));
        }
        let after = (pc & !0xffff) | ((pc + len as u64) & 0xffff);
        let mut continuation = None;
        let mut at = pc;
        for _ in 0..=(2 * u32::from(u16::MAX) + 1) {
            let block = if at == pc {
                &entry.block
            } else {
                if continuation.is_none() {
                    continuation = Some(lift(at)?);
                }
                &continuation.as_ref().unwrap().block
            };
            let outcome =
                interp::run_verified(block, &mut state, &mut ram, &mut Calls, &mut NoDevices)
                    .map_err(|err| format!("IR execution at {at:#x}: {err}"))?;
            if outcome.flow != Flow::Jump || outcome.resume.is_some() {
                return Err(format!("unexpected transfer at {at:#x}: {outcome:?}"));
            }
            at = outcome.next;
            if at == after {
                break;
            }
            if at != pc && at != (pc | HALF) {
                return Err(format!(
                    "unexpected exit {at:#x}, expected {after:#x} or a repeat"
                ));
            }
        }
        if at != after {
            return Err(format!(
                "repeat did not reach its next instruction at {after:#x}"
            ));
        }
        pc = at;
        bytes = &bytes[len..];
    }
    if !bytes.is_empty() {
        return Err(format!("{} unconsumed instruction bytes", bytes.len()));
    }
    let mut actual = [0; NAMES.len()];
    for (slot, r) in actual.iter_mut().zip(REGS) {
        *slot = u16::try_from(state.regs[r.index()]).unwrap();
    }
    actual[IP] = u16::try_from(pc & 0xffff).unwrap();
    actual[FLAGS] = 0x7002;
    for (bit, r) in regs::PSW_BITS.into_iter().rev().enumerate() {
        if let Some(r) = r {
            actual[FLAGS] |= u16::try_from(state.regs[r.index()]).unwrap() << bit;
        }
    }
    let mut mismatch = String::new();
    for (i, name) in NAMES.iter().enumerate() {
        let mask = case.mask[i];
        let expected = case.expected[i];
        if (actual[i] ^ expected) & mask != 0 {
            let _ = write!(
                mismatch,
                " {name}={:04x}, expected {expected:04x} (mask {mask:04x});",
                actual[i]
            );
        }
    }
    for (addr, expected) in &case.final_ram.0 {
        let actual = ram.0.get(addr);
        if actual != Some(expected) {
            let _ = write!(
                mismatch,
                " RAM[{addr:05x}]={actual:02x?}, expected {expected:02x};"
            );
            break;
        }
    }
    if let Some((addr, value)) = ram
        .0
        .iter()
        .find(|(addr, _)| !case.final_ram.0.contains_key(*addr))
    {
        let _ = write!(mismatch, " unrecorded RAM write {addr:05x}={value:02x};");
    }
    if mismatch.is_empty() {
        Ok(())
    } else {
        Err(mismatch)
    }
}

fn replay(cases: Vec<Case<'_>>, permit_unsupported: bool) {
    let options = Options::new(IoMap::memory());
    let total = cases.len();
    let mut failures = Vec::new();
    let mut unsupported = BTreeMap::new();
    let mut ran = 0;
    for case in cases {
        if case.mode != "run" {
            assert!(
                permit_unsupported,
                "{}: unsupported mode {}",
                case.id, case.mode
            );
            *unsupported.entry(case.mode).or_insert(0) += 1;
            continue;
        }
        ran += 1;
        if let Err(err) = execute(&case, &options) {
            failures.push(format!("{} {:02x?}: {err}", case.id, case.bytes));
        }
    }
    assert_ne!(ran, 0, "no replayable rows");
    eprintln!(
        "V30 hardware: {ran}/{total} replayed, {} failed, unsupported: {unsupported:?}",
        failures.len()
    );
    assert!(failures.is_empty(), "{}", failures.join("\n"));
}

#[test]
fn v30_hardware_embedded() {
    let cases = fixture(EMBEDDED);
    assert_eq!(cases.len(), 63);
    let nec = cases
        .iter()
        .filter_map(|case| {
            let bytes = case.bytes.as_slice();
            match bytes {
                [0x0f, op, ..] => Some(*op),
                _ => None,
            }
        })
        .collect::<BTreeSet<_>>();
    assert_eq!(
        nec,
        (0x10..=0x1f)
            .chain([0x20, 0x22, 0x26, 0x28, 0x2a, 0x31, 0x33, 0x39, 0x3b])
            .collect::<BTreeSet<_>>()
    );
    for op in (0xa4..=0xa7).chain(0xaa..=0xaf) {
        for prefix in [0x64, 0x65] {
            assert!(
                cases.iter().any(|case| {
                    case.bytes.first() == Some(&prefix) && case.bytes.last() == Some(&op)
                }),
                "missing {prefix:02x} {op:02x}"
            );
        }
    }
    replay(cases, false);
}

#[test]
#[ignore = "requires RELIFT_V30_HARDWARE_TSV pointing to a converted offline corpus"]
fn v30_hardware_external() {
    let path = std::env::var_os("RELIFT_V30_HARDWARE_TSV").expect("RELIFT_V30_HARDWARE_TSV");
    let text = std::fs::read_to_string(path).expect("read external V30 hardware fixture");
    replay(fixture(&text), true);
}
