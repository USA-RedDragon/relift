use super::*;
use crate::state::BP_MASK as BP_MASK_REG;

mod tev;

fn cp(reg: u8, v: u32) -> Vec<u8> {
    let mut b = vec![0x08, reg];
    b.extend(v.to_be_bytes());
    b
}

fn bp(reg: u8, v: u32) -> Vec<u8> {
    let mut b = vec![0x61];
    b.extend((u32::from(reg) << 24 | v).to_be_bytes());
    b
}

/// The vertex format of neheGX lesson 8 (devkitPro's examples): position
/// xyz, normal and one texture coordinate st, all direct f32.
fn lesson8_format() -> Vec<u8> {
    let mut s = Vec::new();
    // VCD: position, normal direct (bits 9 and 11), texture 0 direct.
    s.extend(cp(CP_VCD_LO, 1 << 9 | 1 << 11));
    s.extend(cp(CP_VCD_HI, 1));
    // VAT 0: position xyz f32 (cnt 1, fmt 4), normal f32 (fmt 4 at bit 10),
    // texture 0 st f32 (cnt bit 21, fmt 4 at bit 22).
    s.extend(cp(CP_VAT_A, 1 | 4 << 1 | 4 << 10 | 1 << 21 | 4 << 22));
    s
}

#[test]
fn a_draw_takes_the_vertex_size_of_its_format() {
    let mut d = Decoder::default();
    let mut s = lesson8_format();
    s.extend([0x80, 0, 24]);
    s.extend(vec![0xAB; 24 * 32]);
    s.extend(bp(0x45, 2));
    let cmds = d.decode(&s).expect("decodes");
    assert_eq!(d.vertex_size(0), 32, "12 position, 12 normal, 8 texture");
    assert_eq!(cmds.len(), 5);
    match &cmds[3] {
        Command::Draw {
            prim,
            vat,
            count,
            data,
        } => {
            assert_eq!(
                (*prim, *vat, *count, data.len()),
                (Primitive::Quads, 0, 24, 768)
            );
        }
        c => panic!("not a draw: {c:?}"),
    }
    assert_eq!(
        cmds[4],
        Command::Bp {
            reg: 0x45,
            value: 2
        }
    );
}

#[test]
fn nbt3_indices_cross_a_burst_without_consuming_finish() {
    for (desc, indices) in [(2, &[1, 0xAB, 3][..]), (3, &[1, 2, 3, 4, 5, 6][..])] {
        let mut s = cp(CP_VCD_LO, 1 << 9 | desc << 11);
        s.extend(cp(CP_VAT_A, 1 << 9 | 1 << 10 | 1 << 31));
        s.resize(26, 0);
        s.extend([0xB8, 0, 1, 7, 8]);
        s.extend(indices);
        s.extend(bp(0x45, 2));
        let mut d = Decoder::default();
        let first = d.decode(&s[..32]).expect("first burst");
        assert!(!first.iter().any(|cmd| matches!(cmd, Command::Draw { .. })));
        let mut data = vec![7, 8];
        data.extend(indices);
        assert_eq!(
            d.decode(&s[32..]).expect("second burst"),
            [
                Command::Draw {
                    prim: Primitive::Points,
                    vat: 0,
                    count: 1,
                    data
                },
                Command::Bp {
                    reg: 0x45,
                    value: 2
                },
            ]
        );
    }
}

#[test]
fn a_command_split_between_bursts_is_decoded_when_complete() {
    let mut d = Decoder::default();
    let mut s = lesson8_format();
    s.extend([0x80, 0, 4]);
    s.extend(vec![1; 4 * 32]);
    s.extend([0x00, 0x48]);
    let mut all = Vec::new();
    for chunk in s.chunks(32) {
        all.extend(d.decode(chunk).expect("decodes"));
    }
    let kinds: Vec<&str> = all
        .iter()
        .map(|c| match c {
            Command::Cp { .. } => "cp",
            Command::Draw { .. } => "draw",
            Command::Nop => "nop",
            Command::InvalidateVertexCache => "inval",
            _ => "other",
        })
        .collect();
    assert_eq!(kinds, ["cp", "cp", "cp", "draw", "nop", "inval"]);
    // A load cut after its opcode waits for the rest.
    assert_eq!(d.decode(&[0x61, 0x45]).expect("decodes"), []);
    assert_eq!(
        d.decode(&[0, 0, 2]).expect("decodes"),
        [Command::Bp {
            reg: 0x45,
            value: 2
        }]
    );
}

#[test]
fn xf_loads_carry_their_words_and_indexed_loads_their_fields() {
    let mut d = Decoder::default();
    let mut s = vec![0x10];
    s.extend((2u32 << 16 | 0x1008).to_be_bytes());
    for v in [1u32, 2, 3] {
        s.extend(v.to_be_bytes());
    }
    s.push(0x28);
    s.extend((7u32 << 16 | 11 << 12 | 0x078).to_be_bytes());
    assert_eq!(
        d.decode(&s).expect("decodes"),
        [
            Command::Xf {
                addr: 0x1008,
                values: vec![1, 2, 3]
            },
            Command::XfIndexed {
                array: 1,
                index: 7,
                len: 12,
                addr: 0x078
            }
        ]
    );
}

#[test]
fn indexed_attributes_and_matrix_indices_take_their_index_sizes() {
    let mut d = Decoder::default();
    // Position matrix index (bit 0), position 16-bit index (3 << 9),
    // colour 0 8-bit index (2 << 13), texture 1 direct s16 st.
    let mut s = cp(CP_VCD_LO, 1 | 3 << 9 | 2 << 13);
    s.extend(cp(CP_VCD_HI, 1 << 2));
    s.extend(cp(CP_VAT_B + 3, 1 | 3 << 1));
    d.decode(&s).expect("decodes");
    assert_eq!(d.vertex_size(3), 1 + 2 + 1 + 4);
    assert_eq!(
        d.vertex_size(0),
        1 + 2 + 1 + 1,
        "format 0: texture 1 as a u8 s"
    );
}

#[test]
fn metrics_and_alternate_quads_preserve_the_stream() {
    for vat in 0..8 {
        let stream = |op: u8| {
            let mut s = cp(CP_VCD_LO, 1 << 9);
            s.extend(cp(CP_VAT_A + vat, 1));
            s.extend(bp(0x44, 7));
            s.push(0x44);
            s.extend([op | vat, 0, 4]);
            s.extend([0x13; 12]);
            s.extend(bp(0x44, 5));
            s.extend(bp(0x45, 2));
            s
        };
        let expected = Decoder::default().decode(&stream(0x80)).unwrap();
        assert!(matches!(expected[4], Command::Draw { vat: v, .. } if v == vat));
        assert_eq!(
            expected[5],
            Command::Bp {
                reg: 0x44,
                value: 5
            }
        );
        assert_eq!(
            expected[6],
            Command::Bp {
                reg: 0x45,
                value: 2
            }
        );
        let s = stream(0x88);
        for split in 0..=s.len() {
            let mut decoder = Decoder::default();
            let mut got = decoder.decode(&s[..split]).unwrap();
            got.extend(decoder.decode(&s[split..]).unwrap());
            assert_eq!(got, expected);
        }
    }
}

#[test]
fn metrics_and_alternate_quads_reach_the_finish_event() {
    let mut gpu = Gpu::default();
    gpu.write(LESSON8_FIFO, &[], &mut |_| {}).unwrap();
    let mut stream = bp(0x44, 7);
    stream.extend([0x44, 0x88, 0, 0]);
    stream.extend(bp(0x44, 5));
    stream.extend(bp(0x45, 2));
    let mut events = Vec::new();
    for burst in stream.chunks(3) {
        gpu.write(burst, &[], &mut |e| match e {
            Event::Draw(d) => events.push(d.regs[state::REGS_BP as usize + 0x44]),
            Event::Finish => events.push(45),
            _ => panic!("unexpected event"),
        })
        .unwrap();
    }
    assert_eq!(events, [7, 45]);
    assert_eq!(gpu.state().bp[0x44], 5);
}

#[test]
fn quads_emit_the_first_triangle_before_the_fourth_vertex() {
    let (st, c) = screen(false);
    let raw: Vec<_> = [
        [-0.5, -0.5, 0.0],
        [0.5, -0.5, 0.0],
        [0.5, 0.5, 0.0],
        [-0.5, 0.5, 0.0],
    ]
    .into_iter()
    .cycle()
    .take(7)
    .flat_map(|p| raw_vertex(p, [90, 140, 210, 255]))
    .collect();
    for (count, triangles) in [0, 0, 0, 1, 2, 2, 2, 3].into_iter().enumerate() {
        let vertices = &raw[..count * vertex::RAW_FLOATS];
        let set = setup::setup(&st, &c, Primitive::Quads, vertices).unwrap();
        assert_eq!(
            set.records.len(),
            triangles * setup::record_words(&c),
            "{count} vertices"
        );
    }
}

#[test]
fn quad_index_order_includes_a_final_triangle() {
    let order = [0, 1, 2, 0, 2, 3, 4, 5, 6];
    for (count, len) in [0, 0, 0, 3, 6, 6, 6, 9].into_iter().enumerate() {
        assert_eq!(vertex::expand(Primitive::Quads, count).1, order[..len]);
    }
}

#[test]
fn metrics_and_alternate_quads_shade_like_regular_quads() {
    let (st, c) = screen(false);
    let raw: Vec<f32> = [
        [-0.5, -0.5, 0.0],
        [0.5, -0.5, 0.0],
        [0.5, 0.5, 0.0],
        [-0.5, 0.5, 0.0],
    ]
    .into_iter()
    .flat_map(|p| raw_vertex(p, [90, 140, 210, 255]))
    .collect();
    let pixel = |op| {
        let prim = Primitive::of(op).unwrap();
        let set = setup::setup(&st, &c, prim, &raw).unwrap();
        assert_eq!(set.records.len(), 2 * setup::record_words(&c));
        let mut regs = st.regs_words();
        regs.extend(set.records);
        run_fragment(&c, &regs, 0, 360, 300)
    };
    for vat in 0..8 {
        assert_eq!(pixel(0x88 | vat), pixel(0x80 | vat));
    }
}

#[test]
fn an_opcode_the_processor_lacks_is_an_error_with_its_offset() {
    let mut d = Decoder::default();
    assert_eq!(
        d.decode(&[0x00, 0x00, 0x13]),
        Err(Error::Opcode { op: 0x13, at: 2 })
    );
}

#[test]
fn bp_loads_take_the_mask_once_and_xf_loads_reach_memory_and_registers() {
    let mut st = State::default();
    let mut d = Decoder::default();
    let mut s = bp(0x28, 0xABCDEF);
    s.extend(bp(BP_MASK_REG, 0x00_00FF));
    s.extend(bp(0x28, 0x123456));
    s.extend(bp(0x29, 0x777777));
    s.push(0x10);
    s.extend((1u32 << 16 | 0x0FFF).to_be_bytes());
    s.extend(5u32.to_be_bytes());
    s.extend(6u32.to_be_bytes());
    let cmds = d.decode(&s).expect("decodes");
    for c in &cmds {
        st.apply(c, &mut d, &mut |_, n| vec![0; n], &mut |_, _| {})
            .expect("applies");
    }
    assert_eq!(st.bp[0x28], 0xABCD56, "only the masked bits changed");
    assert_eq!(st.bp[0x29], 0x777777, "the mask lasts one load");
    assert_eq!((st.xf(0x0FFF), st.xf(0x1000)), (5, 6));
}

