//! The register forms of opcode DE (`DE C0`-`DE FF`) choose their operation
//! by the ModRM reg field: each lifts to its own x87 intrinsic, and the
//! reversed forms differ from the plain ones. A generator that merged the
//! arms of that match lifted every one as a multiply.

use relift_cpu_x86::lift::lift_bytes;

fn intrinsics(modrm: u8) -> (Vec<String>, String) {
    let l = lift_bytes(&[0xDE, modrm], 0x40_1000).expect("lifts");
    assert_eq!(l.len, 2, "DE {modrm:02x}");
    let s = format!("{:?}", l.block);
    let mut names: Vec<String> = s
        .split('"')
        .filter(|x| x.starts_with("x86.f80_"))
        .map(String::from)
        .collect();
    names.sort();
    names.dedup();
    (names, s)
}

#[test]
fn each_register_form_lifts_to_its_own_operation() {
    let forms = [
        (0xC1, "x86.f80_add"),
        (0xC9, "x86.f80_mul"),
        (0xD9, "x86.f80_compare"),
        (0xE1, "x86.f80_sub"),
        (0xE9, "x86.f80_sub"),
        (0xF1, "x86.f80_div"),
        (0xF9, "x86.f80_div"),
    ];
    for (modrm, op) in forms {
        let (names, _) = intrinsics(modrm);
        assert_eq!(names, [op], "DE {modrm:02x}");
    }
}

#[test]
fn the_reversed_forms_differ_from_the_plain_ones() {
    for (a, b) in [(0xE1, 0xE9), (0xF1, 0xF9)] {
        assert_ne!(
            intrinsics(a).1,
            intrinsics(b).1,
            "DE {a:02x} and DE {b:02x}"
        );
    }
}
