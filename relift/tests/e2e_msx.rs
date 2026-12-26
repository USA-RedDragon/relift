//! End to end for the MSX1: synthetic `AB` cartridges go through `relift
//! import` and `relift build` on the C-BIOS MSX1 main ROM relift ships, with
//! the code found by discovery alone (no trace), and the programs run
//! headless. C-BIOS boots, finds the cartridge in slot 1 and calls its INIT,
//! which enables interrupts and waits; every frame interrupt runs C-BIOS's
//! handler through its RAM hooks. A plain 16 KiB cartridge at 0x4000 counts
//! frames into RAM and cycles the backdrop colour; a 32 KiB Konami
//! cartridge and a 32 KiB ASCII8 cartridge map one bank, then another, at
//! 0x6000 every frame and call code in each. The builds leave out the M1
//! wait (`game.m1_wait = false`), as the ares MSX core does, and every frame
//! CRC of 300 and every RAM hash (64 KiB at the start of line 192) of the
//! first 299 frames are those of ares (the lane's `sega-oracle --system
//! msx` with the same C-BIOS image, `--mapper linear`, `konami` and
//! `ascii8`). Skipped with a note when clang is not on `PATH`.

mod tiny;

use std::collections::BTreeMap;

/// The plain cartridge: the header (INIT 0x4010), then INIT: `ei`, `halt`,
/// count frames at 0xE000, write the count to VDP register 7.
const PLAIN: &[(usize, &str)] = &[
    (0x0000, "4142 1040 0000 0000 0000 0000 0000 0000"),
    (0x0010, "FB 76 3A00E0 3C 3200E0 D399 3E87 D399 18EF"),
];

/// The Konami cartridge: INIT maps bank 2 and bank 3 at 0x6000 (writes to
/// 0x6000) and calls each every frame; bank 2 counts at 0xE001, bank 3 at
/// 0xE002 and writes VDP register 7.
const KONAMI: &[(usize, &str)] = &[
    (0x0000, "4142 1040 0000 0000 0000 0000 0000 0000"),
    (0x0010, "FB 76 3E02 320060 CD0060 3E03 320060 CD0060 18EC"),
    (0x4000, "3A01E0 3C 3201E0 C9"),
    (0x6000, "3A02E0 3C 3202E0 D399 3E87 D399 C9"),
];

/// The ASCII8 cartridge: INIT maps bank 1 and bank 3 at 0x6000 (writes to
/// 0x6800) and calls each every frame; bank 1 counts at 0xE003, bank 3 at
/// 0xE002 and writes VDP register 7.
const ASCII8: &[(usize, &str)] = &[
    (0x0000, "4142 1040 0000 0000 0000 0000 0000 0000"),
    (0x0010, "FB 76 3E01 320068 CD0060 3E03 320068 CD0060 18EC"),
    (0x2000, "3A03E0 3C 3203E0 C9"),
    (0x6000, "3A02E0 3C 3202E0 D399 3E87 D399 C9"),
];

/// What ares gives for a cartridge: (first frame, last frame, CRC) spans
/// that cover all 300 frames, and the RAM hashes of frames 0 to 298.
struct Ares {
    frames: &'static [(u64, u64, &'static str)],
    ram: &'static str,
}

/// Reads the keyboard matrix rows 0 to 10 through the PPI (ports 0xAA, 0xA9) into 0xE100, then joystick 1 and
/// joystick 2 through the AY (register 14, port 15 bit 6 selects) into 0xE10B and 0xE10C, every frame.
const KEYS: &[(usize, &str)] = &[
    (0x0000, "4142 1040 0000 0000 0000 0000 0000 0000"),
    (
        0x0010,
        "fb762100e1060078d3aadba977230478fe0b20f33e0fd3a03e0fd3a13e0ed3a0dba2320be13e0fd3a03e4fd3a13e0ed3a0dba2320ce13e0fd3a03e0fd3a118c0",
    ),
];

/// The script of the keyboard run, in the oracle's format. The cartridge's INIT first runs at frame 136 and
/// samples the matrix and both joysticks every frame from then on, so every press comes after it: each key on a
/// host key with the same label, then joystick 1 and joystick 2 (four directions and both triggers each).
const KEYS_INPUT: &str = "150 k:a 4\n156 k:space 3\n161 k:shift 6\n163 k:return 3\n169 k:1 2\n173 k:left 2\n177 k:kp5 2\n181 k:esc 2\n185 k:ctrl 2\n189 k:stop 2\n193 k:z 2\n197 k:graph 2\n201 k:f3 2\n205 k:select 2\n209 k:f1 2\n213 k:home 2\n217 k:f5 2\n221 k:ins 2\n225 k:del 2\n229 k:caps 2\n233 up 2\n237 down 2\n241 left 2\n245 right 2\n249 fire 2\n253 fire2 2\n257 p2.up 2\n261 p2.down 2\n265 p2.left 2\n269 p2.right 2\n273 p2.fire 2\n277 p2.fire2 2\n";

