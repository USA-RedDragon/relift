//! The library through its C ABI on a real Vulkan device (llvmpipe in CI:
//! `RELIFT_VK_DEVICE=llvmpipe` picks it): a two-pass preset with a LUT
//! renders the known picture, broken presets are refused with a reason,
//! and relift's own looks load.
#![allow(unsafe_code)]

use std::ffi::{CStr, CString, c_char};
use std::path::{Path, PathBuf};

use ash::vk;
use relift_screenfx::{
    RlsfxImage, RlsfxVulkan, rlsfx_frame, rlsfx_free, rlsfx_look_count, rlsfx_look_name,
    rlsfx_look_write, rlsfx_new, rlsfx_passes,
};

struct Gpu {
    entry: ash::Entry,
    instance: ash::Instance,
    phys: vk::PhysicalDevice,
    device: ash::Device,
    queue: vk::Queue,
    family: u32,
}

fn fixture(p: &str) -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("tests/fixtures")
        .join(p)
}

fn gpu() -> Option<Gpu> {
    let want = std::env::var("RELIFT_VK_DEVICE").unwrap_or_default();
    match init_gpu(&want) {
        Ok(gpu) => Some(gpu),
        Err(err) if want.is_empty() => {
            eprintln!("no Vulkan device: {err}; skipped");
            None
        }
        Err(err) => panic!("RELIFT_VK_DEVICE={want}: {err}"),
    }
}

fn init_gpu(want: &str) -> Result<Gpu, Box<dyn std::error::Error>> {
    let entry = unsafe { ash::Entry::load() }?;
    let app = vk::ApplicationInfo::default().api_version(vk::API_VERSION_1_1);
    let mut ci = vk::InstanceCreateInfo::default().application_info(&app);
    let portability = [ash::khr::portability_enumeration::NAME.as_ptr()];
    let extensions = unsafe { entry.enumerate_instance_extension_properties(None) }?;
    if has_extension(&extensions, ash::khr::portability_enumeration::NAME) {
        ci = ci
            .flags(vk::InstanceCreateFlags::ENUMERATE_PORTABILITY_KHR)
            .enabled_extension_names(&portability);
    }
    let instance = unsafe { entry.create_instance(&ci, None) }?;
    let devs = unsafe { instance.enumerate_physical_devices() }?;
    let phys = devs
        .iter()
        .copied()
        .find(|&d| {
            let p = unsafe { instance.get_physical_device_properties(d) };
            let name = p
                .device_name_as_c_str()
                .map(|s| s.to_string_lossy().to_lowercase())
                .unwrap_or_default();
            want.is_empty() || name.contains(&want.to_lowercase())
        })
        .ok_or("no matching physical device")?;
    let fams = unsafe { instance.get_physical_device_queue_family_properties(phys) };
    let family = fams
        .iter()
        .position(|f| f.queue_flags.contains(vk::QueueFlags::GRAPHICS))
        .ok_or("no graphics queue")? as u32;
    let prio = [1.0f32];
    let q = [vk::DeviceQueueCreateInfo::default()
        .queue_family_index(family)
        .queue_priorities(&prio)];
    let mut dci = vk::DeviceCreateInfo::default().queue_create_infos(&q);
    let portability = [ash::khr::portability_subset::NAME.as_ptr()];
    let extensions = unsafe { instance.enumerate_device_extension_properties(phys) }?;
    if has_extension(&extensions, ash::khr::portability_subset::NAME) {
        dci = dci.enabled_extension_names(&portability);
    }
    let device = unsafe { instance.create_device(phys, &dci, None) }?;
    let queue = unsafe { device.get_device_queue(family, 0) };
    Ok(Gpu {
        entry,
        instance,
        phys,
        device,
        queue,
        family,
    })
}

fn has_extension(extensions: &[vk::ExtensionProperties], name: &CStr) -> bool {
    extensions
        .iter()
        .any(|ext| ext.extension_name_as_c_str().is_ok_and(|ext| ext == name))
}

