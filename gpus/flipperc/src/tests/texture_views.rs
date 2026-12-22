use super::*;
use crate::texture_views::*;
use std::cell::UnsafeCell;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct Geometry {
    key: u64,
    vert: usize,
    vert_words: usize,
    frag: usize,
    frag_words: usize,
    prim: c_int,
    vertices: usize,
    vertex_count: u32,
    regs: usize,
    regs_words: u32,
    viewport: [u32; 6],
    scissor: [u32; 4],
}

#[derive(Default)]
struct Probe {
    queries: Vec<RlflViewKeyV1>,
    draws: Vec<(Geometry, u64, RlflMapV1, bool)>,
    accepted: usize,
    legacy: usize,
    empty: usize,
    finishes: usize,
    reject_resident: bool,
    reject_cpu: bool,
    no_token: bool,
    previous_token: Option<u64>,
    required_epoch: Option<u64>,
    required_generation: Option<u64>,
    unknown_status: Option<c_int>,
    land_red: *mut u8,
    ram_base: usize,
    landing_override: Option<(u32, u32)>,
    bump_stamp: bool,
    reports: usize,
    generation: u64,
    cpu_rgba: Vec<u8>,
    alias_rgba: Vec<Vec<u8>>,
    legacy_rgba: Vec<u8>,
}

unsafe extern "C" fn query(user: *mut c_void, key: *const RlflViewKeyV1) -> u64 {
    // SAFETY: both pointers are valid for the callback and the key is copied by value.
    let (p, key) = unsafe { (&mut *user.cast::<Probe>(), *key) };
    p.queries.push(key);
    if p.no_token {
        0
    } else {
        p.previous_token.unwrap_or(p.queries.len() as u64)
    }
}

unsafe extern "C" fn typed(user: *mut c_void, draw: *const RlflDrawV1) -> c_int {
    // SAFETY: the packet and its used image bytes are accessible during the callback.
    let (p, d) = unsafe { (&mut *user.cast::<Probe>(), &*draw) };
    let m = d.maps[0];
    p.draws.push((
        Geometry {
            key: d.key,
            vert: d.vert as usize,
            vert_words: d.vert_words,
            frag: d.frag as usize,
            frag_words: d.frag_words,
            prim: d.prim,
            vertices: d.vertices as usize,
            vertex_count: d.vertex_count,
            regs: d.regs as usize,
            regs_words: d.regs_words,
            viewport: d.viewport.map(f32::to_bits),
            scissor: d.scissor,
        },
        d.binding_epoch,
        RlflMapV1 {
            rgba: core::ptr::null(),
            ..m
        },
        m.rgba.is_null(),
    ));
    if m.kind == MAP_CPU_RGBA && !m.rgba.is_null() {
        let n = m.width as usize * m.height as usize * 4;
        // SAFETY: the fixture uses one mip, and this is a nonnull CPU map.
        p.cpu_rgba = unsafe { std::slice::from_raw_parts(m.rgba, n) }.to_vec();
    }
    let alias = d.maps[1];
    if alias.kind == MAP_CPU_RGBA && !alias.rgba.is_null() {
        let n = alias.width as usize * alias.height as usize * 4;
        // SAFETY: the aliased fixture map also uses one mip.
        p.alias_rgba
            .push(unsafe { std::slice::from_raw_parts(alias.rgba, n) }.to_vec());
    }
    if let Some(status) = p.unknown_status {
        return status;
    }
    let reject = if m.kind == MAP_RESIDENT_IMAGE {
        p.reject_resident
            || p.required_epoch
                .is_some_and(|epoch| epoch != d.binding_epoch)
            || p.required_generation
                .is_some_and(|generation| generation != p.queries.last().unwrap().generation)
    } else {
        p.reject_cpu
    };
    if reject {
        if m.kind == MAP_RESIDENT_IMAGE && !p.land_red.is_null() {
            // SAFETY: the harness points at its writable, complete RGB565 image.
            // A rejecting draw may land pending RAM without recording a draw.
            unsafe {
                std::slice::from_raw_parts_mut(p.land_red, 128 * 128 * 2)
                    .as_chunks_mut::<2>()
                    .0
                    .fill([0xf8, 0]);
            }
        }
        if p.bump_stamp {
            p.generation += 1;
        }
        DRAW_NEED_CPU
    } else {
        p.accepted += 1;
        DRAW_OK
    }
}

unsafe extern "C" fn landing(user: *mut c_void, address: *mut u32) -> u32 {
    let (p, address) = unsafe { (&mut *user.cast::<Probe>(), &mut *address) };
    p.reports += 1;
    if let Some((start, len)) = p.landing_override {
        *address = start;
        return len;
    }
    if p.land_red.is_null() {
        return 0;
    }
    *address = (p.land_red as usize - p.ram_base) as u32;
    128 * 128 * 2
}

