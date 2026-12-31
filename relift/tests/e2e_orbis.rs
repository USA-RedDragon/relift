#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[path = "tiny/orbis_profile.rs"]
mod orbis_profile;
mod tiny;

#[derive(Clone, Copy, PartialEq, Eq)]
enum ComputeLayout {
    Packed,
    Split,
}

impl ComputeLayout {
    fn offset(self) -> u32 {
        match self {
            Self::Packed => 0,
            Self::Split => 0x4000,
        }
    }

    fn base(self) -> u32 {
        (synth::BASE * 2) as u32 + self.offset()
    }

    fn build(self, mut spec: Spec, code_len: usize, pointers: &[(u64, u64)]) -> Vec<u8> {
        if self == Self::Packed {
            return synth::build_with_pointers(&spec, pointers);
        }
        assert!((1..=self.offset() as usize).contains(&code_len));
        let mut data = vec![0; code_len];
        data.extend_from_slice(&spec.code[code_len..]);
        spec.code.truncate(code_len);
        let offset = u64::from(self.offset());
        let pointers: Vec<_> = pointers
            .iter()
            .map(|&(slot, target)| (slot + offset, target + offset))
            .collect();
        synth::build_split_with_pointers(&spec, &data, &pointers)
    }
}

fn compute_image(first: u32, change: bool, name: &str, layout: ComputeLayout) -> Vec<u8> {
    let base = layout.base();
    let buffer = name.starts_with("buffer");
    let mixed = name == "mixed";
    let companion = name == "companion";
    let paired = name.starts_with("paired") || companion;
    let shader_base = if companion {
        base + 0x4000 + layout.offset() + synth::BASE as u32
    } else {
        base
    };
    let mut code = Vec::new();
    if paired {
        for (offset, value) in [
            (0x80, base + 0x100),
            (0x128, (shader_base + 0x200) >> 8),
            (0x154, 0xc0031502),
        ] {
            code.extend([0xc7, 0x04, 0x25]);
            code.extend((base + offset).to_le_bytes());
            code.extend(value.to_le_bytes());
        }
    }
    if change {
        code.extend([0xc6, 0x04, 0x25]);
        code.extend((base + 0x200).to_le_bytes());
        code.push(3);
    }
    code.push(0xbf);
    code.extend((base + 0x80).to_le_bytes());
    code.extend([0xff, 0x15]);
    code.extend((layout.offset() + 0x600 - code.len() as u32 - 4).to_le_bytes());
    code.extend([0xbf, 1, 0, 0, 0]);
    for (addr, value) in [(0x240, 0x76543210_u32), (0x244, 0x12345678)] {
        code.extend([0x81, 0x3c, 0x25]);
        code.extend((base + addr).to_le_bytes());
        code.extend(value.to_le_bytes());
        code.extend([0x74, 6, 0xff, 0x15]);
        code.extend((layout.offset() + 0x608 - code.len() as u32 - 4).to_le_bytes());
    }
    code.extend([0xbf, 33, 0, 0, 0, 0xff, 0x15]);
    code.extend((layout.offset() + 0x608 - code.len() as u32 - 4).to_le_bytes());
    code.push(0xc3);
    let mut words = vec![
        0xc0067602,
        0x204,
        0,
        0,
        0,
        1,
        1,
        1,
        0xc0027602,
        0x20c,
        if paired { 0 } else { (base + 0x200) >> 8 },
        0,
        0xc0027602,
        0x212,
        if paired && name != "paired_wrong_mode" {
            0xc0000
        } else {
            0x8f0000
        },
        6,
        0xc0037602,
        0x240,
        base + 0x240,
        0,
        0x76543210,
        if paired { 0 } else { 0xc0031502 },
        1,
        1,
        1,
        0x8001,
        0xc0064900,
        0x514,
        1 << 29,
        base + 0x244,
        0,
        0x12345678,
        0,
        0,
    ];
    if buffer {
        let mut descriptor = [base + 0x23c, 0, 8, 0x31014fac];
        match name {
            "buffer_base" => descriptor[0] += 1,
            "buffer_stride" => descriptor[1] |= 4 << 16,
            "buffer_count" => descriptor[2] = 7,
            "buffer_format" => descriptor[3] ^= 1 << 12,
            "buffer_swizzle" => descriptor[1] |= 1 << 31,
            "buffer_oob" => descriptor[3] ^= 1 << 28,
            "buffer_tid" => descriptor[3] |= 1 << 23,
            "buffer_dst" => descriptor[3] ^= 1,
            "buffer" => (),
            _ => unreachable!(),
        }
        words[15] = 8;
        words[16] = 0xc0047602;
        words.splice(18..21, descriptor);
    }
    let code_len = code.len();
    assert!(code_len <= 0x80);
    code.resize(0x80, 0);
    code.extend(
        if paired {
            0u64
        } else {
            u64::from(base + 0x100)
        }
        .to_le_bytes(),
    );
    code.extend((words.len() as u32).to_le_bytes());
    if mixed {
        code.resize(0x90, 0);
        code.extend(u64::from(base + 0x280).to_le_bytes());
        code.extend((words.len() as u32).to_le_bytes());
    }
    code.resize(0x100, 0);
    code.extend(words.iter().copied().flat_map(u32::to_le_bytes));
    code.resize(0x200, 0);
    if buffer {
        code.extend(
            [
                0xe0300000u32,
                0x80000400,
                0xbf8c0000,
                0xe0700004,
                0x80000400,
                0xbf810000,
            ]
            .into_iter()
            .flat_map(u32::to_le_bytes),
        );
        code.resize(0x23c, 0);
        code.extend(0x76543210u32.to_le_bytes());
    } else {
        code.extend(
            [0xbf890001, 0xbf810000, first, 0xdc708000, 0x400, 0xbf810000]
                .into_iter()
                .flat_map(u32::to_le_bytes),
        );
    }
    if mixed {
        let mut unused = words;
        unused[10] = (base + 0x500) >> 8;
        code.resize(0x280, 0);
        code.extend(unused.into_iter().flat_map(u32::to_le_bytes));
        code.resize(0x500, 0);
        code.extend(0xbf921234_u32.to_le_bytes());
        code.extend(0xbf810000_u32.to_le_bytes());
    }
    if companion {
        code.truncate(0x200);
    }
    if paired && !companion {
        code.resize(0x340, 0);
        code.extend(*b"1234\x18\0\0\0");
        code.resize(0x360, 0);
        code.extend(64u64.to_le_bytes());
        code.resize(0x384, 0);
        code.extend(if name == "paired_short" { 20u32 } else { 24 }.to_le_bytes());
        code.resize(0x39a, 0);
        code.push(u8::from(name == "paired_graphics"));
        code.resize(0x39c, 0);
        code.extend(10u32.to_le_bytes());
        for (r, v) in [
            (0x207u32, 1u32),
            (0x208, 1),
            (0x209, 1),
            (0x20c, 0),
            (0x20d, 0),
            (0x212, 0xc0000),
            (0x213, 6),
            (0x228, 0),
            (0x22a, 1),
            (0x22a, 2),
        ] {
            code.extend(r.to_le_bytes());
            code.extend(v.to_le_bytes());
        }
    }
    code.resize(0x600, 0);
    layout.build(
        Spec {
            code,
            imports: [
                (1, "libSceAgcDriver", "sceAgcDriverSubmitDcb"),
                (2, "libkernel", "_exit"),
            ]
            .into_iter()
            .map(|(id, lib, func)| ImportSpec {
                library: lib.into(),
                library_id: id,
                module: lib.into(),
                module_id: id,
                funcs: vec![func.into()],
            })
            .collect(),
            ps5_tags: true,
            ..Spec::default()
        },
        code_len,
        if name == "paired_unlinked" {
            &[(0x300, 0x340)]
        } else if paired && !companion {
            &[(0x300, 0x340), (0x308, 0x200)]
        } else {
            &[]
        },
    )
}

#[derive(Clone, Copy)]
enum NativeComputeLayout {
    Packed,
    PackedRecipe,
    Split,
    SplitRecipe,
}

impl NativeComputeLayout {
    fn placement(self) -> ComputeLayout {
        match self {
            Self::Packed | Self::PackedRecipe => ComputeLayout::Packed,
            Self::Split | Self::SplitRecipe => ComputeLayout::Split,
        }
    }

    fn recipe(self) -> bool {
        matches!(self, Self::PackedRecipe | Self::SplitRecipe)
    }
}

