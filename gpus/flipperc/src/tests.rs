use super::*;

#[path = "tests/texture_views.rs"]
mod texture_views;

/// Frame 1 of devkitPro's neheGX lesson 8 as its CPU wrote the gather pipe.
const LESSON8: &[u8] = include_bytes!("../../flipper/src/testdata/lesson08-frame1.fifo");

/// A draw's fields as the sink saw them: key, program sizes, primitive,
/// the first vertex, register words, map 0's used flag and width, the
/// viewport, the scissor and texel (5, 9) of map 0.
type SeenDraw = (
    u64,
    usize,
    usize,
    u32,
    Vec<f32>,
    u32,
    [u32; 2],
    [f32; 4],
    [u32; 4],
    u32,
);

#[derive(Default)]
struct Seen {
    log: Vec<String>,
    draw: Option<SeenDraw>,
    copies: Vec<RlflCopy>,
}

unsafe extern "C" fn on_draw(user: *mut c_void, d: *const RlflDraw) {
    // SAFETY: the test's user is a Seen; the draw is valid during the call.
    let (s, d) = unsafe { (&mut *(user as *mut Seen), &*d) };
    s.log.push("draw".into());
    // SAFETY: every pointer holds the counts beside it during the call.
    let verts =
        unsafe { std::slice::from_raw_parts(d.vertices, d.vertex_count as usize * VERTEX_FLOATS) };
    let m = d.maps[0];
    // SAFETY: a used map's rgba holds width * height texels.
    let px = unsafe { (m.rgba.add((9 * 128 + 5) * 4) as *const u32).read_unaligned() };
    // SAFETY: as above.
    let magic = unsafe { (*d.vert, *d.frag) };
    assert_eq!(magic, (0x0723_0203, 0x0723_0203), "SPIR-V magic");
    s.draw = Some((
        d.key,
        d.vert_words,
        d.frag_words,
        d.prim as u32,
        verts[..VERTEX_FLOATS].to_vec(),
        d.regs_words,
        [m.used, m.width],
        [d.vp_x, d.vp_y, d.vp_w, d.vp_h],
        d.scissor,
        px,
    ));
    assert!(d.maps[1..].iter().all(|m| m.used == 0));
}

unsafe extern "C" fn on_copy(user: *mut c_void, c: *const RlflCopy) {
    // SAFETY: as in on_draw.
    let (s, c) = unsafe { (&mut *(user as *mut Seen), &*c) };
    s.log.push("copy".into());
    s.copies.push(RlflCopy { ..*c });
}

unsafe extern "C" fn on_finish(user: *mut c_void) {
    // SAFETY: as in on_draw.
    unsafe { &mut *(user as *mut Seen) }
        .log
        .push("finish".into());
}

/// A main memory holding lesson 8's texture (RGB565 128x128 at 0xE86 << 5)
/// with each 4x4 tile filled with its number.
fn mem1() -> Vec<u8> {
    let mut mem = vec![0u8; 24 << 20];
    let tex = 0xE86usize << 5;
    for t in 0..32 * 32 {
        for k in 0..16 {
            mem[tex + 32 * t + 2 * k..][..2].copy_from_slice(&(t as u16).to_be_bytes());
        }
    }
    mem
}

#[test]
fn cpu_efb_access_sees_complete_bp_writes_without_a_draw() {
    let cmd = [0x61_u8, 0x43, 0, 0, 0x1a];
    // SAFETY: no memory or sink, and cmd is live across both writes.
    unsafe {
        let g = rlfl_new(std::ptr::null(), 0, std::ptr::null());
        assert!(!g.is_null());
        assert_eq!(rlfl_write(g, cmd.as_ptr(), 4), 0);
        assert_eq!(rlfl_zcontrol(g), 0);
        assert_eq!(rlfl_write(g, cmd[4..].as_ptr(), 1), 0);
        assert_eq!(rlfl_zcontrol(g), 0x1a);
        rlfl_free(g);
    }
}