unsafe extern "C" fn legacy(user: *mut c_void, draw: *const RlflDraw) {
    // SAFETY: a callback-scoped ABI4 packet and the live test user.
    let (p, d) = unsafe { (&mut *user.cast::<Probe>(), &*draw) };
    p.legacy += 1;
    let m = d.maps[0];
    if m.used == 1 && !m.rgba.is_null() {
        // SAFETY: the one-level lesson fixture supplies the reported bytes.
        p.legacy_rgba =
            unsafe { std::slice::from_raw_parts(m.rgba, m.width as usize * m.height as usize * 4) }
                .to_vec();
    }
}

unsafe extern "C" fn empty(user: *mut c_void, _: u32, _: u32) {
    // SAFETY: the harness keeps the probe alive throughout all callbacks.
    unsafe { (*user.cast::<Probe>()).empty += 1 };
}

unsafe extern "C" fn finish(user: *mut c_void) {
    // SAFETY: the harness keeps the probe alive throughout all callbacks.
    unsafe { (*user.cast::<Probe>()).finishes += 1 };
}

unsafe extern "C" fn stamp(user: *mut c_void, _: u32, _: u32) -> u64 {
    // SAFETY: the harness keeps the probe alive throughout all callbacks.
    unsafe { (*user.cast::<Probe>()).generation }
}

struct Harness {
    g: *mut Rlfl,
    probe: Box<UnsafeCell<Probe>>,
    _ram: Vec<u8>,
}
impl Harness {
    fn new() -> Self {
        let mut ram = mem1();
        let probe = Box::new(UnsafeCell::new(Probe {
            ram_base: ram.as_ptr() as usize,
            ..Probe::default()
        }));
        let sink = RlflSink {
            user: probe.get().cast(),
            draw: Some(legacy),
            copy: None,
            finish: Some(finish),
            token: None,
            feedback: None,
        };
        // SAFETY: RAM and probe live until Drop, and rlfl_new copies the sink.
        let g = unsafe { rlfl_new(ram.as_mut_ptr(), ram.len(), &sink) };
        assert!(!g.is_null());
        Self {
            g,
            probe,
            _ram: ram,
        }
    }

    fn cfg(&self) -> RlflTextureViewsV1 {
        RlflTextureViewsV1 {
            version: 1,
            size: std::mem::size_of::<RlflTextureViewsV1>() as u32,
            user: self.probe.get().cast(),
            query: Some(query),
            draw: Some(typed),
        }
    }

    fn enable(&self) {
        // SAFETY: the setter copies cfg, and the callbacks/user outlive the binding.
        unsafe {
            assert_eq!(
                rlfl_set_stamps(self.g, Some(stamp), self.probe.get().cast()),
                0
            );
            assert_eq!(rlfl_set_texture_views_v1(self.g, &self.cfg()), 0);
            assert_eq!(rlfl_set_retry_landing_v1(self.g, Some(landing)), 0);
        }
    }

    fn write(&mut self, bytes: &[u8]) -> c_int {
        // SAFETY: no references to the probe are held across this mutable call.
        unsafe { rlfl_write(self.g, bytes.as_ptr(), bytes.len()) }
    }

    fn p(&mut self) -> &mut Probe {
        self.probe.get_mut()
    }

    fn epoch(&mut self) -> u64 {
        assert_eq!(self.write(LESSON8), 0);
        self.p()
            .queries
            .last()
            .expect("expected exact-view query")
            .binding_epoch
    }
}
impl Drop for Harness {
    fn drop(&mut self) {
        // SAFETY: g is live and freed exactly once before the backing RAM and probe.
        unsafe { rlfl_free(self.g) };
    }
}

