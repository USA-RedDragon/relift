//! Lists a SHBIN: each DVLE's settings, then the program words.
//!
//! ```sh
//! cargo run -p relift-gpu-pica --example picadis -- file.shbin [--source]
//! ```

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let Some(path) = args.get(1) else {
        eprintln!("usage: picadis file.shbin [--source]");
        std::process::exit(2);
    };
    let data = std::fs::read(path).unwrap_or_else(|e| {
        eprintln!("{path}: {e}");
        std::process::exit(1)
    });
    let sh = relift_gpu_pica::parse(&data).unwrap_or_else(|e| {
        eprintln!("{path}: {e}");
        std::process::exit(1)
    });
    if args.iter().any(|a| a == "--source") {
        match relift_gpu_pica::source(&sh) {
            Ok(s) => print!("{s}"),
            Err(e) => {
                eprintln!("{path}: {e}");
                std::process::exit(1)
            }
        }
        return;
    }
    for (n, d) in sh.dvles.iter().enumerate() {
        println!(
            "; DVLE {n}: {:?}, main {}..{}, inputs {:#06x}, outputs {:#06x}",
            d.stage, d.main, d.endmain, d.input_mask, d.output_mask
        );
        for o in &d.outputs {
            println!(";   o{} mask {:#x}: {:?}", o.reg, o.mask, o.semantic);
        }
        for u in &d.uniforms {
            println!(";   uniform {} {:#x}..{:#x}", u.name, u.start, u.end);
        }
        for c in &d.constants {
            println!(";   {c:?}");
        }
    }
    print!("{}", relift_gpu_pica::listing(&sh.program));
}