#[test]
fn empty_display_lists_still_require_a_valid_ram_address_without_views() {
    let mem1 = [0u8; 64];
    let mem2 = [0u8; 64];
    // SAFETY: both banks remain live until the front end is freed.
    unsafe {
        let g = rlfl_new(mem1.as_ptr(), mem1.len(), std::ptr::null());
        assert!(!g.is_null());
        let call = |addr: u32| {
            let mut packet = [0u8; 9];
            packet[0] = 0x40;
            packet[1..5].copy_from_slice(&addr.to_be_bytes());
            rlfl_write(g, packet.as_ptr(), packet.len())
        };
        assert_eq!(call(0x8000_0020), 0, "inside MEM1");
        assert_eq!(call(0x8000_0040), 0, "exactly at MEM1 end");
        assert_eq!(call(0x8000_0060), -1, "past MEM1 end");
        assert_eq!(call(0x9000_0000), -1, "unbound MEM2");
        assert_eq!(rlfl_set_mem2(g, mem2.as_ptr(), mem2.len()), 0);
        assert_eq!(call(0x9000_0040), 0, "exactly at MEM2 end");
        assert_eq!(call(0x9000_0060), -1, "past MEM2 end");
        rlfl_free(g);
    }
}

#[test]
fn a_wii_front_end_reads_display_lists_from_mem2() {
    unsafe extern "C" fn finish(user: *mut c_void) {
        // SAFETY: the test supplies a live counter through the sink.
        unsafe { *user.cast::<u32>() += 1 };
    }
    // A display list at MEM2's start (physical 0x1000_0000): a draw-done BP
    // write, BP 0x45 = 2, that finishes.
    let mut mem2 = [0u8; 64];
    mem2[..5].copy_from_slice(&[0x61, 0x45, 0, 0, 2]);
    let mem1 = [0u8; 64];
    let mut finishes = 0u32;
    let sink = RlflSink {
        user: (&mut finishes as *mut u32).cast(),
        draw: None,
        copy: None,
        finish: Some(finish),
        token: None,
        feedback: None,
    };
    let call = [0x40_u8, 0x10, 0, 0, 0, 0, 0, 0, 32];
    // SAFETY: mem1, mem2 and finishes outlive g; the sink matches its user.
    unsafe {
        let g = rlfl_new(mem1.as_ptr(), mem1.len(), &sink);
        assert_ne!(
            rlfl_write(g, call.as_ptr(), call.len()),
            0,
            "MEM1 only: outside memory"
        );
        assert_eq!(finishes, 0);
        assert_eq!(rlfl_set_mem2(g, mem2.as_ptr(), mem2.len()), 0);
        assert_eq!(rlfl_write(g, call.as_ptr(), call.len()), 0);
        assert_eq!(finishes, 1);
        rlfl_free(g);
        assert_eq!(rlfl_set_mem2(std::ptr::null_mut(), mem2.as_ptr(), 1), -1);
    }
}

#[test]
fn a_sink_can_rewrite_either_ram_bank_before_the_next_list_read() {
    struct Writer {
        ram: *mut u8,
        finishes: u32,
    }
    unsafe extern "C" fn finish(user: *mut c_void) {
        // SAFETY: the test keeps Writer and its UnsafeCell RAM alive.
        let writer = unsafe { &mut *user.cast::<Writer>() };
        writer.finishes += 1;
        if writer.finishes == 1 {
            // SAFETY: no GPU memory read is live during the sink callback.
            unsafe {
                writer
                    .ram
                    .add(32)
                    .copy_from_nonoverlapping([0x61, 0x45, 0, 0, 2].as_ptr(), 5)
            };
        }
    }
    for address in [0x0000_0020u32, 0x1000_0020] {
        let mem1 = std::cell::UnsafeCell::new([0u8; 64]);
        let mem2 = std::cell::UnsafeCell::new([0u8; 64]);
        let mut writer = Writer {
            ram: if address < 0x1000_0000 {
                mem1.get().cast()
            } else {
                mem2.get().cast()
            },
            finishes: 0,
        };
        let sink = RlflSink {
            user: (&mut writer as *mut Writer).cast(),
            finish: Some(finish),
            draw: None,
            copy: None,
            token: None,
            feedback: None,
        };
        let mut stream = vec![0x61, 0x45, 0, 0, 2, 0x40];
        stream.extend_from_slice(&address.to_be_bytes());
        stream.extend_from_slice(&32u32.to_be_bytes());
        // SAFETY: both banks, the sink and the nonoverlapping stream outlive g.
        unsafe {
            let g = rlfl_new(mem1.get().cast(), 64, &sink);
            assert_eq!(rlfl_set_mem2(g, mem2.get().cast(), 64), 0);
            assert_eq!(rlfl_write(g, stream.as_ptr(), stream.len()), 0);
            assert_eq!(writer.finishes, 2);
            rlfl_free(g);
        }
    }
}

