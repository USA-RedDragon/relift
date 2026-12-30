use relift_gpu_amdgpu::{
    Isa,
    cfg::{
        Graph,
        WaveSize::{self, Wave32, Wave64},
        first_key::{ExitExec, Split, Stop, prove},
    },
};

fn program(wave: WaveSize, body: &[u32]) -> Vec<u32> {
    let (width, wide) = if wave == Wave32 {
        (0x300, 0)
    } else {
        (0x400, 0x800000)
    };
    let mut code = vec![
        0xbe8e007e | width,
        0xbe8c007e | width,
        0x7e140502,
        0x7da4040a,
    ];
    code.extend(body);
    code.extend([
        0x8a0c7e0c | wide,
        0xbefe000c | width,
        0xbf890000 | (-(body.len() as i16 + 5)) as u16 as u32,
        0xbefe000e | width,
        0xbf810000,
    ]);
    code
}

fn split(code: &[u32], wave: WaveSize) -> Result<Split, Stop> {
    let graph = Graph::decode(Isa::Ps5, code).unwrap();
    prove(&graph, wave).remove(&2).unwrap()
}

#[test]
fn key_body_copy_and_relative_read_are_round_local() {
    for wave in [Wave32, Wave64] {
        let body = [0xbe92030a, 0xbefc030a, 0x7e088702, 0x06080612];
        let mut code = program(wave, &body);
        let proof = split(&code, wave).expect("local key body");
        assert_eq!(proof.body, [4, 5, 6, 7]);
        assert!(split(&program(wave, &[0xbf8c0000, 0xbefc030a, 0x7e088702]), wave).is_ok());
        assert_eq!(
            split(&program(wave, &[0xbf8c0001]), wave),
            Err(Stop::ScalarBody)
        );
        code.swap(3, 5);
        assert!(split(&code, wave).is_ok());
        for (at, replacement, why) in [
            (4, 0xbeea030a, Stop::ScalarBody),
            (4, 0xbe8c030a, Stop::ScalarBody),
            (4, 0xbe8e030a, Stop::ScalarBody),
            (4, 0xbe8a030a, Stop::ScalarBody),
            (4, 0xbe92030c, Stop::ScalarBody),
            (5, 0xbefc0308, Stop::ScalarBody),
            (5, 0xbf800000, Stop::WaveRead),
            (6, 0x7e048702, Stop::KeyWrite),
            (6, 0x7e088602, Stop::WaveRead),
            (6, 0x7e088502, Stop::UnknownBody),
        ] {
            let mut bad = program(wave, &body);
            bad[at] = replacement;
            assert_eq!(split(&bad, wave), Err(why), "{wave:?} {at} {replacement:x}");
        }
        for read in [0xbe93037c, 0xbe930312] {
            let mut escape = program(wave, &body);
            escape.insert(escape.len() - 1, read);
            assert_eq!(split(&escape, wave), Err(Stop::ScalarEscape));
        }
    }
}

#[test]
fn entry_mask_and_ordered_lane_body() {
    for wave in [Wave32, Wave64] {
        let mut code = program(wave, &[0x4a06060a, 0x3a08060a]);
        code[8] = 0xbf85fff9;
        let s = split(&code, wave).unwrap();
        assert_eq!((s.header, s.latch, s.restore), (2, 8, 9));
        assert_eq!((s.key_vgpr, s.key_sgpr), (2, 10));
        assert_eq!(s.body, [4, 5]);
        assert_eq!(
            s.exit_exec,
            ExitExec::Entry {
                saved_sgpr: 14,
                wave
            }
        );
        assert!(s.descriptor.is_none());
    }
}

#[test]
fn mismatched_selection_retirement_or_coverage_is_not_a_split() {
    for (at, word, why) in [
        (0, 0xbe8e0308, Stop::EntryMask),
        (1, 0xbe8c0308, Stop::EntryMask),
        (2, 0x7e180502, Stop::Alias),
        (3, 0x7da4060a, Stop::Equality),
        (3, 0x7da40408, Stop::Equality),
        (3, 0x7da0040a, Stop::Equality),
        (4, 0x7e04030a, Stop::KeyWrite),
        (4, 0x7e06027e, Stop::WaveRead),
        (4, 0x7e06020c, Stop::WaveRead),
        (4, 0x7e06020e, Stop::WaveRead),
        (4, 0x7e0602fd, Stop::WaveRead),
        (4, 0x7e140502, Stop::CrossLane),
        (4, 0xbefe030c, Stop::MaskWrite),
        (5, 0x8a0c0e0c, Stop::Retirement),
        (5, 0x8a0c7e08, Stop::Retirement),
        (6, 0xbefe030e, Stop::Remainder),
        (7, 0xbf84fffa, Stop::Guard),
        (8, 0xbefe030c, Stop::Alias),
        (8, 0xbf800000, Stop::Restore),
    ] {
        let mut code = program(Wave32, &[0x4a06060a]);
        code[at] = word;
        assert_eq!(split(&code, Wave32), Err(why), "{at} {word:x}");
    }
    let mut code = program(Wave64, &[0x4a06060a]);
    code[2] = 0x7e1a0502;
    assert_eq!(split(&code, Wave64), Err(Stop::Alias));
    assert!(split(&program(Wave32, &[0x4a06060a]), Wave64).is_err());
}

