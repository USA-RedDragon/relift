use core::cell::Cell;
use core::num::NonZeroU64;
use core::ops::Deref;
use relift_gpu_flipper::gpu::{
    Draw, Event, Gpu, Memory, ResidentMap, TextureView, TextureViews, TypedDrawResult,
};
use std::sync::{
    Arc,
    atomic::{AtomicBool, Ordering::Relaxed},
};

const TEX: u32 = 0xe86 << 5;
const LESSON: &[u8] = include_bytes!("../src/testdata/lesson08-frame1.fifo");

struct Ram<'a> {
    active: Arc<AtomicBool>,
    allow_texture: &'a Cell<bool>,
    texture_reads: Cell<usize>,
    bytes: Vec<u8>,
    landed: Vec<u8>,
}
impl Memory for Ram<'_> {
    fn checked_tail(&self, address: u32) -> Option<&[u8]> {
        assert!(
            self.active.load(Relaxed),
            "texture view escaped the RAM guard"
        );
        let address = address & 0x3fff_ffff;
        if address == TEX {
            assert!(
                self.allow_texture.get(),
                "resident query or first draw read guest texels"
            );
            self.texture_reads.set(self.texture_reads.get() + 1);
        }
        let bytes = if self.allow_texture.get() {
            &self.landed
        } else {
            &self.bytes
        };
        bytes.get(address as usize..)
    }
}

struct Guard<'a, 'b>(&'a Ram<'b>);
impl<'b> Deref for Guard<'_, 'b> {
    type Target = Ram<'b>;
    fn deref(&self) -> &Self::Target {
        self.0
    }
}
impl Drop for Guard<'_, '_> {
    fn drop(&mut self) {
        assert!(self.0.active.swap(false, Relaxed));
    }
}

struct Sink<'a, 'b> {
    ram: &'a Ram<'b>,
    attempts: Vec<u64>,
}
impl TextureViews for Sink<'_, '_> {
    fn mem1_len(&self) -> usize {
        self.ram.bytes.len()
    }
    fn query(&mut self, view: TextureView) -> Option<NonZeroU64> {
        assert!(!self.ram.active.load(Relaxed));
        assert_eq!(view.address, TEX);
        assert_eq!(self.ram.texture_reads.get(), 0);
        NonZeroU64::new(3)
    }
    fn draw(&mut self, draw: &Draw, resident: &[Option<ResidentMap>; 8]) -> TypedDrawResult {
        assert!(!self.ram.active.load(Relaxed));
        if let Some(map) = resident[0] {
            assert_eq!(self.ram.texture_reads.get(), 0);
            self.attempts.push(map.token.get());
            self.ram.allow_texture.set(true);
            return TypedDrawResult::NeedCpu;
        }
        assert_ne!(self.ram.texture_reads.get(), 0);
        assert_eq!(
            &*draw.maps[0].as_ref().expect("CPU map").rgba,
            &[255, 0, 0, 255].repeat(128 * 128)
        );
        self.attempts.push(0);
        TypedDrawResult::Accepted
    }
}

#[test]
fn typed_views_never_hold_ram_and_read_texels_only_after_need_cpu() {
    let allow_texture = Cell::new(false);
    let ram = Ram {
        active: Arc::new(AtomicBool::new(false)),
        allow_texture: &allow_texture,
        texture_reads: Cell::new(0),
        bytes: vec![0; 24 << 20],
        landed: {
            let mut bytes = vec![0; 24 << 20];
            bytes[TEX as usize..TEX as usize + 128 * 128 * 2]
                .as_chunks_mut::<2>()
                .0
                .fill([0xf8, 0]);
            bytes
        },
    };
    let mut sink = Sink {
        ram: &ram,
        attempts: Vec::new(),
    };
    let mut gpu = Gpu::default();
    let active = ram.active.clone();
    gpu.set_stamps(Some(Box::new(move |_, _| {
        assert!(!active.load(Relaxed), "stamp callback held a RAM guard");
        0
    })));
    gpu.write_scoped_views(
        LESSON,
        || {
            assert!(!ram.active.swap(true, Relaxed));
            Guard(&ram)
        },
        None,
        Some(&mut sink),
        &mut |event| {
            assert!(!ram.active.load(Relaxed));
            assert!(!matches!(event, Event::Draw(_)));
        },
    )
    .expect("the typed replay finishes");
    assert_eq!(sink.attempts, [3, 0]);
    assert!(!ram.active.load(Relaxed));
}
