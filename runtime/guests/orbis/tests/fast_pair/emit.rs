//! Authored ordinary vertex and independent fragment fixtures for the FAST pair gate.
use relift_gpu_amdgpu::lower::{Lower, Options, Stage};
use relift_gpu_amdgpu::{Decode, Isa};
use relift_gpu_nv::spirv::{Module, inst, op, str_words};
use std::path::PathBuf;

fn save(name: &str, words: &[u32]) {
    let path = PathBuf::from(std::env::var_os("PAIR_FIXTURES").unwrap()).join(name);
    let data: Vec<_> = words.iter().flat_map(|v| v.to_le_bytes()).collect();
    relift_cache::write_if_changed(&path, &data).unwrap();
}

fn start(m: &mut Module, model: u32, vars: &[u32]) {
    let main = m.id();
    inst(&mut m.caps, op::CAPABILITY, &[1]);
    inst(&mut m.head, op::MEMORY_MODEL, &[0, 1]);
    let mut entry = vec![model, main];
    entry.extend(str_words("main"));
    entry.extend_from_slice(vars);
    inst(&mut m.head, op::ENTRY_POINT, &entry);
    if model == 4 {
        inst(&mut m.modes, op::EXECUTION_MODE, &[main, 7]);
    }
    let void = m.t_void();
    let signature = m.t_fn(void);
    let label = m.id();
    m.emit_void(op::FUNCTION, &[void, main, 0, signature]);
    m.emit_void(op::LABEL, &[label]);
}

fn finish(mut m: Module) -> Vec<u32> {
    m.emit_void(op::RETURN, &[]);
    m.emit_void(op::FUNCTION_END, &[]);
    m.finish()
}

fn locations(m: &mut Module, class: u32, count: u32, flat: u32) -> Vec<u32> {
    let f = m.t_f32();
    let vec4 = m.t_vec(f, 4);
    let ptr = m.t_ptr(class, vec4);
    (0..count)
        .map(|n: u32| {
            let v = m.global(ptr, class);
            m.deco(v, 30, &[n]);
            if flat & (1 << n) != 0 {
                m.deco(v, 14, &[]);
            }
            v
        })
        .collect()
}

fn ordinary(count: u32, flat: u32, clip: u32) -> Vec<u32> {
    let mut m = Module::new();
    let i = m.t_i32();
    let b = m.t_bool();
    let f = m.t_f32();
    let v = m.t_vec(f, 4);
    let input = m.t_ptr(1, i);
    let index = m.global(input, 1);
    m.deco(index, 11, &[42]);
    let output = m.t_ptr(3, v);
    let pos = m.global(output, 3);
    m.deco(pos, 11, &[0]);
    let mut vars = locations(&mut m, 3, count, flat);
    vars.extend([index, pos]);
    let distances = if clip != 0 {
        inst(&mut m.caps, op::CAPABILITY, &[32]);
        let ty = m.t_array(f, clip.count_ones());
        let ptr = m.t_ptr(3, ty);
        let var = m.global(ptr, 3);
        m.deco(var, 11, &[3]);
        vars.push(var);
        Some((ty, var))
    } else {
        None
    };
    start(&mut m, 0, &vars);
    let id = m.emit(op::LOAD, i, &[index]);
    let flags = [0, 1, 2].map(|k| {
        let which = m.c_i32(k);
        m.emit(op::I_EQUAL, b, &[id, which])
    });
    let [lo, hi, zero, one] = [-1.0_f32, 3.0, 0.0, 1.0].map(|x| m.c_f32(x.to_bits()));
    let x = m.emit(op::SELECT, f, &[flags[1], hi, lo]);
    let y = m.emit(op::SELECT, f, &[flags[2], hi, lo]);
    let xyzw = m.emit(op::COMPOSITE_CONSTRUCT, v, &[x, y, zero, one]);
    m.emit_void(op::STORE, &[pos, xyzw]);
    if let Some((ty, var)) = distances {
        let planes = [x, one, one, y];
        let value = m.emit(
            op::COMPOSITE_CONSTRUCT,
            ty,
            &planes[..clip.count_ones() as usize],
        );
        m.emit_void(op::STORE, &[var, value]);
    }
    for n in 0..count {
        let value = (n + 1) as f32 / 64.0;
        let first = m.c_f32(value.to_bits());
        let rest = m.c_f32((value + 0.5).to_bits());
        let red = m.emit(op::SELECT, f, &[flags[0], first, rest]);
        let rgba = m.emit(op::COMPOSITE_CONSTRUCT, v, &[red, zero, zero, one]);
        m.emit_void(op::STORE, &[vars[n as usize], rgba]);
    }
    finish(m)
}

