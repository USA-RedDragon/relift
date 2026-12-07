//! `r700dis <file.gsh> [out-dir]`: lists each shader of a GFD file in the
//! GX2 assembler's spelling and, with an output folder, writes each
//! translation as `vs<i>.spv` / `ps<i>.spv` there.

use relift_gpu_r700::{Options, decode, gfd, listing, translate};

fn spv_bytes(w: &[u32]) -> Vec<u8> {
    w.iter().flat_map(|x| x.to_le_bytes()).collect()
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let Some(path) = args.get(1) else {
        eprintln!("usage: r700dis <file.gsh> [out-dir]");
        std::process::exit(2);
    };
    let bytes = std::fs::read(path).expect("read the GFD file");
    let f = gfd::parse(&bytes).expect("parse the GFD file");
    let mut out: Vec<(String, Vec<u8>)> = Vec::new();
    for (i, vs) in f.vertex_shaders.iter().enumerate() {
        let p = decode(&vs.program).expect("decode the vertex shader");
        println!("; vertex shader {i}\n{}", listing(&p));
        match translate(&p, &Options::vertex(vs)) {
            Ok(w) => out.push((format!("vs{i}.spv"), spv_bytes(&w))),
            Err(e) => eprintln!("vertex shader {i}: {e}"),
        }
    }
    for (i, ps) in f.pixel_shaders.iter().enumerate() {
        let p = decode(&ps.program).expect("decode the pixel shader");
        println!("; pixel shader {i}\n{}", listing(&p));
        match translate(&p, &Options::pixel(ps)) {
            Ok(w) => out.push((format!("ps{i}.spv"), spv_bytes(&w))),
            Err(e) => eprintln!("pixel shader {i}: {e}"),
        }
    }
    if let Some(dir) = args.get(2) {
        for (name, b) in out {
            let p = std::path::Path::new(dir).join(name);
            relift_cache::write_if_changed(&p, &b).expect("write the SPIR-V");
        }
    }
}