impl Gpu {
    fn objects(&self) -> RlsfxVulkan {
        use ash::vk::Handle;
        RlsfxVulkan {
            instance: self.instance.handle().as_raw(),
            physical_device: self.phys.as_raw(),
            device: self.device.handle().as_raw(),
            queue: self.queue.as_raw(),
            get_instance_proc_addr: self.entry.static_fn().get_instance_proc_addr as *const _,
        }
    }

    fn memory(&self, bits: u32, flags: vk::MemoryPropertyFlags) -> u32 {
        let m = unsafe {
            self.instance
                .get_physical_device_memory_properties(self.phys)
        };
        (0..m.memory_type_count)
            .find(|&i| {
                bits & (1 << i) != 0 && m.memory_types[i as usize].property_flags.contains(flags)
            })
            .expect("a memory type")
    }

    fn image(&self, w: u32, h: u32, usage: vk::ImageUsageFlags) -> (vk::Image, vk::DeviceMemory) {
        let ci = vk::ImageCreateInfo::default()
            .image_type(vk::ImageType::TYPE_2D)
            .format(vk::Format::R8G8B8A8_UNORM)
            .extent(vk::Extent3D {
                width: w,
                height: h,
                depth: 1,
            })
            .mip_levels(1)
            .array_layers(1)
            .samples(vk::SampleCountFlags::TYPE_1)
            .tiling(vk::ImageTiling::OPTIMAL)
            .usage(usage);
        unsafe {
            let img = self.device.create_image(&ci, None).unwrap();
            let req = self.device.get_image_memory_requirements(img);
            let ai = vk::MemoryAllocateInfo::default()
                .allocation_size(req.size)
                .memory_type_index(
                    self.memory(req.memory_type_bits, vk::MemoryPropertyFlags::DEVICE_LOCAL),
                );
            let mem = self.device.allocate_memory(&ai, None).unwrap();
            self.device.bind_image_memory(img, mem, 0).unwrap();
            (img, mem)
        }
    }

    fn buffer(&self, size: u64) -> (vk::Buffer, vk::DeviceMemory, *mut u8) {
        let ci = vk::BufferCreateInfo::default()
            .size(size)
            .usage(vk::BufferUsageFlags::TRANSFER_SRC | vk::BufferUsageFlags::TRANSFER_DST);
        unsafe {
            let b = self.device.create_buffer(&ci, None).unwrap();
            let req = self.device.get_buffer_memory_requirements(b);
            let ai = vk::MemoryAllocateInfo::default()
                .allocation_size(req.size)
                .memory_type_index(self.memory(
                    req.memory_type_bits,
                    vk::MemoryPropertyFlags::HOST_VISIBLE | vk::MemoryPropertyFlags::HOST_COHERENT,
                ));
            let mem = self.device.allocate_memory(&ai, None).unwrap();
            self.device.bind_buffer_memory(b, mem, 0).unwrap();
            let p = self
                .device
                .map_memory(mem, 0, size, vk::MemoryMapFlags::empty())
                .unwrap()
                .cast::<u8>();
            (b, mem, p)
        }
    }
}

fn barrier(
    d: &ash::Device,
    cmd: vk::CommandBuffer,
    img: vk::Image,
    from: vk::ImageLayout,
    to: vk::ImageLayout,
) {
    let b = vk::ImageMemoryBarrier::default()
        .image(img)
        .old_layout(from)
        .new_layout(to)
        .src_access_mask(vk::AccessFlags::MEMORY_WRITE)
        .dst_access_mask(vk::AccessFlags::MEMORY_READ | vk::AccessFlags::MEMORY_WRITE)
        .subresource_range(vk::ImageSubresourceRange {
            aspect_mask: vk::ImageAspectFlags::COLOR,
            base_mip_level: 0,
            level_count: 1,
            base_array_layer: 0,
            layer_count: 1,
        });
    unsafe {
        d.cmd_pipeline_barrier(
            cmd,
            vk::PipelineStageFlags::ALL_COMMANDS,
            vk::PipelineStageFlags::ALL_COMMANDS,
            vk::DependencyFlags::empty(),
            &[],
            &[],
            &[b],
        );
    }
}