#[test]
fn rebinding_mem2_invalidates_stamped_texture_bytes() {
    unsafe extern "C" fn clean_stamp(_: *mut c_void, _: u32, _: u32) -> u64 {
        0 // A different untouched mapping may start at the same stamp.
    }

    // Move the existing RGB565 fixture's IMAGE3 address from MEM1 to MEM2.
    let mut fifo = LESSON8.to_vec();
    let at = fifo
        .windows(5)
        .position(|bytes| bytes == [0x61, 0x94, 0x00, 0x0e, 0x86])
        .expect("the fixture programs map 0's image address");
    fifo[at + 2] = 0x80; // IMAGE3 units of 32 bytes: 0x800000 << 5 = MEM2.
    let tex = 0xe86 << 5;
    let size = tex + 128 * 128 * 2;
    let mut bank = vec![0; size];
    let mut replacement = vec![0; size];
    bank[tex..].as_chunks_mut::<2>().0.fill([0xf8, 0x00]); // Red.
    replacement[tex..].as_chunks_mut::<2>().0.fill([0x00, 0x1f]); // Blue.
    let seen = std::cell::UnsafeCell::new(Seen::default());
    let sink = RlflSink {
        user: seen.get().cast(),
        draw: Some(on_draw),
        copy: None,
        finish: None,
        token: None,
        feedback: None,
    };
    let bindings = [
        (bank.as_ptr(), size, [255, 0, 0, 255]),
        (replacement.as_ptr(), size, [0, 0, 255, 255]),
        (std::ptr::null(), 0, [0, 0, 0, 255]),
        (replacement.as_ptr(), size, [0, 0, 255, 255]),
        // Same pointer, but the new length no longer contains the image.
        (replacement.as_ptr(), tex, [0, 0, 0, 255]),
    ];
    // SAFETY: both allocations, the FIFO and the sink outlive the frontend.
    unsafe {
        let g = rlfl_new(std::ptr::null(), 0, &sink);
        assert_eq!(
            rlfl_set_stamps(g, Some(clean_stamp), std::ptr::null_mut()),
            0
        );
        for (ptr, len, expected) in bindings {
            assert_eq!(rlfl_set_mem2(g, ptr, len), 0);
            assert_eq!(rlfl_write(g, fifo.as_ptr(), fifo.len()), 0);
            let draw = (*seen.get()).draw.take().expect("one legacy draw");
            assert_eq!(draw.9.to_ne_bytes(), expected);
        }
        rlfl_free(g);
    }
}

#[test]
fn empty_callback_is_optional_and_observes_pe_control() {
    unsafe extern "C" fn empty(user: *mut c_void, mode: u32, pe: u32) {
        // SAFETY: the test supplies a live pair through the sink.
        unsafe { *user.cast::<[u32; 2]>() = [mode, pe] };
    }
    let mut seen = [u32::MAX; 2];
    let sink = RlflSink {
        user: seen.as_mut_ptr().cast(),
        draw: None,
        copy: None,
        finish: None,
        token: None,
        feedback: None,
    };
    let cmd = [0x61, 0x43, 0, 0, 0x1a, 0x90, 0, 0];
    // SAFETY: seen and cmd outlive the front end. No memory fetch is needed.
    unsafe {
        let g = rlfl_new(std::ptr::null(), 0, &sink);
        assert_eq!(rlfl_set_empty_sink(g, Some(empty)), 0);
        assert_eq!(rlfl_write(g, cmd.as_ptr(), cmd.len()), 0);
        assert_eq!(seen, [0, 0x1a]);
        assert_eq!(rlfl_set_empty_sink(g, None), 0);
        rlfl_free(g);
    }
}

