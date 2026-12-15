# WebAssembly headless presentation probe

This compares the latency of **the last application queue submit to delivery of
an 800×600 RGBA8 frame in CPU memory**, not frame rate, input latency, compositor
presentation, scanout, or the cost of running the whole app. It deliberately
includes an extra WebGPU texture-to-buffer copy, mapping, and row packing on
both hosts. Normal browser presentation does not require this readback.

Use a single canvas and queue on the main thread. Use the same rewritten wasm,
glue and asset versions, identical viewport, timezone, GPU and input trace. For a
live map, check the same radar scan and tile coverage on both sides of the drag;
reject any pair where the view is still filling in. Wait for network and pipeline
warm-up. Keep captures and logging outside the measured path. Alternate at least
four native/browser pairs and record the GPU clocks during each arm.

## Browser (Chromium with WebGPU)

Inject `browser.js` with CDP `Page.addScriptToEvaluateOnNewDocument` before
navigation. Use a cross-origin isolated page for shared memory. Check the actual
adapter and `configured-test rgba8unorm`. The probe requests COPY_SRC and a
matching RGBA8 canvas. It defers animation callbacks during a pending map, like
the blocking native presenter. A synchronous group of submits after canvas acquisition
counts as one frame. Only the first group per acquired texture is copied;
`measure.repeated` counts later groups targeting the same texture. This is a
sample of the packed frame, not a guarantee that later writes to the same
texture reached the display. Reject runs with differing redraw behavior when
comparing frame cadence. Don't use this with rendering split across JS tasks.

Capture the last packed frame with `measure.capture()` before starting. At the
start of the gesture set `measure.overlap = 0; measure.active = true`. Stop with
`measure.active = false; await measure.drain()` and save `JSON.stringify(measure)`.
Capture again and verify movement. Never time `toDataURL()`.

## Native (ELF, SDL3, wgpu-native)

Include `native.h` once in the harness, with both linker flags listed there.
Use a release wgpu-native build. Reset `pipelines` at the start of the gesture.
At the beginning of each tick clear `submitted`, deliver the events and run the
guest. Then bracket the existing headless presentation call as follows:

```c
uint64_t begin = submitted;  /* before the readback's own queue submit */
if (rlw_gpu_present(realm, context, rgba, capacity)) {
    uint64_t end = SDL_GetTicksNS();
    fprintf(log, "PAN %" PRIu64 " %" PRIu64 " %" PRIu64 " %u\n",
            gesture_ms, begin, end, pipelines);
}
```

Log `after events t=<trap>` followed by a space and the final import when the
guest stops. The hooks count render pipeline creation only; this probe assumes
a render-only workload. Reject multi-queue or unrelated background submissions.

Run `python3 test_frames.py` and `python3 frames.py native.log browser.json`.
The parser rejects missing or overlapping samples, pipeline creation, browser
map errors and guest traps. Device, input cadence, image and scan matching are
separate checks; the parser cannot verify them from the timestamps alone.
