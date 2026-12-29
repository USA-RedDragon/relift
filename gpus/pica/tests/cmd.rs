//! The command processor: f24 uniform packing, the attribute loaders with
//! the permutation, strips, the geometry stage's passes, and the
//! textures a draw carries (row order, cube faces).

use relift_gpu_pica::cmd::{Event, Gpu, Memory, VERTEX_FLOATS, id, unpack_f24x4};
use relift_gpu_pica::translate;

struct Ram(Vec<u8>);

impl Memory for Ram {
    fn read(&self, addr: u32, len: u32) -> Option<&[u8]> {
        let a = addr.checked_sub(0x1800_0000)? as usize;
        self.0.get(a..a + len as usize)
    }
}

fn cmd(list: &mut Vec<u32>, reg: u16, vals: &[u32]) {
    list.push(vals[0]);
    list.push(u32::from(reg) | 0xf << 16 | (vals.len() as u32 - 1) << 20 | 1 << 31);
    list.extend_from_slice(&vals[1..]);
    if list.len() % 2 == 1 {
        list.push(0);
    }
}

/// Writes `vals` to `reg` one after another (a FIFO register).
fn fifo(list: &mut Vec<u32>, reg: u16, vals: &[u32]) {
    list.push(vals[0]);
    list.push(u32::from(reg) | 0xf << 16 | (vals.len() as u32 - 1) << 20);
    list.extend_from_slice(&vals[1..]);
    if list.len() % 2 == 1 {
        list.push(0);
    }
}

#[test]
fn unreadable_command_jump_and_nonterminating_chain_report_distinct_stops() {
    for (address, expected) in [
        (0x1800_2000, "command list jump: unreadable target"),
        (0x1800_0040, "command list jump: execution limit reached"),
    ] {
        let mut l = Vec::new();
        cmd(&mut l, 0x0238, &[2]);
        cmd(&mut l, 0x023A, &[address >> 3]);
        cmd(&mut l, 0x023C, &[1]);
        cmd(&mut l, 0, &[0]);
        let mut mem = ram();
        let mut looping = Vec::new();
        cmd(&mut looping, 0x023C, &[1]);
        cmd(&mut looping, 0, &[0]);
        for (i, word) in looping.iter().enumerate() {
            mem.0[0x40 + i * 4..0x44 + i * 4].copy_from_slice(&word.to_le_bytes());
        }
        let mut stops = Vec::new();
        Gpu::new().run(&l, &mem, &mut |e| {
            if let Event::Stop(reason) = e {
                stops.push(reason);
            }
        });
        assert_eq!(stops, [expected]);
    }
}

#[test]
fn unidentified_commands_preserve_masked_readback_and_run_the_next_command() {
    let mut gpu = Gpu::new();
    let mem = ram();
    let mut flushes = 0;
    gpu.run(
        &[0xABCD_1234, 0x0005_0057, 1, 0x000F_0110],
        &mem,
        &mut |event| {
            if matches!(event, Event::Flush) {
                flushes += 1;
            }
            assert!(!matches!(event, Event::Stop(_) | Event::Draw(_)));
        },
    );
    assert_eq!(gpu.regs.get(0x0057), 0x00CD_0034);
    assert_eq!(flushes, 1);
}

#[test]
fn unidentified_command_is_reported_only_on_its_first_effective_write_per_gpu() {
    let mut gpu = Gpu::new();
    let mem = ram();
    let mut notices = Vec::new();
    let mut flushes = 0;
    let mut sink = |event: Event<'_>| match event {
        Event::Flush => flushes += 1,
        Event::Stop(reason) => panic!("unexpected stop: {reason}"),
        event => notices.push(format!("{event:?}")),
    };
    gpu.run(
        &[0xFFFF_FFFF, 0x0057, 0xABCD_1234, 0x0005_0057],
        &mem,
        &mut sink,
    );
    gpu.run(
        &[
            0x1234_ABCD,
            0x000F_0057,
            0x1122_3344,
            0x000F_02FF,
            1,
            0x000F_0110,
        ],
        &mem,
        &mut sink,
    );
    assert_eq!(flushes, 1);
    assert_eq!(gpu.regs.get(0x0057), 0x1234_ABCD);
    assert_eq!(gpu.regs.get(0x02FF), 0x1122_3344);
    assert_eq!(
        notices.len(),
        2,
        "each unidentified register should report its first effective write"
    );
    assert_eq!(
        notices[0],
        "UnmodeledWrites([UnmodeledWrite { id: 87, value: 13434932 }])"
    );
    assert_eq!(
        notices[1],
        "UnmodeledWrites([UnmodeledWrite { id: 767, value: 287454020 }])"
    );
}

#[test]
fn unidentified_writes_in_one_submission_are_grouped() {
    let mut gpu = Gpu::new();
    let mut list = Vec::new();
    for slot in 0..8 {
        let mut data = [0; 12];
        data[8] = 0x7000_0000 | u32::from(slot);
        cmd(&mut list, 0x0140 + 16 * slot, &data);
    }
    let mut notices = Vec::new();
    gpu.run(&list, &ram(), &mut |event| {
        notices.push(format!("{event:?}"))
    });
    assert_eq!(
        notices.len(),
        1,
        "one notice for the eight submitted light-slot bursts"
    );
    assert!(notices[0].starts_with("UnmodeledWrites(["));
    for slot in 0..8 {
        let id = 0x0148 + 16 * slot;
        let value = 0x7000_0000 | u32::from(slot);
        assert_eq!(gpu.regs.get(id), value);
        assert!(notices[0].contains(&format!("id: {id}, value: {value}")));
    }
}

fn ram() -> Ram {
    let mut ram = vec![0u8; 0x1000];
    for k in 0..12 {
        ram[0x100 + 4 * k..][..4].copy_from_slice(&(k as f32 + 1.0).to_le_bytes());
    }
    Ram(ram)
}

