//! The generated decoder against Ruffle's reader: for every body of every
//! ABC of the corpus, each instruction the verifier reached must decode in
//! the templates generated from `sail/avm2.sail` to the opcode, length and
//! operands `swf::avm2::read::Reader::read_op` reads at the same offset.
//! The corpus is the committed fixtures plus, when `RELIFT_AVM2_CORPUS`
//! names it, Ruffle's playerglobal ABC.

use relift_cpu_avm2::{DecodeError, Module, Operand, decode, has_template, verify};
use swf::avm2::read::Reader;
use swf::avm2::types::Op;
use swf::extensions::ReadSwfExt;

/// Opcode byte, length and operands of one instruction.
type Decoded = (u8, u32, Vec<Operand>);

fn arg(k: &'static str, x: u32) -> Operand {
    Operand::Arg(k, x)
}

/// What Ruffle's reader gives at `at`, in the operand order of the model.
fn ruffle(code: &[u8], at: usize) -> Option<Decoded> {
    let mut r = Reader::new(&code[at..]);
    let op = r.read_op().ok()?;
    let len = (code.len() - at - r.as_slice().len()) as u32;
    let byte = code[at];
    let ops = match op {
        Op::ApplyType { num_types: n }
        | Op::Call { num_args: n }
        | Op::Construct { num_args: n }
        | Op::ConstructSuper { num_args: n }
        | Op::NewArray { num_args: n }
        | Op::NewObject { num_args: n } => vec![arg("count", n)],
        Op::AsType { type_name: i } => vec![arg("multiname", i.0)],
        Op::Coerce { index: i }
        | Op::DeleteProperty { index: i }
        | Op::FindDef { index: i }
        | Op::FindProperty { index: i }
        | Op::FindPropStrict { index: i }
        | Op::GetDescendants { index: i }
        | Op::GetLex { index: i }
        | Op::GetProperty { index: i }
        | Op::GetSuper { index: i }
        | Op::InitProperty { index: i }
        | Op::IsType { index: i }
        | Op::SetProperty { index: i }
        | Op::SetSuper { index: i } => vec![arg("multiname", i.0)],
        Op::CallProperty { index, num_args }
        | Op::CallPropLex { index, num_args }
        | Op::CallPropVoid { index, num_args }
        | Op::CallSuper { index, num_args }
        | Op::CallSuperVoid { index, num_args }
        | Op::ConstructProp { index, num_args } => {
            vec![arg("multiname", index.0), arg("count", num_args)]
        }
        Op::CallMethod { index, num_args } => vec![arg("disp", index), arg("count", num_args)],
        Op::CallStatic { index, num_args } => vec![arg("method", index.0), arg("count", num_args)],
        Op::BkptLine { line_num: n } | Op::DebugLine { line_num: n } => vec![arg("line", n)],
        Op::Debug {
            is_local_register,
            register_name,
            register,
            extra,
        } => {
            let flag = code[at + 1];
            assert_eq!(flag != 0, is_local_register);
            vec![
                arg("flag", u32::from(flag)),
                arg("string", register_name.0),
                arg("register", u32::from(register)),
                arg("extra", extra),
            ]
        }
        Op::DebugFile { file_name: i } | Op::Dxns { index: i } | Op::PushString { value: i } => {
            vec![arg("string", i.0)]
        }
        Op::GetLocal { index: n } if (0xd0..=0xd3).contains(&byte) => vec![arg("local", n)],
        Op::SetLocal { index: n } if (0xd4..=0xd7).contains(&byte) => vec![arg("local", n)],
        Op::DecLocal { index: n }
        | Op::DecLocalI { index: n }
        | Op::IncLocal { index: n }
        | Op::IncLocalI { index: n }
        | Op::GetLocal { index: n }
        | Op::SetLocal { index: n }
        | Op::Kill { index: n } => vec![arg("local", n)],
        Op::HasNext2 {
            object_register,
            index_register,
        } => vec![arg("local", object_register), arg("local", index_register)],
        Op::GetGlobalSlot { index: n }
        | Op::SetGlobalSlot { index: n }
        | Op::GetSlot { index: n }
        | Op::SetSlot { index: n } => vec![arg("slot", n)],
        Op::GetOuterScope { index: n } => vec![arg("scope", n)],
        Op::GetScopeObject { index: n } => vec![arg("scope", u32::from(n))],
        Op::IfEq { offset: o }
        | Op::IfFalse { offset: o }
        | Op::IfGe { offset: o }
        | Op::IfGt { offset: o }
        | Op::IfLe { offset: o }
        | Op::IfLt { offset: o }
        | Op::IfNge { offset: o }
        | Op::IfNgt { offset: o }
        | Op::IfNle { offset: o }
        | Op::IfNlt { offset: o }
        | Op::IfNe { offset: o }
        | Op::IfStrictEq { offset: o }
        | Op::IfStrictNe { offset: o }
        | Op::IfTrue { offset: o }
        | Op::Jump { offset: o } => vec![Operand::Offset(o)],
        Op::LookupSwitch(s) => {
            let mut v = vec![
                Operand::Offset(s.default_offset),
                arg("count", s.case_offsets.len() as u32 - 1),
            ];
            v.extend(s.case_offsets.iter().map(|o| Operand::Offset(*o)));
            v
        }
        Op::NewCatch { index: i } => vec![arg("exception", i.0)],
        Op::NewClass { index: i } => vec![arg("class", i.0)],
        Op::NewFunction { index: i } => vec![arg("method", i.0)],
        Op::PushByte { value } => vec![arg("byte", u32::from(value))],
        Op::PushShort { value } => vec![arg("short", i32::from(value) as u32)],
        Op::PushDouble { value } => vec![arg("double", value.0)],
        Op::PushInt { value } => vec![arg("int", value.0)],
        Op::PushUint { value } => vec![arg("uint", value.0)],
        Op::PushNamespace { value } => vec![arg("namespace", value.0)],
        _ => Vec::new(),
    };
    Some((byte, len, ops))
}

