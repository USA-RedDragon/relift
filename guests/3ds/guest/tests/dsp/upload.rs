use sha2::{Digest, Sha256};

pub fn upload(right: u8) -> Vec<u8> {
    let words = [
        0x0482,
        0x0501,
        0x7dbe,
        0x0512,
        0x7dc6,
        0x0500 | u16::from(right),
        0x7dc6,
        0x57f0,
    ];
    let mut file = vec![0; 0x300];
    file.extend(words.into_iter().flat_map(u16::to_le_bytes));
    file[0x100..0x104].copy_from_slice(b"DSP1");
    file[0x104..0x108].copy_from_slice(&0x310_u32.to_le_bytes());
    file[0x108] = 1;
    file[0x10e] = 1;
    file[0x120..0x124].copy_from_slice(&0x300_u32.to_le_bytes());
    file[0x128] = 16;
    let digest = Sha256::digest(&file[0x300..]);
    file[0x130..0x150].copy_from_slice(&digest);
    file
}

pub fn autonomous(code: &[u16]) -> Vec<u8> {
    let mut file = upload(0);
    file.truncate(0x300);
    file.extend(code.iter().copied().flat_map(u16::to_le_bytes));
    let n = u32::try_from(file.len()).unwrap();
    file[0x104..0x108].copy_from_slice(&n.to_le_bytes());
    file[0x109] = 255;
    file[0x10f] = 1;
    file[0x128..0x12c].copy_from_slice(&(n - 0x300).to_le_bytes());
    let digest = Sha256::digest(&file[0x300..]);
    file[0x130..0x150].copy_from_slice(&digest);
    file
}

pub fn stream() -> Vec<u16> {
    vec![
        0x0480, 0x0501, 0x7dc0, 0x7dc4, 0x7dc8, 0x0400, 0x0560, 0x7d34, 0x0508, 0x7d35, 0x0504,
        0x7d38, 0x0480, 0x0520, 0x7dc8, 0x0482, 0x0501, 0x7dbe, 0x0512, 0x0c9f, 0x7dc6, 0x05f4,
        0x0c9f, 0x7dc6, 0x0480, 0x0504, 0x7dc8, 0x0580, 0x7dcc, 0x57f0,
    ]
}

pub fn signed_pcm_stream() -> Vec<u16> {
    let mut code = stream();
    code.splice(
        18..24,
        [
            0x5e1f, 0x8000, 0x0c7f, 0x7dc6, 0x5e1f, 0x7fff, 0x0c7f, 0x7dc6, 0x5e1f, 0x41c0, 0x0c3d,
            0x7dc6, 0x5e1f, 0xf000, 0x7dc6, 0x5e1f, 0x0020, 0x7dc6,
        ],
    );
    code
}

pub fn event_stream() -> Vec<u16> {
    let mut code = stream();
    code.splice(
        18..24,
        [
            0x0480, 0x0505, 0x7d24, 0x5e1f, 0x060c, 0x7d20, 0x0501, 0x7d22, 0x7d22, 0x6d28, 0x0482,
            0x0c9f, 0x7dc6, 0x0480, 0x0520, 0x7d34, 0x5e1f, 0x060c, 0x7d30, 0x0501, 0x7d32, 0x6d38,
            0x0482, 0x0c9f, 0x7dc6,
        ],
    );
    code
}

pub fn split_stream() -> Vec<u8> {
    let mut file = autonomous(&stream());
    file[0x109] = 1;
    file[0x10e] = 2;
    let n = file.len();
    for (record, start, end, kind) in [(0x120, 0x328, n, 1), (0x150, 0x300, 0x328, 0)] {
        let sum = Sha256::digest(&file[start..end]);
        let fields = [start, (start - 0x300) / 2, end - start];
        for (dst, value) in file[record..record + 12]
            .as_chunks_mut::<4>()
            .0
            .iter_mut()
            .zip(fields)
        {
            dst.copy_from_slice(&u32::try_from(value).unwrap().to_le_bytes());
        }
        file[record + 15] = kind;
        file[record + 16..record + 48].copy_from_slice(&sum);
    }
    file
}

