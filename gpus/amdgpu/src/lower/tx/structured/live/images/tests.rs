use super::{Table, Tx, access, op, storage};
use crate::lower::{Options, Stage};
use crate::{Decode, Inst, Isa};

fn site(code: u32, dim: u32) -> Inst {
    let z = if code == 0 { 0x0002_0400 } else { 0x0082_0400 };
    Isa::Ps5
        .decode(&[0xf000_0f00 | code << 18 | dim << 3, z])
        .unwrap()
}

#[test]
fn descriptor_inputs_and_refusals() {
    let load = site(0, 1);
    let sample = site(39, 1);
    let level = site(36, 1);
    let (scalar, coords, dst) = access(&load).unwrap();
    assert_eq!(scalar, (8..16).collect::<Vec<_>>());
    assert_eq!(coords, [0, 1]);
    assert_eq!(dst, 4..8);
    assert_eq!(access(&level).unwrap().1, [0, 1, 2]);
    assert_eq!(access(&sample).unwrap().0, (8..20).collect::<Vec<_>>());
    let mut alias = sample;
    alias.raw[1] = 0x0042_0400;
    let mut short = load;
    short.raw[1] |= 0xff00;
    let mut packed = sample;
    packed.raw[1] |= 1 << 31;
    let mut beyond = sample;
    beyond.raw[1] |= 31 << 21;
    let mut resource = load;
    resource.raw[1] |= 31 << 16;
    for (i, why) in [
        (site(32, 1), "derivative"),
        (site(39, 4), "view"),
        (site(39, 6), "view"),
        (site(39, 7), "view"),
        (site(0, 3), "cube"),
        (alias, "overlap"),
        (short, "span"),
        (packed, "controls"),
        (beyond, "span"),
        (resource, "span"),
    ] {
        let error = access(&i).unwrap_err();
        assert!(format!("{error:?}").contains(why), "{error:?}");
    }
}

fn fixture(code: u32, capacity: u32, use_id: u32) -> super::Res<Vec<u32>> {
    fixture_sites([site(code, 1); 2], capacity, use_id)
}

fn fixture_sites(sites: [Inst; 2], capacity: u32, use_id: u32) -> super::Res<Vec<u32>> {
    let mut o = Options::graphics(Stage::Pixel, 32, 0);
    o.float_mode = 0xc0;
    o.ieee = false;
    o.combined_sampler = true;
    let mut t = Tx::buffers(&o, 1, true);
    t.flush = true;
    let void = t.m.t_void();
    let ty = t.m.t_fn(void);
    let main = t.m.id();
    let entry = t.m.id();
    t.m.emit_void(op::FUNCTION, &[void, main, 0, ty]);
    t.m.emit_void(op::LABEL, &[entry]);
    let splice = t.m.body.len();
    let fault = t.var(0);
    let lane = t.cu(0);
    let table = Table::init(&mut t, fault, capacity, &sites)?;
    let float = t.m.t_f32();
    let vec4 = t.m.t_vec(float, 4);
    let position = t.io_var(1, vec4, None, Some(15));
    let pos = t.m.emit(op::LOAD, vec4, &[position]);
    let x = t.m.emit(op::COMPOSITE_EXTRACT, float, &[pos, 0]);
    let x = t.un(op::CONVERT_F_TO_U, x);
    let parity = t.opk(op::BITWISE_AND, x, 1);
    let base = t.opk(op::I_MUL, parity, 12);
    for k in 0..12 {
        let index = t.opk(op::I_ADD, base, k);
        let value = t.load_at(index);
        t.set_sreg(8 + k, value);
    }
    for reg in 0..3 {
        let value = t.load_word(24 + reg);
        t.set_vreg(reg, lane, value);
    }
    let level = t.load_word(29);
    t.set_vreg(3, lane, level);
    let sentinel = t.cu(0.5f32.to_bits());
    for reg in 4..8 {
        t.set_vreg(reg, lane, sentinel);
    }
    let prior = t.load_word(27);
    let clean = t.ld(fault);
    let empty = t.testk(op::I_EQUAL, clean, 0);
    let sticky = t.sel(empty, prior, clean);
    t.st(fault, sticky);
    let mask = t.load_word(28);
    let work = t.op(op::BITWISE_AND, mask, parity);
    let issue = t.testk(op::I_EQUAL, work, 0);
    t.when(issue, |t| table.emit(t, lane, use_id))?;
    let status = storage(&mut t, 137);
    let ptr = t.m.emit(op::ACCESS_CHAIN, t.pword, &[status, lane, lane]);
    let bits = t.ld(fault);
    t.atomic(op::ATOMIC_OR, ptr, bits);
    let out = t.io_var(3, vec4, Some(0), None);
    let rgba = [4, 5, 6, 7].map(|r| {
        let value = t.vreg(r, lane);
        t.m.bitcast(float, value)
    });
    let color = t.m.emit(op::COMPOSITE_CONSTRUCT, vec4, &rgba);
    t.m.emit_void(op::STORE, &[out, color]);
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::FUNCTION_END, &[]);
    Ok(t.finish(main, splice, false))
}