#[test]
fn effects_peers_and_scalar_dependence_stop() {
    for (body, why) in [
        (&[0xe0700010, 0x14020a14][..], Stop::Store),
        (&[0xe0c80010, 0x14020a14], Stop::Atomic),
        (&[0xf800000f, 0x04030701], Stop::Export),
        (&[0xd760000a, 0x00000902], Stop::CrossLane),
        (&[0xd777000a, 0x00180902], Stop::CrossLane),
        (&[0xf0800f00, 0x00620a14], Stop::Derivative),
        (&[0x80088108], Stop::ScalarBody),
        (&[0xbf850001, 0x4a06060a], Stop::Region),
    ] {
        assert_eq!(split(&program(Wave64, body), Wave64), Err(why), "{body:x?}");
    }
}

#[test]
fn last_round_scalar_and_condition_cannot_escape() {
    for op in [0xbe93030a, 0xbe93030c, 0x7e06020a, 0xbf850000, 0xbe92040a] {
        let mut code = program(Wave32, &[0x4a06060a]);
        code.insert(9, op);
        assert_eq!(split(&code, Wave32), Err(Stop::ScalarEscape));
    }
    let mut code = program(Wave64, &[0x4a06060a]);
    code.insert(9, 0xbe93030d);
    assert_eq!(split(&code, Wave64), Err(Stop::ScalarEscape));
}

#[test]
fn paired_predicates_still_require_the_filtered_entry_mask_on_exit() {
    let mut code = vec![0x7d8408f9, 0x06868c80, 0x7d8408f9, 0x0686fe80, 0xbe8e037e];
    code.extend_from_slice(&program(Wave32, &[0x4a06060a])[2..]);
    let result = |code: &[u32]| {
        prove(&Graph::decode(Isa::Ps5, code).unwrap(), Wave32)
            .remove(&3)
            .unwrap()
    };
    assert!(result(&code).is_ok());
    code[3] = 0x0686fe81;
    assert_eq!(result(&code), Err(Stop::EntryMask));
    code[3] = 0x0686fe80;
    code[4] = 0xbf800000;
    assert_eq!(result(&code), Err(Stop::EntryMask));
}

#[test]
fn unfinished_load_before_entry_cannot_change_a_key_during_the_split() {
    let mut code = vec![0xf40c0402, 0xfa000010, 0xbf800000];
    code.extend(program(Wave32, &[0x4a06060a]));
    let result = |code: &[u32]| {
        prove(&Graph::decode(Isa::Ps5, code).unwrap(), Wave32)
            .remove(&4)
            .unwrap()
    };
    assert_eq!(result(&code), Err(Stop::PendingEntry));
    code[2] = 0xbf8c0000;
    assert!(result(&code).is_ok());
}

#[test]
fn scalar_temporaries_are_defined_in_this_round_and_dead_on_exit() {
    let mut code = program(Wave64, &[0x8f10850a, 0x4a060610]);
    assert_eq!(split(&code, Wave64).unwrap().body, [4, 5]);
    code.insert(10, 0xbe930310);
    assert_eq!(split(&code, Wave64), Err(Stop::ScalarEscape));
    for op in [0x8f108510, 0x8f10850c, 0x8f0d850a, 0x8f0f850a, 0x8f0a850a] {
        let code = program(Wave64, &[op, 0x4a060610]);
        assert_eq!(split(&code, Wave64), Err(Stop::ScalarBody));
    }
    let code = program(Wave32, &[0x4a060610, 0x8f10850a]);
    assert_eq!(split(&code, Wave32), Err(Stop::WaveRead));
}

#[test]
fn scaled_descriptor_index_is_not_a_byte_offset_or_a_feature_check() {
    let code = program(Wave32, &[0x8f10850a, 0xf40c0602, 0x20000000]);
    let Err(Stop::NonUniformDescriptor(d)) = split(&code, Wave32) else {
        panic!()
    };
    assert_eq!(d.index(1, 64), Some(1));
    assert_eq!(d.index(2, 64), None);
    assert_eq!(d.index(1 << 27, u64::MAX), None);
}

#[test]
fn key_byte_offset_needs_a_checked_descriptor_table() {
    let code = program(Wave32, &[0xf40c0402, 0x14000000]);
    let Err(Stop::NonUniformDescriptor(d)) = split(&code, Wave32) else {
        panic!()
    };
    assert_eq!((d.key_vgpr, d.table_sgpr, d.record_bytes), (2, 4, 32));
    assert_eq!(d.index(32, 64), Some(1));
    assert_eq!(d.index(32, 63), None);
    assert_eq!(d.index(33, 128), None);
    assert_eq!(d.index(u32::MAX, 128), None);
}