fn native_compute_image(
    indirect: bool,
    raw: bool,
    lanes: u32,
    short: bool,
    wave64: bool,
    groups: u32,
    fixture: NativeComputeLayout,
) -> Vec<u8> {
    let layout = fixture.placement();
    let recipe = fixture.recipe();
    let multi_lane = lanes > 1;
    let grid = multi_lane && groups > 1;
    let wave_words = 66 + lanes + (groups - 1) * 128;
    let mut wave_input = vec![0xa5a5a5a5u32; wave_words as usize];
    for group in 0..groups {
        for lane in 0..lanes {
            wave_input[(128 * group + lane + 1) as usize] = 0x76543210 + 256 * group + lane;
        }
    }
    let mut wave_expected = wave_input.clone();
    for group in 0..groups {
        for lane in 0..lanes {
            wave_expected[(128 * group + 65 + lane) as usize] =
                wave_input[(128 * group + 1 + lane) as usize];
        }
    }
    let rsrc2: u32 = if raw { 0x88 } else { 0x84 };
    let base = layout.base();
    let slots = if multi_lane { 0x2800 } else { 0x600 };
    let mut code = Vec::new();
    let call = |out: &mut Vec<u8>, offset: u32| {
        out.extend([0xff, 0x15]);
        out.extend((layout.offset() + slots + offset - out.len() as u32 - 4).to_le_bytes());
    };
    code.push(0xbf);
    code.extend((base + 0x140).to_le_bytes());
    code.push(0xbe);
    code.extend((if indirect { 0 } else { groups }).to_le_bytes());
    code.extend([0xba, 1, 0, 0, 0, 0xb9, 1, 0, 0, 0]);
    call(&mut code, 0);
    let initiator_fixups = if multi_lane {
        code.extend([0xbf, 1, 0, 0, 0, 0x81, 0x3c, 0x25]);
        let first = code.len();
        code.extend([0, 0, 0, 0, 0x41, 0, 0, 0, 0x74, 6]);
        call(&mut code, 16);
        let mut fixups = vec![first];
        if !wave64 {
            code.extend([0xc7, 0x04, 0x25]);
            fixups.push(code.len());
            code.extend([0, 0, 0, 0, 0x41, 0x80, 0, 0]);
        }
        fixups
    } else {
        Vec::new()
    };
    code.push(0xbf);
    code.extend((base + 0x100).to_le_bytes());
    call(&mut code, 8);
    code.extend([0xbf, 1, 0, 0, 0]);
    if multi_lane {
        code.push(0xb9);
        code.extend(wave_words.to_le_bytes());
        code.push(0xbe);
        code.extend((base + 0xffc).to_le_bytes());
        code.push(0xba);
        code.extend((base + 0x2000).to_le_bytes());
        let start = code.len();
        code.extend([0x8b, 0x02, 0x39, 0x06, 0x74, 6]);
        call(&mut code, 16);
        code.extend([0x83, 0xc6, 4, 0x83, 0xc2, 4, 0xff, 0xc9, 0x75, 0]);
        let end = code.len();
        code[end - 1] = i8::try_from(start as isize - end as isize).unwrap() as u8;
    }
    for (offset, expected) in [
        (0x340, 0xa5a5a5a5u32),
        (0x344, if raw { 0x76543210 } else { 0 }),
        (0x348, if raw { 0x76543210 } else { 1 }),
        (0x34c, if raw { 0xa5a5a5a5 } else { 2 }),
        (0x350, 0xa5a5a5a5),
    ] {
        if multi_lane {
            break;
        }
        code.extend([0x81, 0x3c, 0x25]);
        code.extend((base + offset).to_le_bytes());
        code.extend(expected.to_le_bytes());
        code.extend([0x74, 6]);
        call(&mut code, 16);
    }
    code.extend([0xbf, 33, 0, 0, 0]);
    call(&mut code, 16);
    code.push(0xc3);
    let mut pm4 = vec![
        0xc0067602,
        0x204,
        0,
        0,
        0,
        lanes,
        1,
        1,
        0xc0027602,
        0x20c,
        (base + 0x300) >> 8,
        0,
        0xc0027602,
        0x212,
        0xc0000,
        rsrc2,
    ];
    if raw {
        let (addr, count) = if multi_lane {
            let exact = 256 + 4 * lanes + (groups - 1) * 512;
            let count = if short {
                exact - 1
            } else if indirect {
                exact + 4
            } else {
                exact
            };
            (base + 0x1000, count)
        } else {
            (base + 0x344, if short { 7 } else { 8 })
        };
        pm4.extend([
            0xc0047602,
            0x240,
            addr,
            0,
            count,
            if recipe { 0x30014fac } else { 0x31014fac },
        ]);
    } else {
        pm4.extend([0xc0027602, 0x240, base + 0x344, 0]);
    }
    if indirect {
        pm4.extend([0xc0021100, 1, base + 0x160, 0]);
    }
    let cursor = base + 0x180 + 4 * pm4.len() as u32;
    let tail = if indirect { 3 } else { 5 };
    let end = cursor + 4 * tail;
    for at in initiator_fixups {
        code[at..at + 4].copy_from_slice(&(end - 4).to_le_bytes());
    }
    let code_len = code.len();
    assert!(code_len <= 0x100);
    code.resize(0x100, 0);
    code.extend(u64::from(base + 0x180).to_le_bytes());
    code.extend((pm4.len() as u32 + tail).to_le_bytes());
    code.resize(0x140, 0);
    for word in [base + 0x180, end, cursor, end] {
        code.extend(u64::from(word).to_le_bytes());
    }
    code.extend([groups, 1, 1].into_iter().flat_map(u32::to_le_bytes));
    code.resize(0x180, 0);
    code.extend(pm4.into_iter().flat_map(u32::to_le_bytes));
    code.resize(0x300, 0);
    let shader: &[u32] = if grid {
        &[
            0x34020082, 0x7e040204, 0x34040489, 0x4a020302, 0xe0301000, 0x80000401, 0xbf8c0000,
            0xe0701100, 0x80000401, 0xbf810000,
        ]
    } else if multi_lane {
        &[
            0x34020082, 0xe0301000, 0x80000401, 0xbf8c0000, 0xe0701100, 0x80000401, 0xbf810000,
        ]
    } else if recipe {
        &[
            0xbe900300, 0xbe910301, 0xbe920302, 0xbe930303, 0xbe931d98, 0xe0300000, 0x80040000,
            0xbf8c0000, 0xe0700004, 0x80040000, 0xbf810000,
        ]
    } else if raw {
        &[
            0xe0300000u32,
            0x80000400,
            0xbf8c0000,
            0xe0700004,
            0x80000400,
            0xbf810000,
        ]
    } else {
        &[
            0x7e000202u32,
            0x34000082,
            0x7e020202,
            0xdc708000,
            0x100,
            0xbf810000,
        ]
    };
    code.extend(shader.iter().copied().flat_map(u32::to_le_bytes));
    code.resize(0x340, 0);
    let mut output = [0xa5a5a5a5u32; 5];
    if raw {
        output[1] = 0x76543210;
    }
    code.extend(output.into_iter().flat_map(u32::to_le_bytes));
    code.resize(0x400, 0);
    code.extend(*b"1234\x18\0\0\0");
    code.resize(0x420, 0);
    code.extend(64u64.to_le_bytes());
    code.resize(0x444, 0);
    code.extend((shader.len() as u32 * 4).to_le_bytes());
    code.resize(0x45c, 0);
    code.extend(8u32.to_le_bytes());
    for (reg, value) in [
        (0x207u32, lanes),
        (0x208, 1),
        (0x209, 1),
        (0x20c, 0),
        (0x20d, 0),
        (0x212, 0xc0000),
        (0x213, rsrc2),
        (0x228, 0),
    ] {
        code.extend(reg.to_le_bytes());
        code.extend(value.to_le_bytes());
    }
    if recipe {
        code[0x428..0x430].copy_from_slice(&0x98u64.to_le_bytes());
        code[0x440..0x444].copy_from_slice(&0xd4u32.to_le_bytes());
        code[0x458..0x45a].copy_from_slice(&20u16.to_le_bytes());
        code.resize(0x4d4, 0);
        code[0x4d0..0x4d4].copy_from_slice(&0x41u32.to_le_bytes());
    }
    if multi_lane {
        code.resize(0xffc, 0);
        code.extend(wave_input.into_iter().flat_map(u32::to_le_bytes));
        code.resize(0x2000, 0);
        code.extend(wave_expected.into_iter().flat_map(u32::to_le_bytes));
    }
    assert!(code.len() <= slots as usize);
    code.resize(slots as usize, 0);
    let builder = if indirect {
        "sceAgcDcbDispatchIndirect"
    } else {
        "sceAgcCbDispatch"
    };
    layout.build(
        Spec {
            code,
            imports: [
                (1, "libSceAgc", builder),
                (2, "libSceAgcDriver", "sceAgcDriverSubmitDcb"),
                (3, "libkernel", "_exit"),
            ]
            .into_iter()
            .map(|(id, lib, func)| ImportSpec {
                library: lib.into(),
                library_id: id,
                module: lib.into(),
                module_id: id,
                funcs: vec![func.into()],
            })
            .collect(),
            ps5_tags: true,
            ..Spec::default()
        },
        code_len,
        &[(0x380, 0x400), (0x388, 0x300)],
    )
}

#[test]
fn gfx10_native_agc_dispatch_writes_each_group_result() {
    check_native_compute(false);
}

#[test]
fn gfx10_native_agc_copies_a_raw_buffer_dword() {
    check_native_compute(true);
}

#[test]
fn gfx10_native_agc_copies_wave32_raw_lanes() {
    check_native_cases(
        "orbis-native-wave32",
        true,
        false,
        1,
        NativeComputeLayout::Packed,
        &[
            ("direct", false, 2, false),
            ("indirect", true, 33, false),
            ("short", false, 33, true),
        ],
    );
}

#[test]
fn gfx10_native_agc_copies_wave64_raw_lanes() {
    check_native_cases(
        "orbis-native-wave64",
        true,
        true,
        1,
        NativeComputeLayout::Packed,
        &[
            ("direct", false, 3, false),
            ("indirect", true, 32, false),
            ("short", false, 32, true),
        ],
    );
}

#[test]
fn gfx10_native_agc_copies_raw_x_workgroups() {
    check_native_cases(
        "orbis-native-x64",
        true,
        true,
        3,
        NativeComputeLayout::Packed,
        &[("direct", false, 3, false), ("short", false, 3, true)],
    );
    check_native_cases(
        "orbis-native-x32",
        true,
        false,
        3,
        NativeComputeLayout::Packed,
        &[("indirect", true, 33, false)],
    );
}

#[test]
fn gfx10_native_agc_assembles_raw_descriptor_before_dispatch() {
    check_native_cases(
        "orbis-native-recipe",
        true,
        true,
        1,
        NativeComputeLayout::PackedRecipe,
        &[("direct", false, 1, false), ("short", false, 1, true)],
    );
}

#[derive(Clone, Copy)]
enum LiveViewCase {
    Ordered,
    Missing,
    Wrap,
}