/// Runs `preset` on the `w` by `h` RGBA picture `px` for `frames` frames, the output `ow` by `oh`; the last frame's
/// pixels.
#[allow(clippy::too_many_arguments)]
fn render(
    g: &Gpu,
    preset: &Path,
    px: &[u8],
    w: u32,
    h: u32,
    ow: u32,
    oh: u32,
    frames: u32,
) -> Vec<u8> {
    render_measured(g, preset, px, w, h, ow, oh, frames, None)
}

#[allow(clippy::too_many_arguments)]
fn render_measured(
    g: &Gpu,
    preset: &Path,
    px: &[u8],
    w: u32,
    h: u32,
    ow: u32,
    oh: u32,
    frames: u32,
    mut samples: Option<&mut Vec<f64>>,
) -> Vec<u8> {
    let objs = g.objects();
    let p = CString::new(preset.to_str().unwrap()).unwrap();
    let mut why = [0 as c_char; 512];
    let chain = unsafe { rlsfx_new(&objs, p.as_ptr(), why.as_mut_ptr(), why.len()) };
    assert!(
        !chain.is_null(),
        "{}",
        unsafe { CStr::from_ptr(why.as_ptr()) }.to_string_lossy()
    );
    use ash::vk::Handle;
    let d = &g.device;
    let (src, src_mem) = g.image(
        w,
        h,
        vk::ImageUsageFlags::SAMPLED
            | vk::ImageUsageFlags::TRANSFER_DST
            | vk::ImageUsageFlags::TRANSFER_SRC,
    );
    let (dst, dst_mem) = g.image(
        ow,
        oh,
        vk::ImageUsageFlags::COLOR_ATTACHMENT
            | vk::ImageUsageFlags::TRANSFER_SRC
            | vk::ImageUsageFlags::SAMPLED,
    );
    let frame_bytes = (w * h * 4) as usize;
    assert!(px.len() == frame_bytes || px.len() == frame_bytes * frames as usize);
    let n = (ow as usize * oh as usize * 4).max(frame_bytes);
    let (buf, buf_mem, map) = g.buffer(n as u64);
    unsafe { std::ptr::copy_nonoverlapping(px.as_ptr(), map, frame_bytes) };
    let pool = unsafe {
        d.create_command_pool(
            &vk::CommandPoolCreateInfo::default().queue_family_index(g.family),
            None,
        )
    }
    .unwrap();
    let region = |w, h| vk::BufferImageCopy {
        image_subresource: vk::ImageSubresourceLayers {
            aspect_mask: vk::ImageAspectFlags::COLOR,
            mip_level: 0,
            base_array_layer: 0,
            layer_count: 1,
        },
        image_extent: vk::Extent3D {
            width: w,
            height: h,
            depth: 1,
        },
        ..Default::default()
    };
    let timing = samples.as_ref().map(|_| unsafe {
        let bits = g
            .instance
            .get_physical_device_queue_family_properties(g.phys)[g.family as usize]
            .timestamp_valid_bits;
        assert!(bits > 0);
        let period = g
            .instance
            .get_physical_device_properties(g.phys)
            .limits
            .timestamp_period;
        let queries = d
            .create_query_pool(
                &vk::QueryPoolCreateInfo::default()
                    .query_type(vk::QueryType::TIMESTAMP)
                    .query_count(2),
                None,
            )
            .unwrap();
        (queries, u64::MAX >> (64 - bits), f64::from(period) / 1e6)
    });
    for f in 0..frames {
        unsafe {
            let cmd = d
                .allocate_command_buffers(
                    &vk::CommandBufferAllocateInfo::default()
                        .command_pool(pool)
                        .command_buffer_count(1),
                )
                .unwrap()[0];
            d.begin_command_buffer(cmd, &vk::CommandBufferBeginInfo::default())
                .unwrap();
            barrier(
                d,
                cmd,
                src,
                vk::ImageLayout::UNDEFINED,
                vk::ImageLayout::TRANSFER_DST_OPTIMAL,
            );
            d.cmd_copy_buffer_to_image(
                cmd,
                buf,
                src,
                vk::ImageLayout::TRANSFER_DST_OPTIMAL,
                &[region(w, h)],
            );
            barrier(
                d,
                cmd,
                src,
                vk::ImageLayout::TRANSFER_DST_OPTIMAL,
                vk::ImageLayout::SHADER_READ_ONLY_OPTIMAL,
            );
            barrier(
                d,
                cmd,
                dst,
                vk::ImageLayout::UNDEFINED,
                vk::ImageLayout::COLOR_ATTACHMENT_OPTIMAL,
            );
            let fmt = vk::Format::R8G8B8A8_UNORM.as_raw() as u32;
            let i = RlsfxImage {
                image: src.as_raw(),
                format: fmt,
                width: w,
                height: h,
            };
            let o = RlsfxImage {
                image: dst.as_raw(),
                format: fmt,
                width: ow,
                height: oh,
            };
            if let Some((q, _, _)) = timing {
                d.cmd_reset_query_pool(cmd, q, 0, 2);
                d.cmd_write_timestamp(cmd, vk::PipelineStageFlags::BOTTOM_OF_PIPE, q, 0);
            }
            let ok = rlsfx_frame(
                chain,
                cmd.as_raw(),
                &i,
                &o,
                u64::from(f),
                why.as_mut_ptr(),
                why.len(),
            );
            if let Some((q, _, _)) = timing {
                d.cmd_write_timestamp(cmd, vk::PipelineStageFlags::BOTTOM_OF_PIPE, q, 1);
            }
            assert_eq!(ok, 1, "{}", CStr::from_ptr(why.as_ptr()).to_string_lossy());
            barrier(
                d,
                cmd,
                dst,
                vk::ImageLayout::COLOR_ATTACHMENT_OPTIMAL,
                vk::ImageLayout::TRANSFER_SRC_OPTIMAL,
            );
            d.cmd_copy_image_to_buffer(
                cmd,
                dst,
                vk::ImageLayout::TRANSFER_SRC_OPTIMAL,
                buf,
                &[region(ow, oh)],
            );
            d.end_command_buffer(cmd).unwrap();
            let cmds = [cmd];
            d.queue_submit(
                g.queue,
                &[vk::SubmitInfo::default().command_buffers(&cmds)],
                vk::Fence::null(),
            )
            .unwrap();
            d.queue_wait_idle(g.queue).unwrap();
            if let (Some((q, mask, ms)), Some(results)) = (timing, samples.as_mut()) {
                let mut ts = [0u64; 2];
                d.get_query_pool_results(
                    q,
                    0,
                    &mut ts,
                    vk::QueryResultFlags::TYPE_64 | vk::QueryResultFlags::WAIT,
                )
                .unwrap();
                results.push((ts[1].wrapping_sub(ts[0]) & mask) as f64 * ms);
            }
            if f + 1 < frames {
                let start = ((f as usize + 1) * frame_bytes) % px.len();
                std::ptr::copy_nonoverlapping(px[start..].as_ptr(), map, frame_bytes);
            }
        }
    }
    let mut out = vec![0u8; ow as usize * oh as usize * 4];
    unsafe {
        std::ptr::copy_nonoverlapping(map, out.as_mut_ptr(), out.len());
        rlsfx_free(chain);
        if let Some((q, _, _)) = timing {
            d.destroy_query_pool(q, None);
        }
        d.destroy_command_pool(pool, None);
        d.destroy_image(src, None);
        d.destroy_image(dst, None);
        d.destroy_buffer(buf, None);
        d.free_memory(src_mem, None);
        d.free_memory(dst_mem, None);
        d.free_memory(buf_mem, None);
    }
    out
}