const KEYS_ARES: Ares = Ares {
    frames: &[
        (0, 8, "9b32eafb"),
        (9, 9, "d3334e4f"),
        (10, 11, "925e5b65"),
        (12, 12, "5b3ec81d"),
        (13, 13, "fe8126c5"),
        (14, 132, "58a9cac7"),
        (133, 134, "4bdd28c9"),
        (135, 135, "1ea5d2c6"),
        (136, 136, "d947e3aa"),
        (137, 299, "cb45f352"),
    ],
    ram: concat!(
        "974fba98 cfcac573 964fb905 e7503888 212b4363 865132d5 3d3ea479 10cced4e ",
        "8ebb6859 d5f4ec69 b06da639 9e813fe5 4cbdbd44 48516f1b de0c5e43 fb73869c ",
        "638dd549 db4873ea 6427ca5f cd56dad0 ac85aa85 3472320e 006b1efb fef5ed24 ",
        "f8a93be1 23f2ee12 1a42cc57 3e6bab58 72ed5ffd e52598d6 ad15ef73 33c1b98c ",
        "75f7e0b9 44fe8fda 9df4528f be8bf640 c366ea35 a1dbd85e 5f55b26b 502f26d4 ",
        "dda825d1 b4720a42 fbeefb47 fe20c1c8 124cfa2d 53246826 8164d0a3 ffc9743c ",
        "24e3e4a9 4414b5ca ae1bff3f c51af670 c7d64ee5 616c2aee e1ae915b 36704d44 ",
        "d2fc9b41 5e259bf2 d6597eb7 f88b23f8 019406dd cd6a2db6 50553f53 b0284dac ",
        "e6131819 3d1154ba 644d2cef 498d71e0 ba356a15 35aa4b3e 6fd72c4b 873d78f4 ",
        "0510f131 cf502522 e7bb39a7 22d9bb68 37c99c8d d45b5806 934b3903 ac49badc ",
        "ba2f2409 73ff11aa 61300c9f de783690 9456fac5 78d168ce f340babb 96265f64 ",
        "b63f23a1 f7d9c952 25b3c697 ac2f7898 f563f93d 75fd4e96 796bab33 f7a11f4c ",
        "e96f7a79 ad82ba9a 5319bfcf 6cef5d80 645f7775 6f65e51e 07eabe2b 5ab5b794 ",
        "d5c80991 fae85d82 33300c87 f524ad88 3daf836d b180d9e6 7a596e63 fb09927c ",
        "03980f69 2083be8a c1a8827f cd172230 f5095525 d79e2eae a119371b 8c55a284 ",
        "dbcd2e01 411b4332 107058f7 7b482b38 6318951d d454ee76 a4dcdb13 03e55c6c ",
        "ed7020d9 1c030a7a 6725ad2f f33fff20 c0b7e355 aedf7725 da3a5535 08ad2cb8 ",
        "872d1fc1 bad72c34 6cca118e d21a93bc 3318b266 025ab100 1ff989b6 d9fabbac ",
        "6745dd7e 8ef33938 a3d5bf6e 19182e2c 17c16db6 8c7312c0 3d25baa6 ad6a099c ",
        "a1380abe 28660e88 61f4402e 4cf0279c 62dd976f 7d2a4d61 3fdbc29f ab1c58ac ",
        "4b988e7e 956f3631 c526f04f ddeaf1bd 2097e097 3a673719 5cb19c07 d14b967c ",
        "c7ed50fe 0daca1a6 c7b011e8 df6b707c 2bc8e426 dcd4d190 92a77046 beb9a92c ",
        "9eddf67e 7ad6f5e1 37e49cbf 67c5e52c 5dbf69f6 438581ec 72cd3df2 ce0120dc ",
        "57b9da7e 89c38312 7f8c7a44 cb6c9d1c 4e3f1a46 8aeae3d0 800e4f46 ac87432c ",
        "b89ff97e 9d655b38 31f1310e fc8dfd6c 0809f636 1c38a644 72985c0a dcb72cbc ",
        "6e9720fe dcb55b68 5cff5a0e d0c922bc 9d60b366 a1cc5dc0 9f5f5876 8a33982c ",
        "5b64adfe 3419c098 1102f1ce 2e95d9ac 11204536 4d44e126 0a351e48 56d100dc ",
        "23c68c7e ada9f16a 7b1f581c f3a4501c b3e5abc6 5a99b64c a159bc02 a6b0452c ",
        "93addffe d2928950 f7853f26 b1a572ec 888ffef6 e94b3128 5bcf336e 2a5454fc ",
        "314b8d7e e9bc0fc3 165c76dd 444f4dfc 62f5d9a6 b687ce9a 275e1c4c f256e8ac ",
        "696e5cfe 55ba177c 6e6456d2 3e90c7ac 84a1a6f6 81dfb8d8 b6ac3e5e ca4b1edc ",
        "392358fe 7c550938 300f15de acdb659c 7e5f59c6 a1d7ba20 51044556 71691bac ",
        "cae59ffe af1d4ce9 a6bb8267 85df2d6c 6cb40db6 095f5fc6 d5d607a8 917d74bc ",
        "9fca4bf9 3057ce23 3d860d43 bd2d2db1 a6b859c1 384f0063 2dbbcba1 ff1303eb ",
        "6c949fb3 5b8d6671 cd017ac1 7a7f9167 be97d169 2956945f 7715f39f 1d896261 ",
        "5df54989 8afd6633 cebbb969 d90a9b13 fb5707fb 741de621 6784dba9 aa6cdb77 ",
        "d1f56fa9 a4a9b5ff fab1717f 8e5c1151 259e1a81 a1db95eb 6953cdc9 abd6b08b ",
        "79084c73 b1ef8aa1 04b38511",
    ),
};

