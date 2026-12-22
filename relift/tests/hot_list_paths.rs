use relift::hot::{Candidate, HotList};

const RAW: &str = "_ZN5guest4main11fn_00000400E";
const DEMANGLED: &str = "guest::main::fn_00000400";

fn candidate(entry: u64, name: &str) -> Candidate<'_> {
    Candidate {
        entry,
        name,
        span: 16,
        calls: Vec::new(),
    }
}

#[test]
fn demangled_numeric_and_mangled_names_choose_one_group() {
    let functions = [candidate(0x1400, RAW), candidate(0x1800, "cold")];
    for spelling in [RAW, DEMANGLED, "main+0x400"] {
        let list = HotList::from_text(spelling);
        assert_eq!(
            list.groups("main", 0x1000, &functions, 4096),
            [vec![0x1400]],
            "{spelling}"
        );
    }
}

#[test]
fn unresolved_and_ambiguous_names_leave_other_functions_cold() {
    let functions = [
        candidate(0x1400, RAW),
        candidate(0x1800, RAW),
        candidate(0x1c00, "selected"),
    ];
    for spelling in [RAW, DEMANGLED] {
        let list = HotList::from_text(&format!("{spelling}\nguest::main::missing\nmain+0xc00\n"));
        assert_eq!(
            list.groups("main", 0x1000, &functions, 4096),
            [vec![0x1c00]],
            "{spelling}"
        );
    }
}
