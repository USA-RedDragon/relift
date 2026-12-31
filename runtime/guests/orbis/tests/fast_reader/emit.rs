//! Authored one-wave linked producer, its raw-window reader and an independent VS.
use super::*;
use relift_gpu_amdgpu::Decode;
use relift_gpu_amdgpu::lower::fast_body::{Pixel, emit_keyed};
use relift_gpu_amdgpu::lower::{Lower, Options, Stage};
use relift_gpu_nv::spirv::{Module, str_words};

fn ordinary() -> Vec<u32> {
    let mut m = Module::new();
    let i = m.t_i32();
    let b = m.t_bool();
    let f = m.t_f32();
    let v = m.t_vec(f, 4);
    let input = m.t_ptr(1, i);
    let index = m.global(input, 1);
    m.deco(index, 11, &[42]);
    let output = m.t_ptr(3, v);
    let position = m.global(output, 3);
    m.deco(position, 11, &[0]);
    let param = m.global(output, 3);
    m.deco(param, 30, &[0]);
    m.deco(param, 14, &[]);
    let main = m.id();
    inst(&mut m.caps, op::CAPABILITY, &[1]);
    inst(&mut m.head, op::MEMORY_MODEL, &[0, 1]);
    let mut entry = vec![0, main];
    entry.extend(str_words("main"));
    entry.extend([index, position, param]);
    inst(&mut m.head, op::ENTRY_POINT, &entry);
    let void = m.t_void();
    let signature = m.t_fn(void);
    let label = m.id();
    m.emit_void(op::FUNCTION, &[void, main, 0, signature]);
    m.emit_void(op::LABEL, &[label]);
    let id = m.emit(op::LOAD, i, &[index]);
    let flags = [0, 1, 2].map(|n| {
        let k = m.c_i32(n);
        m.emit(op::I_EQUAL, b, &[id, k])
    });
    let [lo, zero, z, hi] = [-1.0_f32, 0.0, 0.25, 1.0].map(|x| m.c_f32(x.to_bits()));
    let x2 = m.emit(op::SELECT, f, &[flags[2], lo, zero]);
    let x = m.emit(op::SELECT, f, &[flags[0], lo, x2]);
    let y1 = m.emit(op::SELECT, f, &[flags[1], lo, hi]);
    let y = m.emit(op::SELECT, f, &[flags[0], lo, y1]);
    let xyzw = m.emit(op::COMPOSITE_CONSTRUCT, v, &[x, y, z, hi]);
    let rgba = m.emit(op::COMPOSITE_CONSTRUCT, v, &[y, zero, zero, zero]);
    m.emit_void(op::STORE, &[position, xyzw]);
    m.emit_void(op::STORE, &[param, rgba]);
    m.emit_void(op::RETURN, &[]);
    m.emit_void(op::FUNCTION_END, &[]);
    m.finish()
}

#[test]
fn linked_reader() {
    let users: Vec<u8> = (0..=11).filter(|&r| r != 3).collect();
    let mut words = program(false);
    assert_eq!(words.pop(), Some(END));
    words[10] += 2;
    words.extend([0xf8000201, 11, END]);
    words.splice(0..0, [0xbea8030a, 0xbea8030b]);
    let c = Contract::check(graph(&words), output_controls(11, false, 0)).unwrap();
    let pixel = Pixel {
        channels: [1, 0, 0, 0],
        flat: 1,
        controls: &[1024],
        provoking_last: false,
    };
    let m = emit_keyed(&c, 1, &users, false, Some(pixel), None).unwrap();
    assert_eq!(m.entry_users, users);
    assert_eq!(m.entry_layout.version, 1);
    assert_eq!(m.link_key, Some([2, 0, 1, 1, 0, 1, 1, 1, 0]));
    let mut meta = vec![
        1,
        1,
        11,
        m.rows.len() as u32,
        0,
        m.entry_layout.words,
        m.publication_words,
        m.scratch_words,
        0,
    ];
    meta.extend(m.link_key.unwrap());
    meta.extend([0; 4]);
    meta.extend(users.into_iter().map(u32::from));
    for &(reg, mask) in &m.rows {
        meta.extend([u32::from(reg), mask as u32, (mask >> 32) as u32]);
    }
    fixture("dispatch1", "meta", &meta);
    fixture("dispatch1", "spv", &m.compute);
    assert_eq!(
        m.reader_for_device(4, 4),
        Err("FAST maxVertexOutputComponents")
    );
    let mut reader = m.reader_for_device(8, 4).unwrap().to_vec();
    let mut rest = &mut reader[5..];
    let mut bindings = 0;
    while let Some(&head) = rest.first() {
        let (op, tail) = rest.split_at_mut((head >> 16) as usize);
        if head & 65535 == 71 && op[2] == 33 {
            assert_eq!(op[3], 2);
            op[3] = 1;
            bindings += 1;
        }
        rest = tail;
    }
    assert_eq!(bindings, 1);
    fixture("linked", "vert", &reader);
    fixture("direct", "vert", &ordinary());
    let code = [
        0xbefc0380, 0xc8020002, 0x7e020200, 0x7e0402f2, 0xf800180f, 0x02020100, END,
    ];
    let mut options = Options::graphics(Stage::Pixel, 1, 0);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.color_format = 9;
    options.flat_param0 = true;
    let program = Isa::Ps5.decode_all(&code).unwrap();
    let ps = Isa::Ps5.lower(&program, &options).unwrap();
    fixture("user", "frag", &ps);
}