fn native(count: u32, flat: u32) -> Vec<u32> {
    let mut m = Module::new();
    let f = m.t_f32();
    let v = m.t_vec(f, 4);
    let mut vars = locations(&mut m, 1, count, flat);
    let color = locations(&mut m, 3, 1, 0)[0];
    vars.push(color);
    start(&mut m, 4, &vars);
    let mut sum = m.c_f32(0);
    let mut values = Vec::new();
    for &var in &vars[..count as usize] {
        let vector = m.emit(op::LOAD, v, &[var]);
        let x = m.emit(op::COMPOSITE_EXTRACT, f, &[vector, 0]);
        values.push(x);
        sum = m.emit(op::F_ADD, f, &[sum, x]);
    }
    let factor = m.c_f32((1.0_f32 / 32.0).to_bits());
    let blue = m.emit(op::F_MUL, f, &[sum, factor]);
    let one = m.c_f32(1.0_f32.to_bits());
    let channels = [values[0], *values.last().unwrap(), blue, one];
    let rgba = m.emit(op::COMPOSITE_CONSTRUCT, v, &channels);
    m.emit_void(op::STORE, &[color, rgba]);
    finish(m)
}

#[test]
fn pair_modules() {
    for (name, count, flat) in [
        ("pos", 0_u32, 0_u32),
        ("flat", 1, 1),
        ("smooth", 1, 0),
        ("nine", 9, 1 << 8),
        ("ten", 10, 1 << 9),
        ("wide", 32, 1 << 31),
        ("clip", 0, 0),
        ("clipflat", 1, 1),
        ("clipfour", 1, 1),
        ("clipten", 10, 1 << 9),
    ] {
        let clip = match name {
            "clip" | "clipflat" => 1,
            "clipfour" | "clipten" => 15,
            _ => 0,
        };
        let mut key = [0; 13];
        let reader = if count == 0 && clip == 0 {
            Options::fast_commit_reader(1, false, 0).unwrap()
        } else {
            let mut exports = vec![[0xf8000941, 0], [0xf80008cf, 0x03020100]];
            let config = if count == 0 { 128 } else { 2 * (count - 1) };
            let geometry = if clip != 0 {
                exports[1][0] = 0xf80000cf;
                exports.push([0xf80008d0 | clip, 0x03020100]);
                [1, 0x44, 0x400000 | clip, config]
            } else {
                [1, 4, 0, config]
            };
            let mut channels = [0; 4];
            let mut controls = Vec::new();
            for n in 0..count {
                exports.push([0xf8000201 | (n << 4), 0]);
                channels[(n / 8) as usize] |= 1 << (4 * (n % 8));
                controls.push(n | (((flat >> n) & 1) << 10));
            }
            let links = Options::fast_links(
                if count > 9 { 3 } else { 2 },
                geometry,
                &exports,
                channels,
                flat,
                &controls,
                false,
            )
            .unwrap();
            key[..9].copy_from_slice(&links.key());
            if let Some(extra) = links.extension() {
                key[9..].copy_from_slice(&extra);
            }
            links.reader()
        };
        let fragment = if matches!(name, "pos" | "flat" | "clip" | "clipflat" | "clipfour") {
            let mut code = if name == "clip" {
                vec![0x7e0002f2; 261]
            } else if count == 0 {
                vec![0x7e0002f2]
            } else {
                vec![0xbefc0300, 0xc8020002]
            };
            code.extend([0x7e020280, 0x7e0402f2, 0xf800180f, 0x02010100, 0xbf810000]);
            save(&format!("{name}.code"), &code);
            let mut options = Options::graphics(Stage::Pixel, 0, 0);
            options.float_mode = 0xc0;
            options.ieee = false;
            options.color_format = 9;
            options.flat_param0 = count != 0;
            let program = Isa::Ps5.decode_all(&code).unwrap();
            Isa::Ps5.lower(&program, &options).unwrap()
        } else {
            native(count, flat)
        };
        save(&format!("{name}.key"), &key);
        save(&format!("{name}.vert"), &reader);
        save(&format!("{name}.ordinary"), &ordinary(count, flat, clip));
        save(&format!("{name}.frag"), &fragment);
    }
}
