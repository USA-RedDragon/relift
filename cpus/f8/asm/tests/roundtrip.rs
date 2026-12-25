//! Every form the assembler knows round-trips through the F8 lifter: the
//! opcode has a template, the template's length is the assembled length,
//! every defined opcode is produced by some form, and branches and jumps
//! reach the label they name.

use std::collections::BTreeSet;

use relift_cpu_f8::{Group, Options, has_template, lift_bytes};
use relift_cpu_f8_asm::assemble;
use relift_cpu_f8_asm::ops::{Shape, TABLE};
use relift_ir::{IoMap, Next};

fn forms() -> Vec<String> {
    let mut out = Vec::new();
    for r in TABLE {
        let fixed = r.fixed.join(",");
        let join = |x: String| {
            if fixed.is_empty() {
                format!("{} {x}", r.mnemonic)
            } else {
                format!("{} {fixed},{x}", r.mnemonic)
            }
        };
        match r.shape {
            Shape::None => out.push(format!("{} {fixed}", r.mnemonic)),
            Shape::Reg | Shape::RegSecond => {
                for x in 0..15 {
                    out.push(join(x.to_string()));
                }
            }
            Shape::RegFirst => {
                for x in 0..15 {
                    out.push(format!("{} {x},A", r.mnemonic));
                }
            }
            Shape::Imm3 => (0..8).for_each(|x| out.push(join(x.to_string()))),
            Shape::Imm4 => (0..16).for_each(|x| out.push(join(x.to_string()))),
            Shape::ShortPort => [0, 1, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15]
                .iter()
                .for_each(|x| out.push(join(x.to_string()))),
            Shape::Imm8 | Shape::Port8 => out.push(join("0x5A".to_owned())),
            Shape::Addr16 | Shape::Rel => out.push(join("there".to_owned())),
            Shape::MaskRel(bits) => {
                for m in 0..(1 << bits) {
                    out.push(join(format!("{m},there")));
                }
            }
        }
    }
    out
}

#[test]
fn every_form_round_trips_through_the_lifter() {
    let opts = Options::new(IoMap::memory());
    let mut seen = BTreeSet::new();
    for form in forms() {
        let src = format!(".org 0x0400\n{form}\n.org 0x0420\nthere: NOP\n");
        let image = assemble(&src).unwrap_or_else(|e| panic!("{form}: {e}"));
        let l = &image.listing[0];
        let code = l.bytes[0];
        assert!(has_template(Group::Base, code), "{form}: {code:02x}");
        let mut bytes = l.bytes.clone();
        bytes.resize(3, 0);
        let lifted = lift_bytes(&bytes, 0x400, &opts).unwrap_or_else(|e| panic!("{form}: {e}"));
        assert_eq!(usize::from(lifted.len), l.bytes.len(), "{form}");
        if form.starts_with("JMP") {
            assert!(
                matches!(lifted.block.exit.next, Next::Const(0x420)),
                "{form}"
            );
        }
        if let Next::Select { taken, .. } = lifted.block.exit.next {
            assert_eq!(taken, 0x420, "{form}");
        }
        seen.insert(code);
    }
    for code in 0..=255u8 {
        assert_eq!(
            seen.contains(&code),
            has_template(Group::Base, code),
            "{code:02x}"
        );
    }
}

#[test]
fn labels_constants_and_directives() {
    let src = "\
/** A doc comment. */
base = 0x800
.org base
start: LI <table // trailing
       DCI table
       BR start
table: .db 1, 'A', \"hi\", -1
       .dw start, >table
       .align 8, 0
       .fill 2, 0x55
       .assert $ == 0x812, \"layout\"
";
    let image = assemble(src).unwrap();
    let flat = image.flat(0x800, 0x12, 0xFF).unwrap();
    assert_eq!(
        flat,
        [
            0x20, 0x07, 0x2A, 0x08, 0x07, 0x90, 0xFA, 0x01, 0x41, 0x68, 0x69, 0xFF, 0x08, 0x00,
            0x00, 0x08, 0x55, 0x55
        ]
    );
    assert_eq!(image.symbols["table"], 0x807);
}

#[test]
fn errors_name_their_line() {
    let e = assemble("NOP\nBR far\n.org 0x200\nfar: NOP\n").unwrap_err();
    assert_eq!(e.line, 2);
    let e = assemble("OUTS 2\n").unwrap_err();
    assert!(e.message.contains("short form"), "{e}");
    let e = assemble("NOP\nLR A,KX\n").unwrap_err();
    assert_eq!(e.line, 2);
    let e = assemble(".assert 0, \"no\"\n").unwrap_err();
    assert!(e.message.contains("no"), "{e}");
    let e = assemble("x: NOP\nx: NOP\n").unwrap_err();
    assert_eq!(e.line, 2);
}
