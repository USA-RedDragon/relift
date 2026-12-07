use super::*;
use crate::state::BP_MASK as BP_MASK_REG;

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
fn configurations_not_drawn_yet_are_named() {
    let mut st = lesson8_state();
    st.bp[0x00] |= 1 << 16;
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
            kind: 0,
            post: None,
            normalize: false,
            stq: true,
            abc1: false,
            source: 5,
        },
        config::TexGen {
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
    let f = shader::fragment(&c).expect("fragment");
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
    let f = shader::fragment(&c).expect("fragment");
    let ok = validates("hard-vert", &v) & validates("hard-frag", &f);
    if !ok {
        eprintln!("spirv-val not on PATH: programs generated, not validated");
    }
    let plain = shader::fragment(&Config::of(&lesson8_state(), 0).unwrap()).unwrap();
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
            Event::Finish => log.push("finish".into()),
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
    assert_eq!(
        verts.len(),
        36 * shader::VERTEX_FLOATS,
        "6 quads, 12 triangles"
    );
    assert_eq!(
        &verts[0..3],
        &[-1.0, 1.0, 1.0],
        "the first vertex's position"
    );
    assert_eq!(&verts[14..16], &[1.0, 0.0], "and its texture coordinate");
    assert_eq!(*nregs, state::REGS_WORDS);
    assert_eq!(*vp, [0.0, 0.0, 640.0, 480.0, 0.0, 1.0]);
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
    // GEN_MODE: one indirect stage.
    s.extend(bp(0x00, 1 << 16));
    s.extend([0x80, 0, 0]);
    s.extend(bp(0x45, 2));
    let mut ev = 0;
    let r = gpu.write(&s, &[], &mut |_| ev += 1);
    assert!(matches!(r, Err(gpu::Fault::Draw(_))));
    assert_eq!(ev, 1, "only the finish");
}

#[test]
fn a_channel_from_an_absent_vertex_colour_reads_white() {
    // neheGX lesson 2: the channel takes the vertex colour (GX_Init's
    // default) but the descriptor has only a position.
    let mut c = Config::of(&lesson8_state(), 0).expect("drawable");
    c.vcd[0] &= !(3 << 13 | 3 << 15);
    c.channels[0].0.mat_vertex = true;
    c.channels[0].0.lit = false;
    c.channels[0].1.mat_vertex = true;
    c.channels[0].1.lit = false;
    let v = shader::vertex(&c).expect("an absent vertex colour is white, not unsupported");
    assert!(!v.is_empty());
    if !validates("absent-colour", &v) {
        eprintln!("spirv-val not on PATH: program generated, not validated");
    }
}

#[test]
fn colours_interpolate_with_perspective() {
    // No NoPerspective (decoration 13) on any vertex output or fragment
    // input: the rasterizer interpolates colours perspective-correct, and
    // screen-space colours brightened neheGX lesson 10's floor.
    let c = Config::of(&lesson8_state(), 0).expect("drawable");
    for (name, w) in [
        ("vertex", shader::vertex(&c).unwrap()),
        ("fragment", shader::fragment(&c).unwrap()),
    ] {
        let mut at = 5;
        while at < w.len() {
            let (n, opc) = ((w[at] >> 16) as usize, w[at] & 0xFFFF);
            assert!(
                !(opc == 71 && n >= 3 && w[at + 2] == 13),
                "{name} program has a NoPerspective decoration"
            );
            at += n.max(1);
        }
    }
}

/// Programs for `c` validate (when spirv-val is there) and exist.
fn drawable(name: &str, c: &Config) {
    let v = shader::vertex(c).unwrap_or_else(|e| panic!("{name}: vertex: {e}"));
    let f = shader::fragment(c).unwrap_or_else(|e| panic!("{name}: fragment: {e}"));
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

/// Runs the vertex program of `c` once on the SPIR-V interpreter, with the
/// register buffer `regs` and the vertex inputs `ins` (location, floats).
/// Returns the clip position and the outputs at locations 0 to 9 (four
/// floats each, unwritten ones zero).
fn run_vertex(c: &Config, regs: &[u32], ins: &[(u32, &[f32])]) -> ([f32; 4], Vec<[f32; 4]>) {
    use relift_gpu_spvi::{Env, Memory, Module, Run, io_key};
    let words = shader::vertex(c).expect("a vertex program");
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
    for &(loc, v) in ins {
        let b: Vec<u8> = v.iter().flat_map(|x| x.to_le_bytes()).collect();
        io.insert(io_key(1, loc, false), place(b, &mut regions));
    }
    io.insert(io_key(3, 0, true), place(vec![0; 16], &mut regions));
    for loc in 0..10 {
        io.insert(io_key(3, loc, false), place(vec![0; 16], &mut regions));
    }
    let env = Env {
        denorm: relift_gpu_spvi::Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms: [((0, 0), regs_at)].into_iter().collect(),
        arrays: Default::default(),
        images: Default::default(),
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
    let mut read4 = |addr: u64| -> [f32; 4] {
        std::array::from_fn(|k| f32::from_bits(run.mem.read(addr + 4 * k as u64, 4) as u32))
    };
    let pos = read4(io[&io_key(3, 0, true)]);
    let outs = (0..10).map(|l| read4(io[&io_key(3, l, false)])).collect();
    (pos, outs)
}

/// lesson 8's state with an identity position matrix 0, an orthographic
/// identity projection and a 640x480 viewport (scissor offset 342, as
/// libogc sets it): clip x and y map to EFB x * 320 + 320, 240 - y * 240.
fn flat_screen() -> (Config, Vec<u32>) {
    let mut c = Config::of(&lesson8_state(), 0).expect("drawable");
    c.ortho = true;
    c.vcd[0] &= !1;
    let mut r = lesson8_state().regs_words();
    r[..12]
        .copy_from_slice(&[1.0f32, 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0.].map(f32::to_bits));
    r[0x1018] = 0;
    let vp = [
        320.0f32,
        -240.0,
        0.0,
        342.0 + 320.0,
        342.0 + 240.0,
        16_777_215.0,
    ];
    for (k, v) in vp.iter().enumerate() {
        r[0x101A + k] = v.to_bits();
    }
    for (k, v) in [1.0f32, 0.0, 1.0, 0.0, 1.0, 0.0].iter().enumerate() {
        r[0x1020 + k] = v.to_bits();
    }
    r[crate::state::REGS_BP as usize + 0x59] = 171 | 171 << 10;
    (c, r)
}

#[test]
fn vertices_snap_to_sixteenths_a_sixteenth_up_and_left() {
    // The rasterizer takes positions in 1/16 pixels, rounded, and covers
    // pixels whose point 9/16 in from their corner is inside; Vulkan
    // samples at 8/16. So an edge at x = 416.53 (6664.48 sixteenths) is at
    // 6664/16 and covers like Vulkan's at 6663/16 = 416.4375: pixel 416 is
    // out (lesson 10's doorway edge was a column too wide).
    let (c, r) = flat_screen();
    for (x, want) in [(416.53f32, 416.4375f32), (100.0, 99.9375), (7.25, 7.1875)] {
        let clip = (x - 320.0) / 320.0;
        let (p, _) = run_vertex(&c, &r, &[(0, &[clip, 0.0, 0.0])]);
        let sx = p[0] / p[3] * 320.0 + 320.0;
        assert!((sx - want).abs() < 1e-3, "x {x}: screen {sx}, want {want}");
        let sy = 240.0 - p[1] / p[3] * 240.0;
        assert!((sy - 239.9375).abs() < 1e-3, "y 240: screen {sy}");
    }
}