/// A list drawing `n` vertices as `topology` with a program that only ENDs,
/// one attribute of three floats per vertex as v3.
fn list(n: u32, topology: u32) -> Vec<u32> {
    let mut l = Vec::new();
    cmd(&mut l, id::VSH_CODETRANSFER_INDEX, &[0]);
    cmd(&mut l, id::VSH_CODETRANSFER_DATA, &[0x8800_0000]);
    cmd(&mut l, id::VSH_OUTMAP_MASK, &[1]);
    cmd(&mut l, id::SH_OUTMAP_TOTAL, &[1, 0x0302_0100]);
    cmd(&mut l, id::VSH_ATTRIBUTES_PERMUTATION_LOW, &[0x3]);
    cmd(&mut l, id::ATTRIBBUFFERS_LOC, &[0x1800_0100 >> 3, 0xb, 0]);
    cmd(
        &mut l,
        id::ATTRIBBUFFER0_OFFSET,
        &[0, 0, 1 << 28 | 12 << 16],
    );
    cmd(
        &mut l,
        relift_gpu_pica::regs::id::FRAMEBUFFER_DIM,
        &[7 << 12 | 8],
    );
    cmd(&mut l, id::PRIMITIVE_CONFIG, &[topology << 8]);
    cmd(&mut l, id::NUMVERTICES, &[n]);
    cmd(&mut l, id::DRAWARRAYS, &[1]);
    l
}

fn run(l: &[u32]) -> Vec<Result<Vec<f32>, String>> {
    let mut g = Gpu::new();
    let mut seen = Vec::new();
    g.run(l, &ram(), &mut |e| match e {
        Event::Draw(d) => seen.push(Ok(d.vertices.clone())),
        Event::Stop(s) => seen.push(Err(s)),
        Event::Flush | Event::UnmodeledWrites(_) | Event::IrqRequest { .. } => {}
    });
    seen
}

#[test]
fn unary_logic_distinguishes_shader_sources_and_blend_state() {
    let mut l = list(3, 0);
    l.truncate(l.len() - 2);
    cmd(&mut l, 0x107, &[0xD00]);
    cmd(&mut l, 0x113, &[0xf]);
    for (op, format) in [(3, 0), (4, 0), (5, 0), (7, 0), (11, 0), (7, 4), (3, 0)] {
        cmd(&mut l, 0x117, &[format << 16]);
        cmd(&mut l, 0x102, &[op]);
        cmd(&mut l, id::DRAWARRAYS, &[1]);
    }
    let mut states = Vec::new();
    Gpu::new().run(&l, &ram(), &mut |e| match e {
        Event::Draw(d) => states.push((d.fs_key, d.vk)),
        Event::Stop(reason) => panic!("{reason}"),
        _ => {}
    });
    let [copy, set, complement, invert, xor, narrow, again] = states.as_slice() else {
        panic!("expected seven draws");
    };
    assert_eq!(copy, again);
    assert_ne!(copy.0, set.0);
    assert_ne!(copy.0, complement.0);
    assert_ne!(set.0, complement.0);
    assert_eq!(set.0, invert.0);
    for (_, state) in [copy, set, complement, invert] {
        assert_eq!(state.logic_op, None);
        assert_eq!(state.write_mask, 0xd);
    }
    assert!(!set.1.blend_enable && !complement.1.blend_enable);
    let v = invert.1;
    assert!(v.blend_enable);
    assert_eq!(
        (v.src_color, v.dst_color, v.src_alpha, v.dst_alpha),
        (5, 0, 9, 0)
    );
    assert_eq!(xor.1.logic_op, Some(6));
    assert_eq!(narrow.1.logic_op, Some(10));
}

#[test]
fn gas_feedback_refuses_unknown_depth_and_invalid_seed() {
    let mut words = list(3, 0);
    words.truncate(words.len() - 2);
    cmd(&mut words, 0x100, &[0x00E4_0101]);
    cmd(&mut words, 0x107, &[0xF00]);
    cmd(&mut words, 0x112, &[15, 15]);
    cmd(&mut words, 0x11D, &[0x1800_0000 >> 3]);
    for delta in [0x100, 0x0100_0100, 0x0100_8000, 0x0200_0100, 0x0300_0100, 0] {
        cmd(&mut words, 0x126, &[delta]);
        cmd(&mut words, id::DRAWARRAYS, &[1]);
    }
    let seen = run(&words);
    assert_eq!(seen.len(), 6);
    assert!(seen[..3].iter().all(Result::is_ok), "{seen:?}");
    for result in &seen[3..] {
        assert!(result.as_ref().unwrap_err().contains("depth weighting"));
    }
    let mut mem = ram();
    mem.0[254..256].copy_from_slice(&0x7c00u16.to_be_bytes());
    let mut stops = Vec::new();
    Gpu::new().run(&words, &mem, &mut |event| match event {
        Event::Draw(_) => panic!("accepted infinite gas density"),
        Event::Stop(why) => stops.push(why),
        _ => (),
    });
    assert_eq!(stops.len(), 6);
    assert!(stops[..3].iter().all(|why| why.contains("density")));
}

#[test]
fn packed_f24_uniforms_unpack_w_highest() {
    let (one, two) = (0x3f_0000u32, 0x40_0000u32);
    assert_eq!(
        unpack_f24x4([two << 8, 0, one]),
        [1.0f32, 0.0, 0.0, 2.0].map(f32::to_bits)
    );
}

#[test]
fn a_draw_reads_its_vertices_through_the_loaders_and_permutation() {
    let seen = run(&list(3, 0));
    assert_eq!(seen.len(), 1, "{seen:?}");
    let v = seen[0].as_ref().expect("a draw");
    assert_eq!(v.len(), 3 * VERTEX_FLOATS);
    assert_eq!(&v[12..16], &[1.0, 2.0, 3.0, 1.0], "attribute 0 is v3");
    assert_eq!(&v[2 * VERTEX_FLOATS + 12..][..3], &[7.0, 8.0, 9.0]);
}