#[test]
fn typed_retry_uses_identical_prepared_draw_and_exact_legacy_pixels() {
    let mut base = Harness::new();
    assert_eq!(base.write(LESSON8), 0);
    assert_eq!(base.p().legacy, 1);
    assert_eq!(base.p().legacy_rgba.len(), 128 * 128 * 4);

    let mut h = Harness::new();
    h.enable();
    h.p().reject_resident = true;
    assert_eq!(h.write(LESSON8), 0);
    let p = h.p();
    assert_eq!(
        (p.queries.len(), p.draws.len(), p.accepted, p.legacy),
        (1, 2, 1, 0)
    );
    let (a, ep, resident, resident_null) = p.draws[0];
    let (b, ep2, cpu, cpu_null) = p.draws[1];
    assert_eq!(
        a, b,
        "geometry, program and register buffers must not be rebuilt"
    );
    assert_eq!(ep, ep2);
    assert_eq!(p.queries[0].binding_epoch, ep);
    assert_eq!(p.queries[0].address, 0xe86 << 5);
    assert_eq!(p.queries[0].byte_len, 128 * 128 * 2);
    assert_eq!(p.queries[0].stride, 128 * 8);
    assert_eq!(p.queries[0].format, 4);
    assert_eq!(
        (resident.kind, resident.token, resident.id),
        (MAP_RESIDENT_IMAGE, 1, 0)
    );
    assert!(resident_null);
    assert_eq!((cpu.kind, cpu.token), (MAP_CPU_RGBA, 0));
    assert!(!cpu_null);
    assert_eq!(
        (resident.width, resident.height, resident.levels),
        (cpu.width, cpu.height, cpu.levels)
    );
    assert_eq!(
        (
            resident.wrap_s,
            resident.wrap_t,
            resident.mag_linear,
            resident.min_linear
        ),
        (cpu.wrap_s, cpu.wrap_t, cpu.mag_linear, cpu.min_linear)
    );
    assert_eq!(p.cpu_rgba, base.p().legacy_rgba);
}

#[test]
fn second_need_cpu_is_an_error_without_duplicate_draw_or_finish() {
    let mut h = Harness::new();
    h.enable();
    h.p().reject_resident = true;
    h.p().reject_cpu = true;
    assert_eq!(h.write(LESSON8), -1);
    // SAFETY: g is live; the error pointer is consumed before any further write.
    let message = unsafe { std::ffi::CStr::from_ptr(rlfl_error(h.g)) }.to_string_lossy();
    assert!(message.contains("typed draw rejected CPU"), "{message}");
    let p = h.p();
    assert_eq!(
        (
            p.queries.len(),
            p.draws.len(),
            p.accepted,
            p.legacy,
            p.finishes
        ),
        (1, 2, 0, 0, 1)
    );
}

#[test]
fn compact_empty_precedes_typed_and_invalid_configuration_preserves_binding() {
    let mut h = Harness::new();
    h.enable();
    let short = [1u32, 8];
    let missing = RlflTextureViewsV1 {
        draw: None,
        ..h.cfg()
    };
    let future = RlflTextureViewsV1 {
        version: 2,
        ..h.cfg()
    };
    // SAFETY: live g, valid config backing, and the copied sink matches its user.
    unsafe {
        assert_eq!(rlfl_set_texture_views_v1(h.g, short.as_ptr().cast()), -1);
        assert_eq!(rlfl_set_texture_views_v1(h.g, &missing), -1);
        assert_eq!(rlfl_set_texture_views_v1(h.g, &future), -1);
        assert_eq!(rlfl_set_empty_sink(h.g, Some(empty)), 0);
    }
    assert_eq!(h.write(&[0x90, 0, 0]), 0);
    let p = h.p();
    assert_eq!(
        (p.empty, p.queries.len(), p.draws.len(), p.legacy),
        (1, 0, 0, 0)
    );
    assert_eq!(h.write(LESSON8), 0);
    assert_eq!(
        (h.p().queries.len(), h.p().accepted, h.p().legacy),
        (1, 1, 0)
    );
    // SAFETY: NULL disables only the extension; legacy callbacks stay alive.
    unsafe { assert_eq!(rlfl_set_texture_views_v1(h.g, std::ptr::null()), 0) };
    assert_eq!(h.write(LESSON8), 0);
    assert_eq!(
        (h.p().queries.len(), h.p().accepted, h.p().legacy),
        (1, 1, 1)
    );
}

#[test]
fn each_draw_queries_fresh_generation_and_binding_epoch() {
    let mut h = Harness::new();
    h.enable();
    assert_eq!(h.write(LESSON8), 0);
    h.p().generation = 29;
    assert_eq!(h.write(LESSON8), 0);
    // SAFETY: detach is outside write and neither call requires RAM backing.
    unsafe { assert_eq!(rlfl_set_mem2(h.g, std::ptr::null(), 0), 0) };
    assert_eq!(h.write(LESSON8), 0);
    h.p().no_token = true;
    assert_eq!(h.write(LESSON8), 0);
    let p = h.p();
    assert_eq!(p.queries.len(), 4);
    assert_eq!(p.draws.len(), 4);
    assert_eq!(p.queries[0].binding_epoch, p.queries[1].binding_epoch);
    assert!(p.queries[2].binding_epoch > p.queries[1].binding_epoch);
    assert_eq!(p.queries[1].generation, 29);
    assert_eq!(
        p.draws.iter().map(|d| d.2.token).collect::<Vec<_>>(),
        [1, 2, 3, 0]
    );
    assert_eq!(p.draws[3].2.kind, MAP_CPU_RGBA);
    assert_eq!((p.accepted, p.legacy), (4, 0));
}

