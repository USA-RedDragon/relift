//! Authored ordinary programs paired with the exact conditional reader.
use relift_gpu_amdgpu::lower::Options;
use relift_orbis_stage::fast_aot::PixelBinding;

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|w| w.to_le_bytes()).collect()
}

fn array(name: &str, words: &[u32]) {
    println!("static const uint32_t {name}[] = {{");
    for word in words {
        println!("0x{word:08x}u,");
    }
    println!("}};");
}

fn fixture(name: &str, count: u32, flat: u32) {
    let mut code = Vec::new();
    let mut channels = [0u32; 4];
    let mut controls = Vec::new();
    let mut exports = vec![[0xf8000941, 0], [0xf80008cf, 0x03020100]];
    if count == 0 {
        code.extend([0x7e0002f2, 0x7e020280, 0x7e0402f2, 0xf800180f, 0x02010100]);
    } else {
        code.push(0xbefc0300);
        for n in 0..count {
            let chan = n % 4;
            channels[n as usize / 8] |= 1 << (4 * (n % 8) + chan);
            controls.push(n | (((flat >> n) & 1) << 10));
            exports.push([0xf800020f | (n << 4), 0x03020100]);
            if flat != 0 {
                code.push(0xc8020002);
            } else {
                let dst = if count == 2 { 2 } else { 2 + n };
                let word = 0xc8000000 | (dst << 18) | (n << 10) | (chan << 8);
                code.extend([word, word | 0x10001]);
            }
        }
        let src = if flat != 0 {
            0
        } else if count == 2 {
            2
        } else {
            count + 1
        };
        let export = if name == "alternate" { 2 } else { src };
        code.extend([0xf800180f, export * 0x01010101]);
    }
    code.extend([0xbf810000, 0x12345678]);
    let mut h = [0; 48];
    h[..2].copy_from_slice(&[0x34333231, 24]);
    h[6] = 72;
    h[8] = 112;
    h[16..18].copy_from_slice(&[192, 4 * code.len() as u32]);
    h[22..24].copy_from_slice(&[0x06010000, 4]);
    let addr = 2 * u32::from(count != 0);
    h[24..36].copy_from_slice(&[
        0x1c4, 0, 0x1c5, 9, 0x1b3, addr, 0x1b4, addr, 0x1b6, count, 0x1b8, 0,
    ]);
    h[36..44].copy_from_slice(&[8, 0, 9, 0, 10, 0xc0000, 11, 0]);
    let p = PixelBinding::compile(&bytes(&h), &bytes(&code)).unwrap();
    let mut key = [0; 13];
    let config = if count == 0 { 128 } else { 2 * (count - 1) };
    let (reader, scratch, publication) = if count == 0 {
        (Options::fast_commit_reader(1, false, 0).unwrap(), 7696, 901)
    } else {
        let links = Options::fast_links(
            if count > 9 { 3 } else { 2 },
            [1, 4, 0, config],
            &exports,
            channels,
            flat,
            &controls,
            false,
        )
        .unwrap();
        key[..9].copy_from_slice(&links.key());
        if let Some(ext) = links.extension() {
            key[9..].copy_from_slice(&ext);
        }
        (links.reader(), links.scratch_words(), links.words())
    };
    for (suffix, words) in [
        ("header", p.header()),
        ("payload", p.payload()),
        ("code", p.reachable()),
        ("fragment", p.fragment()),
        ("reader", reader.as_slice()),
        ("key", key.as_slice()),
    ] {
        array(&format!("{name}_{suffix}"), words);
    }
    let k = p.key();
    println!("static const fixture {name} = {{");
    println!(".pixel = {{.code = {name}_code, .code_bytes = sizeof {name}_code,");
    println!(".spv = {name}_fragment, .spv_bytes = sizeof {name}_fragment,");
    println!(
        ".stage = 1, .user_sgprs = {}, .wave_size = {},",
        k.users, k.wave
    );
    println!(".rsrc1_mode = {}, .ps_input_addr = {},", k.mode, k.inputs);
    println!(
        ".color_format = {}, .depth_format = {},",
        k.colour, k.depth_format
    );
    println!(".requirements = {} }},", k.requirements);
    println!(".header = {{ {name}_header, sizeof {name}_header / 4 }},");
    println!(".payload = {{ {name}_payload, sizeof {name}_payload / 4 }},");
    println!(".reader = {{ {name}_reader, sizeof {name}_reader / 4 }},");
    println!(".key = {name}_key, .scratch = {scratch}, .publication = {publication},");
    println!(".config = {config}, .inputs = {count}, .flat = {flat} }};");
}

fn main() {
    fixture("plain", 0, 0);
    fixture("flat", 1, 1);
    fixture("smooth", 1, 0);
    fixture("rewrite", 2, 0);
    fixture("triple", 3, 0);
    fixture("nine", 9, 0);
    fixture("alternate", 9, 0);
    fixture("ten", 10, 0);
    fixture("wide", 31, 0);
}