/// The RAM hashes ares gives for the keyboard cartridge with no input at all: a script whose presses the cartridge
/// never reads would give exactly these.
const KEYS_IDLE_RAM: &str = concat!(
    "974fba98 cfcac573 964fb905 e7503888 212b4363 865132d5 3d3ea479 10cced4e ",
    "8ebb6859 d5f4ec69 b06da639 9e813fe5 4cbdbd44 48516f1b de0c5e43 fb73869c ",
    "638dd549 db4873ea 6427ca5f cd56dad0 ac85aa85 3472320e 006b1efb fef5ed24 ",
    "f8a93be1 23f2ee12 1a42cc57 3e6bab58 72ed5ffd e52598d6 ad15ef73 33c1b98c ",
    "75f7e0b9 44fe8fda 9df4528f be8bf640 c366ea35 a1dbd85e 5f55b26b 502f26d4 ",
    "dda825d1 b4720a42 fbeefb47 fe20c1c8 124cfa2d 53246826 8164d0a3 ffc9743c ",
    "24e3e4a9 4414b5ca ae1bff3f c51af670 c7d64ee5 616c2aee e1ae915b 36704d44 ",
    "d2fc9b41 5e259bf2 d6597eb7 f88b23f8 019406dd cd6a2db6 50553f53 b0284dac ",
    "e6131819 3d1154ba 644d2cef 498d71e0 ba356a15 35aa4b3e 6fd72c4b 873d78f4 ",
    "0510f131 cf502522 e7bb39a7 22d9bb68 37c99c8d d45b5806 934b3903 ac49badc ",
    "ba2f2409 73ff11aa 61300c9f de783690 9456fac5 78d168ce f340babb 96265f64 ",
    "b63f23a1 f7d9c952 25b3c697 ac2f7898 f563f93d 75fd4e96 796bab33 f7a11f4c ",
    "e96f7a79 ad82ba9a 5319bfcf 6cef5d80 645f7775 6f65e51e 07eabe2b 5ab5b794 ",
    "d5c80991 fae85d82 33300c87 f524ad88 3daf836d b180d9e6 7a596e63 fb09927c ",
    "03980f69 2083be8a c1a8827f cd172230 f5095525 d79e2eae a119371b 8c55a284 ",
    "dbcd2e01 411b4332 107058f7 7b482b38 6318951d d454ee76 a4dcdb13 03e55c6c ",
    "ed7020d9 1c030a7a 6725ad2f f33fff20 c0b7e355 aedf7725 da3a5535 08ad2cb8 ",
    "872d1fc1 bad72c34 6cca118e d21a93bc 3318b266 025ab100 1ff989b6 d9fabbac ",
    "6745dd7e 8ef33938 a3d5bf6e 19182e2c 17c16db6 8c7312c0 5b3903e6 080361dc ",
    "886546fe 013d08c8 61f4402e 4cf0279c d0518e46 bd2da900 c07a22f6 ab1c58ac ",
    "4b988e7e 8dfbf278 187d724e a73349ec 48aa85f6 e840e540 ce31ef06 d14b967c ",
    "c7ed50fe e680cba8 9d3d4f4e df6b707c 2bc8e426 2f0ca400 a2fd8e76 beb9a92c ",
    "9eddf67e 568ca4f8 9f933d6e 67c5e52c 5dbf69f6 128921c0 dbe19da6 ce0120dc ",
    "57b9da7e 26ee4d48 ff38e7ae cb6c9d1c 4e3f1a46 67c39400 6dba9236 ac87432c ",
    "b89ff97e 5e70b8b8 f703e68e fc8dfd6c 0809f636 1edc7ec0 53804606 dcb72cbc ",
    "6e9720fe 4c42ede8 44c59e8e d0c922bc 9d60b366 b5bd7480 da609e36 8a33982c ",
    "5b64adfe 019b6938 ce19ceee 2e95d9ac 11204536 229d0cc0 2dc147e6 56d100dc ",
    "23c68c7e b3efffc8 8affda2e f3a4501c b3e5abc6 f2852d80 b0ebbbf6 a6b0452c ",
    "93addffe 3a13f1f8 2cb04dce b1a572ec 888ffef6 85d15240 d861db06 2a5454fc ",
    "314b8d7e 5efe56a8 9ccfdcce 444f4dfc 62f5d9a6 5dbb3880 f833d676 f256e8ac ",
    "696e5cfe e3d2c578 a4a957ee 3e90c7ac 84a1a6f6 827ca1c0 4511cb26 ca4b1edc ",
    "392358fe 14d42348 d1273aae acdb659c 7e5f59c6 1db50180 42da92b6 71691bac ",
    "cae59ffe 00a4feb8 f7439d8e 85df2d6c 6cb40db6 a62f7fc0 c8112c06 917d74bc ",
    "9fca4bf9 4d46286f 787c9a3f bd2d2db1 a6b859c1 dacfcb5b c7dfb799 ff1303eb ",
    "6c949fb3 13a02de1 1252a4d1 7a7f9167 be97d169 918b307f 3af526bf 1d896261 ",
    "5df54989 8afd6633 cebbb969 d90a9b13 fb5707fb 741de621 6784dba9 aa6cdb77 ",
    "d1f56fa9 a4a9b5ff fab1717f 8e5c1151 259e1a81 a1db95eb 6953cdc9 abd6b08b ",
    "79084c73 b1ef8aa1 04b38511",
);

/// The frames `script` holds any input on (`FRAME NAME HOLD` lines).
fn held_frames(script: &str) -> std::collections::BTreeSet<u64> {
    script
        .lines()
        .filter_map(|l| {
            let mut w = l.split_whitespace();
            let from: u64 = w.next()?.parse().ok()?;
            let hold: u64 = w.nth(1).map_or(Some(4), |h| h.parse().ok())?;
            Some(from..from + hold)
        })
        .flatten()
        .collect()
}

