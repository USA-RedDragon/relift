/** Offscreen webgpu.h imports for a single-threaded wasm32 command.
 * Descriptor offsets follow the pinned header's wasm32 C layout. No native
 * pointer crosses the ABI. Requests complete synchronously on wgpu-native;
 * map completion is driven by DevicePoll on this same command thread. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wasm.h>
#include <wgpu.h>

#define TYPES(X)                                                                                             \
    X(Instance)                                                                                              \
    X(Adapter) X(Device) X(Queue) X(Texture) X(TextureView) X(ShaderModule) X(RenderPipeline) X(Buffer)      \
        X(CommandEncoder) X(RenderPassEncoder) X(CommandBuffer)
#define KIND(T) K##T,
enum kind { KNone, TYPES(KIND) };
typedef struct {
    enum kind kind;
    void *ptr;
    WGPUDevice owner;
    uint32_t next;
    uint16_t generation;
} object;
static object *objects;
static uint32_t used, available, live, empty;
static size_t capacity;
static WGPUDevice device;

typedef struct mapping {
    struct mapping *next;
    uint32_t owner, offset, size, addr;
    uint64_t capacity;
} mapping;
static mapping *ranges;

static void recycle(uint32_t id)
{
    for (mapping *r = ranges; r; r = r->next)
        if (r->owner == id)
            r->owner = 0;
    for (mapping *hi = ranges; hi && hi->next;) {
        mapping *lo = hi->next;
        if (hi->owner || lo->owner || lo->addr + lo->capacity != hi->addr) {
            hi = lo;
            continue;
        }
        hi->addr = lo->addr;
        hi->capacity += lo->capacity;
        hi->next = lo->next;
        free(lo);
    }
}

static uint32_t mapped_range(rl_ctx *c, uint8_t *mem, WGPUBuffer buffer, uint32_t id, uint32_t off, uint32_t n)
{
    mapping *slot = NULL;
    for (mapping *r = ranges; r; r = r->next) {
        if (r->owner == id && r->offset == off && r->size == n)
            return r->addr;
        if (!r->owner && r->capacity >= n && (!slot || slot->capacity > r->capacity))
            slot = r;
    }
    const void *src = wgpuBufferGetConstMappedRange(buffer, off, n);
    if (!src)
        return 0;
    uint32_t pages = (uint32_t)(((uint64_t)n + 65535) >> 16);
    uint64_t bytes = (uint64_t)pages << 16;
    if (slot && bytes && slot->capacity > bytes) {
        mapping *tail = calloc(1, sizeof *tail);
        if (!tail)
            return 0;
        tail->next = slot->next;
        tail->addr = slot->addr;
        tail->capacity = slot->capacity - bytes;
        slot->next = tail;
        slot->addr += (uint32_t)tail->capacity;
        slot->capacity = bytes;
    }
    if (!slot && !c->shared && ranges && !ranges->owner && ranges->addr + ranges->capacity == c->mem_size) {
        uint32_t delta = pages - (uint32_t)(ranges->capacity >> 16);
        if (rl_wasm_grow(c, mem, c->mem_size, delta) == UINT32_MAX)
            return 0;
        slot = ranges;
        slot->capacity = bytes;
    }
    if (!slot) {
        slot = malloc(sizeof *slot);
        if (!slot)
            return 0;
        uint32_t page = rl_wasm_grow(c, mem, c->mem_size, pages + !c->mem_size);
        if (page == UINT32_MAX) {
            free(slot);
            return 0;
        }
        slot->addr = (page ? page : 1) << 16;
        slot->capacity = (uint64_t)pages << 16;
        slot->next = ranges;
        ranges = slot;
    }
    slot->owner = id;
    slot->offset = off;
    slot->size = n;
    memcpy(mem + slot->addr, src, n);
    return slot->addr;
}

#define RELEASE(T) case K##T: wgpu##T##Release(ptr); break;
static void release_native(enum kind k, void *ptr)
{
    switch (k) {
        TYPES(RELEASE)
    case KNone: break;
    }
}

static uint32_t save(enum kind k, void *ptr)
{
    if (!ptr)
        return 0;
    uint32_t slot = available;
    uint16_t generation = 0;
    if (slot) {
        available = objects[slot].next;
        generation = objects[slot].generation;
    } else {
        if (used == UINT16_MAX) {
            release_native(k, ptr);
            return 0;
        }
        if ((size_t)used + 1 >= capacity) {
            size_t cap = capacity ? capacity * 2 : 16;
            object *more = realloc(objects, cap * sizeof *more);
            if (!more) {
                release_native(k, ptr);
                return 0;
            }
            objects = more;
            capacity = cap;
        }
        slot = ++used;
    }
    objects[slot] = (object){.kind = k, .ptr = ptr, .generation = generation};
    live++;
    return ((uint32_t)generation << 16) | slot;
}

static object *lookup(uint32_t id, enum kind k)
{
    uint16_t slot = (uint16_t)id;
    if (!slot || slot > used)
        return NULL;
    object *o = &objects[slot];
    return o->kind == k && o->generation == (id >> 16) ? o : NULL;
}

static void release(uint32_t slot)
{
    object o = objects[slot];
    if (o.kind == KBuffer)
        recycle(((uint32_t)o.generation << 16) | slot);
    if (o.kind == KDevice)
        device = NULL;
    objects[slot] = (object){0};
    if (o.generation != UINT16_MAX) {
        objects[slot].generation = o.generation + 1;
        objects[slot].next = available;
        available = slot;
    }
    live--;
    release_native(o.kind, o.ptr);
    if (o.owner)
        wgpuDeviceRelease(o.owner);
}

void rl_wasm_gpu_close(void)
{
    for (uint32_t id = used; id; id--)
        if (objects[id].kind != KNone)
            release(id);
    while (ranges) {
        mapping *next = ranges->next;
        free(ranges);
        ranges = next;
    }
    free(objects);
    objects = NULL;
    used = available = empty = 0;
    capacity = 0;
}
#define API(name) RL_LIFTED(rlw_env__wgpu##name)
#define A(i) ((uint32_t)c->fp[i])
#define CHECK(cond)                                                                                          \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            fprintf(stderr, "WebGPU: %s: %s\n", __func__, #cond);                                            \
            return rl_wasm_trap(c, mem, RL_WASM_TRAP_UNSUPPORTED, c->pc);                                    \
        }                                                                                                    \
    } while (0)
#define GET(T, v, id)                                                                                        \
    uint32_t v##_id = (id);                                                                                   \
    object *v##_obj = lookup(v##_id, K##T);                                                                   \
    CHECK(v##_obj);                                                                                           \
    WGPU##T v = v##_obj->ptr
#define PUT(T, val)                                                                                          \
    do {                                                                                                     \
        c->fp[0] = save(K##T, (val));                                                                        \
        CHECK(c->fp[0]);                                                                                     \
        return RL_OK;                                                                                        \
    } while (0)
#define READ(v, p, len)                                                                                      \
    uint32_t v[len];                                                                                         \
    CHECK((p) && (uint64_t)(p) + sizeof v <= c->mem_size);                                                   \
    memcpy(v, mem + (p), sizeof v)
static uint64_t wide(const uint32_t *a) { return a[0] | ((uint64_t)a[1] << 32); }
static int string_view(rl_ctx *c, uint8_t *mem, const uint32_t *v, WGPUStringView *s)
{
    if (!v[0])
        return v[1] == UINT32_MAX || !v[1];
    if (v[0] >= c->mem_size)
        return 0;
    size_t avail = c->mem_size - v[0];
    const char *data = (const char *)mem + v[0];
    size_t n = v[1];
    if (n == UINT32_MAX) {
        const char *end = memchr(data, 0, avail);
        if (!end)
            return 0;
        n = (size_t)(end - data);
    }
    if (n > avail)
        return 0;
    *s = (WGPUStringView){data, n};
    return 1;
}
API(CreateInstance)
{
    CHECK(!A(0) && !live);
    PUT(Instance, wgpuCreateInstance(NULL));
}

typedef struct {
    uint32_t status, handle;
} completion;
static void adapter_done(WGPURequestAdapterStatus status, WGPUAdapter a, WGPUStringView msg, void *out,
                         void *unused)
{
    (void)msg;
    (void)unused;
    *(completion *)out = (completion){status, save(KAdapter, a)};
}
static void device_done(WGPURequestDeviceStatus status, WGPUDevice d, WGPUStringView msg, void *out,
                        void *unused)
{
    (void)msg;
    (void)unused;
    uint32_t id = save(KDevice, d);
    device = id ? d : NULL;
    *(completion *)out = (completion){status, id};
}
static void map_done(WGPUMapAsyncStatus status, WGPUStringView msg, void *out, void *unused)
{
    (void)msg;
    (void)unused;
    *(completion *)out = (completion){status, 0};
}
/** A callback's by-value StringView is indirect. Give it an empty view in
 * a reserved page; never use a guest pointer as a native callback. */