#[test]
fn user_clipping_requires_unit_w_and_uses_distinct_shader_keys() {
    let mut l = list(3, 0);
    cmd(&mut l, id::VSH_CODETRANSFER_INDEX, &[0]);
    fifo(
        &mut l,
        id::VSH_CODETRANSFER_DATA,
        &[0x4c00_3000, 0x8800_0000],
    );
    cmd(&mut l, 0x2D5, &[0]);
    fifo(&mut l, 0x2D6, &[0x36f]);
    for enable in [1, 0, 1] {
        cmd(&mut l, 0x047, &[enable, 0x3f_0000, 0, 0, 0]);
        cmd(&mut l, id::DRAWARRAYS, &[1]);
    }
    cmd(&mut l, 0x2D5, &[0]);
    fifo(&mut l, 0x2D6, &[0x32f]);
    cmd(&mut l, id::DRAWARRAYS, &[1]);
    let mut shaders = Vec::new();
    let mut stops = Vec::new();
    Gpu::new().run(&l, &ram(), &mut |e| match e {
        Event::Draw(d) => shaders.push((d.vs_key, d.vs.windows(2).any(|w| w == [0x20011, 32]))),
        Event::Stop(reason) => stops.push(reason),
        _ => (),
    });
    assert_eq!(
        shaders.iter().map(|s| s.1).collect::<Vec<_>>(),
        [false, true, false, true]
    );
    assert_ne!(shaders[1].0, shaders[2].0);
    assert_eq!(shaders[1], shaders[3]);
    assert_eq!(
        stops,
        ["the user clipping plane requires vertex position W to be known to be 1"]
    );
}

#[test]
fn depth_transform_gate_is_independent_of_w_buffering() {
    let mut l = Vec::new();
    cmd(&mut l, 0x04c, &[0, 0x40_0000, 0x3f_0000]);
    cmd(&mut l, id::DEPTHMAP_ENABLE, &[1]);
    l.extend(list(3, 0));
    for (transform, mode) in [(1, 1), (1, 0), (0, 0)] {
        cmd(&mut l, 0x04c, &[transform]);
        cmd(&mut l, id::DEPTHMAP_ENABLE, &[mode]);
        cmd(&mut l, id::DRAWARRAYS, &[1]);
    }
    let mut seen = Vec::new();
    Gpu::new().run(&l, &ram(), &mut |event| {
        if let Event::Draw(draw) = event {
            let i = 4 * translate::UNIFORM_DEPTH as usize;
            seen.push(draw.uniforms[i..i + 3].to_vec());
        }
    });
    let default = (-1.0f32).to_bits();
    let (scale, offset) = (2.0f32.to_bits(), 1.0f32.to_bits());
    assert_eq!(
        seen,
        [
            [default, 0, 0],
            [scale, offset, 0],
            [scale, offset, 1],
            [default, 0, 1],
        ]
    );
}

#[test]
fn early_depth_fresh_clear_gates_flat_triangle_once() {
    use relift_gpu_pica::regs::id as rid;
    for func in 0..4 {
        for (z, nearer) in [(0x3c_8000, true), (0x3e_a000, false)] {
            let mut l = Vec::new();
            cmd(&mut l, 0x107, &[0x1f11]);
            cmd(&mut l, 0x114, &[3, 3, 3]);
            cmd(&mut l, id::DEPTHMAP_ENABLE, &[1]);
            cmd(&mut l, id::DEPTHMAP_TRANSFORM_ENABLE, &[1, 0, z]);
            cmd(&mut l, rid::EARLYDEPTH_FUNC, &[func]);
            cmd(&mut l, rid::EARLYDEPTH_TEST1, &[1]);
            cmd(&mut l, rid::EARLYDEPTH_DATA, &[0x80_0000]);
            cmd(&mut l, 0x063, &[1]);
            l.extend(list(3, 0));
            cmd(&mut l, id::DRAWARRAYS, &[1]);
            let mut seen = Vec::new();
            Gpu::new().run(&l, &ram(), &mut |event| match event {
                Event::Draw(draw) => seen.push(Ok(draw.scissor)),
                Event::Stop(reason) => seen.push(Err(reason)),
                Event::Flush | Event::UnmodeledWrites(_) | Event::IrqRequest { .. } => {}
            });
            let pass = nearer == (func >= 2);
            assert_eq!(seen[0], Ok(if pass { [0, 0, 8, 8] } else { [0; 4] }));
            assert!(seen[1].as_ref().unwrap_err().contains("early depth buffer"));
        }
    }
}

#[test]
fn early_depth_uses_constant_vertex_z_only_with_unit_w() {
    let mut l = list(3, 0);
    l.truncate(l.len() - 2);
    cmd(&mut l, id::VSH_CODETRANSFER_INDEX, &[0]);
    fifo(
        &mut l,
        id::VSH_CODETRANSFER_DATA,
        &[0x4c00_3000, 0x8800_0000],
    );
    cmd(&mut l, 0x107, &[0x1f11]);
    cmd(&mut l, 0x114, &[3, 3, 3]);
    cmd(&mut l, id::DEPTHMAP_ENABLE, &[1]);
    cmd(&mut l, id::DEPTHMAP_TRANSFORM_ENABLE, &[1, 0xbf_0000, 0]);
    cmd(&mut l, 0x061, &[3, 1]);
    cmd(&mut l, 0x06a, &[0x80_0000]);
    for (last, desc, expected) in [
        (-0.25f32, 0x36f, Some([0, 0, 8, 8])),
        (-0.75, 0x36f, None),
        (-0.25, 0x32f, None),
        (f32::NAN, 0x36f, None),
    ] {
        let mut mem = ram();
        for (i, z) in [-0.25, -0.25, last].into_iter().enumerate() {
            let at = 0x108 + i * 12;
            mem.0[at..at + 4].copy_from_slice(&z.to_le_bytes());
        }
        let mut one = l.clone();
        cmd(&mut one, 0x2D5, &[0]);
        fifo(&mut one, 0x2D6, &[desc]);
        cmd(&mut one, 0x063, &[1]);
        cmd(&mut one, id::DRAWARRAYS, &[1]);
        let mut seen = Vec::new();
        Gpu::new().run(&one, &mem, &mut |event| match event {
            Event::Draw(draw) => seen.push(Some(draw.scissor)),
            Event::Stop(reason) if reason.contains("early depth buffer") => seen.push(None),
            Event::Stop(reason) => panic!("{reason}"),
            _ => {}
        });
        assert_eq!(seen, [expected]);
    }
}

