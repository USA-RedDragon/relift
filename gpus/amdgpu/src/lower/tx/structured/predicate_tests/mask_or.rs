use super::{LT, PREFIX, SELECT, TAIL, sample};

const GUARD: [u32; 3] = [0xbf06_8000, 0xbf85_0001, 0x7e04_0281];
const CMP: [u32; 2] = [0xd402_0018, 0x0002_0702];
const OR: u32 = 0x88ea_186a;

#[test]
fn sampled_block_predicate_or() {
    let body = [CMP[0], CMP[1], LT, OR, SELECT];
    sample(&[&PREFIX, &GUARD, &body, &TAIL]).expect("block-local predicate OR");
    let exact = [0xf09c_0f08, TAIL[1], TAIL[2]];
    sample(&[&PREFIX[..5], &PREFIX[7..], &body, &exact, &TAIL[4..]])
        .expect("exact cohort predicate OR");
}

#[test]
fn sampled_block_predicate_or_rejects_stale_pairs_and_observations() {
    let run = |body: &[u32]| sample(&[&PREFIX, &GUARD, body, &TAIL]);
    for words in [
        &[LT, OR, SELECT][..],
        &[CMP[0], CMP[1], LT, 0xbe99_0380, OR, SELECT],
        &[CMP[0], CMP[1], LT, OR, 0x7e04_026a],
        &[CMP[0], CMP[1], LT, OR, 0x7e04_026b],
        &[CMP[0], CMP[1], LT, OR, 0xbf84_0001, SELECT],
    ] {
        assert!(run(words).is_err(), "{words:x?}");
    }
    assert!(sample(&[&PREFIX, &CMP, &GUARD, &[LT, OR, SELECT], &TAIL]).is_err());
}