static uint64_t complete(rl_ctx *c, uint8_t *mem, uint32_t info, completion r, WGPUFuture future, int map)
{
    READ(cb, info, 5);
    CHECK(!cb[0] && cb[1] == WGPUCallbackMode_AllowSpontaneous && r.status);
    CHECK(c->mod->ntables && cb[2] < c->tables[0].size);
    rl_wasm_elem e = c->tables[0].e[cb[2]];
    CHECK(e.fn && e.value && c->depth < c->depth_max && e.frame <= (uint64_t)(c->fp_hi - c->fp));
    uint32_t f = (uint32_t)(e.value - 1);
    const uint32_t *arity = c->mod->func_arity[f];
    unsigned stride = c->mod->func_wide ? 2 : 1;
    CHECK(arity[0] == (map ? 4u : 5u) && !arity[1] && rl_wasm_word_arity(c->mod, f, 0) == arity[0] &&
          (uint64_t)(c->fp_hi - c->fp) >= stride * arity[0]);
    if (!empty) {
        uint32_t page = rl_wasm_grow(c, mem, c->mem_size, 1);
        CHECK(page != UINT32_MAX);
        empty = page << 16;
    }
    memset(mem + empty, 0, 8);
    uint64_t *fp = c->fp;
    fp[0] = r.status;
    if (!map)
        fp[stride] = r.handle;
    fp[stride * (arity[0] - 3)] = empty;
    fp[stride * (arity[0] - 2)] = cb[3];
    fp[stride * (arity[0] - 1)] = cb[4];
    c->depth++;
    uint64_t rc = e.fn(c, mem);
    c->depth--;
    c->fp = fp;
    fp[0] = future.id;
    return rc;
}
API(InstanceRequestAdapter)
{
    GET(Instance, i, A(0));
    CHECK(!A(1));
    completion r = {0};
    WGPUFuture f = wgpuInstanceRequestAdapter(
        i, NULL,
        (WGPURequestAdapterCallbackInfo){
            .mode = WGPUCallbackMode_AllowSpontaneous, .callback = adapter_done, .userdata1 = &r});
    return complete(c, mem, A(2), r, f, 0);
}
API(AdapterRequestDevice)
{
    GET(Adapter, a, A(0));
    CHECK(!A(1) && !device);
    completion r = {0};
    WGPUFuture f = wgpuAdapterRequestDevice(
        a, NULL,
        (WGPURequestDeviceCallbackInfo){
            .mode = WGPUCallbackMode_AllowSpontaneous, .callback = device_done, .userdata1 = &r});
    return complete(c, mem, A(2), r, f, 0);
}
API(DeviceGetQueue)
{
    GET(Device, d, A(0));
    PUT(Queue, wgpuDeviceGetQueue(d));
}
API(DeviceCreateTexture)
{
    GET(Device, d, A(0));
    READ(v, A(1), 16);
    CHECK(!v[0] && !v[13]);
    WGPUTextureDescriptor t = WGPU_TEXTURE_DESCRIPTOR_INIT;
    t.usage = wide(v + 4);
    t.dimension = v[6];
    t.size = (WGPUExtent3D){v[7], v[8], v[9]};
    t.format = v[10];
    t.mipLevelCount = v[11];
    t.sampleCount = v[12];
    PUT(Texture, wgpuDeviceCreateTexture(d, &t));
}
API(TextureCreateView)
{
    GET(Texture, t, A(0));
    CHECK(!A(1));
    PUT(TextureView, wgpuTextureCreateView(t, NULL));
}
API(DeviceCreateShaderModule)
{
    GET(Device, d, A(0));
    READ(v, A(1), 3);
    READ(src, v[0], 4);
    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    CHECK(!src[0] && src[1] == WGPUSType_ShaderSourceWGSL && src[2] &&
          string_view(c, mem, src + 2, &wgsl.code));
    WGPUShaderModuleDescriptor sd = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    sd.nextInChain = &wgsl.chain;
    PUT(ShaderModule, wgpuDeviceCreateShaderModule(d, &sd));
}
API(DeviceCreateRenderPipeline)
{
    GET(Device, d, A(0));
    READ(v, A(1), 24);
    READ(f, v[23], 8);
    READ(t, f[7], 6);
    CHECK(!v[0] && !v[3] && !v[4] && !v[8] && !v[10] && !v[12] && !v[18] && !v[19] && !f[0] && !f[4] &&
          f[6] == 1 && !t[0] && !t[2]);
    GET(ShaderModule, vs, v[5]);
    GET(ShaderModule, fs, f[1]);
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = t[1];
    target.writeMask = wide(t + 4);
    WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
    frag.module = fs;
    frag.targetCount = 1;
    frag.targets = &target;
    WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    pd.vertex.module = vs;
    pd.fragment = &frag;
    CHECK(string_view(c, mem, v + 6, &pd.vertex.entryPoint) && string_view(c, mem, f + 2, &frag.entryPoint));
    pd.primitive.topology = v[13];
    pd.primitive.stripIndexFormat = v[14];
    pd.primitive.frontFace = v[15];
    pd.primitive.cullMode = v[16];
    pd.primitive.unclippedDepth = v[17];
    pd.multisample.count = v[20];
    pd.multisample.mask = v[21];
    pd.multisample.alphaToCoverageEnabled = v[22];
    PUT(RenderPipeline, wgpuDeviceCreateRenderPipeline(d, &pd));
}
API(DeviceCreateBuffer)
{
    GET(Device, d, A(0));
    READ(v, A(1), 10);
    CHECK(!v[0] && !v[8]);
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.usage = wide(v + 4);
    bd.size = wide(v + 6);
    uint32_t id = save(KBuffer, wgpuDeviceCreateBuffer(d, &bd));
    CHECK(id);
    wgpuDeviceAddRef(d);
    objects[(uint16_t)id].owner = d;
    c->fp[0] = id;
    return RL_OK;
}
API(DeviceCreateCommandEncoder)
{
    GET(Device, d, A(0));
    CHECK(!A(1));
    PUT(CommandEncoder, wgpuDeviceCreateCommandEncoder(d, NULL));
}
API(CommandEncoderBeginRenderPass)
{
    GET(CommandEncoder, enc, A(0));
    READ(v, A(1), 8);
    READ(a, v[4], 14);
    CHECK(!v[0] && v[3] == 1 && !v[5] && !v[6] && !v[7] && !a[0] && !a[3]);
    GET(TextureView, view, a[1]);
    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = view;
    ca.depthSlice = a[2];
    ca.loadOp = a[4];
    ca.storeOp = a[5];
    memcpy(&ca.clearValue, a + 6, sizeof ca.clearValue);
    WGPURenderPassDescriptor rd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rd.colorAttachmentCount = 1;
    rd.colorAttachments = &ca;
    PUT(RenderPassEncoder, wgpuCommandEncoderBeginRenderPass(enc, &rd));
}
API(RenderPassEncoderSetPipeline)
{
    GET(RenderPassEncoder, p, A(0));
    GET(RenderPipeline, r, A(1));
    wgpuRenderPassEncoderSetPipeline(p, r);
    return RL_OK;
}
API(RenderPassEncoderDraw)
{
    GET(RenderPassEncoder, p, A(0));
    wgpuRenderPassEncoderDraw(p, A(1), A(2), A(3), A(4));
    return RL_OK;
}
API(RenderPassEncoderEnd)
{
    GET(RenderPassEncoder, p, A(0));
    wgpuRenderPassEncoderEnd(p);
    return RL_OK;
}
API(CommandEncoderCopyTextureToBuffer)
{
    GET(CommandEncoder, enc, A(0));
    READ(s, A(1), 6);
    READ(b, A(2), 6);
    READ(z, A(3), 3);
    GET(Texture, tex, s[0]);
    GET(Buffer, buf, b[4]);
    WGPUTexelCopyTextureInfo src = {tex, s[1], {s[2], s[3], s[4]}, s[5]};
    WGPUTexelCopyBufferInfo dst = {{wide(b), b[2], b[3]}, buf};
    WGPUExtent3D size = {z[0], z[1], z[2]};
    wgpuCommandEncoderCopyTextureToBuffer(enc, &src, &dst, &size);
    return RL_OK;
}
API(CommandEncoderFinish)
{
    GET(CommandEncoder, e, A(0));
    CHECK(!A(1));
    PUT(CommandBuffer, wgpuCommandEncoderFinish(e, NULL));
}
API(QueueSubmit)
{
    GET(Queue, q, A(0));
    CHECK(A(1) == 1);
    READ(ids, A(2), 1);
    GET(CommandBuffer, b, ids[0]);
    wgpuQueueSubmit(q, 1, &b);
    return RL_OK;
}
API(BufferMapAsync)
{
    GET(Buffer, b, A(0));
    CHECK(c->fp[1] == WGPUMapMode_Read && b_obj->owner);
    static completion r;
    r = (completion){0};
    WGPUFuture f = wgpuBufferMapAsync(b, WGPUMapMode_Read, A(2), A(3),
                                      (WGPUBufferMapCallbackInfo){.mode = WGPUCallbackMode_AllowSpontaneous,
                                                                  .callback = map_done,
                                                                  .userdata1 = &r});
    wgpuDevicePoll(b_obj->owner, 1, NULL);
    return complete(c, mem, A(4), r, f, 1);
}
API(BufferGetConstMappedRange)
{
    GET(Buffer, b, A(0));
    uint32_t n = A(2);
    CHECK(n && n != UINT32_MAX);
    c->fp[0] = mapped_range(c, mem, b, b_id, A(1), n);
    CHECK(c->fp[0]);
    return RL_OK;
}
API(BufferUnmap)
{
    GET(Buffer, b, A(0));
    wgpuBufferUnmap(b);
    recycle(b_id);
    return RL_OK;
}
#define RELEASE_API(T)                                                                                       \
    API(T##Release)                                                                                          \
    {                                                                                                        \
        uint32_t id = A(0);                                                                                   \
        CHECK(lookup(id, K##T));                                                                              \
        release((uint16_t)id);                                                                               \
        return RL_OK;                                                                                        \
    }
TYPES(RELEASE_API)