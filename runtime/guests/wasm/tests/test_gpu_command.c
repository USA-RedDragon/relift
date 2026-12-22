#include <assert.h>
#include "../run/gpu.c"

static unsigned creates, releases, unmaps, device_refs, device_releases, polls;
static uint8_t memory[4 * 65536];
static uint8_t mapped[16], large[3 * 65536];
static int native_device, new_native_device, native_buffer;

void wgpuDeviceAddRef(WGPUDevice d)
{
    assert(d == (WGPUDevice)&native_device);
    device_refs++;
}

void wgpuDeviceRelease(WGPUDevice d)
{
    assert(d == (WGPUDevice)&native_device || d == (WGPUDevice)&new_native_device);
    device_releases++;
}

WGPUFuture wgpuBufferMapAsync(WGPUBuffer b, WGPUMapMode mode, size_t off, size_t size,
                              WGPUBufferMapCallbackInfo info)
{
    assert(b == (WGPUBuffer)&native_buffer && mode == WGPUMapMode_Read && !off && size == sizeof mapped);
    assert(info.callback != NULL);
    return (WGPUFuture){1};
}

WGPUBool wgpuDevicePoll(WGPUDevice d, WGPUBool wait, const WGPUSubmissionIndex *index)
{
    assert(d == (WGPUDevice)&native_device && wait && !index);
    polls++;
    return 1;
}

WGPUBuffer wgpuDeviceCreateBuffer(WGPUDevice d, const WGPUBufferDescriptor *desc)
{
    assert(d == (WGPUDevice)&native_device && desc->size == sizeof mapped);
    creates++;
    return (WGPUBuffer)&native_buffer;
}

#define RECORD(T) void wgpu##T##Release(WGPU##T p) { assert(p); releases++; }
RECORD(Instance)
RECORD(Adapter)
RECORD(Queue)
RECORD(TextureView)
RECORD(ShaderModule)
RECORD(RenderPipeline)
RECORD(Buffer)
RECORD(CommandEncoder)
RECORD(RenderPassEncoder)
RECORD(CommandBuffer)

const void *wgpuBufferGetConstMappedRange(WGPUBuffer b, size_t offset, size_t size)
{
    if (b == (WGPUBuffer)large && !offset && size <= sizeof large)
        return large;
    assert(b == (WGPUBuffer)&native_buffer && offset <= sizeof mapped && size <= sizeof mapped - offset);
    return mapped + offset;
}

void wgpuBufferUnmap(WGPUBuffer b)
{
    assert(b == (WGPUBuffer)&native_buffer);
    unmaps++;
}

int rl_wasm_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc)
{
    assert(c && mem == memory && code == RL_WASM_TRAP_UNSUPPORTED && pc == c->pc);
    return RL_PENDING;
}

uint32_t rl_wasm_grow(rl_ctx *c, uint8_t *mem, uint64_t size, uint32_t delta)
{
    assert(mem == memory && size == c->mem_size);
    if (size + (uint64_t)delta * 65536 > sizeof memory)
        return UINT32_MAX;
    c->mem_size += (uint64_t)delta * 65536;
    return size >> 16;
}

static uint32_t create_buffer(rl_ctx *c, uint32_t dev)
{
    uint32_t desc[10] = {0};
    desc[6] = sizeof mapped;
    memcpy(memory + 8, desc, sizeof desc);
    c->fp[0] = dev;
    c->fp[1] = 8;
    assert(rlw_env__wgpuDeviceCreateBuffer(c, memory) == RL_OK);
    assert(c->fp[0]);
    return c->fp[0];
}

static unsigned textures, texture_releases;

WGPUTexture wgpuDeviceCreateTexture(WGPUDevice d, const WGPUTextureDescriptor *desc)
{
    assert(d == (WGPUDevice)&native_device && desc->size.width == 1);
    textures++;
    return (WGPUTexture)&textures;
}

void wgpuTextureRelease(WGPUTexture texture)
{
    assert(texture == (WGPUTexture)&textures);
    texture_releases++;
}

static void recycle_textures(rl_ctx *c, uint32_t dev)
{
    uint32_t desc[16] = {0};
    desc[7] = desc[8] = desc[9] = 1;
    memcpy(memory + 8, desc, sizeof desc);
    uint32_t stale = 0;
    for (unsigned i = 0; i < 512; i++) {
        c->fp[0] = dev;
        c->fp[1] = 8;
        assert(rlw_env__wgpuDeviceCreateTexture(c, memory) == RL_OK);
        uint32_t id = c->fp[0];
        assert(id && id != stale);
        if (i == 1) {
            c->fp[0] = stale;
            assert(rlw_env__wgpuTextureRelease(c, memory) == RL_PENDING);
            c->fp[0] = id;
            assert(rlw_env__wgpuBufferRelease(c, memory) == RL_PENDING);
        }
        assert(rlw_env__wgpuTextureRelease(c, memory) == RL_OK);
        stale = id;
    }
    assert(textures == 512 && texture_releases == textures);
}

