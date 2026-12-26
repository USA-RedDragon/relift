//! Loads a decrypted XEX and prints what discovery found: `lift FILE.xex`.
fn main() {
    let path = std::env::args().nth(1).expect("a XEX path");
    let p = relift_xbox360::program::Program::load(&std::fs::read(path).expect("reads"))
        .expect("a decrypted XEX");
    let im = &p.image;
    println!(
        "base {:#x} size {:#x} entry {:#x} stack {:#x} tls {:?}",
        im.base,
        im.size,
        im.entry,
        p.stack_size(),
        im.tls
    );
    for i in &im.imports {
        println!(
            "import {:#x} {:?} {} {}",
            i.address, i.kind, i.library, i.ordinal
        );
    }
    for s in &im.sections {
        println!(
            "section {} {:#x} {:#x} exec {} write {}",
            s.name, s.addr, s.size, s.exec, s.write
        );
    }
    println!("pdata {}", im.functions.len());
    for h in &p.helpers {
        println!("helper {:#x} {}", h.addr, h.name());
    }
    let l = relift_xbox360::program::lift(&p);
    println!(
        "functions {} lifted {} failed {} data {} unresolved {} outside {}",
        l.functions,
        l.lifted,
        l.failed.len(),
        l.data_entries,
        l.unresolved.len(),
        l.outside.len()
    );
    for f in l.failed.iter().take(20) {
        println!("fail {:#x} {}", f.0, f.1);
    }
    for (f, t) in l.unresolved.iter().take(20) {
        println!("unresolved in {f:#x}: {t:?}");
    }
}
