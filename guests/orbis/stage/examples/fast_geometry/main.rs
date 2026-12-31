//! Emit only the fixed authored FAST point fixtures for the detached C test.

#[cfg(feature = "fast-aot-catalog")]
mod pin;

#[cfg(not(feature = "fast-aot-catalog"))]
fn main() {
    panic!("fast-aot-catalog required");
}

#[cfg(feature = "fast-aot-catalog")]
fn main() -> Result<(), String> {
    use relift_gpu_amdgpu::lower::fast_body::Pixel;
    use relift_orbis_stage::fast_aot::geometry::GeometryPin;

    const USERS: [u8; 12] = [10, 0, 1, 2, 4, 5, 6, 7, 11, 8, 12, 9];
    const LINK: Pixel<'static> = Pixel {
        channels: [1, 0, 0, 0],
        flat: 1,
        controls: &[0x400],
        provoking_last: false,
    };

    /// Joined compiler load arm, plus a complete relative header and nested table.
    fn input(params: u32) -> (Vec<u8>, Vec<u8>) {
        let mut words = vec![
            0xbefe0481,
            0xbf850003,
            0xd8340000,
            0x00000500,
            0xbf8cc07f,
            0xbf8a0000,
            0xbefe0400,
            0xd8d80000,
            0x06000000,
            0xbf8cc07f,
            0xbf85001b + 2 * params,
            0xbf860010,
            0xbe8c0304,
            0xbe8d0305,
            0xbe8e0306,
            0xbe8f0307,
            0xe8001000 | (22 << 19),
            0x80030e01,
            0xe0301004,
            0x80030f01,
            0xbf8c3f71,
            0x7e14030e,
            0xbf8c3f70,
            0x7e16030f,
            0xf4000502,
            0xfa000014,
            0xbf8cc07f,
            0x7e180214,
            0x887c0802,
            0xbe820380,
            0xbf900009,
            0xbefe0309,
            0xf8000941,
            7,
            0xbf8cff0f,
            0xbefe0400,
            0xf80008cf,
            0x0c060b0a,
        ];
        for i in 0..params {
            words.extend([0xf800020f | (i << 4), 0x0c060b0a]);
        }
        words.extend([0xbf810000, 0x12345678]);
        let code: Vec<_> = words.into_iter().flat_map(u32::to_le_bytes).collect();
        let mut h = vec![0; 96];
        h[..8].copy_from_slice(b"1234\x18\0\0\0");
        h[8] = 184;
        h[24] = 72;
        h[32] = 120;
        h[40] = 208;
        h[68..72].copy_from_slice(&(code.len() as u32).to_le_bytes());
        h[88] = 20;
        h[90..93].copy_from_slice(&[2, 7, 5]);
        for (reg, value) in [
            (0x1b1u32, if params == 0 { 128 } else { 2 * (params - 1) }),
            (0x1c3, 4),
            (0x207, 0),
            (0x1c2, 1),
            (0x2d3, 128),
            (0x2e4, 0),
            (0x1ff, 128),
            (0xc8, 0),
            (0xc9, 0),
            (0x8a, 0x002c0007),
            (0x8b, 0x80018),
            (0x80, 7),
        ] {
            h.extend(reg.to_le_bytes());
            h.extend(value.to_le_bytes());
        }
        h.resize(272, 0);
        h[64..68].copy_from_slice(&272u32.to_le_bytes());
        h[192] = 76;
        h[236] = 1;
        (h, code)
    }

    use std::fmt::Write;
    let mut generated = String::new();
    for (name, tail) in [
        ("build", false),
        ("offer", false),
        ("second", true),
        ("second_offer", true),
    ] {
        let (h, mut code) = input(1);
        if tail {
            *code.last_mut().unwrap() ^= 1;
        }
        let original = GeometryPin::compile(&h, &code, &USERS, true, Some(LINK), Some(3))?;
        write!(generated, "static const rl_fast_geometry_pin gm_{name} = ").unwrap();
        pin::initializer(&mut generated, &original)?;
        generated.push_str(";\n");
    }
    print!("{generated}");
    Ok(())
}