fn native_view_image(case: LiveViewCase, layout: ComputeLayout) -> Vec<u8> {
    let base = layout.base();
    let slots = 0x600;
    let root = base + 0x500;
    let decoy = base + 0x520;
    let live = base + 0x540;
    let link = match case {
        LiveViewCase::Ordered => u64::from(live),
        LiveViewCase::Missing => 0x1_2345_6000,
        LiveViewCase::Wrap => u64::MAX - 7,
    };
    let sentinel = 0xa5a5a5a5u32;
    let decoy_value = 0x11223344u32;
    let live_value = 0x76543210u32;
    let rsrc2 = 0x84u32;
    let mut code = vec![0xbf];
    code.extend((base + 0x100).to_le_bytes());
    let call = |out: &mut Vec<u8>, offset: u32| {
        out.extend([0xff, 0x15]);
        out.extend((layout.offset() + slots + offset - out.len() as u32 - 4).to_le_bytes());
    };
    call(&mut code, 0);
    code.extend([0xbf, 1, 0, 0, 0]);
    for (offset, expected) in [
        (0x340, sentinel),
        (0x344, decoy_value),
        (0x348, sentinel),
        (0x34c, sentinel),
        (0x350, live_value),
        (0x354, live_value),
        (0x358, live_value),
        (0x35c, sentinel),
        (0x508, link as u32),
        (0x50c, (link >> 32) as u32),
    ] {
        code.extend([0x81, 0x3c, 0x25]);
        code.extend((base + offset).to_le_bytes());
        code.extend(expected.to_le_bytes());
        code.extend([0x74, 6]);
        call(&mut code, 8);
    }
    code.extend([0xbf, 33, 0, 0, 0]);
    call(&mut code, 8);
    code.push(0xc3);
    let code_len = code.len();
    assert!(code_len <= 0x100);
    let pm4 = [
        0xc0043700,
        0x00100500,
        root + 8,
        0,
        link as u32,
        (link >> 32) as u32,
        0xc0067602,
        0x204,
        0,
        0,
        0,
        1,
        1,
        1,
        0xc0027602,
        0x20c,
        (base + 0x300) >> 8,
        0,
        0xc0027602,
        0x212,
        0xc0000,
        rsrc2,
        0xc0027602,
        0x240,
        root,
        0,
        0xc0031500,
        1,
        1,
        1,
        0x41,
        0xc0033700,
        0x00100500,
        live + 16,
        0,
        base + 0x354,
        0xc0031500,
        1,
        1,
        1,
        0x41,
        0xc0043700,
        0x00100500,
        live + 16,
        0,
        base + 0x358,
        0,
        0xc0033700,
        0x00100500,
        live + 24,
        0,
        4,
        0xc0031500,
        1,
        1,
        1,
        0x41,
    ];
    code.resize(0x100, 0);
    code.extend(u64::from(base + 0x180).to_le_bytes());
    code.extend((pm4.len() as u32).to_le_bytes());
    code.resize(0x180, 0);
    code.extend(pm4.into_iter().flat_map(u32::to_le_bytes));
    code.resize(0x300, 0);
    let shader = [
        0xf4040100u32,
        0xfa000008,
        0xbf8cc07f,
        0xf4080402,
        0xfa000010,
        0xbf8cc07f,
        0xe0300000,
        0x80040000,
        0xbf8c0000,
        0xe0700004,
        0x80040000,
        0xbf810000,
    ];
    code.extend(shader.into_iter().flat_map(u32::to_le_bytes));
    code.resize(0x340, 0);
    code.extend(
        [
            sentinel,
            decoy_value,
            sentinel,
            sentinel,
            live_value,
            sentinel,
            sentinel,
            sentinel,
        ]
        .into_iter()
        .flat_map(u32::to_le_bytes),
    );
    code.resize(0x400, 0);
    code.extend(*b"1234\x18\0\0\0");
    code.resize(0x420, 0);
    code.extend(64u64.to_le_bytes());
    code.extend(0x98u64.to_le_bytes());
    code.resize(0x440, 0);
    code.extend(0xd4u32.to_le_bytes());
    code.extend((shader.len() as u32 * 4).to_le_bytes());
    code.resize(0x458, 0);
    code.extend(20u16.to_le_bytes());
    code.resize(0x45c, 0);
    code.extend(8u32.to_le_bytes());
    for (reg, value) in [
        (0x207u32, 1),
        (0x208, 1),
        (0x209, 1),
        (0x20c, 0),
        (0x20d, 0),
        (0x212, 0xc0000),
        (0x213, rsrc2),
        (0x228, 0),
    ] {
        code.extend(reg.to_le_bytes());
        code.extend(value.to_le_bytes());
    }
    code.resize(0x4d0, 0);
    code.extend(0x41u32.to_le_bytes());
    code.resize(0x508, 0);
    code.extend(u64::from(decoy).to_le_bytes());
    for (descriptor, data) in [(0x530, base + 0x344), (0x550, base + 0x350)] {
        code.resize(descriptor, 0);
        code.extend(
            [data, 0, 8, 0x31014fac]
                .into_iter()
                .flat_map(u32::to_le_bytes),
        );
    }
    code.resize(slots as usize, 0);
    layout.build(
        Spec {
            code,
            imports: [
                (1, "libSceAgcDriver", "sceAgcDriverSubmitDcb"),
                (2, "libkernel", "_exit"),
            ]
            .into_iter()
            .map(|(id, lib, func)| ImportSpec {
                library: lib.into(),
                library_id: id,
                module: lib.into(),
                module_id: id,
                funcs: vec![func.into()],
            })
            .collect(),
            ps5_tags: true,
            ..Spec::default()
        },
        code_len,
        &[(0x380, 0x400), (0x388, 0x300)],
    )
}

fn run_native_view(case: LiveViewCase, layout: ComputeLayout) -> (Option<i32>, String) {
    let label = match case {
        LiveViewCase::Ordered => "ordered",
        LiveViewCase::Missing => "missing",
        LiveViewCase::Wrap => "wrap",
    };
    let prefix = match layout {
        ComputeLayout::Packed => "orbis-live-view",
        ComputeLayout::Split => "orbis-split-live-view",
    };
    let root = tiny::scratch(&format!("{prefix}-{label}"));
    let cache = root.join("cache");
    let input = root.join("fixture.elf");
    relift_cache::write_if_changed(&input, &native_view_image(case, layout)).unwrap();
    let run = |args: &[&str]| {
        let mut cmd = vec!["--cache-dir", cache.to_str().unwrap(), "-j", "4"];
        cmd.extend_from_slice(args);
        let out = tiny::relift_env(&root, &cmd, &[("RELIFT_TEST_SEED", "off")]);
        let text = format!(
            "{}{}",
            String::from_utf8_lossy(&out.stdout),
            String::from_utf8_lossy(&out.stderr)
        );
        (out.status.code(), text)
    };
    for args in [&["import", input.to_str().unwrap()][..], &["build"]] {
        let (status, text) = run(args);
        assert_eq!(status, Some(0), "{args:?}: {text}");
    }
    let result = run(&["run"]);
    std::fs::remove_dir_all(root).unwrap();
    result
}

#[test]
fn gfx10_native_agc_view_uses_same_submit_write_data() {
    let (status, text) = run_native_view(LiveViewCase::Ordered, ComputeLayout::Packed);
    assert_eq!(status, Some(33), "ordered dispatches and V# OOB: {text}");
}

#[test]
fn gfx10_native_agc_view_reports_a_missing_scalar_range() {
    let (status, text) = run_native_view(LiveViewCase::Missing, ComputeLayout::Packed);
    assert_eq!(status, Some(70), "{text}");
    assert!(
        text.contains("compute live view miss (4 bytes") && !text.contains("0x123456010"),
        "{text}"
    );
}

#[test]
fn gfx10_native_agc_view_rejects_wrapping_scalar_address() {
    let (status, text) = run_native_view(LiveViewCase::Wrap, ComputeLayout::Packed);
    assert_eq!(status, Some(70), "{text}");
    assert!(
        text.contains("compute live view guest address wraps"),
        "{text}"
    );
}

#[test]
fn gfx10_native_agc_unwatched_rwx_compute_buffer() {
    check_native_cases(
        "orbis-native-unwatched-rwx",
        true,
        true,
        3,
        NativeComputeLayout::Packed,
        &[("unwatched-rwx", false, 3, false)],
    );
}

#[test]
fn gfx10_native_agc_split_compute_buffers() {
    check_native_cases(
        "orbis-split-native",
        true,
        true,
        3,
        NativeComputeLayout::Split,
        &[("direct", false, 3, false), ("short", false, 3, true)],
    );
    check_native_cases(
        "orbis-split-native-recipe",
        true,
        true,
        1,
        NativeComputeLayout::SplitRecipe,
        &[("direct", false, 1, false), ("short", false, 1, true)],
    );
}

#[test]
fn gfx10_native_agc_split_live_view() {
    let layout = ComputeLayout::Split;
    let (status, text) = run_native_view(LiveViewCase::Ordered, layout);
    assert_eq!(status, Some(33), "ordered dispatches and V# OOB: {text}");
    let (status, text) = run_native_view(LiveViewCase::Missing, layout);
    assert_eq!(status, Some(70), "{text}");
    assert!(
        text.contains("compute live view miss (4 bytes") && !text.contains("0x123456010"),
        "{text}"
    );
    let (status, text) = run_native_view(LiveViewCase::Wrap, layout);
    assert_eq!(status, Some(70), "{text}");
    assert!(
        text.contains("compute live view guest address wraps"),
        "{text}"
    );
}

fn check_native_compute(raw: bool) {
    check_native_cases(
        if raw {
            "orbis-native-raw"
        } else {
            "orbis-native-compute"
        },
        raw,
        true,
        if raw { 1 } else { 3 },
        NativeComputeLayout::Packed,
        &[("direct", false, 1, false), ("indirect", true, 1, false)],
    );
}

fn check_native_cases(
    scratch: &str,
    raw: bool,
    wave64: bool,
    groups: u32,
    fixture: NativeComputeLayout,
    cases: &[(&str, bool, u32, bool)],
) {
    let root = tiny::scratch(scratch);
    let cache = root.join("cache");
    for &(name, indirect, lanes, short) in cases {
        let project = root.join(name);
        std::fs::create_dir_all(&project).unwrap();
        let input = project.join("fixture.elf");
        relift_cache::write_if_changed(
            &input,
            &native_compute_image(indirect, raw, lanes, short, wave64, groups, fixture),
        )
        .unwrap();
        for args in [
            vec!["import", input.to_str().unwrap()],
            vec!["build"],
            vec!["run"],
        ] {
            let mut cmd = vec!["--cache-dir", cache.to_str().unwrap(), "-j", "4"];
            cmd.extend(&args);
            let out = tiny::relift(&project, &cmd);
            let text = format!(
                "{}{}",
                String::from_utf8_lossy(&out.stdout),
                String::from_utf8_lossy(&out.stderr)
            );
            if args[0] == "run" {
                if short {
                    assert_eq!(out.status.code(), Some(70), "{name}: {text}");
                    assert!(text.contains("V# count"), "{name}: {text}");
                } else {
                    assert_eq!(out.status.code(), Some(33), "{name}: {text}");
                }
                eprintln!("{name}: {text}");
            } else {
                assert!(out.status.success(), "{name}: {text}");
            }
        }
    }
}

fn check_compute_stop(text: &str, reason: &str, report_dir: &std::path::Path, shader: &str) {
    const HASH: &str = "code hash fnv1a64=";
    assert!(!text.contains(HASH), "{text}");
    let path = text
        .lines()
        .find_map(|line| {
            let (_, stop) = line.split_once("[relift error stop] orbis-agc: ")?;
            let (summary, path) = stop.split_once("; report written to ")?;
            assert!(!summary.contains(shader), "{line}");
            (!summary.is_empty() && summary.starts_with(reason))
                .then_some(std::path::Path::new(path))
        })
        .unwrap_or_else(|| panic!("missing public compute stop for {reason:?}: {text}"));
    assert_eq!(path.parent(), Some(report_dir));
    let report = std::fs::read_to_string(path).expect("read the private compute stop report");
    assert!(
        report.contains(&format!("compute at {shader}, {HASH}")),
        "{report}"
    );
}

#[test]
fn gfx10_compute() {
    check_gfx10_compute(ComputeLayout::Packed);
}

#[test]
fn gfx10_compute_split() {
    check_gfx10_compute(ComputeLayout::Split);
}