/// The input run's RAM differs from the no-input run's on exactly the frames the script holds a key or a joystick
/// input, so a press the cartridge never sees fails the test instead of passing unnoticed.
fn check_presses_seen(ram_log: &str, script: &str) {
    let hashes = column(ram_log);
    let idle: Vec<&str> = KEYS_IDLE_RAM.split(' ').collect();
    assert_eq!(idle.len(), 299);
    let held = held_frames(script);
    assert!(held.iter().all(|f| *f >= 136 && *f < 299), "{held:?}");
    for (f, h) in idle.iter().enumerate() {
        let f = f as u64;
        let seen = hashes.get(&f).map(String::as_str) != Some(*h);
        assert_eq!(
            seen,
            held.contains(&f),
            "RAM at {f} against the no-input run"
        );
    }
}

const PLAIN_ARES: Ares = Ares {
    frames: &[
        (0, 8, "9b32eafb"),
        (9, 9, "d3334e4f"),
        (10, 11, "925e5b65"),
        (12, 12, "5b3ec81d"),
        (13, 13, "fe8126c5"),
        (14, 132, "58a9cac7"),
        (133, 134, "4bdd28c9"),
        (135, 135, "1ea5d2c6"),
        (136, 136, "d947e3aa"),
        (137, 299, "cb45f352"),
    ],
    ram: concat!(
        "974fba98 cfcac573 964fb905 e7503888 212b4363 865132d5 3d3ea479 10cced4e ",
        "8ebb6859 d5f4ec69 b06da639 9e813fe5 4cbdbd44 48516f1b de0c5e43 fb73869c ",
        "638dd549 db4873ea 6427ca5f cd56dad0 ac85aa85 3472320e 006b1efb fef5ed24 ",
        "f8a93be1 23f2ee12 1a42cc57 3e6bab58 72ed5ffd e52598d6 ad15ef73 33c1b98c ",
        "75f7e0b9 44fe8fda 9df4528f be8bf640 c366ea35 a1dbd85e 5f55b26b 502f26d4 ",
        "dda825d1 b4720a42 fbeefb47 fe20c1c8 124cfa2d 53246826 8164d0a3 ffc9743c ",
        "24e3e4a9 4414b5ca ae1bff3f c51af670 c7d64ee5 616c2aee e1ae915b 36704d44 ",
        "d2fc9b41 5e259bf2 d6597eb7 f88b23f8 019406dd cd6a2db6 50553f53 b0284dac ",
        "e6131819 3d1154ba 644d2cef 498d71e0 ba356a15 35aa4b3e 6fd72c4b 873d78f4 ",
        "0510f131 cf502522 e7bb39a7 22d9bb68 37c99c8d d45b5806 934b3903 ac49badc ",
        "ba2f2409 73ff11aa 61300c9f de783690 9456fac5 78d168ce f340babb 96265f64 ",
        "b63f23a1 f7d9c952 25b3c697 ac2f7898 f563f93d 75fd4e96 796bab33 f7a11f4c ",
        "e96f7a79 ad82ba9a 5319bfcf 6cef5d80 645f7775 6f65e51e 07eabe2b 5ab5b794 ",
        "d5c80991 fae85d82 33300c87 f524ad88 3daf836d b180d9e6 7a596e63 fb09927c ",
        "03980f69 2083be8a c1a8827f cd172230 f5095525 d79e2eae a119371b 8c55a284 ",
        "dbcd2e01 411b4332 107058f7 7b482b38 6318951d d454ee76 a4dcdb13 03e55c6c ",
        "ed7020d9 1c030a7a 6725ad2f f33fff20 c0b7e355 aedf7725 da3a5535 08ad2cb8 ",
        "872d1fc1 302bdfba 6ddced17 fb7f6574 01a2aaf1 e8aab806 2020b12b 47bb2df0 ",
        "67e57d05 382f360a b5769b17 f59d2464 fbc66471 fdcc5696 875f667b 1d2d7660 ",
        "d9770bc5 fa47130a 8df543e7 17e041c4 d76a6001 c423bcb6 fffc7c3b 9ed3a200 ",
        "2d612395 dd28545a 0d5a5967 a0465e54 93b0d261 548b4a26 c6a1a9cb 088b6e10 ",
        "a3d5bcb5 3bc761fa c0782c57 79b921b4 ef3161b1 7a853f46 2b6663ab 526703f0 ",
        "ca7e7545 a2d10e8a 6b045f57 a80ebfa4 905e47b1 c9a93956 54b35f3b ca757920 ",
        "e1564d85 7eb131ca a68213e7 5a0ca7c4 256ca981 74fdf936 79d43abb 5feee680 ",
        "5b10f495 32129f5a edc37de7 0f8c1a54 f4491421 b4d95926 e04b274b 6a2997d0 ",
        "67e35c75 cf7eca7a 32cdb157 840a0ab4 1d9094b1 9c7d6546 ccf813eb d71f7eb0 ",
        "db81b9c5 b9d000ca 3de104d7 e62424a4 78ee6a31 3625c1d6 3706febb e092c2a0 ",
        "8931db05 2ef4fe0a 42fa3da7 8a74ad84 da86a441 27f8d8f6 169dc57b 459d6c40 ",
        "c2dcee55 269ed59a 5834bda7 72d44f94 0dfa1a21 65c181e6 78449b8b dc791fd0 ",
        "a7b626f5 ed2a69ba 74cbb717 0480f574 18dd8771 96540f86 d20d49eb 681d4630 ",
        "814d2905 89f98eca d39c8997 a32dbfe4 de298571 279d0116 a8cc58fb e0e424e0 ",
        "0f4752c5 9889208a 315ed2a7 b4c79c84 e55a1341 e8a581f6 f535cdfb 596a75c0 ",
        "bc771fd5 f9e3c99a 7faa5927 6e717214 37623661 d7b1fbe6 9e39350b c6d11890 ",
        "35668ba2 95ef5f1d a8a1673a 1349caad 294e53f2 893d9119 3621cfe0 4e96f6f7 ",
        "7f442100 d84d57db 6b53d904 b0aca6df 5f23e436 12705529 aaef56f6 da4e1039 ",
        "ab5f1c0e af920119 8554d064 70a6b8db 6f138144 f400e7d7 19408740 e7029b8b ",
        "95b25d22 d6c32e3d bb84cc0a 3ff7ab3d b645e942 8cbc0339 fed20d50 789d3587 ",
        "9e76f6b0 8ffcc49b 7a559f54",
    ),
};