fn ours(code: &[u8], at: usize) -> Result<Decoded, DecodeError> {
    decode(code, at).map(|i| (i.opcode, i.len, i.operands))
}

/// Compares every instruction the verifier reached in every body of the
/// ABC `bytes`: the count compared and the mismatches.
fn compare(name: &str, bytes: &[u8]) -> (usize, usize, Vec<String>) {
    let module = Module::read(bytes).unwrap_or_else(|e| panic!("{name}: {e}"));
    let (mut n, mut bodies, mut bad) = (0, 0, Vec::new());
    for b in 0..module.bodies().len() {
        let Ok(v) = verify(&module, b) else {
            continue;
        };
        bodies += 1;
        let code = &module.bodies()[b].code;
        for i in &v.instructions {
            let at = i.offset as usize;
            n += 1;
            let want = ruffle(code, at);
            let got = ours(code, at);
            assert_eq!(want.as_ref().map(|w| w.1), Some(i.len));
            if want.as_ref() != got.as_ref().ok() {
                bad.push(format!(
                    "{name} body {b} at {at}:\n  swf  {want:?}\n  ours {got:?}"
                ));
            }
        }
    }
    eprintln!(
        "{name}: {bodies} bodies, {n} instructions, {} mismatches",
        bad.len()
    );
    (n, bodies, bad)
}

fn fixture(name: &str) -> Vec<u8> {
    std::fs::read(format!(
        "{}/tests/fixtures/{name}",
        env!("CARGO_MANIFEST_DIR")
    ))
    .unwrap()
}

#[test]
fn decode_matches_swf_reader_on_fixtures() {
    let mut total = 0;
    for f in ["Hello.abc", "Flow.abc", "Catch.abc"] {
        let (n, _, bad) = compare(f, &fixture(f));
        assert!(bad.is_empty(), "{}", bad.join("\n"));
        total += n;
    }
    assert!(total > 20, "control: only {total} instructions");
}

#[test]
fn decode_matches_swf_reader_on_corpus() {
    let Some(path) = std::env::var_os("RELIFT_AVM2_CORPUS") else {
        println!("RELIFT_AVM2_CORPUS is unset: skipping the playerglobal corpus");
        return;
    };
    let bytes = std::fs::read(&path).unwrap();
    let (n, bodies, bad) = compare("corpus", &bytes);
    println!(
        "corpus: {bodies} bodies, {n} instructions compared, {} mismatches",
        bad.len()
    );
    assert!(n > 1000, "control: only {n} instructions");
    assert!(
        bad.is_empty(),
        "{} differ:\n{}",
        bad.len(),
        bad[..bad.len().min(20)].join("\n")
    );
}

#[test]
fn every_opcode_agrees_with_swf_reader() {
    let tails: [&[u8]; 4] = [
        &[
            0x05, 0x02, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        ],
        &[
            0xff, 0xff, 0xff, 0xff, 0x0f, 0x83, 0x01, 0x07, 0x90, 0x03, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00,
        ],
        &[
            0x80, 0x80, 0x80, 0x80, 0xff, 0x7f, 0x80, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00,
        ],
        &[
            0xfe, 0xff, 0x7f, 0x01, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x00, 0x00, 0x00,
            0x00, 0x00,
        ],
    ];
    let mut defined = 0;
    for op in 0..=255u8 {
        for t in tails {
            let mut code = vec![op];
            code.extend_from_slice(t);
            let want = ruffle(&code, 0);
            let got = ours(&code, 0).ok();
            assert_eq!(got, want, "opcode {op:#04x} on {t:02x?}");
        }
        assert_eq!(
            has_template(op),
            ruffle(&[op, 0, 0, 0, 0, 0, 0, 0], 0).is_some()
        );
        defined += usize::from(has_template(op));
    }
    assert_eq!(defined, 167);
}

#[test]
fn mutated_code_does_not_match() {
    let bytes = fixture("Flow.abc");
    let module = Module::read(&bytes).unwrap();
    let (mut tried, mut differ) = (0, 0);
    for b in 0..module.bodies().len() {
        let Ok(v) = verify(&module, b) else {
            continue;
        };
        let code = &module.bodies()[b].code;
        for i in v.instructions.iter().filter(|i| i.len > 1) {
            let at = i.offset as usize;
            let mut m = code.clone();
            m[at + 1] ^= 0x01;
            tried += 1;
            if ours(&m, at).ok() != ruffle(code, at) {
                differ += 1;
            }
        }
    }
    assert!(
        tried > 5,
        "control: only {tried} instructions with operands"
    );
    assert_eq!(differ, tried, "a flipped operand bit went unseen");
    let code = [0x24];
    assert_eq!(ours(&code, 0), Err(DecodeError::Truncated));
    assert_eq!(
        ours(&[0x1b, 0, 0, 0, 2, 0, 0, 0], 0),
        Err(DecodeError::Truncated)
    );
    assert_eq!(ours(&[0x00], 0), Err(DecodeError::Undefined(0)));
    assert_eq!(ours(&[], 0), Err(DecodeError::Empty));
}