#[test]
fn mem2_with_matching_mem1_offset_is_never_queried_as_resident() {
    let mut h = Harness::new();
    h.enable();
    let mut fifo = LESSON8.to_vec();
    let image3 = fifo
        .windows(5)
        .position(|bytes| bytes == [0x61, 0x94, 0x00, 0x0e, 0x86])
        .expect("fixture programs map 0's image address");
    fifo[image3 + 2] = 0x80;
    let mut mem2 = vec![0; (0xe86 << 5) + 128 * 128 * 2];
    mem2[(0xe86 << 5)..].as_chunks_mut::<2>().0.fill([0xf8, 0]);
    // SAFETY: the bank remains live until the explicit detach below.
    unsafe { assert_eq!(rlfl_set_mem2(h.g, mem2.as_ptr(), mem2.len()), 0) };
    assert_eq!(h.write(&fifo), 0);
    let p = h.p();
    assert!(p.queries.is_empty());
    assert_eq!(
        (p.draws.len(), p.accepted, p.legacy, p.draws[0].2.kind),
        (1, 1, 0, MAP_CPU_RGBA)
    );
    assert!(
        p.cpu_rgba
            .as_chunks::<4>()
            .0
            .iter()
            .all(|rgba| *rgba == [255, 0, 0, 255])
    );
    assert_eq!(p.cpu_rgba.len(), 128 * 128 * 4);
    // SAFETY: setter is called outside the callback/write; no bank remains bound.
    unsafe { assert_eq!(rlfl_set_mem2(h.g, core::ptr::null(), 0), 0) };
}

#[test]
fn provider_rejects_earlier_epoch_and_draw_retries_cpu_once() {
    let mut h = Harness::new();
    h.enable();
    assert_eq!(h.write(LESSON8), 0);
    let first = h.p().queries[0].binding_epoch;
    let bank = [0; 64];
    // SAFETY: the bank remains live through the final detach. Setters do not
    // run from a write, and reissuing the same binding still changes identity.
    unsafe {
        assert_eq!(rlfl_set_mem2(h.g, bank.as_ptr(), bank.len()), 0);
        assert_eq!(rlfl_set_mem2(h.g, bank.as_ptr(), bank.len()), 0);
        assert_eq!(rlfl_set_mem2(h.g, core::ptr::null(), 0), 0);
    }
    // The provider deliberately offers an earlier token; the frontend does
    // not interpret it. Its owner uses the packet epoch to reject it.
    h.p().previous_token = Some(1);
    h.p().required_epoch = Some(first);
    assert_eq!(h.write(LESSON8), 0);
    let p = h.p();
    assert!(p.queries[1].binding_epoch > first);
    assert_eq!(p.draws.len(), 3);
    assert_eq!((p.draws[1].2.token, p.draws[2].2.kind), (1, MAP_CPU_RGBA));
    assert_eq!((p.accepted, p.legacy), (2, 0));
}

#[test]
fn provider_without_a_stamp_or_with_zero_token_cannot_use_residency() {
    let mut h = Harness::new();
    // SAFETY: callbacks and user remain valid through Drop.
    unsafe { assert_eq!(rlfl_set_texture_views_v1(h.g, &h.cfg()), 0) };
    assert_eq!(h.write(LESSON8), 0);
    let p = h.p();
    assert!(p.queries.is_empty());
    assert_eq!(
        (p.draws.len(), p.draws[0].2.kind, p.accepted, p.legacy),
        (1, MAP_CPU_RGBA, 1, 0)
    );

    h.enable();
    h.p().no_token = true;
    h.p().reject_cpu = true;
    assert_eq!(h.write(LESSON8), -1);
    let p = h.p();
    assert_eq!(
        (p.queries.len(), p.draws.len(), p.accepted, p.legacy),
        (1, 2, 1, 0)
    );
}

