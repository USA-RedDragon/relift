//! Lifts a decrypted XEX to C and writes the load image beside it, for a
//! hand-built run: `emit FILE.xex OUTDIR` writes OUTDIR/*.c, *.h and
//! OUTDIR/NAME.rlx3 (link the C with the runtime's core, ppc and x360
//! libraries and `tests/harness.c`, then run the binary on NAME.rlx3).
fn main() {
    let mut args = std::env::args().skip(1);
    let path = args.next().expect("a XEX path");
    let out = std::path::PathBuf::from(args.next().expect("an output folder"));
    let p = relift_xbox360::program::Program::load(&std::fs::read(&path).expect("reads the XEX"))
        .expect("a decrypted XEX");
    let l = relift_xbox360::program::lift(&p);
    assert!(l.failed.is_empty(), "{:?}", l.failed);
    assert!(l.unresolved.is_empty(), "{:?}", l.unresolved);
    std::fs::create_dir_all(&out).expect("makes the output folder");
    for f in &l.output.files {
        relift_cache::write_if_changed(&out.join(&f.name), f.text.as_bytes())
            .expect("writes the C");
    }
    let name = std::path::Path::new(&path)
        .file_stem()
        .expect("a file name")
        .to_string_lossy()
        .into_owned();
    relift_cache::write_if_changed(&out.join(format!("{name}.rlx3")), &p.to_image())
        .expect("writes the image");
    println!("{} functions, {} instructions", l.functions, l.lifted);
}