#[test]
fn bounded_switch() {
    for capacity in [0, 17] {
        assert!(fixture(39, capacity, 1).is_err());
    }
    for use_id in [0, 3] {
        assert!(fixture(39, 2, use_id).is_err());
    }
    for (name, code, capacity) in [
        ("sample", 39, 2),
        ("level", 36, 2),
        ("load", 0, 2),
        ("wide", 39, 16),
    ] {
        let module = fixture(code, capacity, 1).expect("PIX1 explicit switch required");
        let mut instructions = &module[5..];
        let mut switches = 0;
        let mut operations = 0;
        while !instructions.is_empty() {
            let n = (instructions[0] >> 16) as usize;
            match instructions[0] as u16 {
                op::SWITCH => {
                    switches += 1;
                    assert_eq!(n, 3 + 2 * capacity as usize);
                }
                op::IMAGE_FETCH | op::IMAGE_SAMPLE_EXPLICIT_LOD => operations += 1,
                op::IMAGE_SAMPLE_IMPLICIT_LOD => panic!("implicit sample in switch"),
                _ => (),
            }
            assert!(n > 0);
            instructions = &instructions[n..];
        }
        assert_eq!(switches, 1);
        assert_eq!(operations, capacity);
        if let Some(dir) = std::env::var_os("PIXDESC_DIR") {
            let bytes: Vec<_> = module.into_iter().flat_map(u32::to_le_bytes).collect();
            relift_cache::write_if_changed(
                &std::path::PathBuf::from(dir).join(format!("{name}.spv")),
                &bytes,
            )
            .unwrap();
        }
    }
}
#[test]
fn typed_views() {
    let mixed = [site(39, 5), site(39, 2)];
    access(&mixed[0]).expect("PIX1 array view required");
    let error = fixture_sites(mixed, 1, 1).unwrap_err();
    assert!(format!("{error:?}").contains("PIX1 view capacity"));
    assert_eq!(super::slot_views(&mixed, 5).unwrap(), [5, 2, 5, 2, 5]);
    for (name, code, dim, count) in [
        ("array", 39, 5, 3),
        ("array_l", 36, 5, 4),
        ("array_load", 0, 5, 3),
        ("line", 39, 0, 1),
        ("line_l", 36, 0, 2),
        ("line_load", 0, 0, 1),
        ("volume", 39, 2, 3),
        ("volume_l", 36, 2, 4),
        ("volume_load", 0, 2, 3),
        ("cube", 39, 3, 3),
        ("cube_l", 36, 3, 4),
    ] {
        let i = site(code, dim);
        assert_eq!(access(&i).unwrap().1, (0..count).collect::<Vec<_>>());
        save(name, fixture_sites([i; 2], 2, 1).unwrap());
    }
    save("mixed", fixture_sites(mixed, 4, 2).unwrap());
}

fn save(name: &str, module: Vec<u32>) {
    if let Some(dir) = std::env::var_os("PIXVIEWS_DIR") {
        let bytes: Vec<_> = module.into_iter().flat_map(u32::to_le_bytes).collect();
        relift_cache::write_if_changed(
            &std::path::PathBuf::from(dir).join(format!("{name}.spv")),
            &bytes,
        )
        .unwrap();
    }
}
