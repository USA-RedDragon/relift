use super::*;
use relift_gpu_amdgpu::lower::fast_body::{Pixel, emit_keyed};
use relift_gpu_nv::spirv::{Module, str_words};

const READ: [u32; 4] = [0x11111111, 0x11111111, 0x11111111, 0x81111111];

fn program(count: u32) -> Vec<u32> {
    let mut words = super::program(false);
    assert_eq!(words.pop(), Some(END));
    words[10] += 2 * count;
    for n in 0..count {
        let (en, source) = match n {
            16 => (5, 0x06060b0a),
            31 => (8, 0x0c060b0a),
            _ => (15, 0x06060b0a),
        };
        words.extend([0xf8000200 | (n << 4) | en, source]);
    }
    words.push(END);
    words
}

#[test]
fn last_parameter_is_flat() {
    let words = program(32);
    let contract = Contract::check(graph(&words), output_controls(9, false, 62))
        .expect("all 32 PARAM targets");
    let mut controls: Vec<u32> = (0..32).collect();
    controls[31] |= 1024;
    let pixel = Pixel {
        channels: READ,
        flat: 1 << 31,
        controls: &controls,
        provoking_last: false,
    };
    for waves in [1, 2] {
        let module = emit_keyed(&contract, waves, &USERS, false, Some(pixel), None).unwrap();
        assert_eq!(module.reader_for_device(132, 128).unwrap(), module.reader);
        assert_eq!(
            module.reader_for_device(131, 128),
            Err("FAST maxVertexOutputComponents")
        );
        assert_eq!(
            module.reader_for_device(132, 127),
            Err("FAST maxFragmentInputComponents")
        );
        fixture(&format!("wide{waves}"), "vert", &module.reader);
        fixture(&format!("wide{waves}"), "frag", &fragment());
        Case {
            wide: true,
            ..Case::default()
        }
        .check(&format!("wide{waves}"), &module);
    }
    let mut wrong = pixel;
    wrong.channels[3] ^= 9 << 28;
    let err = emit_keyed(&contract, 1, &USERS, false, Some(wrong), None).unwrap_err();
    assert!(err.contains("PARAM31 channel proof"), "{err}");
    let err = emit(&contract, 1, &USERS, false).unwrap_err();
    assert!(err.contains("PARAM reader"), "{err}");
}

#[test]
fn ten_outputs_and_one_input() {
    let words = program(10);
    let contract = Contract::check(graph(&words), output_controls(9, false, 18)).unwrap();
    let pixel = Pixel {
        channels: [1, 0, 0, 0],
        flat: 0,
        controls: &[0],
        provoking_last: false,
    };
    let module = emit_keyed(&contract, 1, &USERS, false, Some(pixel), None).unwrap();
    assert_eq!(module.publication_words, 914 + 10 * 512);
    assert_eq!(module.scratch_words, 16 + 13 * 640);
    assert_eq!(module.link_extension, Some([0; 4]));
    assert_eq!(module.reader_for_device(8, 4).unwrap(), module.reader);
}

pub(super) fn expected(module: &Conditional<'_>, scratch: &mut [u32], output: &mut [u32]) {
    let key = [3, 0, 32, u32::MAX, u32::MAX, 32, 1 << 31, READ[0], READ[1]];
    let extra = [0xfffffff5, 0x8fffffff, READ[2], READ[3]];
    assert_eq!(module.link_key, Some(key));
    assert_eq!(module.link_extension, Some(extra));
    assert_eq!(output.len(), 914 + 32 * 512);
    output[901..910].copy_from_slice(&key);
    output[910..914].copy_from_slice(&extra);
    for n in 0..32 {
        let mask = match n {
            16 => 5,
            31 => 8,
            _ => 15,
        };
        for k in 0..4 {
            let at = 16 + (3 + n) * 640 + k * 5;
            scratch[at] = mask;
            let w = if n == 31 { 1.0 } else { 0.25 };
            for (j, value) in [X[k], Y[k], 0.25, w].into_iter().enumerate() {
                if mask & (1 << j) != 0 {
                    scratch[at + 1 + j] = value.to_bits();
                    output[914 + n * 512 + k * 4 + j] = value.to_bits();
                }
            }
        }
    }
}

pub(super) fn short_buffers(module: &Conditional<'_>, inputs: &[Vec<u32>; 4]) {
    for binding in [2, 3, 0] {
        let mut changed = inputs.clone();
        if binding == 0 {
            let stale = 16 + 34 * 640 + 127 * 5;
            changed[3][stale] = 8;
        } else {
            changed[binding].pop().unwrap();
        }
        let done = run(&module.compute, &changed, module.waves, None);
        assert_eq!(done.mem.regions[2].1, bytes(&changed[2]));
        let header = done.mem.regions[3].1.as_chunks::<4>().0;
        assert_eq!(
            u32::from_le_bytes(header[10]),
            if binding == 0 { 1 << 31 } else { 1 }
        );
        assert_eq!(u32::from_le_bytes(header[11]), 2);
        if binding == 3 {
            for word in &header[..module.waves as usize] {
                assert_eq!(u32::from_le_bytes(*word), 512);
            }
        }
    }
}

/// The only exported alpha equal to one is the high nibble of PARAM31.
fn fragment() -> Vec<u32> {
    let mut m = Module::new();
    let f = m.t_f32();
    let vec4 = m.t_vec(f, 4);
    let input = m.t_ptr(1, vec4);
    let var = m.global(input, 1);
    m.deco(var, 30, &[31]);
    m.deco(var, 14, &[]);
    let output = m.t_ptr(3, vec4);
    let color = m.global(output, 3);
    m.deco(color, 30, &[0]);
    let main = m.id();
    inst(&mut m.caps, op::CAPABILITY, &[1]);
    inst(&mut m.head, op::MEMORY_MODEL, &[0, 1]);
    let mut entry = vec![4, main];
    entry.extend(str_words("main"));
    entry.extend([var, color]);
    inst(&mut m.head, op::ENTRY_POINT, &entry);
    inst(&mut m.modes, op::EXECUTION_MODE, &[main, 7]);
    let void = m.t_void();
    let signature = m.t_fn(void);
    let label = m.id();
    let zero = m.c_f32(0);
    let one = m.c_f32(1.0_f32.to_bits());
    m.emit_void(op::FUNCTION, &[void, main, 0, signature]);
    m.emit_void(op::LABEL, &[label]);
    let value = m.emit(op::LOAD, vec4, &[var]);
    let red = m.emit(op::COMPOSITE_EXTRACT, f, &[value, 3]);
    let rgba = m.emit(op::COMPOSITE_CONSTRUCT, vec4, &[red, zero, zero, one]);
    m.emit_void(op::STORE, &[color, rgba]);
    m.emit_void(op::RETURN, &[]);
    m.emit_void(op::FUNCTION_END, &[]);
    m.finish()
}