fn refused(g: &Gpu, preset: &Path) -> String {
    let objs = g.objects();
    let p = CString::new(preset.to_str().unwrap()).unwrap();
    let mut why = [0 as c_char; 1024];
    let chain = unsafe { rlsfx_new(&objs, p.as_ptr(), why.as_mut_ptr(), why.len()) };
    assert!(chain.is_null(), "{} loaded", preset.display());
    unsafe { CStr::from_ptr(why.as_ptr()) }
        .to_string_lossy()
        .into_owned()
}

#[test]
fn a_two_pass_preset_with_a_lut_renders_the_known_picture() {
    let Some(g) = gpu() else {
        eprintln!("no Vulkan device: skipped");
        return;
    };
    let (w, h) = (4u32, 2u32);
    let mut px = Vec::new();
    for y in 0..h {
        for x in 0..w {
            px.extend_from_slice(&[(x * 60 + 15) as u8, (y * 200 + 40) as u8, 77, 255]);
        }
    }
    let out = render(
        &g,
        &fixture("two-pass-lut/two-pass-lut.slangp"),
        &px,
        w,
        h,
        8,
        4,
        3,
    );
    for y in 0..4u32 {
        for x in 0..8u32 {
            let s = &px[((y / 2 * w + x / 2) * 4) as usize..][..4];
            let o = &out[((y * 8 + x) * 4) as usize..][..4];
            let want = [
                ((f32::from(s[1]) * 128.0 / 255.0).round()) as i32,
                i32::from(s[0]),
                255,
                255,
            ];
            for c in 0..4 {
                assert!(
                    (i32::from(o[c]) - want[c]).abs() <= 1,
                    "pixel {x},{y} channel {c}: {} want {} (source {s:?}, got {o:?})",
                    o[c],
                    want[c]
                );
            }
        }
    }
    unsafe { g.device.destroy_device(None) };
}

