pub const SOURCE_GUESTS: &[&str] = &[
    "switch", "gb", "gba", "nds", "n64", "gc", "sms", "linux", "macos", "windows", "wasm",
];

pub const IMPORTED_ONLY_GUESTS: &[(&str, bool)] = &[
    ("ps1", true),
    ("orbis", true),
    ("ps3", true),
    ("3ds", true),
    ("ngp", true),
    ("odyssey2", true),
    ("channelf", true),
    ("supervision", true),
    ("genesis", true),
    ("segacd", true),
    ("c64", true),
    ("pokemini", true),
    ("pce", true),
    ("vectrex", true),
    ("vb", true),
    ("java", true),
    ("vita", true),
    ("xbox", true),
    ("ios", false),
];
