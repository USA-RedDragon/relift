use relift_gpu_nv::translate::{HostProfile, Options, WarpPath, translate_with};

fn main() {
    let mut o = Options::default();
    let mut no_fma = false;
    let mut hmma_staged = false;
    let mut no_coop = false;
    let mut flush_fix = None;
    let mut no_xfb_host = false;
    let mut gs_pass = false;
    let mut raw = std::env::args().peekable();
    let mut kept = Vec::new();
    while let Some(a) = raw.next() {
        if a == "--flush-fix" {
            flush_fix = raw.next().and_then(|v| v.parse::<u8>().ok());
        } else if a == "--trace" {
            let spec = raw.next().unwrap_or_default();
            o.trace = Some(
                relift_gpu_nv::translate::Trace::parse(&spec).unwrap_or_else(|e| panic!("{e}")),
            );
        } else if a == "--debug-info" {
            o.debug_info = true;
        } else if a == "--gs-input" {
            let name = raw.next().unwrap_or_default();
            use relift_gpu_nv::translate::GsInput;
            o.pipeline.gs_input = match name.as_str() {
                "points" => GsInput::Points,
                "lines" => GsInput::Lines,
                "triangles" => GsInput::Triangles,
                "lines-adjacency" => GsInput::LinesAdjacency,
                "triangles-adjacency" => GsInput::TrianglesAdjacency,
                _ => panic!(
                    "--gs-input {name}: points, lines, lines-adjacency or triangles-adjacency"
                ),
            };
        } else if a == "--gs-compute" {
            o.gs_compute = true;
        } else if a == "--vs-stash" {
            o.vs_stash = true;
        } else if a == "--gs-pass" {
            gs_pass = true;
        } else if a == "--xfb-memory" {
            no_xfb_host = true;
        } else if a == "--xfb" {
            let v = raw.next().expect("--xfb <stride>:<select byte>,...");
            let (stride, sel) = v.split_once(':').expect("--xfb <stride>:<select byte>,...");
            let attr = sel
                .split(',')
                .map(|b| b.parse::<u8>().expect("a select byte") as i8)
                .collect::<Vec<_>>();
            let n = attr.len();
            o.xfb = Some(relift_gpu_nv::translate::XfbLayout::from_glslc(
                true,
                &[relift_gpu_nv::translate::XfbGlslcBuffer {
                    stride: stride.parse().expect("a stride"),
                    stream: 0,
                    attr,
                    first: vec![0; n],
                    ncomp: vec![1; n],
                }],
            ));
        } else if a == "--uniform-texel-buffers" {
            o.uniform_texel_buffers = true;
        } else if a == "--no-bit-reverse-idiom" {
            o.no_bit_reverse_idiom = true;
        } else if a == "--no-coop-hmma" {
            no_coop = true;
        } else {
            kept.push(a);
        }
    }
    let args: Vec<String> = kept
        .into_iter()
        .filter(|a| {
            let flag = a == "--exact-mufu";
            o.exact_mufu |= flag;
            let native = a == "--native-math";
            if native {
                o.math = relift_gpu_nv::translate::Math::Native;
            }
            let unfused = a == "--no-fused-fma";
            no_fma |= unfused;
            let staged = a == "--hmma-staged";
            hmma_staged |= staged;
            !flag && !unfused && !staged && !native
        })
        .collect();
    let b = std::fs::read(&args[1]).unwrap_or_else(|e| panic!("{}: {e}", args[1]));
    let p = relift_gpu_sm86::program::parse(&b);
    let host = match args.get(3) {
        Some(n) if n.ends_with(".json") => {
            let text = std::fs::read_to_string(n).unwrap_or_else(|e| panic!("{n}: {e}"));
            let caps = relift_gpu_nv::translate::DeviceCaps::from_json(&text)
                .unwrap_or_else(|e| panic!("{n}: {e}"));
            HostProfile::from_device("device", &caps)
        }
        Some(n) => HostProfile::preset(n).unwrap_or_else(|| panic!("no host preset {n}")),
        None => HostProfile::default(),
    };
    o.host = host;
    o.host.rdna_wide = args.iter().any(|a| a == "--rdna-wide");
    o.host.rdna_exact = args.iter().any(|a| a == "--rdna-exact");
    o.host.rdna_wmma =
        (args.iter().any(|a| a == "--rdna-wmma") || o.host.rdna_wide || o.host.rdna_exact)
            && !no_coop;
    o.host.native_f16 |= args.iter().any(|a| a == "--probe-half");
    o.host.transform_feedback &= !no_xfb_host;
    o.host.fused_fma &= !no_fma;
    o.host.hmma_staged |= hmma_staged;
    o.host.coop_hmma &= !no_coop;
    if let Some(f) = flush_fix {
        o.host.denorm = relift_gpu_nv::translate::Denorm::Unknown;
        o.host.denorm_preserve_mode = false;
        o.host.flush_fix = Some(f);
    }
    if gs_pass {
        let sph = p.sph.as_ref().expect("a program with an SPH");
        match relift_gpu_nv::translate::gs_pass_vertex(&sph.words, &o.host) {
            Ok(w) => {
                let bytes: Vec<u8> = w.iter().flat_map(|w| w.to_le_bytes()).collect();
                if let Some(out) = args.get(2) {
                    relift_cache::write_if_changed(std::path::Path::new(out), &bytes)
                        .unwrap_or_else(|e| panic!("{out}: {e}"));
                }
                println!("ok pass vertex");
            }
            Err(e) => println!("unsupported {}", e.0),
        }
        return;
    }
    match translate_with(&p, &o) {
        Ok(s) => {
            let bytes: Vec<u8> = s.spirv.iter().flat_map(|w| w.to_le_bytes()).collect();
            if let Some(out) = args.get(2) {
                relift_cache::write_if_changed(std::path::Path::new(out), &bytes)
                    .unwrap_or_else(|e| panic!("{out}: {e}"));
            }
            let report = &s.interface.host;
            let subgroup = if report.warp_ops == 0 {
                0
            } else if report.check_warp32 || report.warp == WarpPath::Subgroup {
                32
            } else if report.warp == WarpPath::Cluster {
                o.host.compute_subgroup.unwrap_or(o.host.subgroup_sizes.0)
            } else {
                0
            };
            println!(
                "ok {:?} {:?} subgroup_width={subgroup}",
                s.stage, s.interface
            );
        }
        Err(e) => println!("unsupported {e}"),
    }
}