#[test]
fn standalone_slang_is_a_single_viewport_pass() {
    let Some(g) = gpu() else { return };
    let px = [230, 50, 20, 255].repeat(4);
    let out = render(&g, &fixture("../../looks/copy.slang"), &px, 2, 2, 6, 4, 1);
    assert_eq!(out, px.repeat(6));
    unsafe { g.device.destroy_device(None) };
}

#[test]
fn broken_presets_are_refused_with_the_reason() {
    let Some(g) = gpu() else {
        eprintln!("no Vulkan device: skipped");
        return;
    };
    let why = refused(&g, &fixture("broken-syntax/broken.slangp"));
    eprintln!("refused: {why}");
    assert!(
        why.contains("not_declared") || why.to_lowercase().contains("compil"),
        "{why}"
    );
    let why = refused(&g, &fixture("broken-missing/missing.slangp"));
    eprintln!("refused: {why}");
    assert!(why.contains("nowhere.slang"), "{why}");
    let why = refused(&g, &fixture("no-such-folder/none.slangp"));
    assert!(why.contains("no such preset file"), "{why}");
    unsafe { g.device.destroy_device(None) };
}

#[test]
fn zero_pass_preset_is_refused_instead_of_leaving_output_untouched() {
    let Some(g) = gpu() else { return };
    let why = refused(&g, &fixture("zero-pass.slangp"));
    assert!(why.contains("no shader passes"), "{why}");
    unsafe { g.device.destroy_device(None) };
}

#[test]
fn native_size_masks_preserve_neutral_fields() {
    let Some(g) = gpu() else { return };
    let dir = std::env::temp_dir().join(format!("rlsfx-native-{}", std::process::id()));
    let src = [200, 200, 200, 255].repeat(240 * 180);
    for id in ["lcd3x", "crt-lottes"] {
        let path = relift_screenfx::write_look(&dir, id).unwrap();
        let out = render(&g, &path, &src, 240, 180, 240, 180, 2);
        let mut lo = 255;
        let mut hi = 0;
        for y in (18..162).step_by(6) {
            for x in (24..216).step_by(6) {
                for c in 0..3 {
                    let mut sum = 0;
                    for row in y..y + 6 {
                        for col in x..x + 6 {
                            sum += u32::from(out[(row * 240 + col) * 4 + c]);
                        }
                    }
                    lo = lo.min(sum / 36);
                    hi = hi.max(sum / 36);
                }
            }
        }
        assert!(lo > 100 && hi - lo <= 5, "{id}: {lo}..{hi}");
    }
    let _ = std::fs::remove_dir_all(&dir);
    unsafe { g.device.destroy_device(None) };
}

