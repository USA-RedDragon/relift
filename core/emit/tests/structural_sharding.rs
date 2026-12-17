use std::collections::BTreeMap;
use std::sync::Mutex;

use relift_emit::{File, Function, Head, Insn, Key, Options, Store, Stream, emit_reusing};
use relift_guest::Frontend;
use relift_guest::toy::{Toy, branch, word};

const CALLER: u64 = 0x1010;
const NEIGHBOR: u64 = 0x1020;
const CALLEE: u64 = 0x1050;
const PEER: u64 = 0x1060;
const UNTOUCHED: u64 = 0x1090;
const ENTRIES: [u64; 5] = [CALLER, NEIGHBOR, CALLEE, PEER, UNTOUCHED];

#[derive(Default)]
struct MemoryStore {
    // Intern exact inputs to avoid a test hash collision looking like cache reuse.
    keys: Mutex<BTreeMap<Vec<u8>, Key>>,
    outputs: Mutex<BTreeMap<Key, Vec<u8>>>,
    writes: Mutex<Vec<(u64, bool)>>,
}

impl Store for MemoryStore {
    fn key(&self, input: &[u8]) -> Key {
        let mut keys = self.keys.lock().unwrap();
        let mut next = [0; 32];
        next[..8].copy_from_slice(&(keys.len() as u64).to_le_bytes());
        *keys.entry(input.to_vec()).or_insert(next)
    }

    fn get(&self, key: &Key) -> Option<Vec<u8>> {
        self.outputs.lock().unwrap().get(key).cloned()
    }

    fn keep(&self, entry: u64, key: &Key, output: Vec<u8>, reused: bool) {
        self.outputs.lock().unwrap().insert(*key, output);
        self.writes.lock().unwrap().push((entry, reused));
    }
}

#[test]
fn explicit_group_colocates_cross_window_call_without_changing_the_untouched_window() {
    // Port the structural fixture's five entries across three windows. The
    // caller really calls the callee; the C bodies and maps are not fixtures.
    let ret = word(0x03, 0, 0);
    let code = [
        vec![branch(0x02, 0, 16), ret],
        vec![ret],
        vec![word(0x04, 0, 42), ret],
        vec![ret],
        vec![ret],
    ];
    let blocks: Vec<Vec<_>> = ENTRIES
        .iter()
        .zip(&code)
        .map(|(&entry, words)| {
            words
                .iter()
                .enumerate()
                .map(|(i, word)| {
                    let pc = entry + 4 * i as u64;
                    (
                        pc,
                        Toy.lift(word, pc).unwrap(),
                        u32::from_le_bytes(*word).into(),
                    )
                })
                .collect()
        })
        .collect();
    let fns: Vec<_> = ENTRIES
        .iter()
        .zip(&blocks)
        .map(|(&entry, blocks)| Function {
            entry,
            name: format!("F_{entry:x}"),
            guest_name: None,
            // These two apparent spans overlap the next entry, as in the Python
            // fixture. Moving them must not change the guest-order clipping point.
            span: if [CALLER, CALLEE].contains(&entry) {
                0x30
            } else {
                4
            },
            insts: blocks
                .iter()
                .map(|(pc, block, raw)| (*pc, Insn::Lifted { block, raw: *raw }))
                .collect(),
            tables: Default::default(),
            pads: Default::default(),
            guesses: Default::default(),
            entries: Default::default(),
        })
        .collect();
    let heads: Vec<_> = fns.iter().map(Head::of).collect();
    let lend = |ks: &[usize], sink: &mut dyn FnMut(usize, &Function<'_>)| {
        for &k in ks {
            sink(k, &fns[k]);
        }
    };
    let opts = Options {
        module_base: 0x1000,
        window: 0x40,
        parts: true,
        ..Options::default()
    };
    let emit = |groups: &[&[u64]], store| {
        let from = Stream {
            heads: &heads,
            lend: &lend,
            store,
        };
        let mut files = Vec::new();
        let mut sink = |f| files.push(f);
        let undefined = if groups.is_empty() {
            emit_reusing(&Toy, &from, &[], &opts, &mut |_, _| {}, &mut sink)
        } else {
            relift_emit::emit_reusing_grouped(
                &Toy,
                &from,
                &[],
                &opts,
                groups,
                &mut |_, _| {},
                &mut sink,
            )
        };
        assert_eq!(undefined, 0);
        files
    };
    let store = MemoryStore::default();
    let plain = emit(&[], Some(&store));
    let entries = |file: &File| file.fns.iter().map(|(pc, _)| *pc).collect::<Vec<_>>();
    assert_eq!(entries(file(&plain, "shard0000.c")), [CALLER, NEIGHBOR]);
    assert_eq!(entries(file(&plain, "shard0001.c")), [CALLEE, PEER]);
    assert_eq!(entries(file(&plain, "shard0002.c")), [UNTOUCHED]);
    assert!(file(&plain, "shard0000.c").text.contains("F_1050(c, mem)"));
    assert_eq!(emit(&[&[], &[0xdead]], None), plain);

    let groups: &[&[u64]] = &[&[0xdead, CALLEE, CALLER, CALLER], &[CALLEE, CALLER]];
    store.writes.lock().unwrap().clear();
    let grouped = emit(groups, Some(&store));
    let hot = file(&grouped, "hot0000.c");
    assert_eq!(entries(hot), [CALLER, CALLEE]);
    assert!(hot.text.contains("RL_TEXT RL_LIFTED(F_1010)\n{"));
    assert!(hot.text.contains("RL_TEXT RL_LIFTED(F_1050)\n{"));
    assert!(hot.text.contains("F_1050(c, mem)"));
    assert_eq!(entries(file(&grouped, "shard0000.c")), [NEIGHBOR]);
    assert_eq!(entries(file(&grouped, "shard0001.c")), [PEER]);
    assert_eq!(file(&grouped, "shard0002.c"), file(&plain, "shard0002.c"));
    assert!(
        hot.text
            .contains("{ UINT64_C(0x1010), UINT64_C(0x1010), 16u,")
    );
    assert!(
        hot.text
            .contains("{ UINT64_C(0x1050), UINT64_C(0x1050), 16u,")
    );
    let unit = &file(&grouped, "unit.c").text;
    assert!(unit.contains("&rl_unit_module_hot_map0,"));
    assert!(unit.contains("#ifdef RL_PART1_hot0000"));
    let mut laid_out: Vec<_> = grouped
        .iter()
        .filter(|f| f.name != "unit.c")
        .flat_map(entries)
        .collect();
    laid_out.sort_unstable();
    assert_eq!(laid_out, ENTRIES);
    let writes = store.writes.lock().unwrap().clone();
    assert_eq!(writes, ENTRIES.map(|pc| (pc, true)));
    assert_eq!(emit(groups, None), grouped);
}

fn file<'a>(files: &'a [File], name: &str) -> &'a File {
    files
        .iter()
        .find(|f| f.name == name)
        .unwrap_or_else(|| panic!("missing emitted file {name}"))
}
