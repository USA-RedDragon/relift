//! Generate the host translation unit from matching wasm-bindgen --target web outputs.

fn main() -> Result<(), String> {
    let args: Vec<_> = std::env::args_os().skip(1).collect();
    let [module, glue, out] = args.as_slice() else {
        return Err("usage: bindgen module_bg.wasm module.js imports.c".into());
    };
    let bytes = std::fs::read(module).map_err(|e| e.to_string())?;
    let js = std::fs::read_to_string(glue).map_err(|e| e.to_string())?;
    let shims = relift_wasm::bindgen::generate(&bytes, &js)?;
    relift_cache::write_if_changed(std::path::Path::new(out), shims.c.as_bytes())
        .map_err(|e| e.to_string())?;
    println!(
        "{} shims, {} unsupported adapters",
        shims.c.matches("RL_LIFTED(").count(),
        shims.unsupported.len()
    );
    for name in shims.unsupported {
        println!("unsupported {name}");
    }
    Ok(())
}