#[test]
fn each_successful_binding_change_advances_epoch_but_invalid_inputs_do_not() {
    let mut h = Harness::new();
    h.enable();
    let mut epoch = h.epoch();
    let bank = [0; 64];
    for (pointer, len) in [
        (bank.as_ptr(), bank.len()),
        (bank.as_ptr(), bank.len()),
        (core::ptr::null(), 0),
        (bank.as_ptr(), bank.len()),
        (core::ptr::null(), 0),
    ] {
        // SAFETY: the bank stays alive until the final detach; no write is active.
        unsafe { assert_eq!(rlfl_set_mem2(h.g, pointer, len), 0) };
        let next = h.epoch();
        assert_eq!(next, epoch + 1);
        epoch = next;
    }
    // SAFETY: bindings use the live probe/config, outside a write.
    unsafe {
        assert_eq!(rlfl_set_stamps(h.g, Some(stamp), h.probe.get().cast()), 0);
        assert_eq!(h.epoch(), epoch + 1);
        let invalid = RlflTextureViewsV1 {
            query: None,
            ..h.cfg()
        };
        assert_eq!(rlfl_set_texture_views_v1(h.g, &invalid), -1);
        assert_eq!(rlfl_set_mem2(h.g, core::ptr::null(), 1), -1);
        assert_eq!(h.epoch(), epoch + 1);
        assert_eq!(rlfl_set_texture_views_v1(h.g, &h.cfg()), 0);
        assert_eq!(h.epoch(), epoch + 2);
        assert_eq!(rlfl_set_texture_views_v1(h.g, core::ptr::null()), 0);
        assert_eq!(h.write(LESSON8), 0);
        assert_eq!(h.p().legacy, 1);
        assert_eq!(rlfl_set_texture_views_v1(h.g, &h.cfg()), 0);
        assert_eq!(h.epoch(), epoch + 4);
    }
}

#[test]
fn stale_generation_retries_once_using_new_landed_pixels_even_with_a_cpu_cache() {
    let mut h = Harness::new();
    h.enable();
    let epoch = h.epoch();
    let old_token = h.p().draws[0].2.token;
    h.p().generation = 29;
    h.p().no_token = true;
    assert_eq!(h.epoch(), epoch); // Prime the CPU cache at the current generation.
    let before = h.p().cpu_rgba.clone();
    let tex = h._ram.as_mut_ptr().wrapping_add(0xe86 << 5);
    let p = h.p();
    p.no_token = false;
    p.previous_token = Some(old_token);
    p.required_generation = Some(0); // Deliberately returns the stale token at this epoch.
    p.land_red = tex;
    assert_eq!(h.epoch(), epoch);
    let p = h.p();
    assert_eq!(
        (p.queries.len(), p.draws.len(), p.accepted, p.legacy),
        (3, 4, 3, 0)
    );
    assert_eq!(p.queries[2].generation, 29);
    assert_eq!(p.draws[2].0, p.draws[3].0);
    assert_eq!(
        (p.draws[2].2.kind, p.draws[3].2.kind),
        (MAP_RESIDENT_IMAGE, MAP_CPU_RGBA)
    );
    assert_ne!(p.cpu_rgba, before);
    assert_eq!(p.cpu_rgba, [255, 0, 0, 255].repeat(128 * 128));
}

#[test]
fn retry_invalidates_an_inactive_ram_alias_at_the_same_generation() {
    let mut map1 = LESSON8.to_vec();
    let image3 = map1
        .windows(5)
        .position(|bytes| bytes == [0x61, 0x94, 0, 0x0e, 0x86])
        .expect("fixture programs map 0's image address");
    map1.splice(
        image3 + 5..image3 + 5,
        [
            0x61, 0x28, 0x04, 0x90, 0x41, // Direct stage uses map 1 only.
            0x61, 0x89, 0x41, 0xfc, 0x7f, // Same RGB565 dimensions as map 0.
            0x61, 0x95, 0, 0x0e, 0x86, // Same RAM range.
        ],
    );
    let mut h = Harness::new();
    h.enable();
    h.p().generation = 29;
    h.p().no_token = true;
    assert_eq!(h.write(&map1), 0);
    assert_eq!(h.p().alias_rgba.len(), 1);

    let tex = h._ram.as_mut_ptr().wrapping_add(0xe86 << 5);
    let p = h.p();
    p.no_token = false;
    p.reject_resident = true;
    p.land_red = tex;
    assert_eq!(h.write(LESSON8), 0);
    let p = h.p();
    assert_eq!(p.alias_rgba.len(), 1, "map 1 inactive during retry");
    assert_eq!(p.cpu_rgba, [255, 0, 0, 255].repeat(128 * 128));

    p.no_token = true;
    assert_eq!(h.write(&map1), 0);
    let p = h.p();
    assert_eq!((p.queries.len(), p.draws.len(), p.accepted), (3, 4, 3));
    assert!(p.queries.iter().all(|q| q.generation == 29));
    assert_eq!(p.alias_rgba.len(), 2);
    assert!(p.alias_rgba[0] != p.cpu_rgba);
    assert!(
        p.alias_rgba[1] == p.cpu_rgba,
        "inactive RAM alias stayed stale"
    );
}

