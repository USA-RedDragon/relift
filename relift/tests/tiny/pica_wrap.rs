use super::*;

const PALETTE: [u32; 4] = [0x5DB6_182B, 0x54BE_032E, 0xC106_A88D, 0xF92F_BA93];
const ROWS: [&[u8; 8]; 8] = [
    b"01111110",
    b"12222221",
    b"12211110",
    b"12322210",
    b"12211100",
    b"12210000",
    b"12210000",
    b"01100000",
];
const BORDER: u32 = 0xFF20_80C0;
const BYTES: u32 = 32 * 32 * 4;

fn texel(x: usize, y: usize) -> u32 {
    PALETTE[usize::from(ROWS[y][x] - b'0')]
}

fn tile(x: usize, y: usize, width: usize) -> usize {
    let interleave = |v: usize| (v & 1) | (v & 2) << 1 | (v & 4) << 2;
    (y / 8 * (width / 8) + x / 8) * 64 + (interleave(x) | interleave(y) << 1)
}

pub(super) fn texture() -> [u32; 64] {
    let mut pixels = [0; 64];
    for y in 0..8 {
        for x in 0..8 {
            pixels[tile(x, y, 8)] = texel(x, y);
        }
    }
    pixels
}

pub(super) fn list(l: &mut List, unit: u16, s: u16) {
    border_probe(l, unit, 0);
    let tex = [0x081, 0x091, 0x099][usize::from(unit)];
    l.one(tex, BORDER);
    l.one(tex + 1, 8 << 16 | 8);
    l.one(tex + 3, 0);
    l.one(0x041, f24(16.0));
    l.one(0x043, f24(16.0));
    l.one(0x11E, 31 << 12 | 32);
    l.one(0x25E, 0);
    for t in 0..8u32 {
        l.one(0x11D, phys(COLOR + t * BYTES) >> 3);
        l.one(tex + 2, u32::from(s) << 12 | t << 8);
        jump_draw(l, 0);
        l.one(0x110, 1);
    }
    l.one(0x010, 0x1234_5678);
}

pub(super) fn vertices() -> Vec<u32> {
    let corners = [[-1.0f32, -1.0], [1.0, -1.0], [-1.0, 1.0], [1.0, 1.0]];
    [0, 1, 2, 2, 1, 3]
        .into_iter()
        .flat_map(|i| {
            let [x, y] = corners[i];
            [x, y, -0.5, 1.0, x * 2.0 + 0.5, y * 2.0 + 0.5, 0.0, 1.0].map(f32::to_bits)
        })
        .collect()
}

pub(super) fn dump(a: &mut Arm) {
    for t in 0..8 {
        a.mov32(0, COLOR + t * BYTES);
        a.mov32(1, BYTES);
        a.0.push(0xEF00_003D);
    }
}

fn select(mode: u16, p: i32) -> Option<usize> {
    let q = match mode {
        0 => p.clamp(0, 7),
        1 if (0..8).contains(&p) => p,
        1 => return None,
        2 | 6 | 7 => p.rem_euclid(8),
        3 => {
            let mirrored = p.rem_euclid(16);
            mirrored.min(15 - mirrored)
        }
        4 | 5 if p < 0 => p.rem_euclid(8),
        4 => return select(0, p),
        5 => return select(1, p),
        _ => unreachable!(),
    };
    Some(q as usize)
}

pub(super) fn expected(s: u16) -> Vec<u8> {
    let mut result = vec![0u8; 8 * BYTES as usize];
    for t in 0..8u16 {
        for y in 0..32 {
            for x in 0..32 {
                let s = select(s, x as i32 - 12);
                let t_sample = select(t, 19 - y as i32);
                let px = s
                    .zip(t_sample)
                    .map_or(BORDER.swap_bytes(), |(s, t)| texel(s, 7 - t));
                let at = usize::from(t) * BYTES as usize + tile(x, y, 32) * 4;
                result[at..at + 4].copy_from_slice(&px.to_le_bytes());
            }
        }
    }
    result
}

#[test]
fn nearest_wrap_modes_match_raw_console_reference() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    for (unit, s) in (0..8).map(|s| (0, s)).chain([(1, 4), (2, 5)]) {
        let name = format!("wrap{unit}s{s}");
        let root = tiny::scratch(&name);
        let project = root.join(&name);
        std::fs::create_dir_all(&project).unwrap();
        let src = root.join("wrap.v.pica");
        let shader = root.join("wrap.shbin");
        relift_cache::write_if_changed(&src, probe_shader(unit).as_bytes()).unwrap();
        let out = relift_proc::command(tiny::picasso())
            .arg("-o")
            .arg(&shader)
            .arg(&src)
            .output()
            .unwrap();
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
        let kind = Kind::Wrap(unit, s);
        let list = command_list(&std::fs::read(shader).unwrap(), kind);
        let source = root.join(format!("{name}.3dsx"));
        relift_cache::write_if_changed(&source, &program(&list, kind)).unwrap();
        let cache = root.join("cache");
        let c = cache.to_str().unwrap();
        let out = tiny::relift(
            &project,
            &["--cache-dir", c, "import", source.to_str().unwrap()],
        );
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
        let out = tiny::relift(&project, &["--cache-dir", c, "-j", "4", "build"]);
        let err = String::from_utf8_lossy(&out.stderr);
        assert!(
            out.status.success() && err.contains(", 0 not lifted"),
            "{err}"
        );
        let host = cache.join("projects").join(&name).join("build/host");
        let raw = root.join("wrap.raw");
        let out =
            relift_proc::command(host.join(format!("{name}{}", std::env::consts::EXE_SUFFIX)))
                .args(["--headless", "--debug-out"])
                .arg(&raw)
                .output()
                .unwrap();
        let err = String::from_utf8_lossy(&out.stderr);
        if err.contains("no Vulkan device") && std::env::var_os("RELIFT_VK_REQUIRE").is_none() {
            relift_build::skip_test("no Vulkan device");
            return;
        }
        assert!(
            out.status.success() && err.contains("8 draws, 16 triangles, 0 not drawn"),
            "{name}: {err}"
        );
        let got = std::fs::read(raw).unwrap();
        assert!(got == expected(s), "{name}: raw RGBA8 capture differs");
    }
}
