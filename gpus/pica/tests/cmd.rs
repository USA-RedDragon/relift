//! The command processor: f24 uniform packing, the attribute loaders with
//! the permutation, strips, and the stop report for geometry shaders.

use relift_gpu_pica::cmd::{Event, Gpu, Memory, VERTEX_FLOATS, id, unpack_f24x4};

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
        Event::Flush => {}
    });
    seen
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
fn a_strip_becomes_triangles_that_keep_their_winding() {
    let seen = run(&list(4, 1));
    let v = seen[0].as_ref().expect("a draw");
    let firsts: Vec<f32> = v.chunks(VERTEX_FLOATS).map(|c| c[12]).collect();
    assert_eq!(firsts, [1.0, 4.0, 7.0, 7.0, 4.0, 10.0]);
}

#[test]
fn a_geometry_shader_draw_is_a_stop_report() {
    let mut l = list(3, 0);
    let draw = l.split_off(l.len() - 2);
    cmd(&mut l, id::GEOSTAGE_CONFIG, &[2]);
    l.extend(draw);
    let seen = run(&l);
    assert!(
        matches!(&seen[..], [Err(s)] if s.contains("geometry")),
        "{seen:?}"
    );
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