#[test]
fn a_display_list_and_an_indexed_load_read_guest_memory() {
    let mut st = State::default();
    let mut d = Decoder::default();
    // Guest memory: a display list at 0x1000 (format, then a 1-vertex
    // point draw with a position matrix index only), and array 12's
    // element 2 at 0x2000 + 2 * 0x30.
    let mut list = cp(CP_VCD_LO, 1);
    list.extend([0xB8, 0, 1, 9]);
    list.extend(bp(0x45, 2));
    list.resize(32, 0);
    let mut ram = vec![0u8; 0x3000];
    ram[0x1000..0x1000 + list.len()].copy_from_slice(&list);
    for k in 0..3u32 {
        let at = 0x2060 + 4 * k as usize;
        ram[at..at + 4].copy_from_slice(&(0x100 + k).to_be_bytes());
    }
    let mut s = cp(state::CP_ARRAY_BASE + 12, 0x2000);
    s.extend(cp(state::CP_ARRAY_STRIDE + 12, 0x30));
    s.push(0x20);
    s.extend((2u32 << 16 | 2 << 12 | 0x040).to_be_bytes());
    s.push(0x40);
    s.extend(0x1000u32.to_be_bytes());
    s.extend((list.len() as u32).to_be_bytes());
    let cmds = d.decode(&s).expect("decodes");
    let mut draws = Vec::new();
    for c in &cmds {
        st.apply(
            c,
            &mut d,
            &mut |a, n| ram[a as usize..a as usize + n].to_vec(),
            &mut |st, c| {
                if matches!(c, Command::Draw { .. }) {
                    draws.push((st.cp[CP_VCD_LO as usize], c.clone()));
                }
            },
        )
        .expect("applies");
    }
    assert_eq!(
        (st.xf(0x40), st.xf(0x41), st.xf(0x42)),
        (0x100, 0x101, 0x102),
        "the indexed load: 3 words from element 2"
    );
    assert_eq!(draws.len(), 1);
    assert_eq!(draws[0].0, 1, "the list's CP load applied before its draw");
    assert!(matches!(&draws[0].1, Command::Draw { count: 1, data, .. } if data == &[9]));
    assert_eq!(st.bp[0x45], 2);
}

fn call_list(addr: u32, size: u32) -> Vec<u8> {
    let mut bytes = vec![0x40];
    bytes.extend(addr.to_be_bytes());
    bytes.extend(size.to_be_bytes());
    bytes
}

#[test]
fn list_replay_checks_bytes_and_layout_and_reapplies_registers() {
    let mut d = Decoder::default();
    let mut st = State::default();
    let mut list = vec![0xb8, 0, 1, 0x13, 0];
    list.extend(cp(CP_VCD_LO, 3));
    list.extend(bp(0x45, 2));
    list.resize(32, 0);
    let call = Command::CallList { addr: 32, size: 32 };
    for (lo, byte, hits) in [(1, 19, 0), (1, 19, 1), (1, 21, 1), (3, 21, 1), (3, 21, 2)] {
        d.decode(&cp(CP_VCD_LO, lo)).unwrap();
        st.cp[CP_VCD_LO as usize] = lo;
        list[3] = byte;
        let mut draws = Vec::new();
        let mut finishes = 0;
        st.apply(
            &call,
            &mut d,
            &mut |_, _| list.clone(),
            &mut |_, cmd| match cmd {
                Command::Draw { data, .. } => draws.push(data.clone()),
                Command::Bp { reg: 0x45, .. } => finishes += 1,
                _ => panic!("unexpected event"),
            },
        )
        .unwrap();
        let expected = if lo == 3 { vec![byte, 0] } else { vec![byte] };
        assert_eq!(draws, [expected]);
        assert_eq!(finishes, 1);
        assert_eq!(d.cp(CP_VCD_LO), 3);
        assert_eq!(st.cp[CP_VCD_LO as usize], 3);
        assert_eq!(d.list_hits, hits);
    }
}

#[test]
fn display_list_vcd_changes_take_effect_at_the_call() {
    let mut list = vec![0xB8, 0, 1, 0x13];
    list.extend(cp(CP_VCD_LO, 3));
    list.resize(32, 0);
    let mut bytes = bp(0x28, 7 << 7);
    bytes.extend(cp(CP_VCD_LO, 1));
    bytes.extend(call_list(0, 32));
    bytes.extend([0xB8, 0, 1, 0x14, 0x15]);
    bytes.extend(cp(CP_VCD_LO, 0));
    bytes.extend(bp(0x45, 2));
    for chunk in [bytes.len(), 1] {
        let mut gpu = Gpu::default();
        let mut events = Vec::new();
        for part in bytes.chunks(chunk) {
            gpu.write(part, &list, &mut |e| match e {
                Event::Draw(_) => events.push("draw"),
                Event::Finish => events.push("finish"),
                _ => panic!("unexpected event"),
            })
            .expect("valid list and outer draws");
        }
        assert_eq!(events, ["draw", "draw", "finish"]);
        assert_eq!(gpu.state().cp[CP_VCD_LO as usize], 0);

        let mut dec = Decoder::default();
        let mut st = State::default();
        let mut payloads = Vec::new();
        for part in bytes.chunks(chunk) {
            let err = dec.walk(part, |dec, cmd| {
                st.apply(&cmd, dec, &mut |_, _| list.clone(), &mut |_, c| {
                    if let Command::Draw { data, .. } = c {
                        payloads.push(data.clone());
                    }
                })
                .unwrap();
            });
            assert_eq!(err, None);
        }
        assert_eq!(payloads, [vec![0x13], vec![0x14, 0x15]]);
    }
}

#[test]
fn display_list_self_call_is_ignored_without_losing_either_tail() {
    let mut list = call_list(0, 32);
    list.extend(bp(0x45, 2));
    list.resize(32, 0);
    let mut gpu = Gpu::default();
    let mut bytes = call_list(0, 32);
    bytes.extend([0x61, 0x45]);
    let mut finishes = 0;
    let mut sink = |e: Event| {
        assert!(matches!(e, Event::Finish));
        finishes += 1;
    };
    assert!(matches!(
        gpu.write(&bytes, &list, &mut sink),
        Err(gpu::Fault::Stream(Error::NestedList { at: 0 }))
    ));
    gpu.write(&[0, 0, 2], &list, &mut sink).unwrap();
    assert_eq!(finishes, 2);
}

#[test]
fn display_list_call_uses_complete_bursts_only() {
    assert_eq!(
        Decoder::default().decode(&call_list(63, 39)).unwrap(),
        [Command::CallList { addr: 32, size: 32 }]
    );
}

#[test]
fn display_list_outside_ram_is_a_fault_not_zero_padding() {
    let mut gpu = Gpu::default();
    let mut bytes = call_list(32, 32);
    bytes.extend(bp(0x45, 2));
    let mut finishes = 0;
    assert!(matches!(
        gpu.write(&bytes, &[0; 63], &mut |_| finishes += 1),
        Err(gpu::Fault::Stream(Error::ListRange { addr: 32, size: 32 }))
    ));
    assert_eq!(finishes, 1);
}

/// A Wii game keeps display lists, vertex arrays, palettes and textures in
/// MEM2 (physical 0x1000_0000 up); MEM1-only reads give it zeros.
#[test]
fn a_wii_display_list_and_its_palette_load_read_mem2() {
    let mut list = [bp(0x64, 0x1000_0040 >> 5), bp(0x65, 1 << 10)].concat();
    list.resize(32, 0);
    let mut mem2 = vec![0u8; 0x80];
    mem2[..32].copy_from_slice(&list);
    mem2[0x40..0x60].fill(0x5a);
    let mut gpu = Gpu::default();
    gpu.set_hollywood(true);
    let ram = gpu::Ram {
        mem1: &[0; 64],
        mem2: &mem2,
    };
    gpu.write(&call_list(0x1000_0000, 32), &ram, &mut |_| {})
        .unwrap();
    assert_eq!(gpu.state().tlut[..32], [0x5a; 32]);
    // Past MEM2's end the list is a fault, as past MEM1's.
    assert!(matches!(
        gpu.write(&call_list(0x1000_0060, 64), &ram, &mut |_| {}),
        Err(gpu::Fault::Stream(Error::ListRange { .. }))
    ));
}

#[test]
fn a_copy_releases_memory_before_the_next_list_command() {
    let mem = std::cell::RefCell::new(vec![0u8; 64]);
    let mut list = [bp(0x52, 0), bp(0x64, 1), bp(0x65, 1 << 10)].concat();
    list.resize(32, 0); // call sizes are whole 32-byte lines
    mem.borrow_mut()[..list.len()].copy_from_slice(&list);
    let mut gpu = Gpu::default();
    gpu.write_scoped(
        &[0x40, 0, 0, 0, 0, 0, 0, 0, 32],
        || std::cell::Ref::map(mem.borrow(), Vec::as_slice),
        &mut |e| {
            if let Event::Copy(_) = e {
                mem.borrow_mut()[32] = 0xa5;
            }
        },
    )
    .unwrap();
    assert_eq!(gpu.state().tlut[0], 0xa5);
}

#[test]
fn a_display_list_cut_inside_a_command_is_an_error() {
    let mut d = Decoder::default();
    assert_eq!(
        d.decode_list(&[0x00, 0x61, 0x45]),
        Err(Error::Truncated { at: 1 })
    );
}

/// The state of the first draw of devkitPro's neheGX lesson 8, as its
/// stream left it (the registers the configuration reads).
fn lesson8_state() -> State {
    let mut st = State::default();
    for (r, v) in [
        (0x00u8, 0x000011u32),
        (0x28, 0x049040),
        (0xC0, 0x08AC8F),
        (0xC1, 0x08F2D0),
        (0xF3, 0x3F0000),
        (0xF6, 0x018064),
        (0xF7, 0x01806E),
    ] {
        st.bp[r as usize] = v;
    }
    st.cp[CP_VCD_LO as usize] = 0xA00;
    st.cp[CP_VCD_HI as usize] = 1;
    st.cp[CP_VAT_A as usize] = 1 | 4 << 1 | 4 << 10 | 1 << 21 | 4 << 22;
    for (a, v) in [
        (0x1009u16, 1u32),
        (0x100E, 0x506),
        (0x1010, 0x506),
        (0x103F, 1),
        (0x1040, 0x282),
    ] {
        st.apply(
            &Command::Xf {
                addr: a,
                values: vec![v],
            },
            &mut Decoder::default(),
            &mut |_, n| vec![0; n],
            &mut |_, _| {},
        )
        .expect("applies");
    }
    st
}

#[test]
fn lesson8s_draw_is_one_lit_channel_one_texgen_and_a_blend_stage() {
    let c = Config::of(&lesson8_state(), 0).expect("drawable");
    let lit = config::Channel {
        mat_vertex: false,
        lit: true,
        lights: 1,
        amb_vertex: false,
        diffuse: 2,
        attn: 0,
    };
    assert_eq!(c.channels, [(lit, lit)]);
    assert_eq!(
        c.texgens,
        [config::TexGen {
            emboss_light: 0,
            kind: 0,
            post: None,
            normalize: false,
            stq: true,
            abc1: false,
            source: 5
        }]
    );
    assert_eq!(c.stages.len(), 1);
    let s = c.stages[0];
    assert_eq!((s.texmap, s.texcoord, s.channel), (Some(0), 0, 0));
    // GX_BLEND's colour: lerp(RASC, ONE, TEXC) + ZERO (inputs 0xA RASC,
    // 0xC ONE, 0x8 TEXC, 0xF ZERO). The alpha inputs as the stream set
    // them: a ZERO, b TEXA, c RASA, d RASA.
    assert_eq!(s.color.abcd, [0xA, 0xC, 0x8, 0xF]);
    assert_eq!(s.alpha.abcd, [7, 4, 5, 5]);
    assert!(s.color.clamp && s.alpha.clamp);
    assert_eq!(c.swaps[0], [0, 1, 2, 3], "the identity swap");
    assert_eq!(c.alpha_test, (7, 7, 0), "always passes");
    assert!(!c.ortho);
}

#[test]
fn absent_tev_coord_uses_zero_or_black() {
    let mut st = lesson8_state();
    st.bp[0x28] = 0x43;
    let frag = |st: &State| {
        let c = Config::of(st, 0).expect("drawable");
        shader::fragment(&c, shader::Pe::Ordered).expect("map 3")
    };
    let coord_zero = frag(&st);
    st.bp[0x28] |= 7 << 3;
    assert_eq!(frag(&st), coord_zero);
    st.bp[0] &= !15;
    st.xf_regs[0x3f] = 0;
    let black = frag(&st);
    st.bp[0x28] = 0;
    assert_eq!(black, frag(&st));
}