pub fn calls() -> Vec<u16> {
    let mut code = stream();
    let audio: Vec<_> = code.drain(18..24).collect();
    let sub = u16::try_from(code.len() + 2).unwrap();
    code.splice(18..18, [0x41c0, sub]);
    code.extend([0x41c0, sub + 3, 0x4580]);
    code.extend(audio);
    code.push(0x4580);
    code
}

pub fn interrupt() -> Vec<u16> {
    let mut code = stream();
    code.splice(17..18, [0x0037, 0x0180, 0x7d06, 0x7d04, 0x0482]);
    code.splice(0..0, [0x4180, 9, 0, 0, 0, 0, 0x7d02, 0x7dbe, 0x45c0]);
    code
}

pub fn standard(flags: u8) -> Vec<u8> {
    let mut file = vec![0; 0x308];
    file[0x100..0x104].copy_from_slice(b"DSP1");
    file[0x104..0x108].copy_from_slice(&0x308_u32.to_le_bytes());
    file[0x108..0x10a].fill(255);
    file[0x10e] = 2;
    file[0x10f] = flags;
    if flags == 3 {
        file[0x10d] = 2;
        file[0x114..0x118].copy_from_slice(&0x214_u32.to_le_bytes());
    }
    for (base, off, kind) in [(0x120, 0x300_u32, 0), (0x150, 0x304, 2)] {
        file[base..base + 4].copy_from_slice(&off.to_le_bytes());
        file[base + 8] = 4;
        file[base + 15] = kind;
        file[base + 16..base + 48].copy_from_slice(&Sha256::digest([0; 4]));
    }
    file
}

pub fn initialized_pipe(table: bool) -> Vec<u8> {
    let mut code = stream();
    code.splice(5..12, []);
    if table {
        let frame = code[8..code.len() - 1].to_vec();
        code.splice(8..8, [0x6dca]);
        code.pop();
        code.extend([0x6dca, 0x6dca]);
        code.extend(frame);
        code.push(0x57f0);
    } else {
        code.splice(8..8, [0x6dca, 0x6dca]);
    }
    let mut file = autonomous(&code);
    let mut data = [0_u16; 0x68 - 0x34];
    data[..10].copy_from_slice(&[0x60, 8, 0, 4, 4, 0x64, 8, 0, 0, 5]);
    data[0x60 - 0x34] = 0x1234;
    data[0x61 - 0x34] = 0xabcd;
    let mut data = data.to_vec();
    if table {
        data.resize(0x78 - 0x34, 0);
        data[..10].copy_from_slice(&[0x60, 40, 0, 32, 4, 0x74, 8, 0, 0, 5]);
        data[0x60 - 0x34..0x70 - 0x34].copy_from_slice(&[
            15, 0x8000, 0x8020, 0x8920, 0x89c0, 0x8b40, 0x8bc0, 0x9400, 0x9600, 0xa000, 0xa400,
            0xa800, 0xac00, 0xb000, 0xb400, 0xb800,
        ]);
    }
    let off = u32::try_from(file.len()).unwrap();
    file.extend(data.into_iter().flat_map(u16::to_le_bytes));
    let size = u32::try_from(file.len()).unwrap();
    file[0x104..0x108].copy_from_slice(&size.to_le_bytes());
    file[0x10e] = 2;
    file[0x150..0x154].copy_from_slice(&off.to_le_bytes());
    file[0x154] = 0x34;
    file[0x158..0x15c].copy_from_slice(&(size - off).to_le_bytes());
    file[0x15f] = 2;
    let digest = Sha256::digest(&file[off as usize..]);
    file[0x160..0x180].copy_from_slice(&digest);
    file
}