fn check_gfx10_compute(layout: ComputeLayout) {
    let root = tiny::scratch(match layout {
        ComputeLayout::Packed => "orbis-compute",
        ComputeLayout::Split => "orbis-split-compute",
    });
    let cache = root.join("cache");
    let shader_warning = format!("{:#x}", layout.base() + 0x200);
    let mixed_warning = format!("{:#x}", layout.base() + 0x500);
    for (name, first, change, warning) in [
        ("companion", 0x7e080202, false, ""),
        ("buffer", 0, false, ""),
        ("buffer_base", 0, false, ""),
        ("buffer_stride", 0, false, ""),
        ("buffer_count", 0, false, ""),
        ("buffer_format", 0, false, ""),
        ("buffer_swizzle", 0, false, ""),
        ("buffer_oob", 0, false, ""),
        ("buffer_tid", 0, false, ""),
        ("buffer_dst", 0, false, ""),
        ("paired", 0x7e080202, false, ""),
        ("paired_short", 0x7e080202, false, ""),
        ("paired_unlinked", 0x7e080202, false, ""),
        ("paired_graphics", 0x7e080202, false, ""),
        ("paired_wrong_mode", 0x7e080202, false, ""),
        ("unsupported", 0xbf921234, false, shader_warning.as_str()),
        ("changed", 0x7e080202, true, ""),
        ("mixed", 0x7e080202, false, mixed_warning.as_str()),
        ("store", 0x7e080202, false, ""),
    ] {
        let project = root.join(name);
        std::fs::create_dir_all(&project).unwrap();
        let input = if name == "companion" {
            let app = root.join("app");
            let modules = app.join("sce_module");
            std::fs::create_dir_all(&modules).unwrap();
            let fixture = compute_image(first, false, "paired", layout);
            let offset = relift_orbis_formats::SonyElf::parse(&fixture)
                .unwrap()
                .segments
                .iter()
                .find(|seg| {
                    seg.kind == relift_orbis_formats::elf::PT_LOAD
                        && seg.vaddr == synth::BASE + u64::from(layout.offset())
                })
                .unwrap()
                .offset as usize;
            let mut code = vec![0xc3; 0x200];
            code.extend_from_slice(&fixture[offset + 0x200..offset + 0x400]);
            let module = layout.build(
                Spec {
                    code,
                    e_type: relift_orbis_formats::elf::ET_SCE_DYNAMIC,
                    module: ("compute_lib".into(), 4),
                    sdk_version: None,
                    ..Spec::default()
                },
                0x200,
                &[(0x300, 0x340), (0x308, 0x200)],
            );
            relift_cache::write_if_changed(&modules.join("compute.sprx"), &module).unwrap();
            relift_cache::write_if_changed(
                &app.join("eboot.bin"),
                &compute_image(first, change, name, layout),
            )
            .unwrap();
            app
        } else {
            let input = root.join("eboot.bin");
            relift_cache::write_if_changed(&input, &compute_image(first, change, name, layout))
                .unwrap();
            input
        };
        let report_dir = project.join("reports");
        for args in [
            vec!["import", input.to_str().unwrap()],
            vec!["build"],
            vec!["run"],
        ] {
            let mut cmd = vec!["--cache-dir", cache.to_str().unwrap(), "-j", "4"];
            cmd.extend(&args);
            let out = tiny::relift_env(
                &project,
                &cmd,
                &[
                    ("RELIFT_REPORT_DIR", report_dir.to_str().unwrap()),
                    ("RELIFT_LOG", "info"),
                ],
            );
            let text = format!(
                "{}{}",
                String::from_utf8_lossy(&out.stdout),
                String::from_utf8_lossy(&out.stderr)
            );
            if args[0] == "build" && !warning.is_empty() {
                eprintln!("{name}: {text}");
                assert!(
                    out.status.success()
                        && text.contains("warning")
                        && text.contains(warning)
                        && text.contains("S_TRAP"),
                    "{text}"
                );
            }
            if args[0] == "run"
                && let Some(field) = name.strip_prefix("buffer_")
            {
                eprintln!("{name}: {text}");
                assert_eq!(out.status.code(), Some(70), "{text}");
                assert!(!text.contains(&shader_warning), "{text}");
                check_compute_stop(&text, &format!("V# {field}"), &report_dir, &shader_warning);
                break;
            }
            if args[0] == "run" && (name == "unsupported" || name.starts_with("paired_") || change)
            {
                eprintln!("{name}: {text}");
                assert_eq!(out.status.code(), Some(70), "{text}");
                if change {
                    assert!(!text.contains(&shader_warning), "{text}");
                }
                check_compute_stop(&text, "", &report_dir, &shader_warning);
                break;
            }
            if args[0] == "run" {
                eprintln!("{name}: {text}");
                let want = std::env::var("RELIFT_VK_DEVICE").unwrap_or_default();
                if want.is_empty()
                    && out.status.code() == Some(70)
                    && let Some(reason) = text.lines().find_map(|line| {
                        let (_, why) = line.split_once("the core's Vulkan device is off: ")?;
                        matches!(
                            why,
                            "no Vulkan loader"
                                | "no compatible Vulkan driver"
                                | "no Vulkan physical device"
                                | "no Vulkan physical device has the required queues"
                                | "Orbis RDNA2 compute failed (VkResult 0)"
                        )
                        .then_some(why)
                    })
                {
                    std::fs::remove_dir_all(&root).unwrap();
                    relift_build::skip_test(reason);
                    return;
                }
                assert_eq!(out.status.code(), Some(33), "{text}");
                if !want.is_empty() {
                    let device = text
                        .lines()
                        .find_map(|line| line.split_once("core device up on "))
                        .and_then(|(_, rest)| rest.split_once(", queue family "))
                        .map(|(name, _)| name)
                        .expect("missing Vulkan device report");
                    assert!(
                        device
                            .to_ascii_lowercase()
                            .contains(&want.to_ascii_lowercase()),
                        "expected {want}, opened {device}"
                    );
                }
            } else {
                assert!(out.status.success(), "{cmd:?}: {text}");
            }
        }
    }
    std::fs::remove_dir_all(root).unwrap();
}

use relift_orbis_formats::synth::{self, ImportSpec, Spec};

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
mod native_ps5 {
    mod cond_imports;
    mod direct_vm;
    mod draw;
    mod edges;
    mod equeue_imports;
    mod file_imports;
    mod flexible;
    mod identity_imports;
    mod mspace;
    mod pwrite;
    mod random;
    mod save_memory;
    mod signal_mask;
    mod startup_sync;
    mod sysmodule;
    mod thread_imports;
    mod time_imports;
    mod user_service;
    mod virtuals;
    mod vm_imports;
    mod writable_file;
    use super::{ImportSpec, Spec, synth, tiny};
    use std::path::{Path, PathBuf};

    const MESSAGE: &[u8] = b"ps5 write\n";

    fn image() -> Vec<u8> {
        let mut code = vec![0xb9, 2, 0, 0, 0, 0xe8, 38, 0, 0, 0, 0xff, 0xc9, 0x75, 0xf7];
        code.extend([0xbf, 1, 0, 0, 0, 0x48, 0x8d, 0x35]);
        code.extend((0x4000_i32 - 26).to_le_bytes());
        code.push(0xba);
        code.extend((MESSAGE.len() as u32).to_le_bytes());
        code.extend([0xff, 0x15]);
        code.extend((0x4010_i32 - 37).to_le_bytes());
        code.extend([0xbf, 37, 0, 0, 0, 0xff, 0x15]);
        code.extend((0x4018_i32 - 48).to_le_bytes());
        code.extend([0xe8, 1, 0, 0, 0, 0xc3, 0xc6, 5]);
        code.extend((0x4000_i32 - 61).to_le_bytes());
        code.extend([b'p', 0x8b, 5]);
        code.extend((0x4000_i32 - 67).to_le_bytes());
        code.push(0xc3);
        synth::build_split(
            &Spec {
                code,
                imports: vec![ImportSpec {
                    library: "libkernel".into(),
                    library_id: 1,
                    module: "libkernel".into(),
                    module_id: 1,
                    funcs: vec!["_write".into(), "_exit".into()],
                }],
                ps5_tags: true,
                ..Spec::default()
            },
            b"?s5 write\n",
        )
    }

    fn build(root: &Path, name: &str, bytes: &[u8], mode: &str) -> (PathBuf, std::process::Output) {
        build_runtime(root, name, bytes, mode, None)
    }

    fn build_runtime(
        root: &Path,
        name: &str,
        bytes: &[u8],
        mode: &str,
        runtime: Option<&Path>,
    ) -> (PathBuf, std::process::Output) {
        let project = root.join(name);
        std::fs::create_dir_all(&project).unwrap();
        let input = root.join("eboot.bin");
        relift_cache::write_if_changed(&input, bytes).unwrap();
        let cache = root.join("cache");
        let run = |args: &[&str]| {
            let mut cmd = vec!["--cache-dir", cache.to_str().unwrap(), "-j", "4"];
            if let Some(rt) = runtime {
                cmd.extend(["--runtime-dir", rt.to_str().unwrap()]);
            }
            cmd.extend_from_slice(args);
            let whole = if mode == "whole" { "1" } else { "0" };
            tiny::relift_env(
                &project,
                &cmd,
                &[("RELIFT_TEST_SEED", "off"), ("RELIFT_ORBIS_WHOLE", whole)],
            )
        };
        if !cache.join("projects").join(name).exists() {
            let imported = run(&["import", input.to_str().unwrap()]);
            assert!(imported.status.success(), "{imported:?}");
        }
        let dir = cache.join("projects").join(name).join("build/host");
        (
            dir,
            if mode.is_empty() {
                run(&["build"])
            } else if mode == "whole" {
                run(&["build", "--dev", "--emit.exec", "native"])
            } else {
                run(&["build", "--emit.exec", mode])
            },
        )
    }

    #[test]
    fn native_profile_omission_keeps_strict_ci_running() {
        use std::os::unix::process::ExitStatusExt;
        const CHILD: &str = "RELIFT_TEST_ORBIS_PROFILE_CHILD";
        const MISSING: &str = "[relift error stop] native-x64-feature: missing SSE4a\n";
        if let Ok(mode) = std::env::var(CHILD) {
            let (status, stderr, skip) = match mode.as_str() {
                "feature" => (70, MISSING, true),
                "profile" => (
                    70,
                    "relift stop report 1\nkind: native-x64-profile\nsummary: Zen 2 mismatch: RCP\nend of report\n",
                    true,
                ),
                "available" => (37, MISSING, false),
                "guest-fault" => (
                    70,
                    "[relift error stop] orbis-native-fault: guest signal 4\n",
                    false,
                ),
                _ => panic!("unexpected child mode {mode}"),
            };
            let out = std::process::Output {
                status: std::process::ExitStatus::from_raw(status << 8),
                stdout: Vec::new(),
                stderr: stderr.as_bytes().to_vec(),
            };
            assert_eq!(unsupported(&out), skip);
            return;
        }
        for (mode, reason) in [
            ("feature", Some("missing SSE4a")),
            ("profile", Some("Zen 2 mismatch: RCP")),
            ("available", None),
            ("guest-fault", None),
        ] {
            let out = relift_proc::command(std::env::current_exe().unwrap())
                .args([
                    "--exact",
                    "native_ps5::native_profile_omission_keeps_strict_ci_running",
                ])
                .env(CHILD, mode)
                .env("RELIFT_CI", "1")
                .env_remove("RELIFT_SKIP_LOG")
                .output()
                .unwrap();
            assert!(out.status.success(), "{out:?}");
            let err = String::from_utf8_lossy(&out.stderr);
            assert_eq!(err.contains("skipped:"), reason.is_some(), "{err}");
            if let Some(reason) = reason {
                assert!(err.contains(reason), "{err}");
            }
        }
    }

    fn unsupported(out: &std::process::Output) -> bool {
        if let Some(reason) = super::orbis_profile::native_profile_refusal(out) {
            relift_build::skip_optional_test(&format!("native Orbis host profile: {reason}"));
            return true;
        }
        false
    }