const KONAMI_ARES: Ares = Ares {
    frames: &[
        (0, 8, "9b32eafb"),
        (9, 9, "d3334e4f"),
        (10, 11, "925e5b65"),
        (12, 12, "5b3ec81d"),
        (13, 13, "fe8126c5"),
        (14, 132, "58a9cac7"),
        (133, 134, "4bdd28c9"),
        (135, 135, "1ea5d2c6"),
        (136, 136, "d947e3aa"),
        (137, 299, "cb45f352"),
    ],
    ram: concat!(
        "974fba98 cfcac573 964fb905 e7503888 212b4363 865132d5 3d3ea479 10cced4e ",
        "8ebb6859 d5f4ec69 b06da639 9e813fe5 4cbdbd44 48516f1b de0c5e43 fb73869c ",
        "638dd549 db4873ea 6427ca5f cd56dad0 ac85aa85 3472320e 006b1efb fef5ed24 ",
        "f8a93be1 23f2ee12 1a42cc57 3e6bab58 72ed5ffd e52598d6 ad15ef73 33c1b98c ",
        "75f7e0b9 44fe8fda 9df4528f be8bf640 c366ea35 a1dbd85e 5f55b26b 502f26d4 ",
        "dda825d1 b4720a42 fbeefb47 fe20c1c8 124cfa2d 53246826 8164d0a3 ffc9743c ",
        "24e3e4a9 4414b5ca ae1bff3f c51af670 c7d64ee5 616c2aee e1ae915b 36704d44 ",
        "d2fc9b41 5e259bf2 d6597eb7 f88b23f8 019406dd cd6a2db6 50553f53 b0284dac ",
        "e6131819 3d1154ba 644d2cef 498d71e0 ba356a15 35aa4b3e 6fd72c4b 873d78f4 ",
        "0510f131 cf502522 e7bb39a7 22d9bb68 37c99c8d d45b5806 934b3903 ac49badc ",
        "ba2f2409 73ff11aa 61300c9f de783690 9456fac5 78d168ce f340babb 96265f64 ",
        "b63f23a1 f7d9c952 25b3c697 ac2f7898 f563f93d 75fd4e96 796bab33 f7a11f4c ",
        "e96f7a79 ad82ba9a 5319bfcf 6cef5d80 645f7775 6f65e51e 07eabe2b 5ab5b794 ",
        "d5c80991 fae85d82 33300c87 f524ad88 3daf836d b180d9e6 7a596e63 fb09927c ",
        "03980f69 2083be8a c1a8827f cd172230 f5095525 d79e2eae a119371b 8c55a284 ",
        "dbcd2e01 411b4332 107058f7 7b482b38 6318951d d454ee76 a4dcdb13 03e55c6c ",
        "ed7020d9 1c030a7a 6725ad2f f33fff20 c0b7e355 aedf7725 da3a5535 08ad2cb8 ",
        "872d1fc1 63c18a75 84ad4e11 d7287eb9 3c513a25 f48c9d35 3c3ebf81 978135d1 ",
        "d4956abd 937c2475 346f7dc9 bac23281 1344115d 1785c01d 3d0a2529 97916cd9 ",
        "ca3d64a5 3569ef6d 09b8dd31 90179199 ae7e1945 9e7739b5 f3ebfb21 78acb6d1 ",
        "a4b18edd 24ef1db5 d7d734c9 7b329c61 1482657d ac76e31d 904d2d69 2be43239 ",
        "7fa80505 b051150d cd698eb1 3f353159 1644e8c5 08b93195 1da344e1 a47e18f1 ",
        "7bb7eb9d 8c5d3cd5 20515ee9 7fd36321 0e7e0d7d 3d157cfd 41cbf709 5baec1f9 ",
        "f9cba585 8d25da0d 477fc111 903c35f9 3f8ed465 4882c715 e2d2a7c1 487562b1 ",
        "badda57d cdfb7f55 924b1ae9 ce60a941 70ed7a1d 284487fd d599b389 4b1b5e99 ",
        "9451b4a5 e7f23f6d c47a60d1 a74ac639 683cdf25 30cb07b5 e19a1501 ed07bdd1 ",
        "ec22723d 0f41fa75 7dbeb7c9 f566ae81 24db8ddd 4a88611d 4c80c0a9 a780abd9 ",
        "967c52a5 8f95916d 0bd62131 cde1bc99 1888f745 2c4a6c35 4be73c21 e67e94d1 ",
        "dcf8695d 72255a35 c8f07fc9 2a320661 d837487d b66cee1d 4ea4da69 eb942939 ",
        "addcd385 12b4828d b43c8c31 496646d9 d3dc51c5 40aa5b95 24228061 3dd8aef1 ",
        "42edac9d 35e49355 7e84eae9 bd3461a1 2d8ad77d b09bd1fd a16b3289 4d218179 ",
        "0b59d805 5e1bf48d 5da74111 0c9f10f9 9594a2e5 ed3e1f15 3a4a0cc1 8d990731 ",
        "c151ff7d c7855bd5 cd2696e9 fb54b5c1 101ccb1d 323a92fd 1c6e9409 c6357219 ",
        "b8ae52b2 54fc8b96 32f2a8b8 365e8788 d9add886 ef15c276 5b997132 b7aed80e ",
        "b852c3d8 c5446e7c 095bd386 253c361e 39889baa f2d79856 995046bc fa2d1980 ",
        "42e66a8e c96c1376 1d5f717a 07f7aefe 48e5c1e0 8a41cb84 b044c23e 966c0eae ",
        "5dbf59ba e013e1fe dd9ebe9c 461b3130 b3980a7e 32680fae e770d27a 21115066 ",
        "803a6800 5f6debb4 57f2901e",
    ),
};

