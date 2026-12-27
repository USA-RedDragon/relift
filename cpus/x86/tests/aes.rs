use relift_cpu_x86::lift::lift_bytes64_zen2;
use relift_ir::Flow;

#[test]
fn zen2_lifts_legacy_and_vex_128_aes_instructions() {
    let mut failed = Vec::new();
    for (map, opcode) in [
        (2, 0xdb),
        (2, 0xdc),
        (2, 0xdd),
        (2, 0xde),
        (2, 0xdf),
        (3, 0xdf),
    ] {
        for rm in [0xc2, 0x02] {
            let mut legacy = vec![0x66, 0x0f, if map == 2 { 0x38 } else { 0x3a }, opcode, rm];
            let mut vex = vec![
                0xc4,
                0xe0 | map,
                if map == 3 || opcode == 0xdb {
                    0x79
                } else {
                    0x71
                },
                opcode,
                rm,
            ];
            if map == 3 {
                legacy.push(0x1b);
                vex.push(0x1b);
            }
            for code in [legacy, vex] {
                match lift_bytes64_zen2(&code, 0x1000) {
                    Ok(lifted)
                        if lifted.len as usize == code.len()
                            && lifted.block.exit.flow == Flow::Jump => {}
                    failure => failed.push(format!("{code:02x?}: {failure:?}")),
                }
            }
        }
    }
    assert!(failed.is_empty(), "{}", failed.join("\n"));
}

#[test]
fn aes_ir_matches_native_vectors_in_both_guest_modes() {
    use relift_cpu_x86::lift::lift_bytes;
    use relift_cpu_x86::{regs, regs64};
    use relift_ir::interp::{FlatMemory, NoIntrinsics, State, run};

    let vectors = include_str!("aes-native-vectors.txt");
    assert_eq!(vectors.lines().count(), 144);
    for line in vectors.lines() {
        let [op, a, b, expected]: [u128; 4] = line
            .split_whitespace()
            .map(|s| u128::from_str_radix(s, 16).unwrap())
            .collect::<Vec<_>>()
            .try_into()
            .unwrap();
        let op = usize::try_from(op).unwrap();
        let sentinel = !b;
        for long in [false, true] {
            for vex in [false, true] {
                for memory in [false, true] {
                    let code = aes_bytes(op, vex, memory);
                    let block = if long {
                        lift_bytes64_zen2(&code, 0x1000)
                    } else {
                        lift_bytes(&code, 0x1000)
                    }
                    .unwrap()
                    .block;
                    let (file, rdx, x0, x1, x2, mxcsr, cf) = if long {
                        (
                            regs64::regs(),
                            regs64::gpr(2),
                            regs64::xmm(0),
                            regs64::xmm(1),
                            regs64::xmm(2),
                            regs64::MXCSR,
                            regs64::CF,
                        )
                    } else {
                        (
                            regs::regs(),
                            regs::gpr(2),
                            regs::xmm(0),
                            regs::xmm(1),
                            regs::xmm(2),
                            regs::MXCSR,
                            regs::CF,
                        )
                    };
                    let mut state = State::new(file.len());
                    let address = if vex { 0x2001 } else { 0x2000 };
                    state.regs[rdx.index()] = u128::from(address);
                    state.regs[x0.index()] = if vex { !a } else { a };
                    state.regs[x1.index()] = a;
                    state.regs[x2.index()] = if memory { sentinel } else { b };
                    state.regs[mxcsr.index()] = 0x1f80;
                    state.regs[cf.index()] = 1;
                    let upper = if long { regs64::ymmh(0) } else { regs::ymmh(0) };
                    state.regs[upper.index()] = u128::MAX;
                    let mut want = state.regs.clone();
                    want[x0.index()] = expected;
                    if vex {
                        want[upper.index()] = 0;
                    }
                    let mut mem = FlatMemory {
                        base: address,
                        bytes: if memory { b } else { sentinel }.to_le_bytes().to_vec(),
                    };
                    let step = run(&block, &mut state, &mut mem, &mut NoIntrinsics).unwrap();
                    assert_eq!(step.flow, Flow::Jump);
                    assert_eq!(step.next, 0x1000 + code.len() as u64);
                    assert_eq!(state.regs, want, "{code:02x?} on {line}, long {long}");
                }
            }
        }
    }
}

#[test]
fn zen2_aes_rejects_vaes_width_and_reserved_vvvv() {
    for op in 0..6 {
        let mut wide = aes_bytes(op, true, false);
        wide[2] |= 4;
        assert!(
            !matches!(lift_bytes64_zen2(&wide, 0x1000), Ok(lifted) if lifted.block.exit.flow == Flow::Jump)
        );
    }
    for op in [0, 5] {
        let mut bad = aes_bytes(op, true, false);
        bad[2] ^= 8;
        assert!(
            !matches!(lift_bytes64_zen2(&bad, 0x1000), Ok(lifted) if lifted.block.exit.flow == Flow::Jump)
        );
    }
}

fn aes_bytes(op: usize, vex: bool, memory: bool) -> Vec<u8> {
    let (map, opcode) = [
        (2, 0xdb),
        (2, 0xdc),
        (2, 0xdd),
        (2, 0xde),
        (2, 0xdf),
        (3, 0xdf),
    ][op];
    let rm = if memory { 0x02 } else { 0xc2 };
    let mut code = if vex {
        vec![
            0xc4,
            0xe0 | map,
            if op == 0 || op == 5 { 0x79 } else { 0x71 },
            opcode,
            rm,
        ]
    } else {
        vec![0x66, 0x0f, if map == 2 { 0x38 } else { 0x3a }, opcode, rm]
    };
    if op == 5 {
        code.push(0x1b);
    }
    code
}
