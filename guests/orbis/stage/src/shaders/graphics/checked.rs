use super::{BTreeMap, BoxError, Catalog, Options, Stage, Variant, graphics_reachable};
use relift_gpu_amdgpu::lower::CheckedSite;
use std::fmt::Write;

impl Catalog {
    pub(super) fn checked_pixel(
        &mut self,
        sh: &BTreeMap<u32, u32>,
        ctx: &BTreeMap<u32, u32>,
        pc: u64,
        data: &[u8],
    ) -> Result<(), String> {
        let (&mode, &rsrc) = sh.get(&10).zip(sh.get(&11)).ok_or("registers")?;
        super::super::ordinary_launch(mode, rsrc)?;
        let users = ((rsrc >> 1) & 31) | ((rsrc >> 22) & 32);
        let control = *ctx.get(&0x1b6).ok_or("control")?;
        let inputs = *ctx.get(&0x1b4).ok_or("inputs")?;
        let colour = *ctx.get(&0x1c5).ok_or("colour")?;
        if sh.get(&8) != Some(&0)
            || sh.get(&9) != Some(&0)
            || !(2..=32).contains(&users)
            || mode & 0x8ff000 != 0xc0000
            || control & !0x803f != 0
            || ctx.get(&0x1b3) != Some(&inputs)
            || ctx.get(&0x1c4) != Some(&0)
            || ctx.get(&0x1b8).is_none_or(|b| b & !(1 << 24) != 0)
        {
            return Err("launch".into());
        }
        let (code, _) = graphics_reachable(data)?;
        let mut options = Options::graphics(Stage::Pixel, users, inputs);
        options.float_mode = 0xc0;
        options.ieee = false;
        options.color_format = colour;
        options.wave64 = control & 0x8000 == 0;
        const DX10_CLAMP: u32 = 1 << 13;
        let (mode, clamp) = super::pixel_key(mode, DX10_CLAMP);
        options.dx10_clamp = clamp;
        let (module, sites) =
            CheckedSite::lower_catalog(&code, &options).map_err(|e| e.to_string())?;
        let key = Variant {
            stage: 1,
            code,
            users,
            mode,
            inputs,
            colour,
            depth_format: 0,
            wave: if options.wave64 { 64 } else { 32 },
            requirements: DX10_CLAMP,
            raw_quads: 0,
            raw: None,
            indirect: None,
            multiplier: None,
            tables: None,
        };
        self.record_sites(key, pc, module, None, Some(sites));
        Ok(())
    }
}

fn checksum(header_and_sites: &[u32], module: &[u32]) -> u64 {
    header_and_sites
        .iter()
        .chain(module)
        .flat_map(|w| w.to_le_bytes())
        .fold(0xcbf2_9ce4_8422_2325, |sum, b| {
            (sum ^ u64::from(b)).wrapping_mul(0x100_0000_01b3)
        })
}

fn encode(sites: &[CheckedSite], module: &[u32]) -> Result<Vec<u32>, BoxError> {
    if sites.len() > CheckedSite::LIMIT {
        return Err("checked site limit".into());
    }
    table(1, sites, module)
}

fn encode_batch(sites: &[CheckedSite], module: &[u32]) -> Result<Vec<u32>, BoxError> {
    if !(CheckedSite::LIMIT + 1..=CheckedSite::BATCH_LIMIT).contains(&sites.len()) {
        return Err("checked site limit".into());
    }
    table(2, sites, module)
}

fn table(version: u32, sites: &[CheckedSite], module: &[u32]) -> Result<Vec<u32>, BoxError> {
    let mut data = vec![version, sites.len() as u32, 0, u32::try_from(module.len())?];
    for site in sites {
        data.extend([site.root, site.offset, site.words]);
    }
    let sum = checksum(&data, module);
    data.extend([sum as u32, (sum >> 32) as u32]);
    Ok(data)
}

