use super::super::common::{Invocation, Ran, execute_module};
use relift_gpu_amdgpu::lower::{ABI_FAULT, Options};
use std::fs;
use std::path::PathBuf;
use std::sync::atomic::{AtomicUsize, Ordering};

pub(super) fn run(spv: &[u32], opts: &Options, inv: &Invocation) -> Ran {
    let Some(program) = std::env::var_os("RELIFT_GFX7_KRUN") else {
        return execute_module(spv, opts, inv, [0; 3], 0);
    };
    assert!(opts.wave64 && inv.inputs.is_empty() && inv.outputs.is_empty());
    let device = std::env::var("RELIFT_GFX7_DEVICE").unwrap();
    assert!(!device.is_empty());
    let runner = PathBuf::from(program).canonicalize().unwrap();
    static NEXT: AtomicUsize = AtomicUsize::new(0);
    let id = NEXT.fetch_add(1, Ordering::Relaxed);
    let dir = runner.parent().unwrap().join(format!("wave-{id}"));
    fs::create_dir(&dir).unwrap();
    let write = |name: &str, words: &[u32]| {
        let bytes: Vec<_> = words.iter().flat_map(|v| v.to_le_bytes()).collect();
        relift_cache::write_if_changed(&dir.join(name), &bytes).unwrap();
    };
    write("shader.spv", spv);
    write("abi.in", &inv.abi);
    write("mem.in", &inv.mem);
    let spec = format!(
        "spv shader.spv\noutf abi.out {} abi.in\noutf mem.out {} mem.in\n",
        inv.abi.len() * 4,
        inv.mem.len() * 4
    );
    relift_cache::write_if_changed(&dir.join("spec"), spec.as_bytes()).unwrap();
    let status = relift_proc::command(runner)
        .current_dir(&dir)
        .args(["spec", &device, "gfx7"])
        .env_remove("KRUN_CACHE")
        .status()
        .unwrap();
    assert!(status.success(), "GFX7 Vulkan runner: {status}");
    let read = |name: &str, count: usize| {
        let bytes = fs::read(dir.join(name)).unwrap();
        assert_eq!(bytes.len(), count * 4);
        bytes
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect::<Vec<_>>()
    };
    let abi = read("abi.out", inv.abi.len());
    let mem = read("mem.out", inv.mem.len());
    fs::remove_dir_all(dir).unwrap();
    eprintln!(
        "GFX7 Vulkan readback: {id}, {} memory words, fault {}",
        mem.len(),
        abi[ABI_FAULT as usize]
    );
    Ran {
        abi,
        mem,
        outputs: vec![],
    }
}