fn mixed_fifo(manual: bool) -> Vec<u8> {
    let image1 = if manual { 0x20 } else { 0 };
    let mut fifo = LESSON8.to_vec();
    let genmode = fifo
        .windows(5)
        .position(|bytes| bytes == [0x61, 0x00, 0x00, 0x00, 0x11])
        .expect("fixture's final GENMODE");
    fifo[genmode + 2] |= 1; // One indirect stage in addition to the direct stage.
    let image3 = fifo
        .windows(5)
        .position(|bytes| bytes == [0x61, 0x94, 0x00, 0x0e, 0x86])
        .expect("fixture programs map 0's image address");
    fifo.splice(
        image3 + 5..image3 + 5,
        [
            0x61, 0x27, 0, 0, 1, // Indirect stage uses map 1 and coordinate 0.
            0x61, 0x89, 0x41, 0xfc, 0x7e, // RGB565, 127x128: not an exact view.
            0x61, 0x8d, image1, 0, 0, // IMAGE1: TMEM or RAM.
            0x61, 0x95, 0, 0x0e, 0x86, // Same address as map 0 when RAM-backed.
        ],
    );
    fifo
}

#[test]
fn retry_does_not_rehash_an_adjacent_mem1_map() {
    let mut fifo = mixed_fifo(false);
    let image3 = fifo
        .windows(5)
        .position(|bytes| bytes == [0x61, 0x95, 0, 0x0e, 0x86])
        .expect("map 1 image address");
    const IMAGE_BYTES: usize = 128 * 128 * 2;
    const NEXT: usize = (0xe86 << 5) + IMAGE_BYTES;
    fifo[image3 + 3..image3 + 5].copy_from_slice(&((NEXT >> 5) as u16).to_be_bytes());
    let mut h = Harness::new();
    h._ram[NEXT..NEXT + IMAGE_BYTES]
        .as_chunks_mut::<2>()
        .0
        .fill([0, 0x1f]);
    h.enable();
    let tex = h._ram.as_mut_ptr().wrapping_add(0xe86 << 5);
    let p = h.p();
    p.generation = 29;
    p.reject_resident = true;
    p.land_red = tex;
    assert_eq!(h.write(&fifo), 0);
    let p = h.p();
    assert_eq!((p.queries.len(), p.draws.len(), p.accepted), (1, 2, 1));
    assert_eq!(p.draws[0].2.kind, MAP_RESIDENT_IMAGE);
    assert_eq!(p.draws[1].2.kind, MAP_CPU_RGBA);
    assert_eq!(p.cpu_rgba, [255, 0, 0, 255].repeat(128 * 128));
    assert_eq!(p.alias_rgba.len(), 2);
    let blue = [0, 0, 255, 255].repeat(127 * 128);
    assert!(p.alias_rgba.iter().all(|map| *map == blue));
    let hashed = unsafe { (*h.g).gpu.texture_bytes_hashed() };
    assert_eq!(hashed, 2 * IMAGE_BYTES as u64, "hash each image only once");
}

#[test]
fn mem1_retry_does_not_rehash_a_disjoint_mem2_map() {
    let mut fifo = mixed_fifo(false);
    let image3 = fifo
        .windows(5)
        .position(|bytes| bytes == [0x61, 0x95, 0, 0x0e, 0x86])
        .expect("map 1 image address");
    fifo[image3 + 2] = 0x80;
    const IMAGE_BYTES: usize = 128 * 128 * 2;
    let mut mem2 = vec![0; (0xe86 << 5) + IMAGE_BYTES];
    mem2[(0xe86 << 5)..].as_chunks_mut::<2>().0.fill([0, 0x1f]);
    let mut h = Harness::new();
    h.enable();
    unsafe { assert_eq!(rlfl_set_mem2(h.g, mem2.as_ptr(), mem2.len()), 0) };
    let tex = h._ram.as_mut_ptr().wrapping_add(0xe86 << 5);
    let p = h.p();
    p.generation = 29;
    p.reject_resident = true;
    p.land_red = tex;
    assert_eq!(h.write(&fifo), 0);
    let p = h.p();
    assert_eq!((p.queries.len(), p.draws.len(), p.accepted), (1, 2, 1));
    assert_eq!(p.draws[0].2.kind, MAP_RESIDENT_IMAGE);
    assert_eq!(p.draws[1].2.kind, MAP_CPU_RGBA);
    assert_eq!(p.cpu_rgba, [255, 0, 0, 255].repeat(128 * 128));
    assert_eq!(p.alias_rgba.len(), 2);
    let blue = [0, 0, 255, 255].repeat(127 * 128);
    assert!(p.alias_rgba.iter().all(|map| *map == blue));
    let hashed = unsafe { (*h.g).gpu.texture_bytes_hashed() };
    assert_eq!(hashed, 2 * IMAGE_BYTES as u64, "hash each bank only once");
}