const ASCII8_ARES: Ares = Ares {
    frames: &[
        (0, 8, "9b32eafb"),
        (9, 9, "d3334e4f"),
        (10, 11, "925e5b65"),
        (12, 12, "5b3ec81d"),
        (13, 13, "fe8126c5"),
        (14, 132, "58a9cac7"),
        (133, 134, "4bdd28c9"),
        (135, 135, "1ea5d2c6"),
        (136, 136, "d947e3aa"),
        (137, 299, "cb45f352"),
    ],
    ram: concat!(
        "974fba98 cfcac573 964fb905 e7503888 212b4363 865132d5 3d3ea479 10cced4e ",
        "8ebb6859 d5f4ec69 b06da639 9e813fe5 4cbdbd44 48516f1b de0c5e43 fb73869c ",
        "638dd549 db4873ea 6427ca5f cd56dad0 ac85aa85 3472320e 006b1efb fef5ed24 ",
        "f8a93be1 23f2ee12 1a42cc57 3e6bab58 72ed5ffd e52598d6 ad15ef73 33c1b98c ",
        "75f7e0b9 44fe8fda 9df4528f be8bf640 c366ea35 a1dbd85e 5f55b26b 502f26d4 ",
        "dda825d1 b4720a42 fbeefb47 fe20c1c8 124cfa2d 53246826 8164d0a3 ffc9743c ",
        "24e3e4a9 4414b5ca ae1bff3f c51af670 c7d64ee5 616c2aee e1ae915b 36704d44 ",
        "d2fc9b41 5e259bf2 d6597eb7 f88b23f8 019406dd cd6a2db6 50553f53 b0284dac ",
        "e6131819 3d1154ba 644d2cef 498d71e0 ba356a15 35aa4b3e 6fd72c4b 873d78f4 ",
        "0510f131 cf502522 e7bb39a7 22d9bb68 37c99c8d d45b5806 934b3903 ac49badc ",
        "ba2f2409 73ff11aa 61300c9f de783690 9456fac5 78d168ce f340babb 96265f64 ",
        "b63f23a1 f7d9c952 25b3c697 ac2f7898 f563f93d 75fd4e96 796bab33 f7a11f4c ",
        "e96f7a79 ad82ba9a 5319bfcf 6cef5d80 645f7775 6f65e51e 07eabe2b 5ab5b794 ",
        "d5c80991 fae85d82 33300c87 f524ad88 3daf836d b180d9e6 7a596e63 fb09927c ",
        "03980f69 2083be8a c1a8827f cd172230 f5095525 d79e2eae a119371b 8c55a284 ",
        "dbcd2e01 411b4332 107058f7 7b482b38 6318951d d454ee76 a4dcdb13 03e55c6c ",
        "ed7020d9 1c030a7a 6725ad2f f33fff20 c0b7e355 aedf7725 da3a5535 08ad2cb8 ",
        "872d1fc1 1f95e97d 4cfc4685 091717fd e318c135 ddff4eed 71fafc9d b747237d ",
        "310adcfd b3b115dd 717412fd 7c2f24c5 26e2b0ad 54718005 012db745 07438f45 ",
        "908694c5 18b4fbc5 58f69705 0f510d3d f9bf7c75 778af52d dc38621d 304ec37d ",
        "cc70cbbd ef74b4fd 90d414dd 138c4825 5b27eb6d 58d97945 68f4dac5 f4d536e5 ",
        "10a2fb45 3a178d05 e926fca5 7f90139d ae296655 cac1fa4d 49523c3d 9fd2d35d ",
        "e5ad291d 56929efd 99b86bdd ab8fc325 72ef52cd e11e1565 d5f1e165 d110da25 ",
        "ff240265 398105a5 0b26b8e5 0ed3439d 6a8eec95 5718914d 611aadbd 05b38a5d ",
        "234a899d 52786e5d fa12e7bd ab766845 af15018d fb0ea9e5 58fca1e5 243a62c5 ",
        "fc31a5a5 225637a5 8a533fc5 f14757fd 0208d135 7fcc49ed 71cdf09d d06d56fd ",
        "7ca73afd c181afdd 753decfd 83f23a45 e6557dad 0e047905 d55dac45 a1976145 ",
        "a28ae3c5 c5dfdb45 2918e385 87a77c3d 1a77fcf5 e561792d 8950ad1d 4e86c2fd ",
        "edb52cbd befab07d 29ca03dd b37d1f25 3da03eed 41ea6e45 7740b9c5 601b1f65 ",
        "558f1345 dbf1ae85 f7eadc25 7210e81d cd197655 6c8ef54d d8c58dbd 818a78dd ",
        "1d645d1d 4283c27d a853b75d eaa97ba5 cd0a554d cd104de5 51e66465 02136525 ",
        "c1a63de5 fd51f9a5 43a79de5 6dc23d9d ba7b7b15 bcd178cd 7d2e243d a38388dd ",
        "74e8be1d e3f6aa5d ce71b0bd a2eb3c45 7b66a98d c02374e5 674880e5 1c2ee2c5 ",
        "e1f16eb2 1ba7d90e 06b401e4 12e6cefc 97a63896 06ab714e 5fb8fd56 4173a9f2 ",
        "c9146a98 a7675074 62f9e01a 6441dbf2 40ba399a cfa886ce 8ad7eeb8 c2132dac ",
        "6760db6e eb779e0e a2efede6 14901caa fb1938f0 7eca7adc 62e4ee2a f176f61a ",
        "b066a21a 993cf166 f7e90820 e405cdb4 9f8a3d4e 2ee1b8d6 f213209e e897d2ba ",
        "972f31c0 42bd327c 595e2ee2",
    ),
};

