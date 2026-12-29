use std::path::Path;

pub fn settings_path(data: &Path, cart: &[u8]) -> std::path::PathBuf {
    let id = cart.iter().fold(0xcbf2_9ce4_8422_2325u64, |hash, byte| {
        (hash ^ u64::from(*byte)).wrapping_mul(0x100_0000_01b3)
    });
    data.join(format!("relift/games/sms-chip-{id:016x}/settings.json"))
}

#[derive(Clone, Copy, Debug)]
pub enum Scene {
    Zoom,
    Mode1110,
    NametableMirror,
}

#[derive(Clone, Copy, Debug)]
pub enum Chip {
    Original,
    Later,
    Unset,
}

#[derive(Clone, Copy, Debug)]
pub enum Region {
    Ntsc,
    Pal,
}

impl Region {
    pub fn manifest_value(self) -> &'static str {
        match self {
            Self::Ntsc => "ntsc-u",
            Self::Pal => "pal",
        }
    }
}

impl Chip {
    pub fn settings_json(self) -> Option<&'static [u8]> {
        match self {
            Self::Original => Some(br#"{"sms.video_chip":"original"}"#),
            Self::Later => Some(br#"{"sms.video_chip":"later"}"#),
            Self::Unset => None,
        }
    }

    fn original(self) -> bool {
        matches!(self, Self::Original)
    }
}

const BLACK: [u8; 3] = [0, 0, 0];
const RED: [u8; 3] = [255, 0, 0];
const GREEN: [u8; 3] = [0, 255, 0];
const COMPLETION: [u8; 2] = [0xa6, 0x59];
const SAT: u16 = 0x3f00;
const ZOOM_BANDS: [(u8, u8, u8); 3] = [(17, 8, 8), (81, 5, 4), (129, 4, 4)];
const T_STATES_PER_LINE: u16 = 228;
const ANCHOR_LINE: u8 = 128;
const SAMPLE_LINE: u8 = 243;
const DELAY_ITERATIONS: u16 = ((SAMPLE_LINE - ANCHOR_LINE) as u16 * T_STATES_PER_LINE + 100) / 26;

struct Z80(Vec<u8>);

impl Z80 {
    fn out(&mut self, port: u8, value: u8) {
        self.0.extend([0x3e, value, 0xd3, port]);
    }

    fn control(&mut self, low: u8, high: u8) {
        self.out(0xbf, low);
        self.out(0xbf, high);
    }

    fn reg(&mut self, reg: u8, value: u8) {
        self.control(value, 0x80 | reg);
    }

    fn stream(&mut self, address: u16, data: &[u8]) {
        let [lo, hi] = address.to_le_bytes();
        self.control(lo, hi);
        for &value in data {
            self.out(0xbe, value);
        }
    }

    fn vram(&mut self, address: u16, data: &[u8]) {
        self.stream(0x4000 | address, data);
    }

    fn cram(&mut self, index: u8, value: u8) {
        self.stream(0xc000 | u16::from(index), &[value]);
    }

    fn store_a(&mut self, address: u16) {
        let [lo, hi] = address.to_le_bytes();
        self.0.extend([0x32, lo, hi]);
    }

    fn store(&mut self, address: u16, value: u8) {
        self.0.extend([0x3e, value]);
        self.store_a(address);
    }

    fn sample_v_at_243(&mut self, address: u16) {
        self.0.extend([0xdb, 0x7e, 0xfe, ANCHOR_LINE, 0x20, 0xfa]);
        let [lo, hi] = DELAY_ITERATIONS.to_le_bytes();
        self.0.extend([0x01, lo, hi, 0x0b, 0x78, 0xb1, 0x20, 0xfb]);
        self.0.extend([0xdb, 0x7e]);
        self.store_a(address);
    }
}

#[derive(Clone, Copy)]
pub enum ZoomProfile {
    GameGear,
    Sg1000,
}

impl ZoomProfile {
    pub fn extension(self) -> &'static str {
        match self {
            Self::GameGear => "gg",
            Self::Sg1000 => "sg",
        }
    }

    pub fn cartridge(self) -> Vec<u8> {
        let mut z = Z80(vec![0xf3]);
        for (reg, value) in [(1, 0), (2, 0x0e), (3, 0x80), (4, 0), (6, 0), (7, 1)] {
            z.reg(reg, value);
        }
        match self {
            Self::GameGear => {
                z.reg(0, 4);
                z.reg(2, 0x0f);
                z.reg(5, 0x7f);
                z.reg(7, 0);
                z.reg(8, 0);
                z.reg(9, 0);
                z.stream(0xc020, &[0, 0, 0x0f, 0]);
                z.vram(64, &[0x80, 0, 0, 0, 0x20, 0, 0, 0]);
                z.vram(SAT, &[79, 0xd0]);
                z.vram(SAT + 0x80, &[96, 2]);
            }
            Self::Sg1000 => {
                z.reg(0, 0);
                z.reg(5, 0x7c);
                z.vram(0x2000, &[0x11]);
                z.vram(16, &[0x80, 0x20]);
                z.vram(0x3e00, &[79, 96, 2, 15, 0xd0]);
            }
        }
        z.reg(1, 0x40);
        z.0.extend([0xdb, 0xbf, 0xe6, 0x80, 0x28, 0xfa]);
        z.reg(1, 0x41);
        z.store(0xc000, COMPLETION[0]);
        z.store(0xc001, COMPLETION[1]);
        z.0.extend([0x18, 0xfe]);
        let mut cart = vec![0; 0x8000];
        cart[..z.0.len()].copy_from_slice(&z.0);
        if matches!(self, Self::GameGear) {
            cart[0x7ff0..0x7ff8].copy_from_slice(b"TMR SEGA");
            cart[0x7fff] = 0x6c;
        }
        cart
    }

