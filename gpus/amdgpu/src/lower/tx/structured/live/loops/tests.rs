use super::{Graph, Isa, Tx, WaveSize, emit, op, project};
use crate::lower::tx::{
    DECO_BINDING, DECO_BLOCK, DECO_DESCRIPTOR_SET, DECO_OFFSET, STORAGE_BUFFER, STORAGE_INPUT,
    STORAGE_OUTPUT,
};
use crate::lower::{Options, Stage, lower_pixel_loop};

fn dump(name: &str, words: &[u32]) {
    if let Some(dir) = std::env::var_os("PIXLOOPS_DRAW_DIR") {
        let path = std::path::PathBuf::from(dir).join(format!("{name}.spv"));
        let bytes: Vec<_> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
        relift_cache::write_if_changed(&path, &bytes).unwrap();
    }
}

#[test]
fn saved_vcc_is_the_selected_partition() {
    let code = [
        0xbe8e_047e,
        0x7e14_0502,
        0x7d84_040a,
        0xbe8c_246a,
        0x0608_060a,
        0x8afe_6a0c,
        0xbf89_fffa,
        0xbefe_040e,
        0xf800_180f,
        0x0404_0404,
        0xbf81_0000,
    ];
    let run = |words: &[u32]| {
        let graph = Graph::decode(Isa::Ps5, words).unwrap();
        project(&graph, words, WaveSize::Wave64)
    };
    let projected = run(&code)
        .expect("PIX1 saved VCC partition must project")
        .unwrap();
    let words: Vec<_> = projected
        .nodes
        .iter()
        .flat_map(|n| n.inst.raw[..n.inst.words()].iter().copied())
        .collect();
    assert!(run(&words).unwrap().is_none());
    let mut options = Options::graphics(Stage::Pixel, 0, 0x302);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.color_format = 9;
    options.wave64 = true;
    let mut wide = vec![
        0xbe86_0385,
        0x0604_04f2,
        0x8086_8106,
        0xbf07_8206,
        0xbf85_fffc,
    ];
    wide.extend(words);
    dump("key", &lower_pixel_loop(&wide, &options).unwrap());
    let mut narrow = code;
    narrow[0] = 0xbe8e_037e;
    narrow[3] = 0xbe8c_3c6a;
    narrow[5] = 0x8a7e_6a0c;
    narrow[7] = 0xbefe_030e;
    let graph = Graph::decode(Isa::Ps5, &narrow).unwrap();
    assert!(
        project(&graph, &narrow, WaveSize::Wave32)
            .unwrap()
            .is_some()
    );
    assert!(project(&graph, &narrow, WaveSize::Wave64).is_err());
    assert!(project(&graph, &code, WaveSize::Wave32).is_err());
    for (at, replacement) in [
        (2, 0x7d84_060a),
        (3, 0xbe8c_2408),
        (4, 0x0604_060a),
        (4, 0x7d84_040a),
        (5, 0x8afe_680c),
        (7, 0xbefe_040c),
    ] {
        let mut bad = code;
        bad[at] = replacement;
        assert!(run(&bad).is_err(), "unsafe partition at {at}");
    }
    for escaped in [0xbe93_030a, 0xbe93_036a, 0xbe93_03fd, 0xbe93_030c] {
        let mut bad = code.to_vec();
        bad.insert(8, escaped);
        assert!(run(&bad).is_err());
    }
}

fn sink(t: &mut Tx) -> u32 {
    let st = t.m.t_struct_unique(&[t.u32t]);
    t.m.deco(st, DECO_BLOCK, &[]);
    t.m.member_deco(st, 0, DECO_OFFSET, &[0]);
    let pt = t.m.t_ptr(STORAGE_BUFFER, st);
    let buf = t.m.global(pt, STORAGE_BUFFER);
    t.m.deco(buf, DECO_DESCRIPTOR_SET, &[1]);
    t.m.deco(buf, DECO_BINDING, &[137]);
    t.interface.push(buf);
    let word = t.m.t_ptr(STORAGE_BUFFER, t.u32t);
    let zero = t.cu(0);
    t.m.emit(op::ACCESS_CHAIN, word, &[buf, zero])
}

fn count(t: &mut Tx, index: u32, again: u32, done: u32) {
    let old = t.ld(index);
    let next = t.opk(op::I_ADD, old, 1);
    t.st(index, next);
    let more = t.testk(op::U_LESS_THAN, next, 2);
    t.m.emit_void(op::BRANCH_CONDITIONAL, &[more, again, done]);
}

#[test]
fn shared_budget_and_first_fault() {
    for (name, budget, prior) in [("exact", 6, 0), ("short", 5, 0), ("prior", 0, 1 << 19)] {
        let options = Options::graphics(Stage::Pixel, 0, 0);
        let mut t = Tx::new(&options);
        t.flush = true;
        let void = t.m.t_void();
        let ty = t.m.t_fn(void);
        let main = t.m.id();
        let entry = t.m.id();
        t.m.emit_void(op::FUNCTION, &[void, main, 0, ty]);
        t.m.emit_void(op::LABEL, &[entry]);
        let splice = t.m.body.len();
        let ptr = sink(&mut t);
        let reporter = |t: &mut Tx, fault| {
            let bits = t.ld(fault);
            t.atomic(op::ATOMIC_OR, ptr, bits);
        };
        let fuel = t.var(budget);
        let fault = t.var(prior);
        let outer = t.var(0);
        let inner = t.var(0);
        let total = t.var(0);
        let float = t.m.t_f32();
        let rgba = t.m.t_vec(float, 4);
        let coords = t.io_var(STORAGE_INPUT, rgba, None, Some(15));
        let dx = t.var(0);
        emit(&mut t, fuel, fault, reporter, |t, again, done| {
            let zero = t.cu(0);
            t.st(inner, zero);
            emit(t, fuel, fault, reporter, |t, again, done| {
                if name == "exact" {
                    const DP_DX: u16 = 207;
                    let coord = t.m.emit(op::LOAD, rgba, &[coords]);
                    let x = t.m.emit(op::COMPOSITE_EXTRACT, float, &[coord, 0]);
                    let slope = t.m.emit(DP_DX, float, &[x]);
                    let bits = t.m.emit(op::BITCAST, t.u32t, &[slope]);
                    t.st(dx, bits);
                }
                let old = t.ld(total);
                let next = t.opk(op::I_ADD, old, 1);
                t.st(total, next);
                count(t, inner, again, done);
                Ok(())
            })?;
            count(t, outer, again, done);
            Ok(())
        })
        .unwrap();
        let output = t.io_var(STORAGE_OUTPUT, rgba, Some(0), None);
        let mut values = [outer, inner, total, fuel].map(|var| {
            let value = t.ld(var);
            t.m.emit(op::CONVERT_U_TO_F, float, &[value])
        });
        let slope = t.ld(dx);
        values[3] = t.f(slope);
        let pixel = t.m.emit(op::COMPOSITE_CONSTRUCT, rgba, &values);
        t.st(output, pixel);
        t.m.emit_void(op::RETURN, &[]);
        t.m.emit_void(op::FUNCTION_END, &[]);
        let words = t.finish(main, splice, false);
        let mut ops = Vec::new();
        let mut stream = &words[5..];
        while let Some(&header) = stream.first() {
            ops.push(header as u16);
            stream = &stream[(header >> 16) as usize..];
        }
        for opcode in [op::LOOP_MERGE, op::ATOMIC_OR] {
            assert_eq!(ops.iter().filter(|&&o| o == opcode).count(), 2);
        }
        assert!(!ops.contains(&op::SWITCH));
        dump(name, &words);
    }
}