#[test]
fn indirect_maps_and_commands_select_the_program_but_matrices_are_data() {
    let mut st = lesson8_state();
    st.bp[0] |= 1 << 16;
    st.bp[0x27] = 3 | 7 << 3;
    st.bp[0x10] = 1 << 9 | 1 << 7 | 7 << 4;
    let config = |st: &State| Config::of(st, 0).expect("indirect map 3");
    let c = config(&st);
    drawable("indirect", &c);
    st.bp[0x27] = 3;
    assert_eq!(
        config(&st),
        c,
        "absent IREF coordinate reads coordinate zero"
    );
    st.bp[0x06] = 0x80_0200;
    assert_eq!(config(&st), c, "matrix and exponent are uniforms");
    st.bp[0x27] = 2;
    assert_ne!(config(&st), c);
    st.bp[0x27] = 3;
    for mode in [5, 9] {
        st.bp[0x10] = mode << 9 | 1 << 7 | 7 << 4;
        let dynamic = config(&st);
        assert_ne!(dynamic, c);
        drawable("indirect-dynamic", &dynamic);
    }
}

#[test]
fn more_than_four_indirect_stages_is_invalid() {
    let mut st = lesson8_state();
    st.bp[0x00] |= 5 << 16;
    assert!(Config::of(&st, 0).is_err(), "indirect stages");
}