    pub fn check(self, shots: &Path) {
        let ram = std::fs::read(shots.join("ram.bin")).unwrap();
        assert_eq!(ram.get(..2), Some(COMPLETION.as_slice()));
        let (width, height, x, y, ink) = match self {
            Self::GameGear => (160, 144, 48, 56, RED),
            Self::Sg1000 => (256, 192, 96, 80, [255, 255, 255]),
        };
        for (file, scale) in [("frame000001.png", 1), ("frame000003.png", 2)] {
            let frame = Frame::read(&shots.join(file));
            assert_eq!((frame.width, frame.height), (width, height));
            for dy in 0..(2 * scale + 1) {
                for dx in 0..(3 * scale + 1) {
                    let solid = (dx < scale && dy < scale)
                        || (dx >= 2 * scale && dx < 3 * scale && dy >= scale && dy < 2 * scale);
                    frame.pixel(x + dx, y + dy, if solid { ink } else { BLACK });
                }
            }
            frame.pixel(x - 1, y, BLACK);
            frame.pixel(x, y - 1, BLACK);
        }
    }
}

pub fn authored_rom(scene: Scene, product_code_low: u8) -> Vec<u8> {
    let mut z = Z80(vec![0xf3]);
    z.reg(1, 0);
    z.reg(2, 0xff);
    z.reg(5, 0x7f);
    z.reg(6, 0);
    z.reg(7, 0);
    z.reg(8, 0);
    z.reg(9, 0);
    z.cram(0, 0);
    z.cram(16, 0);
    let (off, on) = match scene {
        Scene::Zoom => {
            z.reg(0, 4);
            z.cram(20, 0x10);
            z.cram(18, 0x0c);
            z.vram(2 * 32, &[0, 0, 0xff, 0]);
            z.vram(3 * 32, &[0, 0xff, 0, 0]);
            z.vram(3 * 32 + 7 * 4, &[0, 0xff, 0, 0]);
            let mut ys = Vec::new();
            let mut xt = Vec::new();
            for (top, admitted, opaque) in ZOOM_BANDS {
                for i in 0..admitted {
                    ys.push(top - 1);
                    xt.extend([16 + 24 * i, if i < opaque { 3 } else { 0 }]);
                }
            }
            ys.push(0xd0);
            z.vram(SAT, &ys);
            z.vram(SAT + 0x80, &xt);
            (0x42, 0x43)
        }
        Scene::NametableMirror => {
            z.reg(0, 4);
            z.reg(2, 0x0e);
            z.cram(1, 0x03);
            z.cram(2, 0x0c);
            z.vram(32, &[0x80, 0, 0, 0]);
            z.vram(64, &[0, 0x80, 0, 0]);
            z.vram(0x3900, &[1, 0]);
            z.vram(0x3d00, &[2, 0]);
            z.vram(SAT, &[0xd0]);
            (0x40, 0x40)
        }
        Scene::Mode1110 => {
            z.reg(0, 6);
            z.cram(1, 0x03);
            z.cram(2, 0x0c);
            z.vram(32, &[0x80, 0, 0, 0]);
            z.vram(2 * 32, &[0, 0x80, 0, 0]);
            z.vram(0x38c0, &[1, 0]);
            z.vram(0x37c0, &[2, 0]);
            z.vram(0x3e40, &[2, 0]);
            z.vram(SAT, &[0xf0; 64]);
            (0x40, 0x48)
        }
    };
    z.reg(1, off);
    z.sample_v_at_243(0xc002);
    if matches!(scene, Scene::NametableMirror) {
        z.reg(2, 0x0f);
    }
    z.reg(1, on);
    z.sample_v_at_243(0xc003);
    z.store(0xc000, COMPLETION[0]);
    z.store(0xc001, COMPLETION[1]);
    z.0.extend([0x18, 0xfe]);

    let mut cart = vec![0; 0x8000];
    assert!(z.0.len() < 0x4000);
    cart[..z.0.len()].copy_from_slice(&z.0);
    cart[0x7ff0..0x7ff8].copy_from_slice(b"TMR SEGA");
    cart[0x7ffc] = product_code_low;
    cart[0x7fff] = 0x4c;
    cart
}

