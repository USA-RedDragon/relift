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
            &mut |st, c| draws.push((st.cp[CP_VCD_LO as usize], c.clone())),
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