/// Runs `spirv-val --target-env vulkan1.2` on a program; false when the
/// validator is not installed.
fn validates(name: &str, words: &[u32]) -> bool {
    let dir = std::env::temp_dir().join(format!("relift-flipper-{}-{name}", std::process::id()));
    std::fs::create_dir_all(&dir).expect("temp dir");
    let path = dir.join(format!("{name}.spv"));
    let bytes: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
    relift_cache::write_if_changed(&path, &bytes).expect("writes");
    let out = match relift_proc::command("spirv-val")
        .args(["--target-env", "vulkan1.2"])
        .arg(&path)
        .output()
    {
        Ok(o) => o,
        Err(_) => return false,
    };
    let _ = std::fs::remove_dir_all(&dir);
    assert!(
        out.status.success(),
        "{name}: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    true
}

/// A configuration well beyond lesson 8: two channels, two texture
/// coordinate generators, three stages using texture, both colours, the
/// registers and the constants, an alpha test, orthographic projection.
fn harder_config() -> Config {
    let mut c = Config::of(&lesson8_state(), 0).expect("drawable");
    // Direct colours 0 and 1 (VCD bits 13 and 15).
    c.vcd[0] |= 2 << 13 | 2 << 15;
    let lit = c.channels[0].0;
    let plain = config::Channel {
        mat_vertex: true,
        lit: false,
        lights: 0,
        amb_vertex: true,
        diffuse: 0,
        attn: 0,
    };
    c.channels = vec![(lit, lit), (plain, plain)];
    c.texgens = vec![
        config::TexGen {
            emboss_light: 0,
            kind: 0,
            post: None,
            normalize: false,
            stq: true,
            abc1: false,
            source: 5,
        },
        config::TexGen {
            emboss_light: 0,
            kind: 0,
            post: None,
            normalize: false,
            stq: false,
            abc1: true,
            source: 1,
        },
    ];
    let base = c.stages[0];
    let comb = |abcd: [u8; 4], sub: bool, scale: u8, dest: u8, clamp: bool| config::Combiner {
        abcd,
        bias: 1,
        sub,
        clamp,
        scale,
        dest,
    };
    c.stages = vec![
        config::Stage {
            color: comb([8, 0, 10, 15], false, 1, 1, true),
            alpha: comb([4, 7, 5, 6], true, 2, 0, false),
            ..base
        },
        config::Stage {
            texmap: Some(1),
            texcoord: 1,
            channel: 1,
            color: comb([2, 4, 9, 0], true, 3, 0, true),
            alpha: comb([1, 2, 3, 0], false, 0, 2, true),
            ras_swap: 1,
            tex_swap: 2,
            kcsel: 12,
            kasel: 20,
            indirect: base.indirect,
        },
        config::Stage {
            texmap: None,
            texcoord: 0,
            channel: 7,
            color: comb([6, 0xE, 0xD, 4], false, 0, 0, false),
            alpha: comb([0, 7, 7, 3], false, 0, 0, true),
            ..base
        },
    ];
    c.swaps = [[0, 1, 2, 3], [2, 1, 0, 3], [0, 0, 0, 0], [3, 2, 1, 0]];
    c.alpha_test = (4, 1, 3);
    c.ortho = true;
    c
}

#[test]
fn lesson8s_programs_are_valid_spirv() {
    let c = Config::of(&lesson8_state(), 0).expect("drawable");
    let v = shader::vertex(&c).expect("vertex");
    let f = shader::fragment(&c, shader::Pe::Interlock).expect("fragment");
    assert_eq!((v[0], f[0]), (0x0723_0203, 0x0723_0203), "SPIR-V magic");
    let ok = validates("lesson8-vert", &v) & validates("lesson8-frag", &f);
    if !ok {
        eprintln!("spirv-val not on PATH: programs generated, not validated");
    }
}

#[test]
fn a_harder_tev_setup_gives_valid_spirv() {
    let c = harder_config();
    let v = shader::vertex(&c).expect("vertex");
    let f = shader::fragment(&c, shader::Pe::Interlock).expect("fragment");
    let ok = validates("hard-vert", &v) & validates("hard-frag", &f);
    if !ok {
        eprintln!("spirv-val not on PATH: programs generated, not validated");
    }
    let plain = shader::fragment(
        &Config::of(&lesson8_state(), 0).unwrap(),
        shader::Pe::Interlock,
    )
    .unwrap();
    assert_ne!(f, plain, "the setups give different programs");
}

/// Frame 1 of devkitPro's neheGX lesson 8 as its CPU wrote the gather
/// pipe (one textured quad draw of 24 vertices, two copies to the XFB, a
/// finish).
const LESSON8_FIFO: &[u8] = include_bytes!("testdata/lesson08-frame1.fifo");

#[test]
fn lesson8s_frame_drives_the_gpu_to_a_draw_two_copies_and_a_finish() {
    // A synthetic main memory: lesson 8's texture (RGB565 128x128 at
    // 0xE86 << 5) filled tile by tile with the tile's number.
    let mut mem = vec![0u8; 0x18_0000];
    let tex = 0xE86usize << 5;
    for t in 0..32 * 32 {
        for k in 0..16 {
            let at = tex + 32 * t + 2 * k;
            mem[at..at + 2].copy_from_slice(&(t as u16).to_be_bytes());
        }
    }
    let mut gpu = Gpu::default();
    let mut log = Vec::new();
    let mut draws = Vec::new();
    for burst in LESSON8_FIFO.chunks(32) {
        gpu.write(burst, &mem, &mut |e| match e {
            Event::Draw(d) => {
                // The triangle records must be included when sizing the register
                // buffer, not added by doubling the finished prefix allocation.
                assert_eq!(d.regs.capacity(), d.regs.len());
                log.push("draw".to_string());
                draws.push((
                    d.programs.key,
                    d.programs.vert.clone(),
                    d.programs.frag.clone(),
                    d.topology,
                    d.vertices.clone(),
                    d.maps.clone(),
                    d.viewport,
                    d.scissor,
                    d.regs.len(),
                ));
            }
            Event::Copy(c) => log.push(format!(
                "copy {:#x} {} {:?} {}",
                c.dest, c.to_texture, c.src, c.frame
            )),
            Event::Token { value, interrupt } => log.push(format!("token {value} {interrupt}")),
            Event::Finish => log.push("finish".into()),
            Event::Feedback(..) => {}
        })
        .expect("the stream decodes and its draw is drawn");
    }
    assert_eq!(
        log,
        [
            "copy 0x138960 false [0, 0, 640, 480] 1",
            "draw",
            "copy 0x138960 false [0, 0, 640, 480] 2",
            "finish"
        ]
    );
    let (_, vert, frag, topo, verts, maps, vp, sc, nregs) = &draws[0];
    assert_eq!(*topo, vertex::Topology::Triangles);
    // 6 quads, 12 triangles, some culled or clipped away: three vertices
    // and one record a triangle.
    let tris = verts.len() / (3 * shader::VERTEX_FLOATS);
    assert!(tris > 0 && verts.len() % (3 * shader::VERTEX_FLOATS) == 0);
    let c = Config::of(&lesson8_state(), 0).unwrap();
    assert_eq!(*nregs, state::REGS_WORDS + tris * setup::record_words(&c));
    assert_eq!(*vp, setup::VIEWPORT);
    assert_eq!(*sc, [0, 0, 640, 480]);
    let m = maps[0].as_ref().expect("map 0 sampled");
    assert!(maps[1..].iter().all(Option::is_none));
    assert_eq!((m.map.width, m.map.height, m.map.format), (128, 128, 4));
    assert_eq!((m.map.wrap_s, m.map.mag_linear), (1, true));
    // Texel (5, 9): tile (1, 2) of 32 a row, number 65 = blue 1, green 2.
    let px = &m.rgba[(9 * 128 + 5) * 4..][..4];
    assert_eq!(px, [0, 8, 8, 255]);
    let ok = validates("l8fifo-vert", vert) & validates("l8fifo-frag", frag);
    if !ok {
        eprintln!("spirv-val not on PATH: programs generated, not validated");
    }
    // The same frame again: the same key, the same texture id.
    let mut again = Vec::new();
    gpu.write(LESSON8_FIFO, &mem, &mut |e| {
        if let Event::Draw(d) = e {
            again.push((d.programs.key, d.maps[0].as_ref().unwrap().id));
        }
    })
    .unwrap();
    assert_eq!(again, [(draws[0].0, m.id)]);
}

#[test]
fn adjacent_draws_reuse_decoded_config_until_a_register_or_vat_changes() {
    let mut gpu = Gpu::default();
    let mut list = bp(0xF5, 4);
    list.extend([0x90, 0, 0]);
    list.resize(32, 0);
    let mut keys = Vec::new();
    config::BUILDS.set(0);
    let mut write = |bytes: &[u8]| {
        gpu.write(bytes, &list, &mut |event| {
            if let Event::Draw(d) = event {
                keys.push(d.programs.key);
            }
        })
        .unwrap();
        config::BUILDS.get()
    };
    assert_eq!(write(&[0x90, 0, 0, 0x90, 0, 0]), 1);
    assert_eq!(write(&[0x91, 0, 0]), 2);
    assert_eq!(write(&cp(CP_VAT_A + 1, 1)), 2);
    assert_eq!(write(&[0x91, 0, 0]), 3);
    assert_eq!(write(&[0x10, 0, 0, 0x10, 0x26, 0, 0, 0, 1, 0x91, 0, 0]), 4);
    assert_eq!(write(&call_list(0, 32)), 5);
    assert_eq!(write(&[0x90, 0, 0]), 5);
    assert_eq!(keys[0], keys[1]);
    assert_ne!(keys[2], keys[3]);
    assert_ne!(keys[3], keys[4]);
    assert_ne!(keys[4], keys[5]);
    assert_eq!(keys[5], keys[6]);
}

#[test]
fn consecutive_equal_programs_skip_the_hash_and_pe_changes_invalidate() {
    let mut gpu = Gpu::default();
    let mem = vec![0u8; 0x18_0000];
    let mut programs = Vec::new();
    for i in 0..3 {
        if i == 2 {
            gpu.set_pe(shader::Pe::Ordered);
        }
        gpu.write(LESSON8_FIFO, &mem, &mut |event| {
            if let Event::Draw(d) = event {
                programs.push(d.programs.clone());
            }
        })
        .unwrap();
        assert_eq!(gpu.program_lookups(), 1);
    }
    assert!(std::sync::Arc::ptr_eq(&programs[0], &programs[1]));
    assert!(!std::sync::Arc::ptr_eq(&programs[1], &programs[2]));
}

#[test]
fn compact_empty_draw_keeps_pe_state_without_reading_textures() {
    let mut gpu = Gpu::default();
    let mem = vec![0; 0x18_0000];
    gpu.write(LESSON8_FIFO, &mem, &mut |_| {}).unwrap();
    let mut bytes = bp(0x43, 0x1a);
    bytes.extend([0x90, 0, 0]);
    let mut expected = None;
    gpu.write(&bytes, &mem, &mut |event| {
        if let Event::Draw(d) = event {
            assert!(d.vertices.is_empty() && d.maps[0].is_some());
            expected = Some((d.regs[0x1100], d.regs[0x1143]));
        }
    })
    .unwrap();
    assert_eq!(expected.unwrap().1, 0x1a);
    let before = gpu.texture_bytes_compared();
    let mut compact = Vec::new();
    let ram = std::cell::RefCell::new(mem);
    gpu.write_scoped_empty(
        &bytes,
        || std::cell::Ref::map(ram.borrow(), Vec::as_slice),
        Some(&mut |mode, pe| {
            compact.push((mode, pe));
            ram.borrow_mut()[0xE86 << 5] ^= 1;
        }),
        &mut |_| panic!("unexpected full event"),
    )
    .unwrap();
    assert_eq!(compact, [expected.unwrap()]);
    assert_eq!(gpu.texture_bytes_compared(), before);
    let hashed = gpu.texture_bytes_hashed();
    gpu.write(LESSON8_FIFO, ram.borrow().as_slice(), &mut |_| {})
        .unwrap();
    assert!(gpu.texture_bytes_hashed() > hashed);
}

#[test]
fn a_texture_drawn_again_unchanged_is_not_hashed_again() {
    // lesson 8's frame over a memory with its texture's bytes set.
    let mut mem = vec![0u8; 0x18_0000];
    let tex = 0xE86usize << 5;
    for (i, b) in mem[tex..tex + 128 * 128 * 2].iter_mut().enumerate() {
        *b = (i * 7) as u8;
    }
    let mut gpu = Gpu::default();
    let mut ids = Vec::new();
    let run = |gpu: &mut Gpu, mem: &[u8], ids: &mut Vec<u64>| {
        let mut addr = 0;
        gpu.write(LESSON8_FIFO, mem, &mut |e| {
            if let Event::Draw(d) = e {
                let m = d.maps[0].as_ref().expect("map 0");
                ids.push(m.id);
                addr = m.map.addr;
            }
        })
        .expect("the stream decodes");
        addr
    };
    let addr = run(&mut gpu, &mem, &mut ids);
    let first = gpu.texture_bytes_hashed();
    assert!(first > 0);
    // The same frame again: no texture byte hashed, the same id.
    run(&mut gpu, &mem, &mut ids);
    assert_eq!(gpu.texture_bytes_hashed(), first);
    assert_eq!(ids[1], ids[0]);
    // One texel byte changed: hashed again, a new id.
    assert_eq!(addr as usize & 0x3FFF_FFFF, tex);
    mem[tex + 5] ^= 0xFF;
    run(&mut gpu, &mem, &mut ids);
    assert_eq!(gpu.texture_bytes_hashed(), 2 * first);
    assert_ne!(ids[2], ids[0]);
}

#[test]
fn with_write_stamps_a_texture_rewritten_between_draws_is_read_again() {
    use std::sync::Arc as A;
    use std::sync::atomic::{AtomicU64, Ordering};
    let mut mem = vec![0u8; 0x18_0000];
    let tex = 0xE86usize << 5;
    for (i, b) in mem[tex..tex + 128 * 128 * 2].iter_mut().enumerate() {
        *b = (i * 7) as u8;
    }
    // The host's stamp of the texture's pages: moved by hand where a write happens.
    let stamp = A::new(AtomicU64::new(1));
    let seen = stamp.clone();
    let mut gpu = Gpu::default();
    gpu.set_stamps(Some(Box::new(move |addr, n| {
        assert_eq!((addr as usize & 0x3FFF_FFFF, n), (tex, 128 * 128 * 2));
        seen.load(Ordering::Relaxed)
    })));
    let run = |gpu: &mut Gpu, mem: &[u8]| {
        let mut ids = Vec::new();
        gpu.write(LESSON8_FIFO, mem, &mut |e| {
            if let Event::Draw(d) = e {
                let m = d.maps[0].as_ref().expect("map 0");
                ids.push((m.id, m.rgba[0..4].to_vec()));
            }
        })
        .expect("the stream decodes");
        ids.pop().expect("a draw")
    };
    let a = run(&mut gpu, &mem);
    let hashed = gpu.texture_bytes_hashed();
    // Drawn again, stamp unchanged: no byte compared or hashed.
    assert_eq!(run(&mut gpu, &mem), a);
    assert_eq!(gpu.texture_bytes_hashed(), hashed);
    assert_eq!(gpu.texture_bytes_compared(), 0);
    // Texel (0, 0) rewritten between the draws, its stamp moved: read again.
    mem[tex] ^= 0xFF;
    stamp.fetch_add(1, Ordering::Relaxed);
    let b = run(&mut gpu, &mem);
    assert_ne!(b.0, a.0);
    assert_ne!(b.1, a.1, "the new texel is sampled");
    assert_eq!(gpu.texture_bytes_hashed(), 2 * hashed);
}

fn tmem_write(gpu: &mut Gpu, mem: &[u8], regs: &[(u8, u32)]) {
    let stream: Vec<_> = regs.iter().flat_map(|&(r, v)| bp(r, v)).collect();
    gpu.write(&stream, mem, &mut |_| {}).unwrap();
}

fn tmem_draw(gpu: &mut Gpu, mem: &[u8]) -> Vec<u8> {
    let mut rgba = Vec::new();
    gpu.write(&[0x80, 0, 0], mem, &mut |e| {
        if let Event::Draw(d) = e {
            rgba.extend_from_slice(&d.maps[0].as_ref().unwrap().rgba);
        }
    })
    .unwrap();
    rgba
}

#[test]
fn tmem_preload_survives_ram_writes_and_automatic_invalidation() {
    let mut gpu = Gpu::default();
    let mut mem = [0; 128];
    gpu.write(LESSON8_FIFO, &mem, &mut |_| {}).unwrap();
    gpu.set_stamps(Some(Box::new(|_, _| 1)));
    mem[0] = 0xf8;
    tmem_write(
        &mut gpu,
        &mem,
        &[
            (0x60, 0),
            (0x61, 17),
            (0x63, 1),
            (0x88, 4 << 20 | 3 << 10 | 3),
            (0x8c, 1 << 21 | 17),
            (0x94, 0),
            (0x80, 0),
        ],
    );
    mem[..2].copy_from_slice(&[0, 31]);
    assert_eq!(&tmem_draw(&mut gpu, &mem)[..4], &[255, 0, 0, 255]);
    let hashed = gpu.texture_bytes_hashed();
    tmem_write(&mut gpu, &mem, &[(0x66, 0x1000), (0x63, 0)]);
    assert_eq!(&tmem_draw(&mut gpu, &mem)[..4], &[255, 0, 0, 255]);
    assert_eq!(gpu.texture_bytes_hashed(), hashed);
    tmem_write(&mut gpu, &mem, &[(0x63, 1)]);
    assert_eq!(&tmem_draw(&mut gpu, &mem)[..4], &[0, 0, 255, 255]);
    tmem_write(&mut gpu, &mem, &[(0x8c, 17)]);
    assert_eq!(&tmem_draw(&mut gpu, &mem)[..4], &[0, 0, 255, 255]);
    gpu.set_stamps(None);
    assert_eq!(&tmem_draw(&mut gpu, &mem)[..4], &[0, 0, 255, 255]);
    mem[..2].copy_from_slice(&[0x07, 0xe0]);
    tmem_write(&mut gpu, &mem, &[(0x66, 0x1000)]);
    assert_eq!(&tmem_draw(&mut gpu, &mem)[..4], &[0, 255, 0, 255]);
}

#[test]
fn tmem_preload_alternates_mips_and_shares_the_upper_bank_with_tlut() {
    let mut gpu = Gpu::default();
    let mut mem = [0; 128];
    gpu.write(LESSON8_FIFO, &mem, &mut |_| {}).unwrap();
    for (i, line) in mem.as_chunks_mut::<32>().0.iter_mut().enumerate() {
        line.fill([11, 33, 22, 44][i]);
    }
    tmem_write(
        &mut gpu,
        &mem,
        &[
            (0x60, 0),
            (0x61, 9),
            (0x63, 2),
            (0x60, 2),
            (0x61, 0x4000),
            (0x63, 2),
            (0x88, 1 << 20 | 3 << 10 | 7),
            (0x8c, 1 << 21 | 9),
            (0x90, 0x4000),
            (0x80, 1 << 5),
        ],
    );
    assert_eq!(&gpu.state().tlut[..2], &[22, 22]);
    let rgba = tmem_draw(&mut gpu, &mem);
    assert_eq!([0, 32, 40, 42].map(|i| rgba[i * 4]), [11, 22, 33, 44]);
    tmem_write(&mut gpu, &mem, &[(0x64, 0), (0x65, 1 << 10)]);
    assert_eq!(tmem_draw(&mut gpu, &mem)[32 * 4], 11);
}

#[test]
fn tmem_preload_deinterleaves_rgba8_lines() {
    let mut gpu = Gpu::default();
    let mut mem = [0; 128];
    gpu.write(LESSON8_FIFO, &mem, &mut |_| {}).unwrap();
    for (i, pair) in mem.as_chunks_mut::<2>().0.iter_mut().enumerate() {
        let n = (i / 16) as u8 * 2;
        pair.copy_from_slice(&[n + 1, n + 2]);
    }
    tmem_write(
        &mut gpu,
        &mem,
        &[
            (0x60, 0),
            (0x61, 9),
            (0x62, 0x4000),
            (0x63, 3 << 15 | 2),
            (0x88, 6 << 20 | 3 << 10 | 7),
            (0x8c, 1 << 21 | 9),
            (0x90, 0x4000),
            (0x80, 0),
        ],
    );
    mem.fill(0);
    assert_eq!(&gpu.state().tlut[32..34], &[7, 8]);
    let rgba = tmem_draw(&mut gpu, &mem);
    assert_eq!(&rgba[..4], &[2, 3, 4, 1]);
    assert_eq!(&rgba[16..20], &[6, 7, 8, 5]);
}

#[test]
fn a_bad_opcode_is_reported_and_the_stream_goes_on() {
    let mut gpu = Gpu::default();
    let mut n = 0;
    let r = gpu.write(&[0x00, 0x13, 0x61, 0x45], &[], &mut |_| n += 1);
    assert_eq!(
        r,
        Err(gpu::Fault::Stream(Error::Opcode { op: 0x13, at: 1 }))
    );
    let r = gpu.write(&bp(0x45, 2), &[], &mut |e| {
        assert!(matches!(e, Event::Finish));
        n += 1;
    });
    assert_eq!((r, n), (Ok(()), 1), "resynchronized at the next write");
}

#[test]
fn a_draw_not_drawn_yet_is_named_and_skipped() {
    let mut gpu = Gpu::default();
    let mut s = lesson8_format();
    // GEN_MODE: invalid indirect stage count.
    s.extend(bp(0x00, 5 << 16));
    s.extend([0x80, 0, 0]);
    s.extend(bp(0x45, 2));
    let mut ev = 0;
    let r = gpu.write(&s, &[], &mut |_| ev += 1);
    assert!(matches!(r, Err(gpu::Fault::Draw(_))));
    assert_eq!(ev, 1, "only the finish");
}

#[test]
fn nbt3_and_single_index_match_direct_basis_and_emboss_before_scaling() {
    let (mut st, _) = screen(false);
    st.bp[0] = 4;
    st.xf_regs[9] = 0;
    st.xf_regs[0x3F] = 4;
    st.xf_regs[0x40] = 3 << 7 | 4;
    st.xf_regs[0x41] = 4 << 7 | 4;
    st.xf_regs[0x42] = 5 << 7 | 2;
    st.xf_regs[0x43] = 1 << 4 | 2 << 12 | 5 << 15;
    st.bp[0x34..0x38].copy_from_slice(&[7, 3, 3, 7]);
    st.xf_mem[0x400..0x409]
        .copy_from_slice(&[2.0f32, 0., 0., 0., 3., 0., 0., 0., 1.].map(f32::to_bits));
    st.xf_mem[0x65A] = 4.0f32.to_bits();
    st.cp[CP_VCD_HI as usize] = 1;
    st.cp[0xA1] = 16;
    st.cp[0xB1] = 12;
    let basis = [0, 0, 64, 8, 0, 0, 0xF0, 32, 0];
    for (desc, split, indices) in [
        (1, false, &basis[..]),
        (2, false, &[1][..]),
        (2, true, &[1, 3, 2][..]),
        (3, true, &[0, 1, 1, 3, 0, 2][..]),
    ] {
        st.cp[CP_VCD_LO as usize] = 1 << 9 | desc << 11;
        st.cp[CP_VAT_A as usize] = 1 << 9 | 1 << 10 | 1 << 21 | 2 << 25 | u32::from(split) << 31;
        let mut data = vec![0, 0];
        data.extend(indices);
        data.extend([1, 3]);
        let mut ram = vec![0; 16 + 260 * 12];
        if split {
            ram[28..31].copy_from_slice(&basis[..3]);
            let b = 16 + 12 * if desc == 3 { 259 } else { 3 } + 3;
            ram[b..b + 3].copy_from_slice(&basis[3..6]);
            ram[46..49].copy_from_slice(&basis[6..]);
        } else {
            ram[28..37].copy_from_slice(&basis);
        }
        let raw = vertex::unpack(&st.cp, 0, 1, &data, &mut |a, n| {
            ram[a as usize..a as usize + n].to_vec()
        });
        assert_eq!(&raw[3..6], &[0., 0., 1.]);
        let c = Config::of(&st, 0).expect("emboss");
        xf::check(&c).expect("emboss does not read the regular source row");
        let v = xf::transform(&st, &c, &raw);
        assert_eq!(v.tex[0], [0.125, 0., 1.]);
        assert_eq!(v.tex[1], [-0.25, 0.5, 1.]);
        assert_eq!(v.tex[2], [2., 3., 1.]);
        assert_eq!(v.tex[3], [2., 2., 1.]);
    }
}

#[test]
fn a_channel_from_an_absent_vertex_colour_reads_white() {
    // neheGX lesson 2: the channel takes the vertex colour (GX_Init's
    // default) but the descriptor has only a position.
    let (st, mut c) = screen(false);
    c.vcd[0] &= !(3 << 13 | 3 << 15);
    let mut raw = [0f32; vertex::RAW_FLOATS];
    raw[6..10].copy_from_slice(&[0.1, 0.2, 0.3, 0.4]);
    let v = xf::transform(&st, &c, &raw);
    assert_eq!(v.color[0], [255; 4]);
    c.vcd[0] |= 2 << 13;
    let v = xf::transform(&st, &c, &raw);
    assert_eq!(v.color[0], [26, 51, 77, 102], "present: the vertex's bytes");
}

/// Programs for `c` validate (when spirv-val is there) and exist.
fn drawable(name: &str, c: &Config) {
    let v = shader::vertex(c).unwrap_or_else(|e| panic!("{name}: vertex: {e}"));
    let f = shader::fragment(c, shader::Pe::Interlock)
        .unwrap_or_else(|e| panic!("{name}: fragment: {e}"));
    if !validates(&format!("{name}-v"), &v) || !validates(&format!("{name}-f"), &f) {
        eprintln!("spirv-val not on PATH: {name} generated, not validated");
    }
}

#[test]
fn a_tev_compare_mode_is_configured_and_generated() {
    for (bias_scale, eq) in [(0, false), (1, true), (2, false), (3, true)] {
        let mut st = lesson8_state();
        st.bp[0xC0] = st.bp[0xC0] & !(0x3F << 16) | 3 << 16 | (eq as u32) << 18 | bias_scale << 20;
        st.bp[0xC1] = st.bp[0xC1] & !(0x3F << 16) | 3 << 16 | (eq as u32) << 18 | bias_scale << 20;
        let c = Config::of(&st, 0).expect("the compare mode is drawn");
        assert_eq!(c.stages[0].color.bias, 3);
        drawable(&format!("cmp{bias_scale}{eq}"), &c);
    }
}

#[test]
fn light_attenuation_is_configured_and_generated() {
    for (bits, want) in [(0u32, 0u8), (1 << 9, 1), (1 << 9 | 1 << 10, 2)] {
        let mut st = lesson8_state();
        for a in [0x100E_u16, 0x1010] {
            let v = st.xf(a) & !(3 << 9) | bits;
            st.xf_regs[usize::from(a - 0x1000)] = v;
        }
        let c = Config::of(&st, 0).expect("attenuation is drawn");
        assert_eq!(c.channels[0].0.attn, want);
        drawable(&format!("attn{want}"), &c);
    }
}

#[test]
fn fog_of_every_type_is_configured_and_generated() {
    for t in [2u32, 4, 5, 6, 7] {
        for ortho in [false, true] {
            let mut st = lesson8_state();
            st.bp[0xF1] = t << 21 | (ortho as u32) << 20;
            let c = Config::of(&st, 0).expect("fog is drawn");
            assert_eq!(c.fog, Some((t as u8, ortho)));
            drawable(&format!("fog{t}{ortho}"), &c);
        }
    }
    let mut st = lesson8_state();
    st.bp[0xF1] = 3 << 21;
    assert!(Config::of(&st, 0).is_err(), "type 3 does not exist");
}

#[test]
fn texgen_from_a_colour_channel_and_a_post_matrix_are_configured() {
    let mut st = lesson8_state();
    // Kind 2: the colour of channel 0 (SRTG), and a dual transform.
    st.xf_regs[0x40] = st.xf_regs[0x40] & !(7 << 4) | 2 << 4 | 2 << 7;
    st.xf_regs[0x12] = 1;
    st.xf_regs[0x50] = 3 | 1 << 8;
    let c = Config::of(&st, 0).expect("drawn");
    assert_eq!(c.texgens[0].kind, 2);
    assert_eq!(c.texgens[0].post, Some(3));
    assert!(c.texgens[0].normalize);
    drawable("srtg-post", &c);
}

/// A state drawing to a 640x480 EFB through an identity position matrix
/// 0: orthographic (clip x, y in -1..1 over the screen) or perspective
/// (GX's projection for a 90 degree view, near 1, far 100). Scissor offset
/// 342 as libogc sets it; the scissor is the whole EFB. Its configuration:
/// one unlit channel from the vertex colour (RGBA8), one stage whose
/// colour and alpha are the rasterized ones (no texture).
fn screen(persp: bool) -> (State, Config) {
    let mut st = lesson8_state();
    st.cp[CP_VCD_LO as usize] = 1 << 13 | 1 << 9;
    st.cp[CP_VCD_HI as usize] = 0;
    st.cp[CP_VAT_A as usize] = 1 | 4 << 1 | 1 << 13 | 5 << 14;
    st.xf_mem[..12]
        .copy_from_slice(&[1.0f32, 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0.].map(f32::to_bits));
    let f = |v: f32| v.to_bits();
    let x = |a: usize| a - 0x1000;
    st.xf_regs[x(0x1018)] = 0;
    for (k, v) in [
        320.0f32,
        -240.0,
        16_777_215.0,
        342.0 + 320.0,
        342.0 + 240.0,
        16_777_215.0,
    ]
    .iter()
    .enumerate()
    {
        st.xf_regs[x(0x101A) + k] = f(*v);
    }
    let proj = if persp {
        // libogc's guPerspective: z' = -(n/(f-n)) z - fn/(f-n), w = -z.
        PERSP
    } else {
        [1.0, 0.0, 1.0, 0.0, 1.0, 0.0]
    };
    for (k, v) in proj.iter().enumerate() {
        st.xf_regs[x(0x1020) + k] = f(*v);
    }
    st.xf_regs[x(0x1026)] = u32::from(!persp);
    // Channel 0 unlit, from the vertex colour; no texgens.
    st.xf_regs[x(0x100E)] = 1;
    st.xf_regs[x(0x1010)] = 1;
    st.xf_regs[x(0x103F)] = 0;
    st.bp[0x00] = 1 << 4;
    st.bp[0x28] = 0x038; // TREF: no map, colour channel 0.
    st.bp[0xC0] = 0xFFFA | 1 << 19;
    st.bp[0xC1] = 7 << 13 | 7 << 10 | 7 << 7 | 5 << 4 | 1 << 19;
    st.bp[0x20] = 342 | 342 << 12;
    st.bp[0x21] = (342 + 479) | (342 + 639) << 12;
    st.bp[0x59] = 171 | 171 << 10;
    // Colour and alpha update, no blend, z off, RGB8.
    st.bp[0x40] = 0;
    st.bp[0x41] = 0x18;
    st.bp[0x43] = 0;
    let c = Config::of(&st, 0).expect("drawable");
    (st, c)
}

/// [`screen`]'s perspective projection: near 1, far 100.
const PERSP: [f32; 6] = [1.0, 0.0, 1.0, 0.0, -1.0 / 99.0, -100.0 / 99.0];

/// An unpacked vertex: position and colour 0 (bytes).
fn raw_vertex(pos: [f32; 3], rgba: [u8; 4]) -> [f32; vertex::RAW_FLOATS] {
    let mut r = [0f32; vertex::RAW_FLOATS];
    r[..3].copy_from_slice(&pos);
    for k in 0..4 {
        r[6 + k] = f32::from(rgba[k]) / 255.0;
    }
    r
}

/// Runs the fragment program of `c` on the SPIR-V interpreter for pixel
/// (x, y) of triangle `tri` with the register buffer `regs` (records
/// appended). Returns the colour as the EFB's RGB8 or RGBA6 word read back
/// to 8 bits a channel (RGB8 alpha reads 255).
fn run_fragment(c: &Config, regs: &[u32], tri: u32, x: i32, y: i32) -> [u8; 4] {
    let fmt = regs[state::REGS_BP as usize + 0x43] & 7;
    let (cw, _) = run_pe(c, regs, tri, x, y, [0, 0]);
    efb_rgba(cw, fmt)
}

/// The EFB colour word `w` of pixel format `fmt` as R, G, B, A
/// (SWEfbInterface.cpp:147-172).
fn efb_rgba(w: u32, fmt: u32) -> [u8; 4] {
    if fmt == 1 {
        let six = |at: u32| {
            let v = (w >> at & 63) as u8;
            v << 2 | v >> 4
        };
        [six(18), six(12), six(6), six(0)]
    } else {
        [(w >> 16) as u8, (w >> 8) as u8, w as u8, 255]
    }
}

/// Runs the fragment program of `c` (storage-image EFB) for pixel (x, y) of
/// triangle `tri` over an EFB whose colour and depth words there are
/// `efb`. Returns the colour and depth words after it.
fn run_pe(c: &Config, regs: &[u32], tri: u32, x: i32, y: i32, efb: [u32; 2]) -> (u32, u32) {
    run_feedback(c, regs, tri, x, y, efb, &mut [0; 16])
}

fn run_feedback(
    c: &Config,
    regs: &[u32],
    tri: u32,
    x: i32,
    y: i32,
    efb: [u32; 2],
    feedback: &mut [u32; 16],
) -> (u32, u32) {
    use relift_gpu_spvi::{Env, Image, Memory, Module, Run, io_key};
    let words = shader::fragment(c, shader::Pe::Interlock).expect("a fragment program");
    let m = Module::parse(&words);
    let mut regions = Vec::new();
    let mut io = std::collections::HashMap::new();
    let mut at = 0x1_0000u64;
    let mut place = |bytes: Vec<u8>, regions: &mut Vec<(u64, Vec<u8>)>| {
        let a = at;
        at += (bytes.len() as u64).next_multiple_of(0x1000) + 0x1000;
        regions.push((a, bytes));
        a
    };
    let rb: Vec<u8> = regs.iter().flat_map(|w| w.to_le_bytes()).collect();
    let regs_at = place(rb, &mut regions);
    let fb = place(
        feedback.iter().flat_map(|w| w.to_le_bytes()).collect(),
        &mut regions,
    );
    io.insert(
        io_key(1, 0, false),
        place(tri.to_le_bytes().to_vec(), &mut regions),
    );
    let fc: Vec<u8> = [x as f32 + 0.5, y as f32 + 0.5, 0.5, 1.0]
        .iter()
        .flat_map(|v| v.to_le_bytes())
        .collect();
    io.insert(io_key(1, 15, true), place(fc, &mut regions));
    let (w, h) = (640u32, 528u32.max(y as u32 + 1));
    let mut images = std::collections::HashMap::new();
    if c.stages.iter().any(|s| s.texmap == Some(0)) {
        let mut tile = [0; 64];
        tile[..2].copy_from_slice(&[0x78, 0x12]);
        tile[32..34].copy_from_slice(&[0x34, 0x56]);
        let bp = state::REGS_BP as usize;
        let map = texture::TexMap::of(regs[bp..bp + 256].try_into().unwrap(), 0);
        let rgba = map.decode_chain(&tile, &[]).expect("RGBA8 tile");
        images.insert(
            (0, 1, 0),
            Image {
                addr: place(rgba, &mut regions),
                width: map.width,
                height: map.height,
                depth: 1,
                layers: 1,
                levels: 1,
                format: 37,
            },
        );
    }
    let mut img_at = [0u64; 2];
    for (k, v) in efb.iter().enumerate() {
        let mut bytes = vec![0u8; (w * h * 4) as usize];
        let o = ((y as u32 * w + x as u32) * 4) as usize;
        bytes[o..o + 4].copy_from_slice(&v.to_le_bytes());
        let a = place(bytes, &mut regions);
        img_at[k] = a;
        images.insert(
            (0, shader::EFB_BINDING + k as u32, 0),
            Image {
                addr: a,
                width: w,
                height: h,
                depth: 1,
                layers: 1,
                levels: 1,
                format: 98,
            },
        );
    }
    if c.stages.iter().any(|s| s.texmap == Some(7)) {
        let red = [255, 0, 0, 255];
        let blue = [0, 0, 255, 255];
        images.insert(
            (0, 8, 0),
            Image {
                addr: place([red, blue, blue, red].concat(), &mut regions),
                width: 2,
                height: 2,
                depth: 1,
                layers: 1,
                levels: 1,
                format: 37,
            },
        );
    }
    let env = Env {
        denorm: relift_gpu_spvi::Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms: [((0, 0), regs_at), ((0, 11), fb)].into_iter().collect(),
        arrays: Default::default(),
        images,
        log_stores: false,
        local_id: [0; 3],
        group_id: [0; 3],
        local_index: 0,
        subgroup_size: 32,
        fold_identity: false,
        io: io.clone(),
    };
    let mut run = Run::new(&m, &env, Memory { regions });
    run.main();
    for (k, v) in feedback.iter_mut().enumerate() {
        *v = run.mem.read(fb + 4 * k as u64, 4) as u32;
    }
    let o = u64::from((y as u32 * w + x as u32) * 4);
    (
        run.mem.read(img_at[0] + o, 4) as u32,
        run.mem.read(img_at[1] + o, 4) as u32,
    )
}

#[test]
fn bbox_tracks_only_survivors_in_inclusive_quads_without_colour_writes() {
    let (mut st, _) = screen(false);
    st.bp[0x41] = 0;
    st.bp[0x55] = 1 << 24;
    let mut fb = [0; 16];
    fb[..4].copy_from_slice(&[1023, 0, 1023, 0]);
    let raw: Vec<f32> = [[-0.9, -0.9, -0.5], [0.9, -0.9, -0.5], [-0.9, 0.9, -0.5]]
        .into_iter()
        .flat_map(|p| raw_vertex(p, [255; 4]))
        .collect();
    for (x, y, z, alpha) in [(13, 26, 0, 7), (18, 21, 0, 7), (1, 1, 1, 7), (29, 31, 0, 0)] {
        st.bp[0x40] = z;
        st.bp[0xF3] = alpha << 16 | alpha << 19;
        let c = Config::of(&st, 0).unwrap();
        let set = setup::setup(&st, &c, Primitive::Triangles, &raw).unwrap();
        let mut regs = st.regs_words();
        regs.extend_from_slice(&set.records);
        run_feedback(&c, &regs, 0, x, y, [0; 2], &mut fb);
    }
    assert_eq!(&fb[..4], &[12, 19, 20, 27]);
}

#[test]
fn zfreeze_keeps_an_offscreen_plane_across_fifo_writes() {
    let (mut st, c) = screen(false);
    st.xf_regs[0x1c] = 960.0f32.to_bits();
    st.xf_regs[0x1f] = 960.0f32.to_bits();
    let mut init = Vec::new();
    for reg in [CP_VCD_LO, CP_VCD_HI, CP_VAT_A] {
        init.extend(cp(reg, st.cp[reg as usize]));
    }
    for reg in [0, 0x20, 0x21, 0x28, 0x59, 0xc0, 0xc1, 0xf3] {
        init.extend(bp(reg, st.bp[reg as usize]));
    }
    for (base, words) in [(0u16, &st.xf_mem[..12]), (0x1000, &st.xf_regs[..])] {
        for (i, w) in words.iter().enumerate() {
            init.extend([0x10, 0, 0]);
            init.extend((base + i as u16).to_be_bytes());
            init.extend(w.to_be_bytes());
        }
    }
    let triangle = |points: [[f32; 3]; 3]| {
        let mut bytes = vec![0x90, 0, 3];
        for p in points {
            bytes.extend(p.into_iter().flat_map(f32::to_be_bytes));
            bytes.extend([255; 4]);
        }
        bytes
    };
    let producer = triangle([[-0.5, 0.5, -0.75], [0., 0.5, -0.5], [-0.5, 0., -0.625]]);
    let consumer = triangle([[0., 0., -0.5], [0.5, 0., -0.5], [0., -0.5, -0.5]]);
    for cull in 0..=3 {
        let mut gpu = Gpu::default();
        let mut submit = |bytes: &[u8]| {
            let mut rec = Vec::new();
            gpu.write(bytes, &[], &mut |e| {
                if let Event::Draw(d) = e {
                    rec.extend_from_slice(&d.regs[state::REGS_WORDS..]);
                }
            })
            .unwrap();
            rec
        };
        submit(&init);
        let freeze = bp(0, st.bp[0] | 1 << 19);
        submit(&freeze);
        assert_eq!(setup::z_at(&c, &submit(&consumer), 321, 241), 1);
        submit(&bp(0, st.bp[0] | cull << 14));
        submit(&bp(0x21, 350 | 350 << 12));
        assert!(submit(&producer).is_empty());
        submit(&triangle([[0.; 3]; 3]));
        submit(&freeze);
        submit(&bp(0x21, st.bp[0x21]));
        submit(&bp(0x59, st.bp[0x59] + 2));
        let rec = submit(&consumer);
        for (x, y) in [(321, 241), (343, 271), (400, 251)] {
            let expected = 240.0 + (x as f32 + 0.495 - 160.) * 1.5 + (y as f32 + 0.495 - 120.);
            assert_eq!(setup::z_at(&c, &rec, x, y), expected as u32, "cull {cull}");
        }
        submit(&bp(0, st.bp[0]));
        assert_eq!(setup::z_at(&c, &submit(&consumer), 321, 241), 480);
    }
}

#[test]
fn vertices_snap_to_sixteenths_a_sixteenth_up_and_left() {
    // The rasterizer takes positions in 1/16 pixels, rounded, and covers
    // pixels whose point 9/16 in from their corner is inside; Vulkan
    // samples at 8/16. So an edge at x = 416.53 (6664.48 sixteenths) is at
    // 6664/16 and covers like Vulkan's at 6663/16 = 416.4375: pixel 416 is
    // out (lesson 10's doorway edge was a column too wide).
    let (st, c) = screen(false);
    for (x, want) in [(416.53f32, 416.4375f32), (100.0, 99.9375), (7.25, 7.1875)] {
        let cx = (x - 320.0) / 320.0;
        let raw: Vec<f32> = [[cx, 0.0, 0.0], [cx, -0.5, 0.0], [cx + 0.25, 0.0, 0.0]]
            .iter()
            .flat_map(|p| raw_vertex(*p, [0; 4]))
            .collect();
        let s = setup::setup(&st, &c, Primitive::Triangles, &raw).expect("set up");
        assert_eq!(s.vertices.len(), 3 * shader::VERTEX_FLOATS, "x {x}");
        let sx = s.vertices[0] * 2048.0;
        let sy = -s.vertices[1] * 2048.0;
        assert_eq!(sx, want, "x {x}");
        assert_eq!(sy, 239.9375, "y 240");
    }
}

#[test]
fn colours_are_screen_linear_planes_read_0_495_in_and_truncated() {
    // A perspective triangle whose vertices differ in depth: the
    // rasterizer's colour is the screen-linear plane of the 8-bit vertex
    // colours (no w), read 0.495 px right of and below each pixel's
    // corner, truncated. The fragment program evaluates the set-up record
    // exactly as setup::plane_at does.
    let (st, c) = screen(true);
    let raw: Vec<f32> = [
        ([-1.0f32, -1.0, -2.0], [0u8, 0, 0, 255]),
        ([4.0, -4.0, -8.0], [255, 0, 0, 255]),
        ([-1.0, 1.0, -2.0], [0, 255, 100, 255]),
    ]
    .iter()
    .flat_map(|(p, c)| raw_vertex(*p, *c))
    .collect();
    let s = setup::setup(&st, &c, Primitive::Triangles, &raw).expect("set up");
    assert_eq!(s.records.len(), setup::record_words(&c));
    let rec = &s.records[..];
    // The screen positions: (160, 360), (480, 360), (160, 120); at pixel
    // (320, 300) the point is (320.495, 300.495).
    let (x, y) = (320, 300);
    let fx = (320.495f32 - 160.0) / 320.0;
    let fy = (360.0f32 - 300.495) / 240.0;
    let want_r = (255.0 * fx) as u8;
    let want_g = (255.0 * fy) as u8;
    let got = setup::color_at(rec, 0, x, y);
    assert_eq!(got[0], want_r, "screen-linear red");
    assert_eq!(got[1], want_g, "screen-linear green");
    assert_ne!(
        got[0],
        {
            // Perspective-correct red at that point (w: 2 and 8).
            let (a, b) = (fx / 8.0, (1.0 - fx - fy) / 2.0 + fy / 2.0);
            (255.0 * a / (a + b)) as u8
        },
        "perspective would differ"
    );
    let mut regs = st.regs_words();
    regs.extend_from_slice(&s.records);
    for (px, py) in [(x, y), (161, 359), (170, 130), (400, 355), (162, 300)] {
        let want = setup::color_at(rec, 0, px, py);
        assert_eq!(
            run_fragment(&c, &regs, 0, px, py),
            want,
            "pixel ({px}, {py})"
        );
    }
}

#[test]
fn a_triangle_through_the_near_plane_is_clipped_with_truncated_colours() {
    // Vertex 0 lies behind the eye (z = +1, w = -1): the clipper cuts the
    // two edges at the near plane z = -w, and the new vertices take the
    // clip-space (perspective) colour, truncated to 8 bits. Then the
    // colours are screen-linear between those vertices.
    let (st, c) = screen(true);
    let raw: Vec<f32> = [
        ([0.0f32, 0.0, -0.5], [0u8, 0, 0, 255]),
        ([2.0, -2.0, -4.0], [255, 255, 255, 255]),
        ([-2.0, -2.0, -4.0], [255, 255, 255, 255]),
    ]
    .iter()
    .flat_map(|(p, c)| raw_vertex(*p, *c))
    .collect();
    let s = setup::setup(&st, &c, Primitive::Triangles, &raw).expect("set up");
    let n = s.records.len() / setup::record_words(&c);
    assert_eq!(s.vertices.len(), 3 * n * shader::VERTEX_FLOATS);
    assert_eq!(n, 2, "cut into a polygon of 4 vertices");
    // Each new vertex lies where z + w = 0, at t = d0 / (d0 - d1) from
    // vertex 0 (outside) toward the other end, its colour std::lerp's,
    // truncated.
    let pz = |z: f32| (PERSP[4] * z + PERSP[5]) * (1.0f32 - 1e-7);
    let (d0, d1) = (pz(-0.5) + 0.5, pz(-4.0) + 4.0);
    let t = d0 / (d0 - d1);
    let new = (f64::from(t) * 255.0) as u8;
    let mut regs = st.regs_words();
    regs.extend_from_slice(&s.records);
    let mut seen = false;
    for tri in 0..n {
        let rec = &s.records[tri * setup::record_words(&c)..][..setup::record_words(&c)];
        // Colour plane f0 is vertex 0's colour.
        let f0 = f32::from_bits(rec[4 + 3 * setup::color_plane(0, 0)]);
        seen |= f0 == f32::from(new);
        assert!(
            f0 == f32::from(new) || f0 == 255.0,
            "vertex 0 colour {f0}, new {new}"
        );
        let (x, y) = (320, 340);
        if tri == 0 {
            assert_eq!(
                run_fragment(&c, &regs, tri as u32, x, y),
                setup::color_at(rec, 0, x, y)
            );
        }
    }
    assert!(seen, "a triangle starts at a new vertex");
}

/// Map 7 is the 2x2 nearest-filtered checker in `run_pe`. Pass its
/// sample straight to the EFB, with no lighting or blending.
fn checker(st: &mut State, coord: u32) {
    st.bp[0x28] = 7 | coord << 3 | 1 << 6 | 7 << 7;
    st.bp[0xAB] = 1 | 1 << 10;
    st.bp[0xC0] = 0xFFF8 | 1 << 19;
    st.bp[0xC1] = 7 << 13 | 7 << 10 | 7 << 7 | 4 << 4 | 1 << 19;
}

#[test]
fn nbt3_emboss_shifts_the_checker_by_one_texel() {
    let (mut st, _) = screen(false);
    st.cp[CP_VCD_LO as usize] = 1 << 9 | 1 << 11;
    st.cp[CP_VCD_HI as usize] = 1;
    st.cp[CP_VAT_A as usize] = 9 | 1 << 9 | 1 << 10 | 1 << 21 | 2 << 25;
    st.bp[0] = 2 | 1 << 4;
    st.bp[0x30..0x34].fill(1);
    st.xf_regs[0x3F] = 2;
    st.xf_regs[0x40] = 5 << 7;
    st.xf_regs[0x41] = 1 << 4;
    st.xf_mem[0x408] = 2.0f32.to_bits();
    st.xf_mem[0x60C] = 65536.0f32.to_bits();
    let mut data = Vec::new();
    for xy in [[-0.5f32, -0.5], [0.5, -0.5], [-0.5, 0.5]] {
        data.extend(xy.into_iter().chain([-0.5]).flat_map(f32::to_be_bytes));
        data.extend([0, 0, 64, 0, 0, 16, 0, 32, 0, 1, 1]);
    }
    let raw = vertex::unpack(&st.cp, 0, 3, &data, &mut |_, _| unreachable!());
    for (coord, want) in [(0, [255, 0, 0, 255]), (1, [0, 0, 255, 255])] {
        checker(&mut st, coord);
        let c = Config::of(&st, 0).expect("checker");
        let set = setup::setup(&st, &c, Primitive::Triangles, &raw).expect("triangle");
        let mut regs = st.regs_words();
        regs.extend(set.records);
        assert_eq!(run_fragment(&c, &regs, 0, 200, 300), want);
    }
}

#[test]
fn sparse_vertex_matrix_indices_select_regular_rows_before_dual_transform() {
    let (mut st, _) = screen(false);
    st.cp[CP_VCD_LO as usize] = 1 | 1 << 1 | 1 << 8 | 1 << 9;
    st.cp[CP_VCD_HI as usize] = 1;
    st.cp[CP_VAT_A as usize] = 9 | 1 << 21 | 2 << 25;
    st.bp[0] = 8 | 1 << 4;
    st.xf_regs[0x3F] = 8;
    st.xf_regs[0x40..0x47].fill(5 << 7);
    st.xf_regs[0x47] = 4;
    st.xf_regs[0x18] = 3 << 6 | 6 << 12;
    st.xf_regs[0x19] = 3 << 12 | 12 << 18;
    st.xf_regs[0x12] = 1;
    st.xf_mem[0x500..0x50C]
        .copy_from_slice(&[2.0f32, 0., 0., 0., 0., 2., 0., 0., 0., 0., 1., 0.].map(f32::to_bits));
    // Slots 0 and 7 use ST0 and position respectively. No ST7 is supplied.
    // The second pair of matrices sources -Z instead of S.
    for (row, dx) in [(3, -0.25f32), (6, 0.25), (9, -0.25), (12, 0.25)] {
        let m = if row < 9 {
            [1., 0., 0., dx, 0., 1., 0., 0.]
        } else {
            [0., 0., -1., dx, 0., 0., 0., 0.25]
        };
        st.xf_mem[row * 4..row * 4 + 8].copy_from_slice(&m.map(f32::to_bits));
    }
    let mut data = Vec::new();
    for (left, idx) in [(-1.0f32, [0, 0xC3, 12]), (0., [0, 6, 0x89])] {
        for pos in [
            [left, -0.5, -0.5],
            [left + 1., -0.5, -0.5],
            [left, 0.5, -0.5],
        ] {
            data.extend(idx);
            data.extend(pos.into_iter().flat_map(f32::to_be_bytes));
            data.extend([2, 1]);
        }
    }
    let raw = vertex::unpack(&st.cp, 0, 6, &data, &mut |_, _| unreachable!());
    let red = [255, 0, 0, 255];
    let blue = [0, 0, 255, 255];
    for (slot, pixels) in [(0, [red, blue]), (7, [blue, red])] {
        checker(&mut st, slot);
        let c = Config::of(&st, 0).expect("checker");
        let set = setup::setup(&st, &c, Primitive::Triangles, &raw).expect("two triangles");
        assert_eq!(set.vertices.len(), 6 * shader::VERTEX_FLOATS);
        let mut regs = st.regs_words();
        regs.extend_from_slice(&set.records);
        for (tri, record) in set
            .records
            .chunks_exact(setup::record_words(&c))
            .enumerate()
        {
            let x = 80 + 320 * tri as i32;
            assert_eq!(setup::tex_at(&c, record, 1, x, 300), [1.5, 0.5]);
            assert_eq!(setup::tex_at(&c, record, 6, x, 300), [0.5, 0.5]);
            assert_eq!(
                run_fragment(&c, &regs, tri as u32, x, 300),
                pixels[tri],
                "slot {slot}, tri {tri}"
            );
        }
    }
}

#[test]
fn texture_coordinates_are_read_0_495_in_from_the_pixel_corner() {
    // One texgen from texture coordinate 0 through identity matrix 0, the
    // texel scale 16: an orthographic triangle whose s runs 0..1 over
    // x = 160..480 gives s = 16 (x - 160 + 0.495) / 320 texels at pixel x
    // (Rasterizer.cpp:33-37, :269-281), not the pixel centre's.
    let (mut st, _) = screen(false);
    st.xf_regs[0x3F] = 1;
    st.xf_regs[0x40] = 5 << 7;
    st.bp[0x00] = 1 << 4 | 1;
    st.bp[0x30] = 15;
    st.bp[0x31] = 15;
    st.cp[CP_VCD_HI as usize] = 1;
    let c = Config::of(&st, 0).expect("drawable");
    let mut raw = Vec::new();
    for (p, tc) in [
        ([-0.5f32, -0.5, 0.0], [0.0f32, 1.0]),
        ([0.5, -0.5, 0.0], [1.0, 1.0]),
        ([-0.5, 0.5, 0.0], [0.0, 0.0]),
    ] {
        let mut v = raw_vertex(p, [255; 4]);
        v[14..16].copy_from_slice(&tc);
        raw.extend(v);
    }
    let set = setup::setup(&st, &c, Primitive::Triangles, &raw).expect("set up");
    assert_eq!(set.records.len(), setup::record_words(&c));
    for x in [160, 200, 333] {
        let [s, t] = setup::tex_at(&c, &set.records, 0, x, 300);
        let want = 16.0 * (x as f32 - 160.0 + 0.495) / 320.0;
        assert!((s - want).abs() < 1e-4, "x {x}: s {s}, want {want}");
        let want_t = 16.0 * (300.0 - 120.0 + 0.495) / 240.0;
        assert!((t - want_t).abs() < 1e-4, "t {t}, want {want_t}");
    }
}

#[test]
fn the_alpha_combiners_subtraction_rounds_toward_minus_infinity() {
    // Alpha: d - lerp(0, RASA, RASA) with the rasterized alpha 17: the
    // product 17 * 17 + 127 = 416 is negated before the shift, so
    // (-416) >> 8 = -2 and 17 - 2 = 15 (Tev.cpp:149); the colour
    // combiner's -(416 >> 8) = -1 would give 16. Stored in an RGBA6 EFB
    // (alpha kept): 15 -> 3 -> read back 12; 16 would read back 16.
    let (mut st, _) = screen(false);
    st.bp[0xC1] = 7 << 13 | 5 << 10 | 5 << 7 | 5 << 4 | 1 << 18 | 1 << 19;
    st.bp[0x43] = 1;
    let c = Config::of(&st, 0).expect("drawable");
    let raw: Vec<f32> = [[-0.5f32, -0.5, 0.0], [0.5, -0.5, 0.0], [-0.5, 0.5, 0.0]]
        .iter()
        .flat_map(|p| raw_vertex(*p, [10, 20, 30, 17]))
        .collect();
    let set = setup::setup(&st, &c, Primitive::Triangles, &raw).expect("set up");
    let mut regs = st.regs_words();
    regs.extend_from_slice(&set.records);
    assert_eq!(run_fragment(&c, &regs, 0, 300, 300)[3], 12);
}

#[test]
fn depth_is_the_z_plane_at_the_sample_point_truncated_to_24_bits() {
    // A perspective triangle tilted in depth: the depth the program writes
    // (and fog reads) is the screen-z plane read 0.495 px in, clamped and
    // truncated (Rasterizer.cpp:153), not the host's interpolation at the
    // pixel centre.
    let (st, c) = screen(true);
    let raw: Vec<f32> = [
        ([-1.0f32, -1.0, -2.0], [0u8; 4]),
        ([4.0, -4.0, -8.0], [0; 4]),
        ([-1.0, 1.0, -2.0], [0; 4]),
    ]
    .iter()
    .flat_map(|(p, c)| raw_vertex(*p, *c))
    .collect();
    let s = setup::setup(&st, &c, Primitive::Triangles, &raw).expect("set up");
    let mut regs = st.regs_words();
    // z test on, ALWAYS, update: the depth written is the pixel's z.
    regs[state::REGS_BP as usize + 0x40] = 1 | 7 << 1 | 1 << 4;
    regs.extend_from_slice(&s.records);
    for (x, y) in [(320, 300), (161, 359), (400, 355)] {
        let want = setup::z_at(&c, &s.records, x, y);
        let (_, z) = run_pe(&c, &regs, 0, x, y, [0, 0]);
        assert_eq!(z, want, "pixel ({x}, {y})");
        // The 0.495 point differs from the centre here.
        let centre = setup::plane_at(&s.records, setup::z_plane(&c), x, y)
            + 0.005
                * (f32::from_bits(s.records[4 + 3 * setup::z_plane(&c) + 1])
                    + f32::from_bits(s.records[4 + 3 * setup::z_plane(&c) + 2]));
        assert_ne!(centre as u32, want, "pixel ({x}, {y}) centre");
    }
}

/// The pixel engine's colour store for one pixel, restated from Dolphin's
/// software renderer (SWEfbInterface.cpp:147-172, :230-450) as the test's
/// model: blend mode `cm` (BP 0x41), destination alpha `dsta` (BP 0x42),
/// pixel format `fmt`, source colour `s` (R, G, B, A), old word `old`.
fn pe_model(cm: u32, dsta: u32, fmt: u32, s: [u32; 4], old: u32, x: i32, y: i32) -> u32 {
    let d = efb_rgba(old, fmt).map(u32::from);
    let factor = |f: u32, own: u32| -> u32 {
        let v = match f {
            0 => 0,
            1 => 255,
            2 => own,
            3 => 255 - own,
            4 => s[3],
            5 => 255 - s[3],
            6 => d[3],
            _ => 255 - d[3],
        };
        v + (v >> 7)
    };
    let mut o = s;
    if cm & 1 != 0 {
        for k in 0..4 {
            o[k] = if cm >> 11 & 1 != 0 {
                d[k].saturating_sub(s[k])
            } else {
                ((s[k] * factor(cm >> 8 & 7, d[k]) + d[k] * factor(cm >> 5 & 7, s[k])) >> 8)
                    .min(255)
            };
        }
    } else if cm >> 1 & 1 != 0 {
        for k in 0..4 {
            let (a, b) = (s[k], d[k]);
            o[k] = 255
                & match cm >> 12 & 15 {
                    0 => 0,
                    1 => a & b,
                    2 => a & !b,
                    3 => a,
                    4 => !a & b,
                    5 => b,
                    6 => a ^ b,
                    7 => a | b,
                    8 => !(a | b),
                    9 => !(a ^ b),
                    10 => !b,
                    11 => a | !b,
                    12 => !a,
                    13 => !a | b,
                    14 => !(a & b),
                    _ => 255,
                };
        }
    }
    if dsta >> 8 & 1 != 0 {
        o[3] = dsta & 255;
    }
    let (cu, au) = (cm >> 3 & 1 != 0, cm >> 4 & 1 != 0);
    if cu && cm >> 2 & 1 != 0 && fmt == 1 {
        let b = [[0, 2], [3, 1]][(y & 1) as usize][(x & 1) as usize];
        for v in o.iter_mut().take(3) {
            *v = ((*v - (*v >> 6)) + b) & 0xfc;
        }
    }
    let six = |v: u32, at: u32| (v >> 2) << at;
    let col6 = six(o[0], 18) | six(o[1], 12) | six(o[2], 6);
    match (fmt == 1, cu, au) {
        (false, true, _) => o[0] << 16 | o[1] << 8 | o[2],
        (true, true, true) => col6 | six(o[3], 0),
        (true, true, false) => col6 | (old & 0x3f),
        (true, false, true) => (old & 0xff_ffc0) | six(o[3], 0),
        _ => old,
    }
}

/// A pixel of a flat triangle with colour `col` at depth 8388607 drawn
/// with BP 0x40-0x43 = `zm`, `cm`, `dsta`, `pc` over EFB words `efb`.
fn pe_pixel(
    [zm, cm, dsta, pc]: [u32; 4],
    col: [u8; 4],
    efb: [u32; 2],
    (x, y): (i32, i32),
) -> (u32, u32) {
    let (mut st, _) = screen(false);
    st.bp[0x40] = zm;
    st.bp[0x41] = cm;
    st.bp[0x42] = dsta;
    st.bp[0x43] = pc;
    let c = Config::of(&st, 0).expect("drawable");
    let raw: Vec<f32> = [[-0.9f32, -0.9, -0.5], [0.9, -0.9, -0.5], [-0.9, 0.9, -0.5]]
        .iter()
        .flat_map(|p| raw_vertex(*p, col))
        .collect();
    let set = setup::setup(&st, &c, Primitive::Triangles, &raw).expect("set up");
    let mut regs = st.regs_words();
    regs.extend_from_slice(&set.records);
    run_pe(&c, &regs, 0, x, y, efb)
}

#[test]
fn aa_sample_planes_use_their_own_pattern_and_reject_other_parities() {
    let (mut st, c) = screen(false);
    st.bp[0] |= 1 << 9;
    st.bp[1] = 0x99_66_22;
    st.bp[0x40] = 31;
    st.bp[0x43] = 2 | 1 << 6;
    let raw: Vec<_> = [[0., 0., -0.5], [0.5, 0., -0.5], [0., -0.5, -0.5]]
        .into_iter()
        .flat_map(|p| raw_vertex(p, [255; 4]))
        .collect();
    let mut records = setup::setup(&st, &c, Primitive::Triangles, &raw)
        .unwrap()
        .records;
    let z = 4 + 3 * setup::z_plane(&c);
    records[z..z + 3].copy_from_slice(&[64f32, 3072., 0.].map(f32::to_bits));
    let mut regs = st.regs_words();
    regs.extend(records);
    for (sample, depth) in [(0, 2), (1, 6), (2, 9)] {
        let pass = (1 + sample * 4) << 24;
        let y = 240 + 528 * sample as i32;
        assert_eq!(run_pe(&c, &regs, pass, 320, y, [0, 0]), (0xffff, depth));
        assert_eq!(run_pe(&c, &regs, pass, 321, y, [1, 2]), (1, 2));
    }
}

#[test]
fn rgb565_stores_packed_color_and_compares_compressed_depth() {
    let col = [200, 101, 53, 77];
    for (y, expected) in [(0, 0), (1, 0x821)] {
        assert_eq!(
            pe_pixel([0, 12, 0, 2], [7, 3, 7, 0], [0, 0], (0, y)).0,
            expected
        );
    }
    for (mode, z) in [(0, 0x7fff), (1, 0x3fff), (2, 0x1fff), (3, 0xfff)] {
        let pc = 2 | mode << 3;
        let dst = [0x12_3456, 0xab_0000 | z];
        let at = (7, 9);
        assert_eq!(
            pe_pixel([31, 24, 0, pc], col, [dst[0], 0xab_0000], at),
            (0x12_cb26, dst[1])
        );
        assert_eq!(pe_pixel([3, 8, 0, pc], col, dst, at), (dst[0], dst[1]));
        assert_eq!(pe_pixel([5, 8, 0, pc], col, dst, at), (0x12_cb26, dst[1]));
        assert_eq!(pe_pixel([0, 16, 0x1ff, pc], col, dst, at), (dst[0], dst[1]));
        assert_eq!(
            pe_pixel([0, 9 | 1 << 5, 0, pc], col, dst, at),
            (dst[0], dst[1])
        );
    }
}

#[test]
fn blending_is_integer_with_widened_factors_on_both_formats() {
    // Every source and destination factor, on RGB8 and RGBA6, against the
    // model; then subtraction.
    let col = [200u8, 100, 50, 64];
    let s = col.map(u32::from);
    for fmt in [0u32, 1] {
        let old = if fmt == 1 { 0x41_8C_E7 } else { 0x10_20_30 };
        for sf in 0..8u32 {
            for df in 0..8u32 {
                let cm = 1 | 0x18 | df << 5 | sf << 8;
                let (got, _) = pe_pixel([0, cm, 0, fmt], col, [old, 0], (100, 100));
                assert_eq!(
                    got,
                    pe_model(cm, 0, fmt, s, old, 100, 100),
                    "fmt {fmt} sf {sf} df {df}"
                );
            }
        }
        let cm = 1 | 0x18 | 1 << 11;
        let (got, _) = pe_pixel([0, cm, 0, fmt], col, [old, 0], (100, 100));
        assert_eq!(
            got,
            pe_model(cm, 0, fmt, s, old, 100, 100),
            "fmt {fmt} subtract"
        );
    }
    // A known value: SRCALPHA, INVSRCALPHA over (16, 32, 48): red
    // (200 * 64 + 16 * 192) >> 8 = 62.
    let (got, _) = pe_pixel(
        [0, 1 | 0x18 | 5 << 5 | 4 << 8, 0, 0],
        col,
        [0x10_20_30, 0],
        (100, 100),
    );
    assert_eq!(got >> 16, 62);
}

#[test]
fn logic_ops_destination_alpha_dither_and_partial_updates() {
    let col = [200u8, 101, 53, 77];
    let s = col.map(u32::from);
    let old = 0x9A_5C_E3;
    for op in 0..16u32 {
        let cm = 2 | 0x18 | op << 12;
        let (got, _) = pe_pixel([0, cm, 0, 1], col, [old, 0], (7, 9));
        assert_eq!(got, pe_model(cm, 0, 1, s, old, 7, 9), "logic op {op}");
    }
    for (x, y) in [(0, 0), (1, 0), (0, 1), (1, 1)] {
        for cm in [0x18 | 4, 0x08 | 4, 0x10 | 4, 4] {
            for dsta in [0, 0x100 | 0x5A] {
                let (got, _) = pe_pixel([0, cm, dsta, 1], col, [old, 0], (x, y));
                assert_eq!(
                    got,
                    pe_model(cm, dsta, 1, s, old, x, y),
                    "dither cm {cm:#x} dsta {dsta:#x} at ({x}, {y})"
                );
            }
        }
    }
    // RGB8 never stores alpha: alpha-only update leaves the word.
    let (got, _) = pe_pixel([0, 0x10, 0, 0], col, [0x123456, 0], (3, 3));
    assert_eq!(got, 0x123456);
}

#[test]
fn the_z_test_runs_early_or_late_around_the_alpha_test() {
    let z = 8_388_607u32;
    let col = [10u8, 20, 30, 40];
    // LEQUAL against a farther depth passes and writes; against a nearer
    // one fails and leaves both words.
    let zm = 1 | 3 << 1 | 1 << 4;
    assert_eq!(
        pe_pixel([zm, 0x18, 0, 0], col, [0, 9_000_000], (50, 50)),
        (0x0a_14_1e, z)
    );
    assert_eq!(
        pe_pixel([zm, 0x18, 0, 0], col, [7, 100], (50, 50)),
        (7, 100)
    );
    // Without update the colour is drawn and the depth kept; a disabled
    // test neither tests nor writes.
    assert_eq!(
        pe_pixel([3 << 1 | 1, 0x18, 0, 0], col, [0, 9_000_000], (50, 50)),
        (0x0a_14_1e, 9_000_000)
    );
    assert_eq!(
        pe_pixel([3 << 1 | 1 << 4, 0x18, 0, 0], col, [0, 5], (50, 50)),
        (0x0a_14_1e, 5)
    );
    // The alpha test fails (GREATER than 200): late, nothing is written;
    // early (BP 0x43 bit 6), the depth is.
    let fail_alpha = |pc: u32| {
        let (mut st, _) = screen(false);
        st.bp[0x40] = 1 | 7 << 1 | 1 << 4;
        st.bp[0x41] = 0x18;
        st.bp[0x43] = pc;
        st.bp[0xF3] = 200 | 4 << 16 | 4 << 19;
        let c = Config::of(&st, 0).expect("drawable");
        let raw: Vec<f32> = [[-0.9f32, -0.9, -0.5], [0.9, -0.9, -0.5], [-0.9, 0.9, -0.5]]
            .iter()
            .flat_map(|p| raw_vertex(*p, col))
            .collect();
        let set = setup::setup(&st, &c, Primitive::Triangles, &raw).expect("set up");
        let mut regs = st.regs_words();
        regs.extend_from_slice(&set.records);
        run_pe(&c, &regs, 0, 50, 50, [7, 100])
    };
    assert_eq!(fail_alpha(0), (7, 100));
    assert_eq!(fail_alpha(1 << 6), (7, z));
}

#[test]
fn the_interlocked_efb_images_are_coherent_and_ordered() {
    // Decoration Coherent (23) on both EFB images and the
    // PixelInterlockOrderedEXT mode (5366): without Coherent a read inside
    // the interlock may see a cached word older than the write the
    // interlock ordered before it (the 3090 drew shared quad edges from
    // stale words).
    let (_, c) = screen(false);
    let w = shader::fragment(&c, shader::Pe::Interlock).unwrap();
    let mut coherent = 0;
    let mut ordered = false;
    let mut at = 5;
    while at < w.len() {
        let (n, opc) = ((w[at] >> 16) as usize, w[at] & 0xFFFF);
        coherent += usize::from(opc == 71 && n == 3 && w[at + 2] == 23);
        ordered |= opc == 16 && w[at + 2] == 5366;
        at += n.max(1);
    }
    assert_eq!(coherent, 2);
    assert!(ordered);
}

#[test]
fn forced_msaa_shades_once_and_tests_the_covered_samples() {
    let (_, c) = screen(false);
    for mode in [shader::Pe::CoveredOrdered, shader::Pe::CoveredInterlock] {
        let words = shader::fragment(&c, mode).unwrap();
        let mut builtins = Vec::new();
        let mut at = 5;
        while at < words.len() {
            let (n, op) = ((words[at] >> 16) as usize, words[at] & 0xffff);
            if op == 71 && n == 4 && words[at + 2] == 11 {
                builtins.push(words[at + 3]);
            }
            at += n;
        }
        assert!(builtins.contains(&20));
        assert!(!builtins.contains(&18));
        if !validates("forced-msaa-f", &words) {
            eprintln!("spirv-val not on PATH: generated, not validated");
        }
    }
}

#[test]
fn framebuffer_fetch_programs_read_input_attachments_and_validate() {
    // Pe::Fetch: the EFB's words are input attachments 0 and 1 (decoration
    // InputAttachmentIndex, 43) written back as colour outputs 0 and 1; the
    // program validates for Vulkan 1.2.
    let (_, c) = screen(false);
    let w = shader::fragment(&c, shader::Pe::Fetch).unwrap();
    let mut index = 0;
    let mut at = 5;
    while at < w.len() {
        let (n, opc) = ((w[at] >> 16) as usize, w[at] & 0xFFFF);
        index += usize::from(opc == 71 && n == 4 && w[at + 2] == 43);
        at += n.max(1);
    }
    assert_eq!(index, 2);
    if !validates("fetch-f", &w) {
        eprintln!("spirv-val not on PATH: generated, not validated");
    }
}
