use super::*;
use relift_gpu_amdgpu::lower::fast_body::{Pixel, emit_keyed};

#[test]
fn private_dispatch() {
    for (version, count, waves, ranges) in [
        (1, 11, 1, None),
        (2, 11, 2, Some(1)),
        (3, 12, 1, None),
        (4, 32, 2, Some(64)),
    ] {
        let users: Vec<u8> = (0..=count).filter(|&r| r != 3).collect();
        let mut words = if version == 4 {
            extended(false, Extra::Ranges)
        } else {
            program(false)
        };
        let linked = count > 11;
        let banked = version == 3;
        let pixel = linked.then_some(Pixel {
            channels: [1, 0, 0, 0],
            flat: 0,
            controls: &[0],
            provoking_last: false,
        });
        if linked {
            assert_eq!(words.pop(), Some(END));
            words[10] += 20;
            for n in 0_u32..10 {
                words.extend([0xf800020f | (n << 4), 0x0c060b0a]);
            }
            words.push(END);
        }
        if banked {
            let read = words.iter().position(|&w| w == 0xd8d80000).unwrap();
            words.insert(read + 3, 0x7e000000 | 6 << 17 | 46 << 9 | 0x106);
        }
        words.splice(0..0, (10..=count).map(|r: u8| 0xbea80300 | u32::from(r)));
        let config = if linked { 18 } else { 0x80 };
        let controls = output_controls(u32::from(count), false, config);
        let c = Contract::check(graph(&words), controls).unwrap();
        let m = emit_keyed(&c, waves, &users, banked, pixel, ranges).unwrap();
        assert_eq!(m.entry_users, users);
        assert_eq!(m.entry_layout.version, version);
        assert_eq!(m.math_bank, banked);
        if !linked {
            reader_limits(&m, 4, 0);
        }
        save(&format!("dispatch{version}"), &m);
        if banked {
            drop(bank());
        }
    }
}

fn save(name: &str, m: &Conditional<'_>) {
    let mut meta = vec![
        m.entry_layout.version,
        m.waves,
        m.entry_users.len() as u32,
        m.rows.len() as u32,
        m.ranges.unwrap_or(0),
        m.entry_layout.words,
        m.publication_words,
        m.scratch_words,
        u32::from(m.math_bank) * 3,
    ];
    meta.extend(m.link_key.unwrap_or_default());
    meta.extend(m.link_extension.unwrap_or_default());
    meta.extend(m.entry_users.iter().copied().map(u32::from));
    for &(reg, mask) in &m.rows {
        meta.extend([u32::from(reg), mask as u32, (mask >> 32) as u32]);
    }
    fixture(name, "meta", &meta);
    fixture(name, "spv", &m.compute);
}

/// First provoking vertex provides Y (-1 or +1); every other flat input
/// must supply one. The last input of the wide case uses the extension.
fn authored_fragment(count: u32, flat: u32) -> Vec<u32> {
    use relift_gpu_nv::spirv::{Module, str_words};
    let mut m = Module::new();
    let f = m.t_f32();
    let vec4 = m.t_vec(f, 4);
    let input = m.t_ptr(1, vec4);
    let mut vars = Vec::new();
    for i in 0..count {
        let var = m.global(input, 1);
        m.deco(var, 30, &[i]);
        if flat & (1 << i) != 0 {
            m.deco(var, 14, &[]);
        }
        vars.push(var);
    }
    let output = m.t_ptr(3, vec4);
    let color = m.global(output, 3);
    m.deco(color, 30, &[0]);
    let main = m.id();
    inst(&mut m.caps, op::CAPABILITY, &[1]);
    inst(&mut m.head, op::MEMORY_MODEL, &[0, 1]);
    let mut entry = vec![4, main];
    entry.extend(str_words("main"));
    entry.extend_from_slice(&vars);
    entry.push(color);
    inst(&mut m.head, op::ENTRY_POINT, &entry);
    inst(&mut m.modes, op::EXECUTION_MODE, &[main, 7]);
    let void = m.t_void();
    let signature = m.t_fn(void);
    let label = m.id();
    m.emit_void(op::FUNCTION, &[void, main, 0, signature]);
    m.emit_void(op::LABEL, &[label]);
    let zero = m.c_f32(0);
    let one = m.c_f32(1.0_f32.to_bits());
    let mut red = zero;
    let mut green = one;
    for (i, var) in vars.into_iter().enumerate() {
        let value = m.emit(op::LOAD, vec4, &[var]);
        let x = m.emit(op::COMPOSITE_EXTRACT, f, &[value, 0]);
        if i == 0 {
            red = x;
        } else {
            green = m.emit(op::F_MUL, f, &[green, x]);
        }
    }
    let rgba = m.emit(op::COMPOSITE_CONSTRUCT, vec4, &[red, green, zero, one]);
    m.emit_void(op::STORE, &[color, rgba]);
    m.emit_void(op::RETURN, &[]);
    m.emit_void(op::FUNCTION_END, &[]);
    m.finish()
}

fn reader_limits(m: &Conditional<'_>, outputs: u32, inputs: u32) {
    assert_eq!(m.reader_for_device(outputs, inputs).unwrap(), m.reader);
    assert_eq!(
        m.reader_for_device(outputs - 1, inputs),
        Err("FAST maxVertexOutputComponents"),
        "Position must consume four components"
    );
    if inputs != 0 {
        assert_eq!(
            m.reader_for_device(outputs, inputs - 1),
            Err("FAST maxFragmentInputComponents")
        );
    }
}

#[test]
fn linked_dispatch() {
    for (name, params, inputs, clip) in [
        ("single", 1_u32, 1_u32, 0_u32),
        ("three", 3, 3, 0),
        ("ten", 10, 1, 0),
        ("edge", 1, 1, 1),
        ("four", 0, 0, 15),
        ("many", 17, 17, 15),
        ("smooth", 1, 1, 0),
        ("mixed", 3, 3, 0),
    ] {
        let mut words = program(false);
        assert_eq!(words.pop(), Some(END));
        words[10] += 2 * (params + u32::from(clip != 0));
        if clip != 0 {
            *words.iter_mut().find(|w| **w == POS).unwrap() = 0xf80000cf;
            words.extend([0xf80008d0 | clip, 0x0c0c0c0b]);
        }
        for i in 0..params {
            let src = if i == 0 { 11 } else { 12 };
            words.extend([0xf8000201 | (i << 4), src]);
        }
        words.push(END);
        let config = if params == 0 { 128 } else { 2 * (params - 1) };
        let c = Contract::check(graph(&words), export_controls(9, clip, config)).unwrap();
        let mut channels = [0; 4];
        let mut controls = Vec::new();
        let flat = match name {
            "smooth" => 0,
            "mixed" => 5,
            _ => (1 << inputs) - 1,
        };
        for i in 0..inputs {
            channels[(i / 8) as usize] |= 1 << (4 * (i % 8));
            controls.push(i | (((flat >> i) & 1) << 10));
        }
        let pixel = Pixel {
            channels,
            flat,
            controls: &controls,
            provoking_last: false,
        };
        let m = emit_keyed(&c, 2, &USERS, false, Some(pixel), Some(1)).unwrap();
        reader_limits(&m, 4 + 4 * inputs + clip.count_ones(), 4 * inputs);
        let stem = format!("linked_{name}");
        save(&stem, &m);
        fixture(&stem, "vert", &m.reader);
        if inputs > 1 {
            fixture(&stem, "frag", &authored_fragment(inputs, flat));
        }
    }
}