#[test]
fn early_depth_refuses_ambiguous_or_unbounded_draws() {
    for (change, value, count) in [
        (0x04e, 0x3e_0000, 3),
        (0x04d, 0xbf_0000, 3),
        (0x06d, 0, 3),
        (0x062, 0, 3),
        (0x063, 0, 3),
        (0x116, 0, 3),
        (0x118, 1, 6),
    ] {
        let mut l = Vec::new();
        cmd(&mut l, 0x107, &[0x1f11]);
        cmd(&mut l, 0x114, &[3, 3, 3]);
        cmd(&mut l, id::DEPTHMAP_ENABLE, &[1]);
        cmd(&mut l, id::DEPTHMAP_TRANSFORM_ENABLE, &[1, 0, 0x3c_8000]);
        cmd(&mut l, 0x062, &[1]);
        cmd(&mut l, 0x06a, &[0x80_0000]);
        cmd(&mut l, 0x063, &[1]);
        cmd(&mut l, change, &[value]);
        cmd(&mut l, 0x062, &[1]);
        l.extend(list(count, 0));
        assert!(
            run(&l)[0]
                .as_ref()
                .unwrap_err()
                .contains("early depth buffer"),
            "register {change:#x}"
        );
    }
}

#[test]
fn early_depth_is_not_silently_replaced_by_ordinary_depth() {
    use relift_gpu_pica::regs::id as rid;
    for second_gate in [0, 1] {
        let mut l = Vec::new();
        cmd(&mut l, rid::EARLYDEPTH_FUNC, &[2]);
        cmd(&mut l, rid::EARLYDEPTH_DATA, &[0xabcdef]);
        cmd(&mut l, rid::EARLYDEPTH_TEST1, &[1]);
        cmd(&mut l, rid::EARLYDEPTH_TEST2, &[second_gate]);
        l.extend(list(3, 0));
        cmd(&mut l, rid::EARLYDEPTH_TEST1, &[0]);
        cmd(&mut l, id::DRAWARRAYS, &[1]);
        let seen = run(&l);
        assert_eq!(seen.len(), 2);
        assert_eq!(
            seen[0].as_ref().expect_err("early depth must stop"),
            "output merger: early depth buffer (function 2, clear 0xabcdef)"
        );
        assert!(seen[1].is_ok(), "TEST2 alone must not stop: {:?}", seen[1]);
    }
}

#[test]
fn flat_color_uses_the_last_vertex_without_changing_winding() {
    let mut words = list(3, 0);
    for enabled in [1, 0x100, 1] {
        cmd(&mut words, 0x058, &[enabled]);
        cmd(&mut words, id::DRAWARRAYS, &[1]);
    }
    cmd(&mut words, id::GEOSTAGE_CONFIG, &[2]);
    cmd(&mut words, id::DRAWARRAYS, &[1]);
    let mut draws = Vec::new();
    let mut stops = Vec::new();
    Gpu::new().run(&words, &ram(), &mut |e| match e {
        Event::Draw(d) => {
            let x = d
                .vertices
                .as_chunks::<VERTEX_FLOATS>()
                .0
                .iter()
                .map(|v| v[12])
                .collect::<Vec<_>>();
            draws.push((d.fs_key, x));
        }
        Event::Stop(why) => stops.push(why),
        _ => (),
    });
    assert_eq!(draws.len(), 4);
    assert_eq!(draws[0], draws[2]);
    assert_eq!(draws[1], draws[3]);
    assert_ne!(draws[0].0, draws[1].0);
    assert_eq!(draws[0].1, [1.0, 4.0, 7.0]);
    assert_eq!(draws[1].1, [7.0, 1.0, 4.0]);
    assert_eq!(
        stops,
        ["flat color is not supported with the geometry shader"]
    );
}

#[test]
fn flat_indexed_triangle_lists_stop_without_affecting_smooth_draws() {
    let mut mem = ram();
    mem.0[0x200..0x203].copy_from_slice(&[0, 1, 2]);
    for topology in [0, 3] {
        let mut words = list(3, topology);
        cmd(&mut words, id::INDEXBUFFER_CONFIG, &[0x100]);
        cmd(&mut words, id::DRAWELEMENTS, &[1]);
        cmd(&mut words, 0x058, &[1]);
        cmd(&mut words, id::DRAWELEMENTS, &[1]);
        let mut outcomes = Vec::new();
        Gpu::new().run(&words, &mem, &mut |e| match e {
            Event::Draw(_) => outcomes.push(Ok(())),
            Event::Stop(why) => outcomes.push(Err(why)),
            _ => (),
        });
        assert_eq!(outcomes.len(), 3);
        assert_eq!(outcomes[..2], [Ok(()), Ok(())]);
        assert_eq!(
            outcomes[2]
                .as_ref()
                .expect_err("flat indexed draw must stop"),
            "flat color is not supported for indexed triangle lists"
        );
    }
}

#[test]
fn a_strip_becomes_triangles_that_keep_their_winding() {
    let seen = run(&list(4, 1));
    let v = seen[0].as_ref().expect("a draw");
    let firsts: Vec<f32> = v.chunks(VERTEX_FLOATS).map(|c| c[12]).collect();
    assert_eq!(firsts, [1.0, 4.0, 7.0, 7.0, 4.0, 10.0]);
}

#[test]
fn strip_and_fan_keep_submitted_vertices_and_reset_on_an_effective_write() {
    for (topology, want) in [(1, [7.0, 4.0, 10.0]), (2, [1.0, 7.0, 10.0])] {
        let mut gpu = Gpu::new();
        let mut mem = ram();
        let reg = u32::from(id::RESTART_PRIMITIVE);
        gpu.run(&[0xA5A5_5A5A, reg | 0xF0000], &mem, &mut |_| {});
        gpu.run(&list(3, topology), &mem, &mut |_| {});
        mem.0[0x100..0x124].fill(0);
        let mut next = vec![123, u32::from(id::RESTART_PRIMITIVE)];
        cmd(&mut next, id::NUMVERTICES, &[1]);
        cmd(&mut next, id::VERTEX_OFFSET, &[3]);
        cmd(&mut next, id::DRAWARRAYS, &[1]);
        let mut seen = Vec::new();
        gpu.run(&next, &mem, &mut |event| match event {
            Event::Draw(draw) => seen.extend(
                draw.vertices
                    .as_chunks::<VERTEX_FLOATS>()
                    .0
                    .iter()
                    .map(|v| v[12]),
            ),
            Event::Stop(reason) => panic!("{reason}"),
            _ => {}
        });
        assert_eq!(seen, want);
        let mut resets = vec![0x1234_5678, reg | 0x50000];
        resets.extend_from_slice(&next[2..]);
        gpu.run(&resets, &mem, &mut |event| {
            assert!(!matches!(event, Event::Draw(_) | Event::Stop(_)))
        });
        assert_eq!(gpu.regs.get(id::RESTART_PRIMITIVE), 0xA534_5A78);
    }
}

