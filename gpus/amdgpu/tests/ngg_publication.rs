use relift_gpu_amdgpu::{Isa, cfg::Graph, lower::analyze_ngg_paths};

const WRITE: u32 = 0xd8340000;
const READ: u32 = 0xd8d80000;
const FENCE: u32 = 0xbf8a0000;
const WAIT: u32 = 0xbf8cc07f;
const END: u32 = 0xbf810000;
const ALLOC: u32 = 0xbf900009;
const PAYLOAD: &str = "NGG LDS payload unproved";
const REPACK: &str = "NGG LDS/repack unproved";

fn stop(body: &[u32]) -> String {
    let mut words = body.to_vec();
    words.extend([ALLOC, 0xf8000941, 0, 0xf80008cf, 0x0d0c0b0a, END]);
    analyze_ngg_paths(&Graph::decode(Isa::Ps5, &words).unwrap(), 4)
}

#[test]
fn ngg_publication_guarded_writer() {
    let mut words = vec![0xbefe03c1, 0xbf850003, WRITE, 0x50a, WAIT, FENCE];
    words.extend([READ, 0x0c00000a, WAIT]);
    assert_eq!(stop(&words), PAYLOAD);
    words.extend([FENCE, WRITE, 0xc0a, WAIT, FENCE, READ, 0x0d00000a, WAIT]);
    assert_eq!(stop(&words), PAYLOAD);
}

#[test]
fn ngg_publication_requires_every_writer_to_wait() {
    for wait in [0xbf800000, WAIT | 0x100, WAIT | 0x80, 0xbf850001] {
        assert_eq!(stop(&[WRITE, 0x50a, wait, FENCE, READ, 0, WAIT]), REPACK);
    }
    assert_eq!(
        stop(&[WRITE, 0, 0xbf850001, WAIT, FENCE, READ, 0, WAIT]),
        REPACK
    );
    assert_eq!(
        stop(&[WRITE, 0, WAIT, WRITE, 0, FENCE, READ, 0, WAIT]),
        REPACK
    );
    assert_eq!(stop(&[WRITE, 0, WAIT, FENCE, READ, 0]), REPACK);
}

#[test]
fn ngg_publication_requires_common_barrier_sites() {
    for middle in [
        vec![0xbf850001, FENCE],
        vec![0xbf850002, FENCE, 0xbf820001, FENCE],
        vec![0xbf850001, END, FENCE],
        vec![FENCE, 0xbf85fffe],
        vec![FENCE, 0xbf850002, WRITE, 0, WAIT],
        vec![FENCE, ALLOC],
        vec![FENCE, 0xbf850003],
    ] {
        let mut words = vec![WRITE, 0, WAIT];
        words.extend(middle);
        words.extend([READ, 0, WAIT]);
        assert_eq!(stop(&words), REPACK);
    }
    assert_eq!(
        stop(&[WRITE | 0x20000, 0, WAIT, FENCE, READ, 0, WAIT]),
        "NGG guest-visible store"
    );
}
