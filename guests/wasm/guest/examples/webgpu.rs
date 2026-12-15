//! Regenerate the WebGPU method table from the pinned schema.
fn main() {
    for ((class, method), symbol) in relift_wasm::bindgen::gpu_methods() {
        println!("RLW_GPU_METHOD(\"{class}\", \"{method}\", {symbol})");
    }
}