#[test]
fn incomplete_strip_does_not_translate_until_it_can_emit_a_triangle() {
    let mut gpu = Gpu::new();
    let mut incomplete = list(2, 1);
    let draw = incomplete.split_off(incomplete.len() - 2);
    cmd(&mut incomplete, id::VSH_CODETRANSFER_INDEX, &[0]);
    cmd(&mut incomplete, id::VSH_CODETRANSFER_DATA, &[0x4000_0000]);
    incomplete.extend(draw);
    gpu.run(&incomplete, &ram(), &mut |event| {
        assert!(!matches!(event, Event::Stop(_) | Event::Draw(_)));
    });
    let mut complete = Vec::new();
    cmd(&mut complete, id::NUMVERTICES, &[1]);
    cmd(&mut complete, id::DRAWARRAYS, &[1]);
    let mut errors = Vec::new();
    gpu.run(&complete, &ram(), &mut |event| {
        if let Event::Stop(reason) = event {
            errors.push(reason);
        }
    });
    assert_eq!(errors.len(), 1);
    assert!(errors[0].starts_with("vertex shader: unknown opcode 0x10"));
}

/// The geometry unit's program: `o0` from v0, v1, v2 as one triangle.
fn gs_words() -> Vec<u32> {
    let mov = |dst: u32, src: u32| 0x13 << 26 | dst << 21 | src << 12;
    vec![
        mov(0, 0),
        0x2b << 26,
        0x2a << 26,
        mov(0, 1),
        0x2b << 26 | 1 << 24,
        0x2a << 26,
        mov(0, 2),
        0x2b << 26 | 2 << 24 | 1 << 23,
        0x2a << 26,
        0x22 << 26,
    ]
}

/// [`list`] with a point-mode geometry shader of stride 3 before the draw.
fn gs_list(n: u32) -> Vec<u32> {
    let mut l = list(n, 3);
    let draw = l.split_off(l.len() - 4);
    cmd(&mut l, id::GEOSTAGE_CONFIG, &[2]);
    cmd(&mut l, id::VSH_COM_MODE, &[1]);
    cmd(&mut l, id::GSH_CODETRANSFER_INDEX, &[0]);
    fifo(&mut l, id::GSH_CODETRANSFER_DATA, &gs_words());
    cmd(&mut l, id::GSH_OPDESCS_INDEX, &[0]);
    cmd(&mut l, id::GSH_OPDESCS_DATA, &[0x36f]);
    cmd(&mut l, id::GSH_ENTRYPOINT, &[0x7fff_0000]);
    cmd(&mut l, id::GSH_OUTMAP_MASK, &[1]);
    cmd(&mut l, id::GSH_INPUTBUFFER_CONFIG, &[0x0800_0002]);
    cmd(
        &mut l,
        id::GSH_ATTRIBUTES_PERMUTATION_LOW,
        &[0x7654_3210, 0xfedc_ba98],
    );
    cmd(&mut l, id::GSH_MISC0, &[0]);
    l.extend(draw);
    l
}

#[test]
fn a_point_mode_geometry_draw_carries_its_passes() {
    let mut g = Gpu::new();
    let mut seen = Vec::new();
    g.run(&gs_list(6), &ram(), &mut |e| match e {
        Event::Draw(d) => seen.push(Ok(d.clone())),
        Event::Stop(s) => seen.push(Err(s)),
        Event::Flush | Event::UnmodeledWrites(_) | Event::IrqRequest { .. } => {}
    });
    assert_eq!(seen.len(), 1, "{seen:?}");
    let d = seen[0].as_ref().expect("a draw");
    let geo = d.geometry.as_ref().expect("geometry passes");
    assert_eq!(geo.invocations, 2);
    assert_eq!(geo.capacity, 1, "the program emits one primitive");
    assert_eq!(geo.gather[1], translate::PLACED_PASS);
    assert_eq!(
        d.vertices.len(),
        6 * VERTEX_FLOATS,
        "each vertex shaded once"
    );
    assert_eq!(
        geo.gather,
        [
            2,
            translate::PLACED_PASS,
            7,
            14,
            0,
            1,
            2,
            3,
            0,
            0,
            1,
            16,
            2,
            32,
            3,
            0,
            48,
            1,
            64,
            2,
            80
        ],
        "invocation n takes records 3n..3n+2, register o0, as v0..v2, and triangle n"
    );
    assert!(!geo.gs.is_empty() && !geo.vs.is_empty() && !d.vs.is_empty());
}

#[test]
fn a_geometry_program_that_cannot_emit_draws_nothing() {
    let mut l = gs_list(3);
    let at = l
        .iter()
        .position(|&w| w == gs_words()[0])
        .expect("program upload");
    l[at] = 0x22 << 26;
    let mut g = Gpu::new();
    let mut n = 0;
    g.run(&l, &ram(), &mut |e| {
        if !matches!(e, Event::Flush) {
            n += 1;
        }
    });
    assert_eq!(n, 0);
}

/// The geometry draw of `l`, or what stopped it.
fn geometry_of(l: &[u32], mem: &Ram) -> relift_gpu_pica::cmd::Geometry {
    let mut g = Gpu::new();
    let mut seen = Vec::new();
    g.run(l, mem, &mut |e| match e {
        Event::Draw(d) => seen.push(Ok(d.geometry.clone())),
        Event::Stop(s) => seen.push(Err(s)),
        Event::Flush | Event::UnmodeledWrites(_) | Event::IrqRequest { .. } => {}
    });
    assert_eq!(seen.len(), 1, "{seen:?}");
    seen.remove(0).expect("a draw").expect("geometry passes")
}

