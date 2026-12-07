//! `dis <program.bin>...`: prints an SM53 program's stage and each
//! instruction in envydis's spelling (the text form), one per line with its
//! code offset. A program file is the code header, the SPH and the code, or
//! (as a build's `shaders/programs` holds it, carved) the SPH and the code.

fn main() {
    for path in std::env::args().skip(1) {
        let b = std::fs::read(&path).unwrap_or_else(|e| panic!("{path}: {e}"));
        let p = relift_gpu_sm53::Program::parse(&b).or_else(|_| {
            let mut whole = relift_gpu_sm53::program::CODE_MAGIC.to_le_bytes().to_vec();
            whole.resize(relift_gpu_sm53::program::CODE_HEADER_LEN, 0);
            whole.extend_from_slice(&b);
            relift_gpu_sm53::Program::parse(&whole)
        });
        let p = p.unwrap_or_else(|e| panic!("{path}: {e:?}"));
        println!("{path}: {:?}, {} code bytes", p.stage(), p.code.len());
        for s in relift_gpu_sm53::bundle::slots(&p.code) {
            match relift_gpu_sm53::Inst::decode(s.word, s.at) {
                Some(i) => println!("{:5x}  {i}", s.at),
                None => println!("{:5x}  ??? {:016x}", s.at, s.word),
            }
        }
    }
}
