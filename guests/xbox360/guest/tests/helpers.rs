//! The save and restore helper patterns against the Sail model's decoder,
//! and their detection in a synthetic XEX.

use relift_cpu_ppc::{Encoding, Profile, decode};
use relift_xbox360::helpers::{COUNT, Family, find};
use relift_xbox360::program::{Program, lift};
use relift_xbox360_formats::synth::{self, Spec};

fn want(f: Family) -> Vec<Encoding> {
    let (step, tail) = match f {
        Family::SaveGprLr => (vec![Encoding::Std], vec![Encoding::Stw, Encoding::Bclr]),
        Family::RestGprLr => (
            vec![Encoding::Ld],
            vec![Encoding::Lwz, Encoding::Mtspr, Encoding::Bclr],
        ),
        Family::SaveFpr => (vec![Encoding::Stfd], vec![Encoding::Bclr]),
        Family::RestFpr => (vec![Encoding::Lfd], vec![Encoding::Bclr]),
        Family::SaveVmx => (vec![Encoding::Addi, Encoding::Stvx], vec![Encoding::Bclr]),
        Family::RestVmx => (vec![Encoding::Addi, Encoding::Lvx], vec![Encoding::Bclr]),
    };
    let mut v: Vec<Encoding> = (0..COUNT).flat_map(|_| step.clone()).collect();
    v.extend(tail);
    v
}

#[test]
fn every_pattern_word_is_the_instruction_the_model_decodes() {
    for f in Family::ALL {
        let got: Vec<Encoding> = f
            .words()
            .iter()
            .map(|&w| decode(w, Profile::Xenon).expect("decodes"))
            .collect();
        assert_eq!(got, want(f), "{f:?}");
    }
}

#[test]
fn the_first_and_last_steps_address_the_frame_edges() {
    assert_eq!(Family::SaveGprLr.words()[0], 0xF9C1_FF68);
    assert_eq!(Family::SaveGprLr.words()[17], 0xFBE1_FFF0);
    assert_eq!(Family::RestFpr.words()[17], 0xCBEC_FFF8);
    assert_eq!(&Family::SaveVmx.words()[..2], &[0x3960_FEE0, 0x7DCB_61CE]);
}

#[test]
fn helpers_in_a_synthetic_xex_are_found_named_and_lifted() {
    let mut code = Vec::new();
    for f in [Family::SaveFpr, Family::RestVmx] {
        code.extend(f.words());
    }
    let entry_at = code.len() as u32 * 4;
    code.extend([0x6000_0000u32, 0x4E80_0020]);
    let bytes: Vec<u8> = code.iter().flat_map(|w| w.to_be_bytes()).collect();
    let mut spec = Spec::flat(&bytes, &[]);
    let call = spec.base + synth::ALIGN + entry_at;
    let target = spec.base + synth::ALIGN + 4 * 10;
    let rel = target.wrapping_sub(call) & 0x03FF_FFFC;
    let text = &mut spec.sections[0].data;
    let at = entry_at as usize;
    text[at..at + 4].copy_from_slice(&(0x4800_0001 | rel).to_be_bytes());
    spec.entry = call;
    let xex = synth::build(&spec).expect("builds").bytes;
    let p = Program::load(&xex).expect("loads");
    let image_helpers = find(&p.image);
    assert_eq!(image_helpers.len(), 2 * COUNT);
    assert_eq!(image_helpers[0].name(), "__savefpr_14");
    assert_eq!(image_helpers[10].name(), "__savefpr_24");
    assert_eq!(image_helpers[10].addr, target);
    let l = lift(&p);
    assert_eq!(l.failed, []);
    assert!(l.functions >= 2 * COUNT);
}