#[test]
fn a_geometry_program_that_loops_is_counted_before_it_is_placed() {
    let mut l = gs_list(6);
    let at = l
        .iter()
        .rposition(|&w| w == gs_words()[9])
        .expect("program upload");
    l[at] = 0x2c << 26 | 2 << 22 | 1 << 24 | 1 << 25;
    let geo = geometry_of(&l, &ram());
    assert_eq!(geo.capacity, 0, "no walk bounds a loop");
    assert_eq!(geo.gather[1], translate::COUNT_PASS);
    assert_eq!(geo.invocations, 2);
    assert_eq!(
        geo.gather[2..7],
        [7, 14, 0, 0, 0],
        "the entry lists start after the placement table"
    );
}

/// The entries of invocation `i` of a gather table as (target, source).
fn entries(gather: &[u32], i: usize) -> Vec<(u32, u32)> {
    let off = gather[2 + i] as usize;
    let n = gather[off] as usize;
    gather[off + 1..off + 1 + 2 * n]
        .as_chunks::<2>()
        .0
        .iter()
        .map(|&[t, s]| (t, s))
        .collect()
}

#[test]
fn two_vertex_outputs_fill_six_point_inputs_before_each_invocation() {
    for (low, inputs) in [
        (0x7654_3210, [0, 1, 2, 3, 4, 5]),
        (0x7654_2301, [1, 0, 3, 2, 4, 5]),
    ] {
        let mut l = gs_list(6);
        let draw = l.split_off(l.len() - 4);
        cmd(&mut l, id::VSH_OUTMAP_MASK, &[3]);
        cmd(&mut l, id::VSH_OUTMAP_TOTAL1, &[1]);
        cmd(&mut l, id::GSH_INPUTBUFFER_CONFIG, &[0x0800_0005]);
        cmd(&mut l, id::GSH_ATTRIBUTES_PERMUTATION_LOW, &[low]);
        l.extend(draw);
        let geo = geometry_of(&l, &ram());
        assert_eq!(geo.invocations, 2, "each invocation takes six outputs");
        assert_eq!(
            entries(&geo.gather, 0),
            inputs
                .into_iter()
                .zip([0, 1, 16, 17, 32, 33])
                .collect::<Vec<_>>(),
            "low permutation routes position and color independently"
        );
        assert_eq!(
            entries(&geo.gather, 1),
            inputs
                .into_iter()
                .zip([48, 49, 64, 65, 80, 81])
                .collect::<Vec<_>>()
        );
    }
}

/// [`gs_list`] in the subdivision mode (3dbrew: `GPUREG_GSH_MISC0` = 1,
/// `GPUREG_GEOSTAGE_CONFIG` bit 31, `GPUREG_GSH_MISC1` the type), two
/// output registers a vertex, stride 2, drawing the index list
/// `[5, 0, 1, 2, 3, 4]`: one primitive of five vertices.
fn subdivision(misc1: u32) -> (Vec<u32>, Ram) {
    let mut l = gs_list(6);
    let draw = l.split_off(l.len() - 4);
    cmd(&mut l, id::GEOSTAGE_CONFIG, &[1 << 31 | 2]);
    cmd(&mut l, id::VSH_OUTMAP_MASK, &[3]);
    cmd(&mut l, id::VSH_OUTMAP_TOTAL1, &[1]);
    cmd(&mut l, id::GSH_INPUTBUFFER_CONFIG, &[0x0800_0101]);
    cmd(&mut l, id::GSH_MISC0, &[1]);
    cmd(&mut l, id::GSH_MISC1, &[misc1]);
    cmd(&mut l, id::INDEXBUFFER_CONFIG, &[0x200]);
    l.extend(draw);
    let n = l.len();
    l[n - 2] = 1;
    l[n - 1] = u32::from(id::DRAWELEMENTS) | 0xf << 16 | 1 << 31;
    let mut mem = ram();
    mem.0[0x300..0x306].copy_from_slice(&[5, 0, 1, 2, 3, 4]);
    (l, mem)
}

#[test]
fn loop_subdivision_gives_three_vertices_full_registers() {
    let (l, mem) = subdivision(2);
    let geo = geometry_of(&l, &mem);
    assert_eq!(geo.invocations, 1);
    assert_eq!(
        entries(&geo.gather, 0),
        [
            (16, 1 << 31 | 5),
            (17, 0),
            (18, 1),
            (19, 16),
            (20, 17),
            (21, 32),
            (22, 33),
            (23, 48),
            (24, 64)
        ],
        "c0 = 5, then o0 and o1 of vertices 0-2, then o0 of vertices 3 and 4"
    );
}

#[test]
fn catmull_clark_subdivision_gives_four_vertices_full_registers() {
    let (l, mem) = subdivision(3);
    let geo = geometry_of(&l, &mem);
    assert_eq!(
        entries(&geo.gather, 0),
        [
            (16, 1 << 31 | 5),
            (17, 0),
            (18, 1),
            (19, 16),
            (20, 17),
            (21, 32),
            (22, 33),
            (23, 48),
            (24, 49),
            (25, 64)
        ],
        "c0 = 5, then o0 and o1 of vertices 0-3, then o0 of vertex 4"
    );
}

#[test]
fn the_subdivision_mode_without_the_geometry_stage_draws_the_list() {
    let mut l = list(3, 3);
    let draw = l.split_off(l.len() - 4);
    cmd(&mut l, id::GSH_MISC0, &[1]);
    cmd(&mut l, id::GSH_MISC1, &[2]);
    l.extend(draw);
    let seen = run(&l);
    let v = seen[0].as_ref().expect("a draw");
    assert_eq!(v.len(), 3 * VERTEX_FLOATS);
}

#[test]
fn the_geometry_primitive_mode_without_a_geometry_shader_is_a_list() {
    let seen = run(&list(3, 3));
    let v = seen[0].as_ref().expect("a draw");
    assert_eq!(v.len(), 3 * VERTEX_FLOATS);
}