const TEX_START: usize = 0xe86 << 5;
const TILED_BYTES: usize = 128 * 128 * 2;

fn blue_cpu_map(start: usize) -> (Harness, Vec<u8>) {
    let mut fifo = mixed_fifo(false);
    let image3 = fifo
        .windows(5)
        .position(|bytes| bytes == [0x61, 0x95, 0, 0x0e, 0x86])
        .expect("map 1 image address");
    fifo[image3 + 3..image3 + 5].copy_from_slice(&((start >> 5) as u16).to_be_bytes());
    let mut h = Harness::new();
    h._ram[start..start + TILED_BYTES]
        .as_chunks_mut::<2>()
        .0
        .fill([0, 0x1f]);
    h.enable();
    h.p().reject_resident = true;
    (h, fifo)
}

#[test]
fn retry_refreshes_only_the_last_tile_of_a_partial_alias() {
    let (mut h, fifo) = blue_cpu_map(TEX_START - TILED_BYTES + 32);
    h.p().land_red = h._ram.as_mut_ptr().wrapping_add(TEX_START);
    assert_eq!(h.write(&fifo), 0);
    let p = h.p();
    assert_eq!((p.reports, p.accepted, p.alias_rgba.len()), (1, 1, 2));
    let mut expected = [0, 0, 255, 255].repeat(127 * 128);
    assert!(p.alias_rgba[0] == expected);
    for y in 124..128 {
        let end = (y + 1) * 127 * 4;
        expected[end - 12..end].copy_from_slice(&[255, 0, 0, 255].repeat(3));
    }
    assert!(p.alias_rgba[1] == expected);
    assert!(p.cpu_rgba == [255, 0, 0, 255].repeat(128 * 128));
}

#[test]
fn retry_rechecks_changed_stamps_outside_the_landing() {
    let (mut h, fifo) = blue_cpu_map(TEX_START + TILED_BYTES);
    h.p().land_red = h._ram.as_mut_ptr().wrapping_add(TEX_START);
    h.p().bump_stamp = true;
    assert_eq!(h.write(&fifo), 0);
    let p = h.p();
    assert_eq!((p.reports, p.generation, p.alias_rgba.len()), (1, 1, 2));
    let blue = [0, 0, 255, 255].repeat(127 * 128);
    assert!(p.alias_rgba.iter().all(|map| *map == blue));
    assert_eq!(
        unsafe { (*h.g).gpu.texture_bytes_hashed() },
        3 * TILED_BYTES as u64
    );
}

#[test]
fn unreported_mem2_write_refreshes_the_other_bank_at_the_same_stamp() {
    let mut fifo = mixed_fifo(false);
    let image3 = fifo
        .windows(5)
        .position(|bytes| bytes == [0x61, 0x95, 0, 0x0e, 0x86])
        .expect("map 1 image address");
    fifo[image3 + 2] = 0x80;
    let mut mem2 = vec![0; TEX_START + TILED_BYTES];
    mem2[TEX_START..].as_chunks_mut::<2>().0.fill([0, 0x1f]);
    let mut h = Harness::new();
    h.enable();
    unsafe { assert_eq!(rlfl_set_mem2(h.g, mem2.as_mut_ptr(), mem2.len()), 0) };
    let p = h.p();
    p.reject_resident = true;
    p.land_red = mem2.as_mut_ptr().wrapping_add(TEX_START);
    p.landing_override = Some((0, 0));
    assert_eq!(h.write(&fifo), 0);
    let p = h.p();
    assert_eq!((p.reports, p.alias_rgba.len(), p.accepted), (1, 2, 1));
    assert!(p.alias_rgba[0] == [0, 0, 255, 255].repeat(127 * 128));
    assert!(p.alias_rgba[1] == [255, 0, 0, 255].repeat(127 * 128));
}