fn expected_counters(scene: Scene, chip: Chip, region: Region) -> [u8; 2] {
    let ordinary = match region {
        Region::Ntsc => 0xed,
        Region::Pal => 0xba,
    };
    let changed = if matches!(scene, Scene::Mode1110) && !chip.original() {
        0xf3
    } else {
        ordinary
    };
    [ordinary, changed]
}

struct Frame {
    width: u32,
    height: u32,
    rgb: Vec<u8>,
}

impl Frame {
    fn read(path: &Path) -> Self {
        let file = std::fs::File::open(path).unwrap();
        let mut reader = png::Decoder::new(std::io::BufReader::new(file))
            .read_info()
            .unwrap();
        let mut rgb = vec![0; reader.output_buffer_size().unwrap()];
        let info = reader.next_frame(&mut rgb).unwrap();
        assert_eq!(info.color_type, png::ColorType::Rgb);
        assert_eq!(info.bit_depth, png::BitDepth::Eight);
        rgb.truncate(info.buffer_size());
        Self {
            width: info.width,
            height: info.height,
            rgb,
        }
    }

    fn size(&self, height: u32) {
        assert_eq!((self.width, self.height), (256, height));
    }

    fn pixel(&self, x: u32, y: u32, expected: [u8; 3]) {
        assert!(x < self.width && y < self.height);
        let offset = ((y * self.width + x) * 3) as usize;
        assert_eq!(&self.rgb[offset..offset + 3], &expected, "pixel ({x},{y})");
    }
}

fn check_zoom(frame: &Frame, chip: Chip, zoom: bool) {
    frame.size(192);
    let blue = [0, 0, if chip.original() { 0x68 } else { 0x55 }];
    let stretch_y = if zoom { 2 } else { 1 };
    for (top, admitted, opaque) in ZOOM_BANDS {
        let y = u32::from(top);
        for i in 0..admitted {
            let x = 16 + 24 * u32::from(i);
            if i >= opaque {
                frame.pixel(x, y, BLACK);
                frame.pixel(x + 1, y, BLACK);
                frame.pixel(x, y + 8 * stretch_y, BLACK);
                continue;
            }
            let width = if zoom && (!chip.original() || i + 4 < admitted) {
                16
            } else {
                8
            };
            frame.pixel(x, y - 1, BLACK);
            frame.pixel(x - 1, y, BLACK);
            frame.pixel(x, y, blue);
            frame.pixel(x + width - 1, y, blue);
            frame.pixel(x + width, y, BLACK);
            frame.pixel(x, y + 1, if zoom { blue } else { BLACK });
            frame.pixel(x, y + stretch_y, BLACK);
            frame.pixel(x, y + 8 * stretch_y, GREEN);
            frame.pixel(x + width - 1, y + 8 * stretch_y, GREEN);
            frame.pixel(x, y + 16 * stretch_y - 1, GREEN);
            frame.pixel(x, y + 16 * stretch_y, BLACK);
        }
    }
}

fn check_mode(frame: &Frame, extended: bool) {
    frame.size(if extended { 240 } else { 192 });
    frame.pixel(0, 24, if extended { GREEN } else { RED });
    frame.pixel(1, 24, BLACK);
    frame.pixel(0, 25, BLACK);
    if extended {
        frame.pixel(0, 232, GREEN);
        frame.pixel(1, 232, BLACK);
    }
}

pub fn run_native_arm(
    exe: &Path,
    data: &Path,
    reports: &Path,
    shots: &Path,
    scene: Scene,
    chip: Chip,
    region: Region,
) {
    std::fs::create_dir(shots).unwrap();
    let ram = shots.join("ram.bin");
    let out = relift_proc::command(exe)
        .args(["--headless", "--frames", "3", "--no-save", "--png-dir"])
        .arg(shots)
        .arg("--dump-ram")
        .arg(&ram)
        .env("XDG_DATA_HOME", data)
        .env("RELIFT_REPORT_DIR", reports)
        .output()
        .unwrap();
    assert!(
        out.status.success(),
        "{scene:?}/{chip:?}/{region:?}: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    let ram = std::fs::read(ram).unwrap();
    assert_eq!(
        ram.get(..2),
        Some(COMPLETION.as_slice()),
        "guest completed both samples"
    );
    assert_eq!(
        &ram[2..4],
        &expected_counters(scene, chip, region),
        "{scene:?}/{chip:?}/{region:?}: V port at physical line 243"
    );

    let before = Frame::read(&shots.join("frame000001.png"));
    let after = Frame::read(&shots.join("frame000003.png"));
    match scene {
        Scene::Zoom => {
            check_zoom(&before, chip, false);
            check_zoom(&after, chip, true);
        }
        Scene::NametableMirror => {
            for (frame, mirrored) in [(&before, chip.original()), (&after, false)] {
                frame.size(192);
                frame.pixel(0, 32, RED);
                frame.pixel(1, 32, BLACK);
                frame.pixel(0, 160, if mirrored { RED } else { GREEN });
                frame.pixel(1, 160, BLACK);
            }
        }
        Scene::Mode1110 => {
            check_mode(&before, false);
            check_mode(&after, !chip.original());
        }
    }
}