/// Procedural texture state written as a list does reaches the draw: the
/// fragment program is the one of the procedural configuration and the
/// data carries its tables.
#[test]
fn a_draw_carries_the_procedural_texture() {
    use relift_gpu_pica::frag::{self, DATA_PT_LUT};
    use relift_gpu_pica::proctex::T_COLOR;
    use relift_gpu_pica::regs::{Regs, id as rid};
    let mut pre = Vec::new();
    cmd(&mut pre, rid::TEXUNIT_CONFIG, &[1 << 10 | 1 << 12]);
    cmd(&mut pre, rid::PROCTEX, &[1 | 1 << 3, 0, 0, 0, 2 << 11, 0]);
    cmd(&mut pre, rid::PROCTEX_LUT, &[4 << 8]);
    pre.extend([
        0xff00_ff00,
        u32::from(rid::PROCTEX_LUT_DATA) | 0xf << 16 | 1 << 20,
        0xffff_0000,
        0,
    ]);
    cmd(&mut pre, rid::TEXENV[0], &[6 | 6 << 16, 0, 0, 0, 0]);
    let mut l = pre.clone();
    l.extend(list(3, 0));
    let mut g = Gpu::new();
    let mut seen = Vec::new();
    g.run(&l, &ram(), &mut |e| {
        if let Event::Draw(d) = e {
            seen.push((d.fs_key, d.frag_data.clone()));
        }
    });
    let mut r = Regs::default();
    r.run(&pre);
    let c = frag::Config::of(&r.frag());
    assert!(c.tex_enabled[3]);
    assert_eq!(c.stages[0].rgb_src[0], 6);
    assert_eq!(seen.len(), 1);
    assert_eq!(seen[0].0, c.key());
    let at = (4 * DATA_PT_LUT + T_COLOR) as usize;
    assert_eq!(seen[0].1[at..at + 2], [0xff00_ff00, 0xffff_0000]);
}
const TEX_AT: u32 = 0x1800_0400;
const TEXUNIT0: u16 = 0x081;
const TEXUNIT0_TYPE: u16 = 0x08E;

/// An 8x8 RGBA8 texture whose texel 0 (the first in memory) is `first`
/// and the others `rest`, as the PICA200 stores it.
fn rgba8_tex(first: [u8; 4], rest: [u8; 4]) -> Vec<u8> {
    let word = |[r, g, b, a]: [u8; 4]| [a, b, g, r];
    let mut t = word(rest).repeat(64);
    t[..4].copy_from_slice(&word(first));
    t
}

/// Runs `list(3, 0)` after `pre` with `tex` at [`TEX_AT`]; the draw's
/// texture unit 0, or the stop report.
fn textured(pre: &[u32], tex: &[u8]) -> Result<relift_gpu_pica::cmd::Texture, String> {
    let mut r = ram();
    r.0.resize(0x4000, 0);
    r.0[0x400..0x400 + tex.len()].copy_from_slice(tex);
    let mut l = pre.to_vec();
    cmd(&mut l, relift_gpu_pica::regs::id::TEXUNIT_CONFIG, &[1]);
    cmd(&mut l, TEXUNIT0_TYPE, &[0]);
    l.extend(list(3, 0));
    let mut g = Gpu::new();
    let mut seen = Vec::new();
    g.run(&l, &r, &mut |e| match e {
        Event::Draw(d) => seen.push(d.textures[0].clone().ok_or("no texture 0".into())),
        Event::Stop(s) => seen.push(Err(s)),
        Event::Flush | Event::UnmodeledWrites(_) | Event::IrqRequest { .. } => {}
    });
    assert_eq!(seen.len(), 1);
    seen.pop().expect("one draw")
}

#[test]
fn custom_border_selects_a_shader_without_keying_on_its_color() {
    let mut l = Vec::new();
    cmd(&mut l, relift_gpu_pica::regs::id::TEXUNIT_CONFIG, &[1]);
    cmd(&mut l, TEXUNIT0_TYPE, &[0]);
    for (wrap, color) in [(0, 0x8855_3311), (1, 0x8855_3311), (1, 0x6644_2200)] {
        cmd(
            &mut l,
            TEXUNIT0,
            &[color, 8 << 16 | 8, wrap << 12, 0, TEX_AT >> 3],
        );
        l.extend(list(3, 0));
    }
    let mut r = ram();
    r.0.resize(0x4000, 0);
    let mut seen = Vec::new();
    Gpu::new().run(&l, &r, &mut |e| match e {
        Event::Draw(d) => seen.push((d.fs_key, d.frag_data.clone())),
        Event::Stop(s) => panic!("{s}"),
        Event::Flush | Event::UnmodeledWrites(_) | Event::IrqRequest { .. } => {}
    });
    assert_eq!(seen.len(), 3);
    assert_ne!(seen[0].0, seen[1].0, "custom border shader");
    assert_eq!(seen[1].0, seen[2].0, "the shader accepts either color");
    assert_ne!(seen[1].1, seen[2].1, "colors are draw data");
}

#[test]
fn extended_wrap_uses_nearest_level_zero_samplers_only() {
    for axis in [8, 12] {
        for wrap in 0..8 {
            let mut pre = Vec::new();
            cmd(
                &mut pre,
                TEXUNIT0,
                &[0, 8 << 16 | 8, wrap << axis, 0, TEX_AT >> 3],
            );
            let tex = textured(&pre, &[0; 256]);
            let t = tex.expect("nearest level-zero wrap");
            let expected = [0, 1, 2, 3, 0, 1, 2, 2][wrap as usize];
            assert_eq!(if axis == 8 { t.wrap_t } else { t.wrap_s }, expected);
            if wrap >= 4 {
                let mut linear = Vec::new();
                cmd(
                    &mut linear,
                    TEXUNIT0,
                    &[0, 8 << 16 | 8, wrap << axis | 6, 0, TEX_AT >> 3],
                );
                assert!(
                    textured(&linear, &[0; 256]).is_err_and(|s| s.contains("texture wrap")),
                    "{axis}:{wrap}"
                );
            }
        }
    }
}