#[test]
fn unrelated_landing_is_visible_with_precise_missing_or_invalid_metadata() {
    let next = TEX_START + TILED_BYTES;
    for (replace, report) in [
        (false, None),
        (true, None),
        (false, Some((0, 0))),
        (false, Some((u32::MAX, 32))),
        (false, Some((0x1000_0000, 32))),
        (false, Some((24 << 20, 32))),
    ] {
        let (mut h, fifo) = blue_cpu_map(next);
        if replace {
            unsafe { assert_eq!(rlfl_set_texture_views_v1(h.g, &h.cfg()), 0) };
        }
        h.p().land_red = h._ram.as_mut_ptr().wrapping_add(next);
        h.p().landing_override = report;
        assert_eq!(h.write(&fifo), 0);
        let p = h.p();
        assert_eq!(p.reports, usize::from(!replace));
        assert_eq!((p.queries.len(), p.alias_rgba.len(), p.accepted), (1, 2, 1));
        assert!(p.alias_rgba[0] == [0, 0, 255, 255].repeat(127 * 128));
        assert!(p.alias_rgba[1] == [255, 0, 0, 255].repeat(127 * 128));
    }
}

#[test]
fn mixed_retry_preserves_the_tmem_slot() {
    let fifo = mixed_fifo(true);
    let mut h = Harness::new();
    h.enable();
    let tex = h._ram.as_mut_ptr().wrapping_add(0xe86 << 5);
    let p = h.p();
    p.reject_resident = true;
    p.land_red = tex;
    assert_eq!(h.write(&fifo), 0);
    let p = h.p();
    assert_eq!((p.queries.len(), p.draws.len(), p.accepted), (1, 2, 1));
    assert_eq!(p.cpu_rgba, [255, 0, 0, 255].repeat(128 * 128));
    assert_eq!(p.alias_rgba.len(), 2);
    assert!(p.alias_rgba[0] == p.alias_rgba[1]);
    assert_eq!(p.alias_rgba[1].len(), 127 * 128 * 4);
    let black = [0, 0, 0, 255];
    assert!(
        p.alias_rgba[1]
            .as_chunks::<4>()
            .0
            .iter()
            .all(|px| *px == black)
    );

    // Both maps must still hit their last slots, not just the content cache.
    p.no_token = true;
    assert_eq!(h.write(&fifo), 0);
    // SAFETY: the harness owns the live GPU and no callback is running.
    let hashed = unsafe { (*h.g).gpu.texture_bytes_hashed() };
    assert_eq!(hashed, 2 * 128 * 128 * 2); // 127-wide map rounds up to full tiles.
}

#[test]
fn mixed_retry_refreshes_the_cpu_alias_without_a_generation_change() {
    let fifo = mixed_fifo(false);

    let mut h = Harness::new();
    h.enable();
    let tex = h._ram.as_mut_ptr().wrapping_add(0xe86 << 5);
    let p = h.p();
    p.generation = 29;
    p.reject_resident = true;
    p.land_red = tex;
    assert_eq!(h.write(&fifo), 0);
    let p = h.p();
    assert_eq!(
        (p.queries.len(), p.draws.len(), p.accepted, p.legacy),
        (1, 2, 1, 0)
    );
    assert_eq!((p.queries[0].generation, p.generation), (29, 29));
    assert_eq!(
        p.draws[0].0, p.draws[1].0,
        "prepared geometry must be reused"
    );
    assert_eq!(
        (p.draws[0].2.kind, p.draws[1].2.kind),
        (MAP_RESIDENT_IMAGE, MAP_CPU_RGBA)
    );
    let [before, after] = p.alias_rgba.as_slice() else {
        panic!("map 1 must be a CPU map on both attempts");
    };
    let red = [255, 0, 0, 255];
    assert!(
        p.cpu_rgba
            .as_chunks::<4>()
            .0
            .iter()
            .all(|pixel| *pixel == red)
    );
    assert_eq!(p.cpu_rgba.len(), 128 * 128 * 4);
    assert_eq!(before.len(), 127 * 128 * 4);
    assert!(before.as_chunks::<4>().0.iter().any(|pixel| *pixel != red));
    assert_eq!(after.len(), 127 * 128 * 4);
    assert!(
        after.as_chunks::<4>().0.iter().all(|pixel| *pixel == red),
        "CPU alias retained stale pixels"
    );
}

#[test]
fn unknown_typed_status_is_a_fault_and_does_not_retry() {
    let mut h = Harness::new();
    h.enable();
    h.p().unknown_status = Some(-73);
    assert_eq!(h.write(LESSON8), -1);
    // SAFETY: g is live and the error string is read before another write.
    let message = unsafe { std::ffi::CStr::from_ptr(rlfl_error(h.g)) }.to_string_lossy();
    assert!(
        message.contains("unknown typed draw status -73"),
        "{message}"
    );
    let p = h.p();
    assert_eq!(
        (
            p.queries.len(),
            p.draws.len(),
            p.accepted,
            p.legacy,
            p.finishes
        ),
        (1, 1, 0, 0, 1)
    );
}