#[test]
fn the_abi_hands_lesson8s_frame_to_the_sink() {
    assert_eq!(rlfl_abi(), 4);
    let mem = mem1();
    let mut seen = Seen::default();
    let sink = RlflSink {
        user: &mut seen as *mut Seen as *mut c_void,
        draw: Some(on_draw),
        copy: Some(on_copy),
        finish: Some(on_finish),
        token: None,
        feedback: None,
    };
    // SAFETY: mem and seen outlive g; the sink's functions match their users.
    unsafe {
        let g = rlfl_new(mem.as_ptr(), mem.len(), &sink);
        assert!(!g.is_null());
        // Gather pipe bursts of 32 bytes: commands span calls.
        for b in LESSON8.chunks(32) {
            assert_eq!(rlfl_write(g, b.as_ptr(), b.len()), 0);
        }
        assert_eq!(std::ffi::CStr::from_ptr(rlfl_error(g)).to_bytes(), b"");
        rlfl_free(g);
    }
    assert_eq!(seen.log, ["copy", "draw", "copy", "finish"]);
    let (key, vw, fw, prim, verts, regs, map, vp, sc, px) = seen.draw.expect("a draw");
    assert_ne!(key, 0);
    assert!(vw > 100 && fw > 100);
    assert_eq!(prim, 0, "triangles");
    // Set up on the CPU (relift_gpu_flipper::setup): positions in EFB
    // pixels over 2048, triangle 0's number at location 12, a record of
    // planes a triangle after the register words.
    assert_eq!(verts[30], 0.0, "triangle 0");
    assert!(verts[0].abs() < 1.0 && verts[1].abs() < 1.0);
    assert!(regs > 0x1208);
    assert_eq!(map, [1, 128]);
    assert_eq!(vp, [-2048.0, -2048.0, 4096.0, 4096.0]);
    assert_eq!(sc, [0, 0, 640, 480]);
    // Texel (5, 9): tile 65, blue 1 and green 2 widened: R 0, G 8, B 8, A 255.
    assert_eq!(px.to_ne_bytes(), [0, 8, 8, 255]);
    assert_eq!(
        seen.copies[1],
        RlflCopy {
            dest: 0x138960,
            to_texture: 0,
            src: [0, 0, 640, 480],
            clear_color: 1,
            clear_alpha: 0,
            clear_z: 1,
            clear_rgba: 0x0000_00ff,
            clear_zvalue: 0xFF_FFFF,
            frame: 2,
            pixel_format: 0,
            stride: 1280,
            filter: [16, 32, 16],
            clamp: 3,
            y_scale: 256,
            pe_control: 0,
            gen_mode: 0x11,
            ..Default::default()
        }
    );
}

#[test]
fn errors_are_reported_and_the_stream_goes_on() {
    let mut seen = Seen::default();
    let sink = RlflSink {
        user: &mut seen as *mut Seen as *mut c_void,
        draw: None,
        copy: None,
        finish: Some(on_finish),
        token: None,
        feedback: None,
    };
    // SAFETY: no memory, a sink with a valid user.
    unsafe {
        let g = rlfl_new(std::ptr::null(), 0, &sink);
        let bad = [0x13u8, 0x61];
        assert_eq!(rlfl_write(g, bad.as_ptr(), bad.len()), -1);
        let msg = std::ffi::CStr::from_ptr(rlfl_error(g))
            .to_string_lossy()
            .into_owned();
        assert!(msg.contains("opcode 0x13"), "{msg}");
        let finish = [0x61u8, 0x45, 0, 0, 2];
        assert_eq!(rlfl_write(g, finish.as_ptr(), finish.len()), 0);
        assert_eq!(rlfl_write(g, std::ptr::null(), 0), 0);
        rlfl_free(g);
        assert!(rlfl_new(std::ptr::null(), 1, &sink).is_null());
        rlfl_free(std::ptr::null_mut());
        let g = rlfl_new(std::ptr::null(), 0, std::ptr::null());
        assert_eq!(rlfl_write(g, finish.as_ptr(), finish.len()), 0, "no sink");
        rlfl_free(g);
    }
    assert_eq!(seen.log, ["finish"]);
}

#[test]
fn the_structs_have_the_headers_layout() {
    use std::mem::{offset_of, size_of};
    // rlfl.h on a 64-bit host (C rules: each field at its alignment); the
    // C runner (tests/c/rlfl_run.c) asserts the same numbers.
    // rlfl_map 40 bytes; rlfl_draw: vertices at 48, regs at 64, maps at 80.
    assert_eq!(size_of::<RlflMap>(), 40);
    assert_eq!(size_of::<RlflDraw>(), 440);
    assert_eq!(size_of::<RlflSink>(), 48);
    assert_eq!(offset_of!(RlflMap, rgba), 24);
    assert_eq!(offset_of!(RlflDraw, prim), 40);
    assert_eq!(offset_of!(RlflDraw, vertices), 48);
    assert_eq!(offset_of!(RlflDraw, regs), 64);
    assert_eq!(offset_of!(RlflDraw, maps), 80);
    assert_eq!(offset_of!(RlflDraw, scissor), 80 + 8 * 40 + 24);
    assert_eq!(offset_of!(RlflCopy, frame), 48);
    assert_eq!(offset_of!(RlflCopy, pixel_format), 56);
    assert_eq!(offset_of!(RlflCopy, stride), 60);
    assert_eq!(offset_of!(RlflCopy, pe_control), 112);
    assert_eq!(offset_of!(RlflCopy, gen_mode), 116);
    assert_eq!(size_of::<RlflCopy>(), 120);
}
