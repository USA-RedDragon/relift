use relift_emit::{Function, Head, Insn, Options, Stream, emit_reusing, emit_reusing_grouped};
use relift_guest::Frontend;
use relift_guest::toy::{Toy, word};
use relift_liftcache::EmitStore;

#[test]
fn regrouping_preserves_store_frames_and_reuses_every_function() {
    let dir = std::env::temp_dir().join(format!("relift-groups-{}", std::process::id()));
    std::fs::create_dir(&dir).unwrap();
    let ret = word(0x03, 0, 0);
    let entries = [0x1010, 0x1020, 0x1050, 0x1060, 0x1090];
    let blocks = entries.map(|pc| Toy.lift(&ret, pc).unwrap());
    let fns: Vec<_> = entries
        .into_iter()
        .zip(&blocks)
        .map(|(entry, block)| Function {
            entry,
            name: format!("F_{entry:x}"),
            guest_name: None,
            span: 4,
            insts: [(
                entry,
                Insn::Lifted {
                    block,
                    raw: u32::from_le_bytes(ret).into(),
                },
            )]
            .into_iter()
            .collect(),
            tables: Default::default(),
            pads: Default::default(),
            guesses: Default::default(),
            entries: Default::default(),
        })
        .collect();
    let heads: Vec<_> = fns.iter().map(Head::of).collect();
    let opts = Options {
        module_base: 0x1000,
        window: 0x40,
        ..Options::default()
    };
    let emit = |groups: &[&[u64]], store: Option<&dyn relift_emit::Store>| {
        let mut files = Vec::new();
        let from = Stream {
            heads: &heads,
            store,
            lend: &|ks, sink| {
                for &k in ks {
                    sink(k, &fns[k]);
                }
            },
        };
        let undefined = if groups.is_empty() {
            emit_reusing(&Toy, &from, &[], &opts, &mut |_, _| {}, &mut |file| {
                files.push(file)
            })
        } else {
            emit_reusing_grouped(
                &Toy,
                &from,
                &[],
                &opts,
                groups,
                &mut |_, _| {},
                &mut |file| files.push(file),
            )
        };
        assert_eq!(undefined, 0);
        files
    };
    let build = |groups: &[&[u64]], reused| {
        let store = EmitStore::open(&dir, [1; 32], opts.module_base, opts.window).unwrap();
        let files = emit(groups, Some(&store));
        let counts = store.finish().unwrap();
        assert_eq!((counts.total, counts.reused), (entries.len(), reused));
        (std::fs::read(dir.join("index.zst")).unwrap(), files)
    };
    let groups: &[&[u64]] = &[&[0x1010, 0x1050]];
    let (plain, original) = build(&[], 0);
    let (grouped, warm) = build(groups, entries.len());
    let (regrouped, _) = build(&[&[0x1090, 0x1020], &[0x1060, 0x1010]], entries.len());
    let (restored, round_trip) = build(&[], entries.len());
    std::fs::remove_dir_all(&dir).unwrap();
    std::fs::create_dir(&dir).unwrap();
    let (_, cold) = build(groups, 0);
    std::fs::remove_dir_all(&dir).unwrap();
    assert_eq!(original, round_trip);
    assert_eq!(cold, warm);
    assert_eq!(cold, emit(groups, None));
    assert!(plain == grouped, "grouping changed the frame index");
    assert!(plain == regrouped, "regrouping changed the frame index");
    assert!(plain == restored, "plain frame index did not round-trip");
}
