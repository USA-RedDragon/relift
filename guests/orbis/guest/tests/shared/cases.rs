use super::{Program, discover, file};
use relift_orbis::{Discovered, lift::Emission};
use std::collections::{BTreeMap, BTreeSet};

fn suffixes() -> Program {
    let mut code = vec![0x89, 0xf6, 0x48, 0x8d, 0x0d];
    code.extend((0x4000i32 - 9).to_le_bytes());
    code.extend([0x48, 0x63, 0x04, 0xb1, 0x48, 0x01, 0xc8, 0xff, 0xe0]);
    for _ in 0..128 {
        code.extend([0x83, 0xc2, 1]);
    }
    code.push(0xe8);
    code.extend((512i32 - 407).to_le_bytes());
    code.extend([0x89, 0xd0, 0xc3]);
    code.resize(512, 0xc3);
    code.extend([0x0f, 0x05, 0xc3]);
    let data = (0..16i32)
        .map(|i| 18 + i * 3)
        .chain([410, 19])
        .flat_map(|i| (i - 0x4000).to_le_bytes())
        .collect::<Vec<_>>();
    Program::parse(&file(code, &data, &[(0, 410), (512, 3)], true)).unwrap()
}

type Files = BTreeMap<String, (String, Vec<(u64, String)>)>;
fn emit(d: &Discovered, p: &Program, share: Option<&BTreeSet<u64>>) -> Files {
    let mut files = BTreeMap::new();
    let mut save = |f: relift_emit::File| {
        assert!(files.insert(f.name, (f.text, f.fns)).is_none());
    };
    assert_eq!(
        d.emit_configured(p, false, None, "orbis", Emission { share }, &mut save),
        0
    );
    files
}

#[test]
fn continuation_sharing_preserves_dispatch() {
    let p = suffixes();
    let d = discover(&p);
    assert_eq!(d.layout.functions.len(), 18);
    let all = d.layout.functions.keys().copied().collect();
    let full = emit(&d, &p, None);
    let mut ordinary = BTreeMap::new();
    d.emit_c(&p, false, None, &mut |f| {
        ordinary.insert(f.name, (f.text, f.fns));
    });
    assert_eq!(ordinary, full);
    assert_eq!(full, emit(&d, &p, Some(&BTreeSet::new())));
    let shared = emit(&d, &p, Some(&all));
    assert_eq!(full["unit.c"], shared["unit.c"]);
    let size = |files: &Files| files.values().map(|(s, _)| s.len()).sum::<usize>();
    assert!(size(&shared) < size(&full));
    for (mode, files, count) in [("full", full, 16), ("shared", shared, 1)] {
        assert_eq!(
            files
                .values()
                .map(|(s, _)| s.matches("L_80003f:").count())
                .sum::<usize>(),
            count
        );
        if std::env::var_os("RELIFT_TEST_CONTINUATIONS").is_some() {
            for (name, (text, _)) in files {
                println!(
                    "source={}",
                    serde_json::to_string(&(mode, name, text)).unwrap()
                );
            }
        }
    }
}

#[test]
fn incompatible_copies_remain_standalone() {
    let p = suffixes();
    let first = p.entry() + 18;
    let second = first + 3;
    for case in 0..4 {
        let mut d = discover(&p);
        let fe = relift_orbis::frontend(&p, false);
        let member = d.layout.functions.get_mut(&second).unwrap();
        match case {
            0 => {
                member.pads.insert(second);
            }
            1 => {
                member.tables.insert(second, vec![second]);
            }
            2 => {
                let mut f = member.lift(&fe, &d.module);
                f.insts.remove(&(second + 3));
                *member = relift_analyze::Outline::of(&f, 1);
            }
            _ => member.kind = relift_analyze::EntryKind::Called,
        }
        assert_eq!(
            emit(&d, &p, None),
            emit(&d, &p, Some(&BTreeSet::from([first, second])))
        );
    }
}

#[derive(Default)]
struct Inputs(std::sync::Mutex<Vec<Vec<u8>>>);
impl relift_emit::Store for Inputs {
    fn key(&self, input: &[u8]) -> relift_emit::Key {
        let mut inputs = self.0.lock().unwrap();
        inputs.push(input.to_vec());
        let mut key = [0; 32];
        key[..8].copy_from_slice(&(inputs.len() as u64).to_le_bytes());
        key
    }
    fn get(&self, _: &relift_emit::Key) -> Option<Vec<u8>> {
        None
    }
    fn keep(&self, _: u64, _: &relift_emit::Key, _: Vec<u8>, _: bool) {}
}

#[test]
fn overlapping_suffixes_have_one_store_input_with_every_wrapper() {
    let p = suffixes();
    let d = discover(&p);
    let a = p.entry() + 18;
    let inputs = |n: u64| {
        let share = (0..n).map(|i| a + i * 3).collect();
        let store = Inputs::default();
        d.emit_configured(
            &p,
            false,
            Some(&store),
            "orbis",
            Emission {
                share: Some(&share),
            },
            &mut |_| {},
        );
        let inputs = store.0.into_inner().unwrap();
        assert_eq!(inputs.len(), 19 - n as usize);
        inputs.into_iter().collect::<BTreeSet<_>>()
    };
    let two = inputs(2);
    let three = inputs(3);
    assert_eq!(three.difference(&two).count(), 1);
    assert_eq!(two.difference(&three).count(), 2);
}