/// The first texel in memory is the one the sampler reads at the top-left
/// corner (s = 0, t = 1): the draw's image has it in its last row.
#[test]
fn the_first_texel_in_memory_is_sampled_at_t_one() {
    use relift_gpu_pica::texture::nearest;
    let (red, black) = ([255, 0, 0, 255], [0, 0, 0, 255]);
    let mut pre = Vec::new();
    cmd(&mut pre, TEXUNIT0, &[0, 8 << 16 | 8, 0, 0, TEX_AT >> 3]);
    let t = textured(&pre, &rgba8_tex(red, black)).expect("a 2D texture");
    assert_eq!((t.width, t.height, t.levels, t.faces), (8, 8, 1, 1));
    assert_eq!(nearest(&t.rgba, 8, 8, 0.0, 1.0), red);
    assert_eq!(nearest(&t.rgba, 8, 8, 0.0, 0.0), black);
    assert_eq!(nearest(&t.rgba, 8, 8, 1.0, 1.0), black);
    assert_eq!(&t.rgba[4 * 56..4 * 57], &red);
}

/// A cube texture's six faces come from ADDR1..6 in +X, -X, +Y, -Y, +Z,
/// -Z order, the five later addresses taking their upper six bits from
/// ADDR1; shadow and disabled texture types stay stop reports.
#[test]
fn a_cube_texture_carries_six_faces() {
    let colors: [[u8; 4]; 6] = core::array::from_fn(|k| [40 * k as u8 + 10, 0, 200, 255]);
    let mut tex = Vec::new();
    for c in colors {
        tex.extend(rgba8_tex([255, 255, 255, 255], c));
    }
    let face = |k: u32| (TEX_AT + 256 * k) >> 3;
    let low = |k: u32| face(k) & 0x003f_ffff;
    let mut pre = Vec::new();
    cmd(
        &mut pre,
        TEXUNIT0,
        &[
            0,
            8 << 16 | 8,
            1 << 28,
            0,
            face(0),
            low(1),
            low(2),
            low(3),
            low(4),
            low(5),
        ],
    );
    let t = textured(&pre, &tex).expect("a cube texture");
    assert_eq!(t.faces, 6);
    assert_eq!(t.rgba.len(), 6 * 8 * 8 * 4);
    for (k, c) in colors.iter().enumerate() {
        let f = &t.rgba[k * 256..(k + 1) * 256];
        assert_eq!(&f[4 * 56..4 * 57], &[255; 4], "face {k} texel 0");
        assert_eq!(&f[..4], c, "face {k}");
    }
    for kind in [2u32, 4, 5] {
        let mut pre = Vec::new();
        cmd(
            &mut pre,
            TEXUNIT0,
            &[0, 8 << 16 | 8, kind << 28 | 1 << 1, 0, face(0)],
        );
        let e = textured(&pre, &tex).expect_err("refused");
        assert!(e.contains(&format!("type {kind}")), "{e}");
    }
}

#[test]
fn a_clipped_strip_checks_retained_vertices_and_plane() {
    for (retained_w, changes_plane, restart) in [
        (1.0f32, &[][..], false),
        (2.0, &[][..], false),
        (1.0, &[(0x048, 0xbf_0000)][..], false),
        (1.0, &[(0x047, 0), (0x047, 1)][..], false),
        (1.0, &[(0x048, 0xbf_0000)][..], true),
    ] {
        let mut gpu = Gpu::new();
        let mut mem = ram();
        for (i, x) in [1.0f32, 2.0, 3.0].into_iter().enumerate() {
            let w = if i == 0 { retained_w } else { 1.0 };
            for (j, value) in [x, 0.0, -0.5, w].into_iter().enumerate() {
                let at = 0x100 + i * 16 + j * 4;
                mem.0[at..at + 4].copy_from_slice(&value.to_le_bytes());
            }
        }
        let mut first = list(2, 1);
        let draw = first.split_off(first.len() - 2);
        cmd(&mut first, id::VSH_CODETRANSFER_INDEX, &[0]);
        fifo(
            &mut first,
            id::VSH_CODETRANSFER_DATA,
            &[0x4c00_3000, 0x8800_0000],
        );
        cmd(&mut first, 0x2d5, &[0]);
        fifo(&mut first, 0x2d6, &[0x36f]);
        cmd(
            &mut first,
            id::ATTRIBBUFFERS_LOC,
            &[0x1800_0100 >> 3, 0xf, 0],
        );
        cmd(
            &mut first,
            id::ATTRIBBUFFER0_OFFSET,
            &[0, 0, 1 << 28 | 16 << 16],
        );
        cmd(&mut first, 0x047, &[1, 0x3f_0000, 0, 0, 0]);
        first.extend(draw);
        gpu.run(&first, &mem, &mut |event| {
            assert!(!matches!(event, Event::Draw(_) | Event::Stop(_)));
        });
        mem.0[0x100..0x120].fill(0);
        let mut next = Vec::new();
        for &(reg, value) in changes_plane {
            cmd(&mut next, reg, &[value]);
        }
        if restart {
            cmd(&mut next, id::RESTART_PRIMITIVE, &[0]);
        }
        cmd(&mut next, id::NUMVERTICES, &[1]);
        cmd(&mut next, id::VERTEX_OFFSET, &[2]);
        cmd(&mut next, id::DRAWARRAYS, &[1]);
        let mut xs = Vec::new();
        let mut stops = Vec::new();
        gpu.run(&next, &mem, &mut |event| match event {
            Event::Draw(d) => {
                assert!(d.vs.windows(2).any(|words| words == [0x20011, 32]));
                xs.extend(
                    d.vertices
                        .as_chunks::<VERTEX_FLOATS>()
                        .0
                        .iter()
                        .map(|v| v[12]),
                );
            }
            Event::Stop(why) => stops.push(why),
            _ => (),
        });
        if restart {
            assert!(xs.is_empty());
            assert!(stops.is_empty());
        } else if !changes_plane.is_empty() {
            assert!(xs.is_empty());
            assert_eq!(
                stops,
                ["the user clipping plane changed while a strip or fan was still in progress"]
            );
        } else if retained_w != 1.0 {
            assert!(xs.is_empty());
            assert_eq!(
                stops,
                ["the user clipping plane requires vertex position W to be known to be 1"]
            );
        } else {
            assert!(stops.is_empty());
            assert_eq!(xs, [1.0, 2.0, 3.0]);
        }
    }
}
