use crate::common::*;
use cab::CompressionType;
use relift_wince_formats::cab::Archive;
use relift_wince_formats::install::{Install, Options, Target};
use relift_wince_formats::pe::Image;
use relift_wince_formats::res;
use relift_wince_formats::setup::{parse_binary, parse_xml};

fn mutate(rng: &mut Rng, base: &[u8], hot: &[(usize, usize)]) -> Vec<u8> {
    let mut f = base.to_vec();
    for _ in 0..1 + rng.below(8) {
        let (lo, hi) = hot[rng.below(hot.len())];
        let at = lo + rng.below(hi - lo);
        match rng.below(4) {
            0 => f[at] = rng.next() as u8,
            1 => f[at] ^= 1 << rng.below(8),
            2 => {
                let w = (rng.next() as u32).to_le_bytes();
                let end = (at + 4).min(f.len());
                f[at..end].copy_from_slice(&w[..end - at]);
            }
            _ => f[at] = [0, 0xFF, 0x80, 0x7F][rng.below(4)],
        }
    }
    if rng.below(16) == 0 {
        let n = rng.below(f.len());
        f.truncate(n);
    }
    f
}

#[test]
fn mutated_pe_images_never_panic() {
    let base = build_pe(&sample());
    let hot = [
        (0, 0x200),
        (0x80, 0x80 + 24 + 96 + 128),
        (0x200, base.len()),
        (0, base.len()),
    ];
    let mut rng = Rng(0x9E37_79B9_7F4A_7C15);
    let mut ok = 0;
    for _ in 0..20_000 {
        let f = mutate(&mut rng, &base, &hot);
        if let Ok(img) = Image::parse(&f) {
            ok += 1;
            let _ = img.load();
            for r in &img.resources {
                let _ = img.bytes_at(r.rva, r.size as usize);
            }
            for p in &img.pdata {
                let _ = p.end(img.cpu);
            }
        }
    }
    assert!(ok > 0);
}

#[test]
fn mutated_cabs_never_panic() {
    let base = cab_with(&[
        (
            CompressionType::None,
            vec![("a.001", vec![1; 300]), ("b.002", vec![2; 300])],
        ),
        (CompressionType::MsZip, vec![("c.003", vec![3; 5000])]),
    ]);
    let hot = [(0, 120), (0, base.len())];
    let mut rng = Rng(0xD1B5_4A32_D192_ED03);
    let mut ok = 0;
    for _ in 0..8_000 {
        let f = mutate(&mut rng, &base, &hot);
        if let Ok(mut cab) = Archive::open_with(&f, 1 << 20, 1 << 22) {
            ok += 1;
            let names: Vec<String> = cab.members().iter().map(|m| m.name.clone()).collect();
            for n in names {
                let _ = cab.extract(&n);
            }
        }
    }
    assert!(ok > 0);
}

#[test]
fn mutated_binary_setups_never_panic() {
    let base = build_setup(&bin_setup());
    let hot = [(0, 100), (100, base.len()), (0, base.len())];
    let mut rng = Rng(0x2545_F491_4F6C_DD1D);
    let mut ok = 0;
    for _ in 0..30_000 {
        let f = mutate(&mut rng, &base, &hot);
        if let Ok(s) = parse_binary(&f) {
            ok += 1;
            let names = vec!["a.001".to_string(), "b.002".to_string()];
            let _ = Install::plan(&s, &names, &Target::default(), &Options::default());
        }
    }
    assert!(ok > 0);
}