static void map_uses_the_buffer_device(void)
{
    uint64_t args[5] = {0};
    rl_ctx c = {.fp = args, .mem_size = 65536};
    completion result;
    device_done(WGPURequestDeviceStatus_Success, (WGPUDevice)&native_device, (WGPUStringView){0}, &result, NULL);
    uint32_t dev = result.handle;
    uint32_t buffer = create_buffer(&c, dev);
    args[0] = dev;
    assert(rlw_env__wgpuDeviceRelease(&c, memory) == RL_OK);
    device_done(WGPURequestDeviceStatus_Success, (WGPUDevice)&new_native_device, (WGPUStringView){0}, &result, NULL);
    assert(result.handle && result.handle != dev);
    args[0] = buffer;
    args[1] = WGPUMapMode_Read;
    args[2] = 0;
    args[3] = sizeof mapped;
    args[4] = 0;
    assert(rlw_env__wgpuBufferMapAsync(&c, memory) == RL_PENDING);
    assert(polls == 1);
    rl_wasm_gpu_close();
    assert(device_releases == device_refs + 3);
}

int main(void)
{
    uint64_t args[3] = {0};
    rl_ctx c = {.fp = args, .mem_size = 65536};
    uint32_t dev = save(KDevice, &native_device);
    recycle_textures(&c, dev);
    const unsigned cycles = UINT16_MAX + 2u;
    uint32_t stale = 0, first = 0;
    for (unsigned i = 0; i < cycles; i++) {
        uint32_t id = create_buffer(&c, dev);
        assert(id != stale && id != first);
        if (!i)
            first = id;
        args[0] = id;
        assert(rlw_env__wgpuBufferRelease(&c, memory) == RL_OK);
        stale = id;
    }
    assert(creates == cycles && releases == creates);
    args[0] = stale;
    assert(rlw_env__wgpuBufferUnmap(&c, memory) == RL_PENDING);
    assert(rlw_env__wgpuBufferRelease(&c, memory) == RL_PENDING);
    uint32_t active_buffer = create_buffer(&c, dev);
    args[0] = first;
    assert(rlw_env__wgpuBufferUnmap(&c, memory) == RL_PENDING);
    args[0] = stale;
    assert(rlw_env__wgpuBufferUnmap(&c, memory) == RL_PENDING);
    assert(rlw_env__wgpuBufferRelease(&c, memory) == RL_PENDING);
    assert(!unmaps && releases == cycles);
    for (unsigned i = 0; i < 512; i++)
        assert(create_buffer(&c, dev) != active_buffer);
    for (unsigned i = 0; i < 512; i++) {
        args[0] = active_buffer;
        args[1] = 0;
        args[2] = sizeof mapped;
        mapped[0] = (uint8_t)i;
        assert(rlw_env__wgpuBufferGetConstMappedRange(&c, memory) == RL_OK);
        assert(args[0] >= 65536 && args[0] + sizeof mapped <= c.mem_size);
        assert(memory[args[0]] == mapped[0]);
        args[0] = active_buffer;
        assert(rlw_env__wgpuBufferUnmap(&c, memory) == RL_OK);
        assert(c.mem_size == 2 * 65536);
    }
    assert(unmaps == 512);
    rl_wasm_gpu_close();
    assert(releases == cycles + 513);
    rl_wasm_gpu_close();
    assert(releases == cycles + 513);
    c.mem_size = 65536;
    WGPUBuffer big = (WGPUBuffer)large;
    for (unsigned round = 0; round < 3; round++) {
        uint32_t a = mapped_range(&c, memory, big, 1, 0, 65536);
        uint32_t b = mapped_range(&c, memory, big, 2, 0, 65536);
        assert(a && b && a != b);
        recycle(1);
        recycle(2);
        large[sizeof large - 1] = 17;
        assert(mapped_range(&c, memory, big, 3, 0, sizeof large) == 65536);
        assert(memory[sizeof memory - 1] == 17);
        recycle(3);
    }
    rl_wasm_gpu_close();
    map_uses_the_buffer_device();
    return 0;
}