fn hex(s: &str) -> Vec<u8> {
    let s: String = s.chars().filter(char::is_ascii_hexdigit).collect();
    (0..s.len() / 2)
        .map(|k| u8::from_str_radix(&s[2 * k..2 * k + 2], 16).expect("hex"))
        .collect()
}

fn image(size: usize, parts: &[(usize, &str)]) -> Vec<u8> {
    let mut out = vec![0xFF; size];
    for (at, h) in parts {
        let b = hex(h);
        out[*at..*at + b.len()].copy_from_slice(&b);
    }
    out
}

/// Imports and builds `rom` as `name.rom` with `mapper`, checks that every
/// discovered instruction lifted on the default C-BIOS, runs it headless for
/// `frames` and returns the frame log and the RAM log.
fn run(name: &str, rom: &[u8], mapper: &str, frames: u32) -> (String, String) {
    run_saved(name, rom, mapper, frames, None)
}

/// [`run`] with the battery image at `save` when given.
fn run_saved(
    name: &str,
    rom: &[u8],
    mapper: &str,
    frames: u32,
    save: Option<&std::path::Path>,
) -> (String, String) {
    run_input(name, rom, mapper, frames, save, None)
}

/// [`run_saved`] with an input script (oracle format) when given.
fn run_input(
    name: &str,
    rom: &[u8],
    mapper: &str,
    frames: u32,
    save: Option<&std::path::Path>,
    input: Option<&str>,
) -> (String, String) {
    let root = tiny::scratch(&format!("e2e-msx-{name}"));
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join(format!("{name}.rom"));
    relift_cache::write_if_changed(&image, rom).expect("the ROM is writable");
    let cache = root.join("cache").display().to_string();
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            &cache,
            "import",
            &image.display().to_string(),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let manifest = project.join("relift.toml");
    let toml = std::fs::read_to_string(&manifest).expect("relift.toml");
    assert!(toml.contains("console = \"msx1\""), "{toml}");
    let toml: String = toml
        .lines()
        .map(|l| match l {
            "[game]" => "[game]\nm1_wait = false".to_string(),
            l if l.starts_with("mapper = ") => format!("mapper = \"{mapper}\""),
            l => l.to_string(),
        })
        .map(|l| l + "\n")
        .collect();
    relift_cache::write_if_changed(&manifest, toml.as_bytes()).expect("relift.toml is writable");
    let out = tiny::relift_env(
        &project,
        &["--cache-dir", &cache, "-j", "4", "build"],
        &[("RELIFT_SMS_TRACE", "")],
    );
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(stderr.contains("0 instructions not lifted"), "{stderr}");
    let named = format!(
        "bios: {} ({}, default)",
        relift_sms_formats::bios::CBIOS_MSX1.name,
        relift_sms_formats::bios::CBIOS_MSX1.license
    );
    assert!(stderr.contains(&named), "{stderr}");
    let exe = root.join("cache/projects/sample/build/host/sample");
    assert!(exe.is_file(), "{stderr}");
    let log = root.join("frames.tsv");
    let ram_log = root.join("ram.tsv");
    let mut cmd = relift_proc::command(&exe);
    cmd.args(["--headless", "--no-audio", "--frames"])
        .arg(frames.to_string());
    if let Some(save) = save {
        cmd.arg("--save").arg(save);
    }
    if let Some(input) = input {
        let path = root.join("input.txt");
        relift_cache::write_if_changed(&path, input.as_bytes()).expect("the input is writable");
        cmd.arg("--input").arg(path);
    }
    let out = cmd
        .arg("--frame-log")
        .arg(&log)
        .arg("--ram-log")
        .arg(&ram_log)
        .env("RELIFT_REPORT_DIR", &root)
        .output()
        .expect("the program runs");
    assert!(
        out.status.success(),
        "{}\n{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
    let logs = (
        std::fs::read_to_string(&log).expect("the frame log"),
        std::fs::read_to_string(&ram_log).expect("the RAM log"),
    );
    let _ = std::fs::remove_dir_all(&root);
    logs
}

fn column(text: &str) -> BTreeMap<u64, String> {
    text.lines()
        .filter_map(|l| {
            let mut f = l.split('\t');
            Some((f.next()?.parse().ok()?, f.next()?.to_string()))
        })
        .collect()
}

/// Checks every frame CRC and RAM hash of a run against those of ares.
fn check(log: &str, ram_log: &str, want: &Ares) {
    let crcs = column(log);
    let hashes = column(ram_log);
    assert_eq!(crcs.len(), 300);
    assert_eq!(want.frames.last().map(|s| s.1), Some(299));
    for (from, to, crc) in want.frames {
        for f in *from..=*to {
            assert_eq!(crcs[&f], *crc, "frame {f}");
        }
    }
    let ram: Vec<&str> = want.ram.split(' ').collect();
    assert_eq!(ram.len(), 299);
    for (f, h) in ram.iter().enumerate() {
        assert_eq!(
            hashes.get(&(f as u64)).map(String::as_str),
            Some(*h),
            "RAM at {f}"
        );
    }
}

fn skip() -> bool {
    let none = relift_build::find_tool("clang").is_none();
    if none {
        relift_build::skip_test("no clang on PATH");
    }
    none
}

#[test]
fn a_plain_cartridge_on_the_shipped_c_bios_matches_ares() {
    if skip() {
        return;
    }
    let (log, ram_log) = run("plain", &image(0x4000, PLAIN), "none", 300);
    check(&log, &ram_log, &PLAIN_ARES);
}

#[test]
fn a_konami_cartridge_on_the_shipped_c_bios_matches_ares() {
    if skip() {
        return;
    }
    let (log, ram_log) = run("konami", &image(0x8000, KONAMI), "konami", 300);
    check(&log, &ram_log, &KONAMI_ARES);
}

#[test]
fn the_keyboard_and_both_joysticks_reach_the_machine_as_in_ares() {
    if skip() {
        return;
    }
    let (log, ram_log) = run_input(
        "keys",
        &image(0x4000, KEYS),
        "none",
        300,
        None,
        Some(KEYS_INPUT),
    );
    check(&log, &ram_log, &KEYS_ARES);
    check_presses_seen(&ram_log, KEYS_INPUT);
}

#[test]
fn an_ascii8_cartridge_on_the_shipped_c_bios_matches_ares() {
    if skip() {
        return;
    }
    let (log, ram_log) = run("ascii8", &image(0x8000, ASCII8), "ascii8", 300);
    check(&log, &ram_log, &ASCII8_ARES);
}

/// The ASCII8 SRAM cartridge (256 KiB, so the SRAM bit is 0x20; INIT 0x6100):
/// selects the slot, maps the SRAM at 0x4000 and 0x8000, counts at 0x8000,
/// writes through the read-only window at 0x4001, counts frames in SRAM at
/// 0x8001 with a table at 0x8100, then stops after 16 frames. The files in
/// `ASCII8_SRAM_SAVES` are what an unmodified openMSX 22.0 (`C-BIOS_MSX1`,
/// `-romtype ASCII8SRAM8`) leaves after the first and the second run.
const ASCII8_SRAM: &[(usize, &str)] = &[
    (0x0000, "4142 0061 0000 0000 0000 0000 0000 0000"),
    (
        0x0100,
        "3e012680cd2400af3210c03e003200683e203200703e203200603a00803c3200803a00403200c03e553201403a01403201c03e203200783e773205a03a05803202c03a01803c3201805f160021008119773e003200703e993210803a00803203c03a01803204c03e203200703a01803205c0fb763a10c03c3210c0fe1020c3f318fe",
    ),
];

/// The same for ASCII16 SRAM (bit 0x10, 2 KiB mirrored, INIT 0x4100).
const ASCII16_SRAM: &[(usize, &str)] = &[
    (0x0000, "4142 0041 0000 0000 0000 0000 0000 0000"),
    (
        0x0100,
        "3e012680cd2400af3210c03e103200703a00803c3200803e553201883a01803201c03a01883202c03a02803c3202803a02803203c0fb763a10c03c3210c0fe1020e6f318fe",
    ),
];

/// The SHA-256 of the 8 KiB (ASCII8) and 2 KiB (ASCII16) SRAM file after
/// the first and the second run, as unmodified openMSX 22.0 writes them.
const ASCII8_SRAM_SAVES: [&str; 2] = [
    "cce9a79c1c4f78b451b0d62635c3ac9b73d74178cb040f98b8fc120b079d3919",
    "ea350dd632b44e22a9ebd16afa638ad3b9f1d31d21e0290b5cbc57071f73f3c0",
];
const ASCII16_SRAM_SAVES: [&str; 2] = [
    "00333bae92f72824a18a148e906d38a205e75fd33dffa194c4faee4cb2e08f32",
    "3dbd0beaa1cbdff518ce526c6b237963becc30d64136a5bed9101ea305a45420",
];

fn sha256(data: &[u8]) -> String {
    use sha2::{Digest, Sha256};
    Sha256::digest(data)
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect()
}

/// Runs `rom` twice on one save path and checks the file after each run
/// against openMSX's, and that no file exists before the first run.
fn sram_round_trip(name: &str, rom: &[u8], mapper: &str, want: &[&str; 2], len: usize) {
    let dir = tiny::scratch(&format!("e2e-msx-{name}-save"));
    let save = dir.join("cart.sav");
    assert!(!save.exists());
    for want in want {
        run_saved(name, rom, mapper, 300, Some(&save));
        let got = std::fs::read(&save).expect("the run writes the save");
        assert_eq!(got.len(), len);
        assert_eq!(&sha256(&got), want);
    }
    let _ = std::fs::remove_dir_all(&dir);
}

#[test]
fn an_ascii8_sram_cartridge_saves_what_openmsx_saves_and_loads_it_back() {
    if skip() {
        return;
    }
    sram_round_trip(
        "ascii8sram",
        &image(0x40000, ASCII8_SRAM),
        "ascii8-sram",
        &ASCII8_SRAM_SAVES,
        0x2000,
    );
}

#[test]
fn an_ascii16_sram_cartridge_saves_what_openmsx_saves_and_loads_it_back() {
    if skip() {
        return;
    }
    sram_round_trip(
        "ascii16sram",
        &image(0x40000, ASCII16_SRAM),
        "ascii16-sram",
        &ASCII16_SRAM_SAVES,
        0x800,
    );
}