#[test]
fn relift_looks_load_and_render() {
    let Some(g) = gpu() else {
        eprintln!("no Vulkan device: skipped");
        return;
    };
    let dir = std::env::temp_dir().join(format!("rlsfx-looks-{}", std::process::id()));
    let expected = ["scanlines", "xbr", "hq2x", "scalefx", "crt-lottes", "lcd3x"];
    assert_eq!(rlsfx_look_count() as usize, expected.len());
    for i in 0..rlsfx_look_count() {
        let name = rlsfx_look_name(i);
        let id = expected[i as usize];
        assert_eq!(unsafe { CStr::from_ptr(name) }.to_str().unwrap(), id);
        let mut out = [0 as c_char; 1024];
        let d = CString::new(dir.to_str().unwrap()).unwrap();
        let ok = unsafe { rlsfx_look_write(d.as_ptr(), name, out.as_mut_ptr(), out.len()) };
        let path = unsafe { CStr::from_ptr(out.as_ptr()) }
            .to_string_lossy()
            .into_owned();
        assert_eq!(ok, 1, "{path}");
        let mut px = Vec::new();
        let mut nearest = Vec::new();
        for (scale, image) in [(1, &mut px), (6, &mut nearest)] {
            for y in 0..8 * scale {
                for x in 0..8 * scale {
                    let v = if x / scale >= y / scale { 220 } else { 30 };
                    image.extend_from_slice(&[v, v, v, 255]);
                }
            }
        }
        let out = render(&g, Path::new(&path), &px, 8, 8, 48, 48, 2);
        assert!(out != nearest, "{id} did not filter the diagonal");
        let red = |x, y| out[(y * 48 + x) * 4];
        assert!(
            red(35usize, 12usize) > red(12, 35),
            "{id} lost the diagonal"
        );
        if id == "scanlines" {
            assert!(red(35, 15) > red(35, 12));
        }
    }
    let _ = std::fs::remove_dir_all(&dir);
    assert_eq!(unsafe { rlsfx_passes(std::ptr::null()) }, 0);
    unsafe { g.device.destroy_device(None) };
}
#[test]
#[ignore = "requires Vulkan timestamps and RLSFX_INPUT (raw 240x160 RGBA)"]
fn benchmark_presets() {
    let g = gpu().expect("a Vulkan device");
    let input = std::fs::read(std::env::var_os("RLSFX_INPUT").expect("RLSFX_INPUT")).unwrap();
    assert_eq!(input.len(), 240 * 160 * 4);
    let dir = std::env::temp_dir().join(format!("rlsfx-bench-{}", std::process::id()));
    for i in 0..rlsfx_look_count() {
        let id = unsafe { CStr::from_ptr(rlsfx_look_name(i)) }
            .to_str()
            .unwrap();
        let preset = relift_screenfx::write_look(&dir, id).unwrap();
        let mut samples = Vec::new();
        render_measured(
            &g,
            &preset,
            &input,
            240,
            160,
            720,
            480,
            144,
            Some(&mut samples),
        );
        assert_eq!(samples.len(), 144);
        let steady = &mut samples[24..];
        steady.sort_by(f64::total_cmp);
        assert!(steady[60] > 0.0);
        println!(
            "{id}: 120 draws, median {:.6} ms, p95 {:.6} ms",
            steady[60], steady[113]
        );
    }
    std::fs::remove_dir_all(dir).unwrap();
    unsafe { g.device.destroy_device(None) };
}

#[test]
fn history_feedback_alias_scales_and_reference_overrides() {
    let Some(g) = gpu() else { return };
    let mut px = Vec::new();
    for red in [40, 80, 120, 160, 200] {
        px.extend([red, 0, 0, 255].repeat(4 * 2));
    }
    let out = render(
        &g,
        &fixture("temporal/override.slangp"),
        &px,
        4,
        2,
        12,
        8,
        5,
    );
    for &pixel in out.as_chunks::<4>().0 {
        assert_eq!(pixel, [100, 160, 48, 255]);
    }
    unsafe { g.device.destroy_device(None) };
}