fn random(seed: &mut u64) -> u64 {
    *seed ^= *seed << 13;
    *seed ^= *seed >> 7;
    *seed ^= *seed << 17;
    *seed
}

#[test]
fn generated_splits_match_direct_wave_execution() {
    let mut seed = 0xbcd3e135bc82a965;
    for wave in [Wave32, Wave64] {
        let all = if wave == Wave32 {
            u64::from(u32::MAX)
        } else {
            u64::MAX
        };
        for case in 0..512 {
            let entry = match case % 8 {
                0 => 0,
                1 => all,
                2 => all ^ (all >> 1),
                _ => random(&mut seed) & all,
            };
            let keys: [u32; 64] = std::array::from_fn(|lane| match case % 5 {
                0 => lane as u32,
                1 => u32::MAX,
                2 => random(&mut seed) as u32,
                _ => random(&mut seed) as u32 % 7,
            });
            let ops: Vec<_> = (0..=random(&mut seed) % 9)
                .map(|_| {
                    if random(&mut seed) & 1 == 0 {
                        0x4a06060a
                    } else {
                        0x3a06060a
                    }
                })
                .collect();
            let code = program(wave, &ops);
            let graph = Graph::decode(Isa::Ps5, &code).unwrap();
            let split = prove(&graph, wave).remove(&2).unwrap().unwrap();
            let mut direct: [u32; 64] = std::array::from_fn(|_| random(&mut seed) as u32);
            let mut projected = direct;
            let mut counts = [0u8; 64];
            let mut exec = entry;
            let mut remaining = entry;
            let mut scalar = 0;
            let mut pc = 2;
            let mut fuel = code.len() * 65;
            loop {
                assert_ne!(fuel, 0);
                fuel -= 1;
                let op = code[pc];
                match op {
                    0x7e140502 => {
                        scalar = keys[if exec == 0 {
                            0
                        } else {
                            exec.trailing_zeros() as usize
                        }]
                    }
                    0x7da4040a => {
                        for (lane, &key) in keys.iter().enumerate() {
                            if key != scalar {
                                exec &= !(1 << lane);
                            }
                            if exec >> lane & 1 != 0 {
                                counts[lane] += 1;
                            }
                        }
                    }
                    0x4a06060a | 0x3a06060a => {
                        for (lane, x) in direct.iter_mut().enumerate() {
                            if exec >> lane & 1 != 0 {
                                *x = if op == 0x4a06060a {
                                    x.wrapping_add(scalar)
                                } else {
                                    *x ^ scalar
                                };
                            }
                        }
                    }
                    0x8a0c7e0c | 0x8a8c7e0c => remaining &= !exec,
                    0xbefe030c | 0xbefe040c => exec = remaining,
                    0xbefe030e | 0xbefe040e => exec = entry,
                    0xbf810000 => break,
                    _ if op >> 16 == 0xbf89 => {
                        if exec != 0 {
                            pc = (pc + 1).checked_add_signed(op as i16 as isize).unwrap();
                            continue;
                        }
                    }
                    _ => panic!(),
                }
                pc += 1;
            }
            assert_eq!(exec, entry);
            for (lane, x) in projected.iter_mut().enumerate() {
                assert_eq!(counts[lane], (entry >> lane & 1) as u8);
                if entry >> lane & 1 != 0 {
                    for &n in &split.body {
                        let i = &graph.nodes[n].inst;
                        assert_eq!(i.field("SRC0"), Some(u32::from(split.key_sgpr)));
                        assert_eq!(split.key_vgpr, 2);
                        *x = match i.name() {
                            "V_ADD_NC_U32" => x.wrapping_add(keys[lane]),
                            "V_XOR_B32" => *x ^ keys[lane],
                            _ => panic!(),
                        };
                    }
                }
            }
            assert_eq!(direct, projected);
        }
    }
}

#[test]
fn direct_remainder_needs_matching_save_and_dead_vcc() {
    for (wave, save, remove, width) in [
        (Wave64, 0xbe8c246a, 0x8afe7e0c, 0x400),
        (Wave32, 0xbe8c3c6a, 0x8a7e7e0c, 0x300),
    ] {
        let mut words = [
            0xbe8e007e | width,
            0x7e140502,
            0x7d84040a,
            save,
            0x0608060a,
            remove,
            0xbf89fffa,
            0xbefe000e | width,
            0xbf800000,
            0xbf810000,
        ];
        let result = |code: &[u32]| {
            prove(&Graph::decode(Isa::Ps5, code).unwrap(), wave)
                .remove(&1)
                .unwrap()
        };
        assert_eq!(result(&words).unwrap().body, [4]);
        for op in [0xbe93036a, 0xbe9303fb, 0xbe93030c] {
            words[8] = op;
            assert_eq!(result(&words), Err(Stop::ScalarEscape));
        }
        words[8] = 0xbf800000;
        words[3] = save - 2;
        assert_eq!(result(&words), Err(Stop::Equality));
    }
}