pub(super) fn emit(
    c: &mut String,
    row: usize,
    key: &Variant,
    sites: &[CheckedSite],
    module: &[u32],
) -> Result<String, BoxError> {
    write!(c, "static const uint32_t ps_checked{row}[] = {{")?;
    let data = if sites.len() > CheckedSite::LIMIT {
        encode_batch(sites, module)?
    } else {
        encode(sites, module)?
    };
    let mut profile = String::new();
    if let [site] = sites
        && matches!(key.inputs, 2 | 0x302)
        && site.scalar_color(&key.code, key.colour)
    {
        let mut words = vec![
            1,
            15,
            u32::from(key.stage),
            key.users,
            key.mode,
            key.inputs,
            key.colour,
            key.depth_format,
            key.wave,
            key.requirements,
            u32::try_from(key.code.len())?,
        ];
        words.extend_from_slice(&data);
        words.extend_from_slice(&key.code);
        let binding = checksum(&words, module);
        write!(
            profile,
            ", .profile = 1, .color_mask = 15, .binding = {binding}ull"
        )?;
    }
    for word in data {
        write!(c, " {word}u,")?;
    }
    writeln!(c, " }};")?;
    writeln!(
        c,
        "static rl_orbis_checked_pixel ps_sites{row} = {{ .data = ps_checked{row}, .words = sizeof ps_checked{row} / sizeof(uint32_t){profile} }};"
    )?;
    Ok(format!(", .checked = &ps_sites{row}"))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn decode<'a>(data: &'a [u32], module: &[u32]) -> Option<&'a [[u32; 3]]> {
        let (&[1, count, 0, len], tail) = data.split_first_chunk::<4>()? else {
            return None;
        };
        let (body, &[lo, hi]) = tail.split_last_chunk::<2>()?;
        let (sites, rest) = body.as_chunks::<3>();
        let sum = checksum(&data[..data.len() - 2], module);
        (count as usize <= CheckedSite::LIMIT
            && count as usize == sites.len()
            && rest.is_empty()
            && len as usize == module.len()
            && sum == (u64::from(lo) | (u64::from(hi) << 32)))
            .then_some(sites)
    }

    #[test]
    fn checked_row_legacy_bytes() {
        let key = Variant {
            stage: 1,
            code: vec![0xbf81_0000],
            users: 2,
            mode: 0xc0000,
            inputs: 2,
            colour: 4,
            depth_format: 0,
            wave: 64,
            requirements: 0,
            raw_quads: 0,
            raw: None,
            indirect: None,
            multiplier: None,
            tables: None,
        };
        let mut catalog = Catalog::default();
        catalog.record(key, 256, vec![0x0723_0203, 0x10000, 0, 1, 0], None);
        let mut source = String::new();
        catalog.emit(&mut source).unwrap();
        assert_eq!(
            source,
            concat!(
                "static const uint32_t ps_code0[] = {\n0xbf810000,\n};\n",
                "static const uint32_t ps_spv0[] = {\n",
                "0x07230203,0x00010000,0x00000000,0x00000001,0x00000000,\n};\n",
                "static const rl_orbis_graphics graphics[] = {\n",
                "    { .code = ps_code0, .code_bytes = sizeof ps_code0, ",
                ".spv = ps_spv0, .spv_bytes = sizeof ps_spv0, .stage = 1, .user_sgprs = 2, ",
                ".rsrc1_mode = 0xc0000, .ps_input_addr = 0x2, .color_format = 4, .wave_size = 64, ",
                ".source = 0x100ull, .requirements = 0 },\n};\n"
            )
        );
    }

    #[test]
    fn checked_large_catalog() {
        let sh = BTreeMap::from([(8, 0), (9, 0), (10, 0xc0000), (11, 4)]);
        let ctx = BTreeMap::from([
            (0x1b3, 0x302),
            (0x1b4, 0x302),
            (0x1b6, 1),
            (0x1b8, 0),
            (0x1c4, 0),
            (0x1c5, 9),
        ]);
        let mut code = Vec::new();
        for i in 0..34u32 {
            code.extend([0xf400_0100 + (i << 6), 0xfa00_0000 + i * 4]);
        }
        code.extend([
            0xbf8c_c07f,
            0x7e08_0225,
            0xf800_180f,
            0x0404_0404,
            0xbf81_0000,
        ]);
        let data = code
            .into_iter()
            .flat_map(u32::to_le_bytes)
            .collect::<Vec<_>>();
        let mut catalog = Catalog::default();
        catalog.checked_pixel(&sh, &ctx, 256, &data).unwrap();
        let mut source = String::new();
        catalog.emit(&mut source).unwrap();
        assert!(source.contains("ps_checked0[] = { 2u, 34u, 0u,"));
    }

    #[test]
    fn checked_batch_row() {
        let module = [0x0723_0203, 0x10000, 0, 1, 0];
        let site = CheckedSite {
            root: 0,
            offset: 0x3ffc,
            words: 1,
        };
        let sites = vec![site; 385];
        assert!(encode_batch(&sites[..33], &module).is_err());
        assert!(encode_batch(&sites, &module).is_err());
        for (n, sum) in [(34, 0x2e5a_3cef_213b_219bu64), (384, 0xae3d_1917_8e43_c02e)] {
            let data = encode_batch(&sites[..n], &module).unwrap();
            assert_eq!(&data[..4], &[2, n as u32, 0, 5]);
            assert_eq!(&data[4 + 3 * n..], &[sum as u32, (sum >> 32) as u32]);
        }
    }

    #[test]
    fn checked_row_format() {
        let mut module = [0x0723_0203, 0x10000, 0, 1, 0];
        let site = CheckedSite {
            root: 0,
            offset: 0x3ffc,
            words: 1,
        };
        for (n, sum) in [
            (0, 0x6ba9_321d_0205_b776u64),
            (1, 0x1cc6_07cc_1b3e_f473),
            (CheckedSite::LIMIT, 0x437f_bad0_c9dc_3093),
        ] {
            let mut data = encode(&vec![site; n], &module).unwrap();
            assert_eq!(decode(&data, &module).unwrap(), vec![[0, 0x3ffc, 1]; n]);
            assert_eq!(&data[4 + 3 * n..], &[sum as u32, (sum >> 32) as u32]);
            module[2] += 1;
            assert!(decode(&data, &module).is_none());
            module[2] -= 1;
            for i in 0..data.len() {
                assert!(decode(&data[..i], &module).is_none());
                data[i] ^= 1;
                assert!(decode(&data, &module).is_none());
                data[i] ^= 1;
            }
        }
        assert!(encode(&[site; CheckedSite::LIMIT + 1], &module).is_err());
    }
}