    fn compare_whole(name: &str, bytes: &[u8], expected: i32) {
        let root = tiny::scratch(name);
        let run = |mode: &str| {
            let (dir, built) = build(&root, mode, bytes, mode);
            assert!(built.status.success(), "{built:?}");
            relift_proc::command(dir.join(mode))
                .current_dir(root.join(mode))
                .output()
                .unwrap()
        };
        let lifted = run("lifted");
        assert_eq!(lifted.status.code(), Some(expected), "{lifted:?}");
        assert!(lifted.stdout.is_empty(), "{lifted:?}");
        let whole = run("whole");
        if !unsupported(&whole) {
            assert_eq!(whole.status.code(), lifted.status.code(), "{whole:?}");
            assert_eq!(whole.stdout, lifted.stdout, "{whole:?}");
        }
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn whole_encoded_jump_table() {
        let root = tiny::scratch("orbis-whole-table");
        let mut code = vec![0x48, 0x8d, 0x15, 0xf9, 0x3f, 0, 0, 0x8b, 0x42, 4, 0x35];
        code.extend(0x12345678u32.to_le_bytes());
        code.extend([0x48, 0x98, 0x48, 1, 0xd0, 0xff, 0xe0]);
        code.resize(71, 0xcc);
        code.extend([0xbf, 37, 0, 0, 0, 0xff, 0x15]);
        code.extend((0x4010_i32 - i32::try_from(code.len()).unwrap() - 4).to_le_bytes());
        let mut data = [0u8; 16];
        data[4..8].copy_from_slice(&((71i32 - 0x4000) ^ 0x12345678).to_le_bytes());
        let bytes = synth::build_split(
            &Spec {
                code,
                imports: vec![ImportSpec {
                    library: "libkernel".into(),
                    library_id: 1,
                    module: "libkernel".into(),
                    module_id: 1,
                    funcs: vec!["_exit".into()],
                }],
                ps5_tags: true,
                ..Spec::default()
            },
            &data,
        );
        for mode in ["lifted", "whole"] {
            let (dir, built) = build(&root, mode, &bytes, mode);
            assert!(built.status.success(), "{built:?}");
            let out = relift_proc::command(dir.join(mode))
                .current_dir(root.join(mode))
                .output()
                .unwrap();
            let log = String::from_utf8_lossy(&out.stderr);
            if mode == "lifted" {
                assert!(
                    log.contains("orbis-unlifted") && log.contains("computed jump"),
                    "{out:?}"
                );
            } else if !unsupported(&out) {
                assert_eq!(out.status.code(), Some(37), "{out:?}");
            }
        }
        std::fs::remove_dir_all(root).unwrap();
    }

    fn kernel(names: &[&str]) -> ImportSpec {
        ImportSpec {
            library: "libkernel".into(),
            library_id: 1,
            module: "libkernel".into(),
            module_id: 1,
            funcs: names.iter().map(|name| (*name).into()).collect(),
        }
    }

    fn rip(code: &mut Vec<u8>, op: &[u8], target: i32) {
        code.extend(op);
        code.extend((target - i32::try_from(code.len()).unwrap() - 4).to_le_bytes());
    }

    fn linked_text_name_image(ps5_tags: bool) -> Vec<u8> {
        let mut code = vec![0x48, 0x83, 0xe4, 0xf0];
        rip(&mut code, &[0x48, 0x8d, 0x3d], 0x4000);
        code.extend([0xbe, 0, 0x40, 0, 0, 0xba, 3, 0, 0, 0, 0x31, 0xc9]);
        rip(&mut code, &[0x4c, 0x8d, 0x05], 0x80);
        rip(&mut code, &[0xff, 0x15], 0x4010);
        code.extend([0x85, 0xc0, 0x75, 0x0b, 0xbf, 37, 0, 0, 0]);
        rip(&mut code, &[0xff, 0x15], 0x4018);
        code.extend([0x0f, 0x0b]);
        code.resize(0x80, 0xcc);
        code.extend(b"authored\0");
        synth::build_split(
            &Spec {
                code,
                imports: vec![kernel(&["sceKernelMapNamedFlexibleMemory", "_exit"])],
                ps5_tags,
                ..Spec::default()
            },
            &[0; 16],
        )
    }

    #[test]
    fn ps4_native_reads_linked_text_name() {
        check_whole("ps4-linked-text-name", &linked_text_name_image(false), None);
    }

    #[test]
    fn ps5_native_reads_linked_text_name() {
        check_whole("ps5-linked-text-name", &linked_text_name_image(true), None);
    }

    fn linked_text_write_image(ps5_tags: bool) -> Vec<u8> {
        let fail = 0xf0;
        let mut code = vec![0x48, 0x83, 0xe4, 0xf0];
        rip(
            &mut code,
            &[0x48, 0x8b, 0x05],
            if ps5_tags { 0x4030 } else { 0x4028 },
        );
        rip(&mut code, &[0x48, 0x8d, 0x0d], 0);
        code.extend([0x48, 0x81, 0xe9, 0, 0, 0x40, 0, 0x48, 0x39, 0xc8]);
        rip(&mut code, &[0x0f, 0x85], fail);
        if ps5_tags {
            rip(&mut code, &[0x48, 0x8b, 0x05], 0x4018);
            code.extend([0x48, 0x83, 0x38, 0]);
            rip(&mut code, &[0x0f, 0x84], fail);
        }
        code.extend([0xbf, 13, 0, 0, 0]);
        rip(&mut code, &[0x48, 0x8d, 0x35], 0x4000);
        code.extend([0xb8, 232, 0, 0, 0, 0x0f, 0x05]);
        rip(&mut code, &[0x0f, 0x82], fail);
        rip(&mut code, &[0x48, 0x8b, 0x05], 0x4000);
        code.extend([0x48, 0x85, 0xc0]);
        rip(&mut code, &[0x0f, 0x84], fail);
        code.extend([0xbf, 13, 0, 0, 0]);
        rip(&mut code, &[0x48, 0x8d, 0x35], 0x100);
        rip(
            &mut code,
            &[0xff, 0x15],
            if ps5_tags { 0x4028 } else { 0x4020 },
        );
        code.extend([0x3d, 0x0e, 0, 0x02, 0x80]);
        rip(&mut code, &[0x0f, 0x85], fail);
        rip(&mut code, &[0x48, 0x8d, 0x3d], 0x110);
        rip(&mut code, &[0x48, 0x8d, 0x35], 0x100);
        rip(
            &mut code,
            &[0xff, 0x15],
            if ps5_tags { 0x4020 } else { 0x4018 },
        );
        code.extend([0x83, 0xf8, 0xff]);
        rip(&mut code, &[0x0f, 0x85], fail);
        rip(&mut code, &[0x8b, 0x05], 0x100);
        code.extend([0x3d, 0x78, 0x56, 0x34, 0x12]);
        rip(&mut code, &[0x0f, 0x85], fail);
        code.extend([0xbf, 37, 0, 0, 0]);
        rip(&mut code, &[0xff, 0x15], 0x4010);
        code.resize(usize::try_from(fail).unwrap(), 0xcc);
        code.extend([0x0f, 0x0b]);
        code.resize(0x100, 0xcc);
        code.extend([0x78, 0x56, 0x34, 0x12]);
        code.resize(0x120, 0);
        synth::build_split_object(
            &Spec {
                code,
                imports: vec![kernel(if ps5_tags {
                    &["_exit", "__progname", "_nanosleep", "sceKernelClockGettime"]
                } else {
                    &["_exit", "nanosleep", "sceKernelClockGettime"]
                })],
                ps5_tags,
                ..Spec::default()
            },
            &[0; 16],
            "__progname",
        )
    }

    #[test]
    fn ps4_native_write_respects_linked_text() {
        check_whole("ps4-linked-write", &linked_text_write_image(false), None);
    }

    #[test]
    fn ps5_native_write_respects_linked_text() {
        check_whole("ps5-linked-write", &linked_text_write_image(true), None);
    }

    fn check_whole(name: &str, bytes: &[u8], stop: Option<&str>) {
        let root = tiny::scratch(name);
        let (dir, built) = build(&root, name, bytes, "whole");
        assert!(built.status.success(), "{built:?}");
        assert!(!dir.join("analysis/0.zst").exists());
        let out = tiny::deadline::child_output(
            relift_proc::command(dir.join(name)).current_dir(root.join(name)),
            std::time::Duration::from_secs(10),
        )
        .unwrap();
        let log = String::from_utf8_lossy(&out.stderr);
        if unsupported(&out) {
            std::fs::remove_dir_all(root).unwrap();
            return;
        }
        if let Some(reason) = stop {
            assert!(
                out.status.code().is_some_and(|rc| rc != 0) && log.contains(reason),
                "{out:?}"
            );
        } else {
            assert_eq!(out.status.code(), Some(37), "{out:?}");
        }
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn whole_boundaries() {
        for (name, code, stop) in [
            (
                "whole-raw",
                vec![0xbf, 37, 0, 0, 0, 0xb8, 1, 0, 0, 0, 0x0f, 5, 0x0f, 0x0b],
                None,
            ),
            (
                "whole-refuse",
                vec![0xb8, 186, 0, 0, 0, 0x0f, 5, 0x0f, 0x0b],
                Some("orbis-syscall"),
            ),
            (
                "whole-fault",
                vec![0x31, 0xc0, 0x8b, 0, 0x0f, 0x0b],
                Some("orbis-native-fault"),
            ),
        ] {
            check_whole(
                name,
                &synth::build_split(
                    &Spec {
                        code,
                        ps5_tags: true,
                        ..Spec::default()
                    },
                    &[0; 16],
                ),
                stop,
            );
        }
    }

    #[test]
    fn whole_signal_context() {
        for (name, action, stop) in [
            ("repair", 0, None),
            ("redirect", 1, None),
            ("nested", 2, Some("orbis-signal-nested")),
            ("unchanged", 3, Some("orbis-signal-unrepaired")),
            ("altstack", 4, None),
        ] {
            let mut code = Vec::new();
            if action == 4 {
                rip(&mut code, &[0x48, 0x8d, 5], 0x4100);
                rip(&mut code, &[0x48, 0x89, 5], 0x4028);
                rip(&mut code, &[0x48, 0x8d, 0x3d], 0x4028);
                code.extend([0x31, 0xf6, 0xb8, 53, 0, 0, 0, 15, 5]);
                code.extend([0x85, 0xc0, 0x74, 2, 15, 11]);
            }
            rip(&mut code, &[0x48, 0x8d, 5], 128);
            rip(&mut code, &[0x48, 0x89, 5], 0x4000);
            code.extend([0xbf, 11, 0, 0, 0]);
            rip(&mut code, &[0x48, 0x8d, 0x35], 0x4000);
            code.extend([0x31, 0xd2]);
            rip(&mut code, &[0xff, 0x15], 0x4040);
            code.extend([0x85, 0xc0, 0x74, 2, 15, 11, 0x31, 0xc0, 0x8b, 0x38]);
            rip(&mut code, &[0xff, 0x15], 0x4048);
            code.resize(96, 0xcc);
            code.extend([0xbf, 37, 0, 0, 0]);
            rip(&mut code, &[0xff, 0x15], 0x4048);
            code.resize(128, 0xcc);
            code.extend([0x83, 0xff, 11, 0x74, 2, 15, 11]);
            code.extend([0x83, 0x3e, 11, 0x74, 2, 15, 11]);
            match action {
                0 => {
                    rip(&mut code, &[0x48, 0x8d, 5], 0x4020);
                    code.extend([0x48, 0x89, 0x42, 72]);
                }
                1 | 4 => {
                    if action == 4 {
                        rip(&mut code, &[0x48, 0x8d, 5], 0x4100);
                        code.extend([0x48, 0x89, 0xe1, 0x48, 0x29, 0xc1]);
                        code.extend([0x48, 0x81, 0xf9, 0, 0x20, 0, 0, 0x72, 2, 15, 11]);
                    }
                    rip(&mut code, &[0x48, 0x8d, 5], 96);
                    code.extend([0x48, 0x89, 0x82, 176, 0, 0, 0]);
                }
                2 => code.extend([0x31, 0xc0, 0x8b, 0]),
                _ => {}
            }
            if action == 4 {
                code.extend([0x48, 0x89, 0xd7, 0xb8, 0xa1, 1, 0, 0, 15, 5, 15, 11]);
            }
            code.push(0xc3);
            let mut data = [0; 64];
            data[8] = 0x40 | u8::from(action == 4);
            data[49] = 0x20;
            data[32] = 37;
            let bytes = synth::build_split(
                &Spec {
                    code,
                    imports: vec![kernel(&["sigaction", "_exit"])],
                    ps5_tags: true,
                    ..Spec::default()
                },
                &data,
            );
            check_whole(name, &bytes, stop);
        }
    }

    #[test]
    fn whole_repaired_loop() {
        let mut code = Vec::new();
        rip(&mut code, &[0x48, 0x8d, 5], 96);
        rip(&mut code, &[0x48, 0x89, 5], 0x4000);
        code.extend([0xbf, 8, 0, 0, 0]);
        rip(&mut code, &[0x48, 0x8d, 0x35], 0x4000);
        code.extend([0x31, 0xd2]);
        rip(&mut code, &[0xff, 0x15], 0x4040);
        code.extend([0x85, 0xc0, 0x74, 2, 15, 11]);
        code.extend([0xbb, 3, 0, 0, 0, 0xb8, 74, 0, 0, 0]);
        code.extend([0x31, 0xd2, 0x31, 0xc9, 0xf7, 0xf1, 0xff, 0xcb, 0x75, 0xf1]);
        rip(&mut code, &[0x83, 0x3d], 0x4020 - 1);
        code.extend([3, 0x74, 2, 15, 11, 0x89, 0xc7]);
        rip(&mut code, &[0xff, 0x15], 0x4048);
        code.resize(96, 0xcc);
        rip(&mut code, &[0xff, 5], 0x4020);
        code.extend([0x48, 0xc7, 0x42, 48, 2, 0, 0, 0, 0xc3]);
        let mut data = [0; 64];
        data[8] = 0x40;
        let bytes = synth::build_split(
            &Spec {
                code,
                imports: vec![kernel(&["sigaction", "_exit"])],
                ps5_tags: true,
                ..Spec::default()
            },
            &data,
        );
        check_whole("whole-repair-loop", &bytes, None);
    }

    #[test]
    fn whole_signal_translation() {
        for (name, sig, fault, code, trap, stop) in [
            ("divide", 8, 0, 2, 18, None),
            ("noncanonical", 10, 1, 3, 9, None),
            ("alarm", 14, 2, 0, 0, None),
            ("escape", 11, 3, 1, 12, Some("orbis-signal-escape")),
        ] {
            let mut text = Vec::new();
            rip(&mut text, &[0x48, 0x8d, 5], 160);
            rip(&mut text, &[0x48, 0x89, 5], 0x4000);
            text.extend([0xbf, sig, 0, 0, 0]);
            rip(&mut text, &[0x48, 0x8d, 0x35], 0x4000);
            text.extend([0x31, 0xd2]);
            rip(&mut text, &[0xff, 0x15], 0x4040);
            text.extend([0x85, 0xc0, 0x74, 2, 15, 11]);
            match fault {
                0 => text.extend([0x31, 0xd2, 0x31, 0xc9, 0xf7, 0xf1]),
                1 => text.extend([0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0x80, 0x8b, 0]),
                2 => {
                    rip(&mut text, &[0x48, 0x8d, 0x35], 0x4020);
                    text.extend([0x31, 0xff, 0x31, 0xd2, 0xb8, 83, 0, 0, 0, 15, 5]);
                    text.extend([0x85, 0xc0, 0x74, 2, 15, 11]);
                    text.extend([0xb9, 0, 0, 0, 4, 0xf3, 0x90, 0xe2, 0xfc]);
                }
                _ => text.extend([0x31, 0xc0, 0x8b, 0]),
            }
            text.extend([15, 11]);
            text.resize(128, 0xcc);
            text.extend([0xbf, 37, 0, 0, 0]);
            rip(&mut text, &[0xff, 0x15], 0x4048);
            text.resize(160, 0xcc);
            text.extend([0x83, 0xff, sig, 0x74, 2, 15, 11]);
            if fault < 2 {
                text.extend([0x83, 0x7e, 8, code, 0x74, 2, 15, 11]);
                text.extend([0x83, 0xba, 144, 0, 0, 0, trap, 0x74, 2, 15, 11]);
                text.extend([
                    0x48, 0x8b, 0x46, 24, 0x48, 0x3b, 0x82, 176, 0, 0, 0, 0x74, 2, 15, 11,
                ]);
                for offset in [152, 168] {
                    text.extend([0x48, 0x83, 0xba, offset, 0, 0, 0, 0, 0x74, 2, 15, 11]);
                }
            }
            if fault == 3 {
                text.extend([0x48, 0x8b, 0xa2, 200, 0, 0, 0, 0x31, 0xc0, 0x8b, 0]);
            }
            rip(&mut text, &[0x48, 0x8d, 5], 128);
            text.extend([0x48, 0x89, 0x82, 176, 0, 0, 0, 0xc3]);
            let mut data = [0; 64];
            data[8] = 0x40;
            data[56..60].copy_from_slice(&20000_u32.to_le_bytes());
            let image = synth::build_split(
                &Spec {
                    code: text,
                    imports: vec![kernel(&["sigaction", "_exit"])],
                    ps5_tags: true,
                    ..Spec::default()
                },
                &data,
            );
            check_whole(name, &image, stop);
        }
    }

    #[test]
    fn whole_signal_peer() {
        let mut code = Vec::new();
        rip(&mut code, &[0x48, 0x8d, 5], 256);
        rip(&mut code, &[0x48, 0x89, 5], 0x4000);
        code.extend([0xbf, 30, 0, 0, 0]);
        rip(&mut code, &[0x48, 0x8d, 0x35], 0x4000);
        code.extend([0x31, 0xd2]);
        rip(&mut code, &[0xff, 0x15], 0x4040);
        code.extend([0x85, 0xc0, 0x74, 2, 15, 11]);
        rip(&mut code, &[0x48, 0x8d, 0x3d], 0x4020);
        code.extend([0xb8, 0xb0, 1, 0, 0, 15, 5, 0x85, 0xc0, 0x74, 2, 15, 11]);
        rip(&mut code, &[0x48, 0x8d, 0x3d], 0x4028);
        code.extend([0x31, 0xf6]);
        rip(&mut code, &[0x48, 0x8d, 0x15], 160);
        code.extend([0x31, 0xc9, 0x45, 0x31, 0xc0]);
        rip(&mut code, &[0xff, 0x15], 0x4048);
        code.extend([0x85, 0xc0, 0x74, 2, 15, 11]);
        rip(&mut code, &[0xff, 5], 0x4030);
        code.extend([0xb9, 0, 0, 0, 4, 0xf3, 0x90, 0xe2, 0xfc, 15, 11]);
        code.resize(160, 0xcc);
        code.extend([0xb9, 0, 0, 0, 4, 0xf3, 0x90]);
        rip(&mut code, &[0x83, 0x3d], 0x4030 - 1);
        code.extend([0, 0xe1, 0xf5, 0x75, 2, 15, 11]);
        rip(&mut code, &[0x48, 0x8b, 0x3d], 0x4020);
        code.extend([0xbe, 30, 0, 0, 0, 0xb8, 0xb1, 1, 0, 0, 15, 5]);
        code.extend([0x85, 0xc0, 0x74, 2, 15, 11, 0xc3]);
        code.resize(256, 0xcc);
        code.extend([0x83, 0xff, 30, 0x74, 2, 15, 11]);
        code.extend([0x83, 0x3e, 30, 0x74, 2, 15, 11]);
        rip(&mut code, &[0x48, 0x8d, 5], 320);
        code.extend([0x48, 0x89, 0x82, 176, 0, 0, 0, 0xc3]);
        code.resize(320, 0xcc);
        rip(&mut code, &[0x48, 0x8b, 0x3d], 0x4028);
        code.extend([0x31, 0xf6]);
        rip(&mut code, &[0xff, 0x15], 0x4050);
        code.extend([0x85, 0xc0, 0x74, 2, 15, 11, 0xbf, 37, 0, 0, 0]);
        rip(&mut code, &[0xff, 0x15], 0x4058);
        let mut data = [0; 64];
        data[8] = 0x40;
        let bytes = synth::build_split(
            &Spec {
                code,
                imports: vec![kernel(&[
                    "sigaction",
                    "scePthreadCreate",
                    "scePthreadJoin",
                    "_exit",
                ])],
                ps5_tags: true,
                ..Spec::default()
            },
            &data,
        );
        check_whole("whole-peer", &bytes, None);
    }
    #[test]
    fn whole_nested_service_callback() {
        let mut code = Vec::new();
        for _ in 0..2 {
            rip(&mut code, &[0x48, 0x8d, 0x3d], 0x4000);
            rip(&mut code, &[0x48, 0x8d, 0x35], 64);
            rip(&mut code, &[0xff, 0x15], 0x4010);
        }
        rip(&mut code, &[0x8b, 0x3d], 0x4004);
        rip(&mut code, &[0xff, 0x15], 0x4018);
        code.resize(64, 0xcc);
        rip(&mut code, &[0x83, 5], 0x4004 - 1);
        code.extend([37, 0xc3]);
        let bytes = synth::build_split(
            &Spec {
                code,
                imports: vec![kernel(&["scePthreadOnce", "_exit"])],
                ps5_tags: true,
                ..Spec::default()
            },
            &[0; 16],
        );
        check_whole("whole-callback", &bytes, None);
    }

    #[test]
    fn whole_output_matches_lifted() {
        let root = tiny::scratch("orbis-whole-parity");
        for mode in ["lifted", "whole"] {
            let (dir, built) = build(&root, mode, &image(), mode);
            assert!(built.status.success(), "{built:?}");
            let out = relift_proc::command(dir.join(mode))
                .current_dir(root.join(mode))
                .output()
                .unwrap();
            if mode == "whole" && unsupported(&out) {
                continue;
            }
            assert_eq!(out.status.code(), Some(37), "{out:?}");
            assert_eq!(out.stdout, MESSAGE, "{out:?}");
        }
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn whole_data_object() {
        let mut code = Vec::new();
        rip(&mut code, &[0x48, 0x8b, 5], 0x4008);
        code.extend([0x48, 0x83, 0x38, 0, 0x74, 11, 0xbf, 37, 0, 0, 0]);
        rip(&mut code, &[0xff, 0x15], 0x4000);
        code.extend([0x0f, 0x0b]);
        let bytes = synth::build_split_object(
            &Spec {
                code,
                imports: vec![kernel(&["_exit", "__progname"])],
                ps5_tags: true,
                ..Spec::default()
            },
            &[],
            "__progname",
        );
        check_whole("whole-data", &bytes, None);
    }

    #[test]
    fn whole_worker_tls_and_syscall() {
        for bad in [false, true] {
            let mut code = vec![0x64, 0x48, 0x8b, 0x0c, 0x25, 0, 0, 0, 0];
            rip(&mut code, &[0x48, 0x8d, 0x3d], 0x4000);
            code.extend([0x31, 0xf6, 0x45, 0x31, 0xc0]);
            rip(&mut code, &[0x48, 0x8d, 0x15], 96);
            rip(&mut code, &[0xff, 0x15], 0x4010);
            rip(&mut code, &[0x48, 0x8b, 0x3d], 0x4000);
            rip(&mut code, &[0x48, 0x8d, 0x35], 0x4008);
            rip(&mut code, &[0xff, 0x15], 0x4018);
            rip(&mut code, &[0x8b, 0x3d], 0x4008);
            rip(&mut code, &[0xff, 0x15], 0x4020);
            code.resize(96, 0xcc);
            if bad {
                code.extend([0xb8, 186, 0, 0, 0, 0x0f, 5]);
            }
            code.extend([
                0x64, 0x48, 0x8b, 4, 0x25, 0, 0, 0, 0, 0x48, 0x39, 0xf8, 0x74, 6, 0xb8, 37, 0, 0,
                0, 0xc3, 0x0f, 0x0b,
            ]);
            let bytes = synth::build_split(
                &Spec {
                    code,
                    imports: vec![kernel(&["scePthreadCreate", "scePthreadJoin", "_exit"])],
                    ps5_tags: true,
                    ..Spec::default()
                },
                &[0; 16],
            );
            check_whole(
                if bad {
                    "whole-worker-stop"
                } else {
                    "whole-worker"
                },
                &bytes,
                bad.then_some("orbis-syscall"),
            );
        }
    }

    #[test]
    fn whole_companion_export() {
        check_companion_export("whole-companion", 0);
        check_companion_export("whole-companion-failed-start", 17);
    }

    fn check_companion_export(name: &str, start_status: u8) {
        let root = tiny::scratch(name);
        let project = root.join("whole-module");
        let app = root.join("app");
        let modules = app.join("sce_module");
        let cache = root.join("cache");
        std::fs::create_dir_all(&modules).unwrap();
        std::fs::create_dir_all(&project).unwrap();
        let mut code = Vec::new();
        rip(&mut code, &[0xff, 0x15], 0x4000);
        code.extend([0x89, 0xc7]);
        rip(&mut code, &[0xff, 0x15], 0x4008);
        let main = synth::build_split(
            &Spec {
                code,
                imports: vec![
                    ImportSpec {
                        library: "sample_lib".into(),
                        library_id: 9,
                        module: "sample_module".into(),
                        module_id: 7,
                        funcs: vec!["sample_start".into()],
                    },
                    kernel(&["_exit"]),
                ],
                ps5_tags: true,
                ..Spec::default()
            },
            &[],
        );
        let mut code = vec![0xb8, 37, 0, 0, 0, 0xc3];
        let entry = code.len() as u64;
        code.extend([0xb8, start_status, 0, 0, 0, 0xc3]);
        let lib = synth::build_split(
            &Spec {
                code,
                entry,
                e_type: relift_orbis_formats::elf::ET_SCE_DYNAMIC,
                module: ("sample_module".into(), 4),
                exports: vec![synth::ExportSpec {
                    library: "sample_lib".into(),
                    library_id: 3,
                    funcs: vec![("sample_start".into(), 0)],
                }],
                ps5_tags: true,
                sdk_version: None,
                ..Spec::default()
            },
            &[0; 16],
        );
        relift_cache::write_if_changed(&app.join("eboot.bin"), &main).unwrap();
        relift_cache::write_if_changed(&modules.join("sample.prx"), &lib).unwrap();
        let imported = tiny::relift(
            &project,
            &[
                "--cache-dir",
                cache.to_str().unwrap(),
                "import",
                app.to_str().unwrap(),
            ],
        );
        assert!(imported.status.success(), "{imported:?}");
        let (dir, built) = build(&root, "whole-module", &main, "whole");
        assert!(built.status.success(), "{built:?}");
        let out = relift_proc::command(dir.join("whole-module"))
            .current_dir(project)
            .output()
            .unwrap();
        if !unsupported(&out) {
            if start_status == 0 {
                assert_eq!(out.status.code(), Some(37), "{out:?}");
            } else {
                assert_eq!(out.status.code(), Some(70), "{out:?}");
                let text = String::from_utf8_lossy(&out.stderr);
                let stop = "orbis-companion: required companion sample_module failed to start";
                assert!(text.contains(stop), "{text}");
            }
        }
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn mixed_leaf_returns_twice_with_lifted_result() {
        let root = tiny::scratch("orbis-mixed");
        for (name, leaf, status, mixed) in [
            ("mixed-run", &[0x8d, 0x3c, 0x3f, 0xc3][..], 76, true),
            ("lifted-run", &[0x0f, 0xcf, 0xc3][..], 19, false),
        ] {
            let mut code = vec![
                0xbf, 19, 0, 0, 0, 0xe8, 11, 0, 0, 0, 0xe8, 6, 0, 0, 0, 0xff, 0x15,
            ];
            code.extend((0x4000_i32 - 21).to_le_bytes());
            code.extend(leaf);
            let bytes = synth::build_split(
                &Spec {
                    code,
                    imports: vec![ImportSpec {
                        library: "libkernel".into(),
                        library_id: 1,
                        module: "libkernel".into(),
                        module_id: 1,
                        funcs: vec!["_exit".into()],
                    }],
                    ps5_tags: true,
                    ..Spec::default()
                },
                &[],
            );
            compare_whole(name, &bytes, status);
            let (dir, built) = build(&root, name, &bytes, "both");
            assert!(built.status.success(), "{built:?}");
            for engine in ["lifted", "native"] {
                let out = relift_proc::command(dir.join(name))
                    .current_dir(root.join(name))
                    .env("RELIFT_CPU_EXEC", engine)
                    .env("RELIFT_X64_NATIVE_TRACE", "1")
                    .output()
                    .unwrap();
                assert_eq!(out.status.code(), Some(status), "{out:?}");
                let direct = mixed && engine == "native";
                let log = String::from_utf8_lossy(&out.stderr);
                assert_eq!(
                    log.matches("native-x64: boundary").count(),
                    if direct { 3 } else { 0 },
                    "{log}"
                );
                assert_eq!(
                    log.matches("native-x64: lifted leaf").count(),
                    if direct { 2 } else { 0 },
                    "{log}"
                );
            }
        }
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn guest_fs_loads_use_the_orbis_thread_pointer() {
        let root = tiny::scratch("orbis-fs-read");
        let mut code = vec![0x64, 0x48, 0x8b, 0x3c, 0x25, 8, 0, 0, 0];
        for _ in 0..2 {
            code.extend([0x64, 0x48, 0x8b, 4, 0x25, 0, 0, 0, 0]);
        }
        code.extend([0x29, 0xc7, 0xb9, 0, 0x10, 0, 0, 0x39, 0xcf]);
        code.extend([0xbf, 2, 0, 0, 0, 0x75, 5, 0xbf, 1, 0, 0, 0, 0xff, 0x15]);
        let next = i32::try_from(code.len() + 4).unwrap();
        code.extend((0x4000_i32 - next).to_le_bytes());
        let bytes = synth::build_split(
            &Spec {
                code,
                imports: vec![ImportSpec {
                    library: "libkernel".into(),
                    library_id: 1,
                    module: "libkernel".into(),
                    module_id: 1,
                    funcs: vec!["_exit".into()],
                }],
                ps5_tags: true,
                ..Spec::default()
            },
            &[],
        );
        compare_whole("whole-fs-parity", &bytes, 1);
        let (dir, built) = build(&root, "fs-run", &bytes, "both");
        assert!(built.status.success(), "{built:?}");
        for engine in ["lifted", "native"] {
            let out = relift_proc::command(dir.join("fs-run"))
                .current_dir(root.join("fs-run"))
                .env("RELIFT_CPU_EXEC", engine)
                .env("RELIFT_X64_NATIVE_TRACE", "1")
                .output()
                .unwrap();
            assert_eq!(out.status.code(), Some(1), "{out:?}");
            assert_eq!(
                String::from_utf8_lossy(&out.stderr)
                    .matches("native-x64: boundary")
                    .count(),
                if engine == "native" { 4 } else { 0 }
            );
        }
    }

    #[test]
    fn register_simd_matches_lifted_exit_on_both_profiles() {
        let root = tiny::scratch("orbis-native-simd");
        for ps5_tags in [false, true] {
            let name = if ps5_tags { "zen-simd" } else { "jaguar-simd" };
            let bytes = synth::build_split(
                &Spec {
                    code: vec![
                        0xbf, 19, 0, 0, 0, 0x66, 0x0f, 0x6e, 0xc7, 0x66, 0x0f, 0xfe, 0xc0, 0x66,
                        0x0f, 0x7e, 0xc7, 0xff, 0x15, 0xe9, 0x3f, 0, 0,
                    ],
                    imports: vec![ImportSpec {
                        library: "libkernel".into(),
                        library_id: 1,
                        module: "libkernel".into(),
                        module_id: 1,
                        funcs: vec!["_exit".into()],
                    }],
                    ps5_tags,
                    ..Spec::default()
                },
                &[],
            );
            if ps5_tags {
                compare_whole(name, &bytes, 38);
            }
            let (dir, built) = build(&root, name, &bytes, "both");
            assert!(built.status.success(), "{built:?}");
            for engine in ["lifted", "native"] {
                let out = relift_proc::command(dir.join(name))
                    .current_dir(root.join(name))
                    .env("RELIFT_CPU_EXEC", engine)
                    .env("RELIFT_X64_NATIVE_TRACE", "1")
                    .output()
                    .unwrap();
                assert_eq!(out.status.code(), Some(38), "{out:?}");
                assert_eq!(
                    String::from_utf8_lossy(&out.stderr)
                        .matches("native-x64: boundary")
                        .count(),
                    usize::from(engine == "native")
                );
            }
        }
    }

    #[test]
    fn data_import_uses_lifted_runner() {
        let root = tiny::scratch("orbis-data-native");
        let bytes = synth::build_split_object(
            &Spec {
                code: vec![0xbf, 37, 0, 0, 0, 0xff, 0x15, 0xf5, 0x3f, 0, 0],
                imports: vec![ImportSpec {
                    library: "libkernel".into(),
                    library_id: 1,
                    module: "libkernel".into(),
                    module_id: 1,
                    funcs: vec!["_exit".into(), "__progname".into()],
                }],
                ps5_tags: true,
                ..Spec::default()
            },
            &[],
            "__progname",
        );
        compare_whole("whole-data-parity", &bytes, 37);
        let (dir, built) = build(&root, "data-run", &bytes, "native");
        assert!(built.status.success(), "{built:?}");
        let log = format!(
            "{}{}",
            String::from_utf8_lossy(&built.stderr),
            String::from_utf8_lossy(&built.stdout)
        );
        assert_eq!(
            log.matches("PS5 guest data imports need the lifted runner")
                .count(),
            1,
            "{log}"
        );
        let out = relift_proc::command(dir.join("data-run"))
            .current_dir(root.join("data-run"))
            .env("RELIFT_X64_NATIVE_TRACE", "1")
            .output()
            .unwrap();
        assert_eq!(out.status.code(), Some(37), "{out:?}");
        assert!(!String::from_utf8_lossy(&out.stderr).contains("native-x64: boundary"));
    }

    #[test]
    fn same_folder_drops_native_unit_and_restores_default_commands() {
        let root = tiny::scratch("orbis-native-switch");
        let mut default = None;
        for mode in ["", "native", "lifted"] {
            let (dir, built) = build(&root, "switch-run", &image(), mode);
            assert!(built.status.success(), "{built:?}");
            let plan = std::fs::read_to_string(dir.join("build.ninja")).unwrap();
            assert_eq!(plan.contains("c/native.c"), mode == "native");
            assert_eq!(plan.contains(" -pie"), mode == "native");
            if mode == "native" {
                assert!(plan.contains("-fPIC"));
            } else if let Some(first) = &default {
                assert_eq!(first, &plan);
            } else {
                default = Some(plan);
            }
            let out = relift_proc::command(dir.join("switch-run"))
                .current_dir(root.join("switch-run"))
                .env("RELIFT_X64_NATIVE_TRACE", "1")
                .env_remove("RELIFT_CPU_EXEC")
                .output()
                .unwrap();
            assert_eq!(out.status.code(), Some(37), "{out:?}");
            assert_eq!(out.stdout, MESSAGE);
            assert_eq!(
                String::from_utf8_lossy(&out.stderr).contains("native-x64: boundary"),
                mode == "native"
            );
        }
    }

    #[test]
    fn returning_import_then_exit() {
        let root = tiny::scratch("orbis-native");
        for mode in ["lifted", "native", "both"] {
            let name = format!("ps5-{mode}");
            let (dir, built) = build(&root, &name, &image(), mode);
            assert!(built.status.success(), "{mode}: {built:?}");
            let unit = dir.join("c/orbis");
            let shards = unit.exists()
                && std::fs::read_dir(unit).unwrap().any(|file| {
                    let name = file.unwrap().file_name();
                    let name = name.to_string_lossy();
                    name.starts_with("shard") && name.ends_with(".c")
                });
            assert!(shards, "missing lifted fallback: {mode}: {dir:?}");
            if mode != "lifted" {
                let fallback = relift_proc::command(dir.join(&name))
                    .current_dir(root.join(&name))
                    .env("RELIFT_CPU_EXEC", "native")
                    .env("RELIFT_HOST_PAGE", "32768")
                    .env("RELIFT_LOG", "info")
                    .env("RELIFT_X64_NATIVE_TRACE", "1")
                    .output()
                    .unwrap();
                let stderr = String::from_utf8_lossy(&fallback.stderr);
                assert_eq!(fallback.status.code(), Some(37), "{mode}: {stderr}");
                assert_eq!(fallback.stdout, MESSAGE, "{mode}: {stderr}");
                assert!(stderr.contains("native-x64-address"), "{mode}: {stderr}");
                assert!(!stderr.contains("native-x64: boundary"), "{mode}: {stderr}");
            }
            for engine in ["lifted", "native"] {
                if mode != "both" && mode != engine {
                    continue;
                }
                let out = relift_proc::command(dir.join(&name))
                    .current_dir(root.join(&name))
                    .env("RELIFT_CPU_EXEC", engine)
                    .env("RELIFT_X64_NATIVE_TRACE", "1")
                    .output()
                    .unwrap();
                let stderr = String::from_utf8_lossy(&out.stderr);
                assert_eq!(out.status.code(), Some(37), "{mode}/{engine}: {stderr}");
                assert_eq!(out.stdout, MESSAGE, "{mode}/{engine}: {stderr}");
                assert_eq!(
                    stderr.matches("native-x64: boundary").count(),
                    if engine == "native" { 2 } else { 0 },
                    "{mode}/{engine}: {stderr}"
                );
            }
        }
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn rejects_writable_code_and_unproved_edges() {
        let root = tiny::scratch("orbis-refuse");
        let mut writable = image();
        writable[0x40 + 4] |= 2;
        let mut indirect = image();
        let text = relift_orbis_formats::SonyElf::parse(&indirect)
            .unwrap()
            .segment(relift_orbis_formats::elf::PT_LOAD)
            .unwrap()
            .offset as usize;
        indirect[text..text + 2].copy_from_slice(&[0xff, 0xe0]);
        for (name, bytes, reason) in [
            ("rwx", writable, "native-x64-writable-code"),
            ("indirect", indirect, "native-x64-unproved-edge"),
        ] {
            let (dir, out) = build(&root, name, &bytes, "native");
            assert!(!out.status.success(), "{name}: {out:?}");
            assert!(
                String::from_utf8_lossy(&out.stderr).contains(reason),
                "{name}: {out:?}"
            );
            assert!(!dir.join(name).exists());
        }
        std::fs::remove_dir_all(root).unwrap();
    }
}

#[test]
fn completed_module_discovery_is_reused() {
    let root = tiny::scratch("orbis-checkpoint");
    let project = root.join("project");
    let app = root.join("app");
    let modules = app.join("sce_module");
    let cache = root.join("cache");
    std::fs::create_dir_all(&project).unwrap();
    std::fs::create_dir_all(&modules).unwrap();
    relift_cache::write_if_changed(
        &app.join("eboot.bin"),
        &synth::build(&Spec {
            code: vec![0x31, 0xc0, 0xc3],
            ps5_tags: true,
            ..Spec::default()
        }),
    )
    .unwrap();
    relift_cache::write_if_changed(
        &modules.join("companion.sprx"),
        &synth::build(&Spec {
            code: vec![0x31, 0xc0, 0xc3],
            e_type: relift_orbis_formats::elf::ET_SCE_DYNAMIC,
            module: ("companion".into(), 4),
            sdk_version: None,
            ..Spec::default()
        }),
    )
    .unwrap();
    let run = |args: &[&str]| {
        let mut cmd = vec!["--cache-dir", cache.to_str().unwrap(), "-j", "2"];
        cmd.extend(args);
        let result = tiny::relift(&project, &cmd);
        let text = format!(
            "{}{}",
            String::from_utf8_lossy(&result.stdout),
            String::from_utf8_lossy(&result.stderr)
        );
        assert!(result.status.success(), "{cmd:?}: {text}");
        text
    };
    run(&["import", app.to_str().unwrap()]);
    let cold = run(&["build"]);
    let snapshots = || {
        let c = cache.join("projects/project/build/host/c");
        let mut files = std::collections::BTreeMap::new();
        for directory in [c.clone(), c.join("orbis"), c.join("orbis_1")] {
            for entry in std::fs::read_dir(directory).unwrap() {
                let path = entry.unwrap().path();
                if path.extension().is_some_and(|ext| ext == "c" || ext == "h") {
                    files.insert(
                        path.strip_prefix(&c).unwrap().to_owned(),
                        std::fs::read(&path).unwrap(),
                    );
                }
            }
        }
        assert!(files.keys().any(|path| path.starts_with("orbis_1")));
        files
    };
    let original = snapshots();
    let warm = run(&["build"]);
    assert_eq!(cold.matches("discovery cached").count(), 0, "{cold}");
    assert_eq!(warm.matches("discovery cached").count(), 2, "{warm}");
    assert_eq!(snapshots(), original);
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn lifted_programs_exit_through_the_kernel() {
    let root = tiny::scratch("orbis");
    let cache = root.join("cache");
    for (ps5, status) in [(false, 24), (true, 25)] {
        let project = root.join(format!("program{status}"));
        std::fs::create_dir_all(&project).unwrap();
        let input = root.join("eboot.bin");
        let bytes = synth::build(&Spec {
            code: vec![
                0xbf, status, 0, 0, 0, 0xff, 0x15, 5, 0, 0, 0, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc,
            ],
            imports: vec![ImportSpec {
                library: "libkernel".into(),
                library_id: 1,
                module: "libkernel".into(),
                module_id: 1,
                funcs: vec!["_exit".into()],
            }],
            ps5_tags: ps5,
            ..Spec::default()
        });
        relift_cache::write_if_changed(&input, &bytes).unwrap();
        for (args, want) in [
            (vec!["import", input.to_str().unwrap()], 0),
            (vec!["build"], 0),
            (vec!["run"], i32::from(status)),
            (
                vec!["run", "--", "--relift-set", "picture.aa=off"],
                i32::from(status),
            ),
            (
                vec!["run", "--", "--relift-set", "picture.aa=invalid"],
                i32::from(status),
            ),
            (
                vec!["run", "--", "--relift-set", "missing.orbis=1"],
                i32::from(status),
            ),
        ] {
            let mut cmd = vec!["--cache-dir", cache.to_str().unwrap(), "-j", "4"];
            cmd.extend(args);
            let out =
                tiny::relift_env(&project, &cmd, &[("XDG_DATA_HOME", root.to_str().unwrap())]);
            let log = String::from_utf8_lossy(&out.stderr);
            if cmd.contains(&"run") {
                eprintln!("PS5={ps5} {cmd:?}: {log}");
                assert_eq!(
                    log.contains("unknown setting; ignored"),
                    cmd.contains(&"missing.orbis=1")
                );
                assert_eq!(
                    log.contains("picture.aa:") && log.contains("; ignored"),
                    cmd.contains(&"picture.aa=invalid")
                );
            }
            assert_eq!(
                out.status.code(),
                Some(want),
                "{cmd:?}: {}{}",
                String::from_utf8_lossy(&out.stdout),
                String::from_utf8_lossy(&out.stderr)
            );
            let text = std::fs::read_to_string(project.join("relift.toml")).unwrap();
            assert!(text.contains("guest = \"orbis\""), "{text}");
        }
    }
    std::fs::remove_dir_all(root).unwrap();
}
