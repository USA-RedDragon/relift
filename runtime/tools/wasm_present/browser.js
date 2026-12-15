// Inject before the page loads. Match rlw_gpu_present's copy and row packing.
(() => {
    const context = GPUCanvasContext.prototype;
    const queue = GPUQueue.prototype;
    const configure = context.configure;
    const acquire = context.getCurrentTexture;
    const submit = queue.submit;
    const stats = window.measure = {
        rows: [], active: false, draws: 0, overlap: 0, err: [], pipelines: 0,
    };
    const width = 800, height = 600, row = width * 4;
    const stride = Math.ceil(row / 256) * 256;
    const target = new Uint8Array(row * height);
    let device, texture, queued = false, start;
    const frames = new WeakSet();
    stats.repeated = 0;
    let pending = 0, delivery;

    // The native presenter blocks before the next frame. Defer a browser
    // animation callback if its previous map hasn't finished. Never discard
    // a submit; the scorer rejects any overlap from other event sources.
    const raf = window.requestAnimationFrame.bind(window);
    window.requestAnimationFrame = callback => raf(time => {
        if (pending) delivery.then(() => raf(callback));
        else callback(time);
    });

    for (const name of ['createRenderPipeline', 'createComputePipeline',
                        'createRenderPipelineAsync', 'createComputePipelineAsync']) {
        const original = GPUDevice.prototype[name];
        GPUDevice.prototype[name] = function (...args) {
            if (stats.active) stats.pipelines++;
            return original.apply(this, args);
        };
    }
    GPU.prototype.getPreferredCanvasFormat = () => 'rgba8unorm';
    context.configure = function (desc) {
        if (this.canvas.width === width && this.canvas.height === height) {
            if (desc.format !== 'rgba8unorm') throw Error('expected rgba8unorm');
            device = desc.device;
            desc = {...desc, usage: (desc.usage ?? GPUTextureUsage.RENDER_ATTACHMENT)
                | GPUTextureUsage.COPY_SRC};
            console.log('configured-test', desc.format);
        }
        return configure.call(this, desc);
    };
    context.getCurrentTexture = function () {
        const t = acquire.call(this);
        if (t.width === width && t.height === height) texture = t;
        return t;
    };

    async function deliver(t, begin, active) {
        if (pending++ && active) stats.overlap++;
        let buffer;
        try {
            buffer = device.createBuffer({size: stride * height,
                usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST});
            const encoder = device.createCommandEncoder();
            encoder.copyTextureToBuffer({texture: t}, {buffer, bytesPerRow: stride}, [width, height]);
            // Bypass instrumentation for the presentation copy itself.
            submit.call(device.queue, [encoder.finish()]);
            await buffer.mapAsync(GPUMapMode.READ);
            const src = new Uint8Array(buffer.getMappedRange());
            for (let i = 0; i < height; i++) {
                target.set(src.subarray(i * stride, i * stride + row), i * row);
            }
            buffer.unmap();
            buffer.destroy();
            const end = performance.now();
            if (active) stats.rows.push([begin, end]);
            stats.draws++;
        } catch (e) {
            buffer?.destroy();
            stats.err.push(String(e));
        } finally {
            pending--;
        }
    }
    queue.submit = function (commands) {
        const begin = performance.now();
        const result = submit.call(this, commands);
        if (texture && this === device?.queue) {
            start = begin;
            // A frame can submit multiple command buffers. Keep the last
            // synchronous application submit and expire the acquisition once.
            if (!queued) {
                queued = true;
                queueMicrotask(() => {
                    const frame = texture;
                    texture = null;
                    queued = false;
                    if (frames.has(frame)) {
                        if (stats.active) stats.repeated++;
                        return;
                    }
                    frames.add(frame);
                    delivery = deliver(frame, start, stats.active);
                });
            }
        }
        return result;
    };
    stats.drain = () => delivery;
    stats.capture = () => {
        const canvas = document.createElement('canvas');
        canvas.width = width;
        canvas.height = height;
        const image = new ImageData(new Uint8ClampedArray(target.buffer), width, height);
        canvas.getContext('2d').putImageData(image, 0, 0);
        return canvas.toDataURL();
    };
})();