#[test]
fn mutated_setup_xml_never_panics() {
    let base = br#"<wap-provisioningdoc><characteristic type="Install"><parm name="OSVersionMin" value="5.1"/></characteristic><characteristic type="FileOperation"><characteristic type="%CE1%\A"><characteristic type="x.exe"><characteristic type="Extract"><parm name="Source" value="x.001"/></characteristic></characteristic></characteristic></characteristic><characteristic type="Registry"><characteristic type="HKLM\S"><parm name="N" value="1" datatype="integer"/></characteristic></characteristic></wap-provisioningdoc>"#.to_vec();
    let hot = [(0, base.len())];
    let mut rng = Rng(0x1234_5678_9ABC_DEF1);
    let mut ok = 0;
    for _ in 0..30_000 {
        let f = mutate(&mut rng, &base, &hot);
        if let Ok(text) = String::from_utf8(f)
            && let Ok(s) = parse_xml(&text)
        {
            ok += 1;
            let names = vec!["x.001".to_string()];
            let _ = Install::plan(&s, &names, &Target::default(), &Options::default());
        }
    }
    assert!(ok > 0);
}

#[test]
fn mutated_resources_never_panic() {
    let samples: Vec<Vec<u8>> = vec![
        res_dialog(),
        res_dialogex(),
        res_menu(),
        res_menuex(),
        res_accel(),
        res_version(),
        res_menubar(),
        res_strings(&["one", "two"]),
        dib(
            3,
            2,
            8,
            0,
            &[],
            &[[1, 2, 3]; 256],
            &[&[1, 2, 3], &[4, 5, 6]],
        ),
        dib(
            3,
            1,
            16,
            3,
            &[0xF800, 0x07E0, 0x001F],
            &[],
            &[&[0, 0xF8, 0xE0, 0x07, 0x1F, 0]],
        ),
        res_group(1, &[(16, 4, 1), (32, 8, 2)]),
        png_header(8, 8),
    ];
    let mut rng = Rng(0x0DDB_1A5E_5BAD_5EED);
    let mut ok = 0;
    for _ in 0..40_000 {
        let base = &samples[rng.below(samples.len())];
        let hot = [(0, base.len())];
        let f = mutate(&mut rng, base, &hot);
        ok += usize::from(res::dialog::parse(&f).is_ok());
        ok += usize::from(res::menu::parse(&f).is_ok());
        ok += usize::from(res::accel::parse(&f).is_ok());
        ok += usize::from(res::version::parse(&f).is_ok());
        ok += usize::from(res::menubar::parse(&f).is_ok());
        ok += usize::from(res::strings::parse_block(1, &f).is_ok());
        ok += usize::from(res::dib::parse_group(&f, res::dib::GroupKind::Icon).is_ok());
        ok += usize::from(res::dib::parse_group(&f, res::dib::GroupKind::Cursor).is_ok());
        ok += usize::from(res::dib::decode_icon(&f).is_ok());
        ok += usize::from(res::dib::decode_cursor(&f).is_ok());
        if let Ok(b) = res::dib::Bitmap::parse(&f) {
            ok += usize::from(b.to_rgba().is_ok());
        }
        if let Ok(text) = String::from_utf8(f) {
            ok += usize::from(res::lnk::parse(&text).is_ok());
        }
    }
    assert!(ok > 0);
}

#[test]
fn mutated_images_with_resources_never_panic() {
    let base = build_pe(&Spec {
        resources: vec![
            (ResKey::Typed(5, 1), res_dialog()),
            (ResKey::Typed(4, 2), res_menu()),
            (ResKey::Typed(16, 1), res_version()),
            (ResKey::Named("SHMENUBAR", 3), res_menubar()),
        ],
        ..Spec::default()
    });
    let hot = [(0x200, base.len()), (0, base.len())];
    let mut rng = Rng(0x5EED_0000_1234_ABCD);
    let mut ok = 0;
    for _ in 0..10_000 {
        let f = mutate(&mut rng, &base, &hot);
        if let Ok(img) = Image::parse(&f) {
            ok += 1;
            ok += res::decode_all(&img)
                .iter()
                .filter(|(_, d)| d.is_ok())
                .count();
            ok += usize::from(res::string_table(&img).is_ok());
        }
    }
    assert!(ok > 0);
}
