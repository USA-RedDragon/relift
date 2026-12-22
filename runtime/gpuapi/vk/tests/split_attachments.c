#include "../vk_pass.c"
#include "../vk_split.c"
#include <assert.h>

static vkf_fns fns;
static vkf_dev device;
static vkf_obj obj = {.dev = &device};
static VkAttachmentDescription a;
static VkAttachmentDescription2 a2;
static VkRenderPassCreateInfo ci = {.attachmentCount = 1, .pAttachments = &a};
static VkRenderPassCreateInfo2 ci2 = {.attachmentCount = 1, .pAttachments = &a2};
static unsigned calls;
static VkAttachmentLoadOp loads[2];
static VkAttachmentStoreOp stores[2];
static VkAttachmentStoreOp stencil_stores[2];
static void *allocations[2];
static unsigned allocated;

void vkf_begin(vkf_call *k, rl_ctx *c, uint8_t *mem)
{
    *k = (vkf_call){.c = c, .mem = mem, .obj = &obj, .fns = &fns};
}
uint64_t vkf_end(vkf_call *k)
{
    while (allocated)
        free(allocations[--allocated]);
    return k->c->x[0];
}
void *vkf_first(vkf_call *k, uint32_t kind, uint64_t g) { (void)k; (void)kind; return (void *)(uintptr_t)g; }
uint64_t vkf_bad_handle(vkf_call *k, int cmd, uint64_t g) { (void)k; (void)cmd; (void)g; abort(); }
void *vkf_alloc(vkf_call *k, size_t n)
{
    (void)k;
    assert(allocated < sizeof allocations / sizeof *allocations);
    void *p = malloc(n);
    assert(p);
    allocations[allocated++] = p;
    return p;
}
int32_t vkf_result(vkf_call *k, int cmd, int32_t r) { (void)k; (void)cmd; return r; }
VkRenderPassCreateInfo *vkg_ain_VkRenderPassCreateInfo(vkf_call *k, uint64_t g, uint64_t n)
{
    (void)k; (void)g; (void)n; return &ci;
}
VkRenderPassCreateInfo2 *vkg_ain_VkRenderPassCreateInfo2(vkf_call *k, uint64_t g, uint64_t n)
{
    (void)k; (void)g; (void)n; return &ci2;
}
VkFormat vkf_depth_format(const vkf_dev *d, VkFormat f) { (void)d; return f; }
uint64_t vkf_depth_pass_mask(const vkf_dev *d, const VkAttachmentDescription *p, uint32_t na,
                            const VkSubpassDescription *s, uint32_t ns)
{
    (void)d; (void)p; (void)na; (void)s; (void)ns; return 0;
}
uint64_t vkf_depth_pass_mask2(const vkf_dev *d, const VkRenderPassCreateInfo2 *p) { (void)d; (void)p; return 0; }
void vkf_depth_note_pass(uint64_t pass, uint64_t mask) { (void)pass; (void)mask; }
vkf_map *vkf_map_new(void) { return (vkf_map *)1; }
void vkf_map_put(vkf_map *m, uint64_t key, void *value) { assert(m && key && value); }

static void record_ops(VkAttachmentLoadOp load, VkAttachmentStoreOp store, VkAttachmentStoreOp stencil_store,
                       VkRenderPass *out)
{
    assert(calls < 2);
    loads[calls] = load;
    stores[calls] = store;
    stencil_stores[calls] = stencil_store;
    *out = (VkRenderPass)(uintptr_t)++calls;
}
static VkResult VKAPI_PTR create_pass(VkDevice d, const VkRenderPassCreateInfo *p,
                                      const VkAllocationCallbacks *cb, VkRenderPass *out)
{
    assert(d && !cb);
    record_ops(p->pAttachments->loadOp, p->pAttachments->storeOp, p->pAttachments->stencilStoreOp, out);
    return VK_SUCCESS;
}
static VkResult VKAPI_PTR create_pass2(VkDevice d, const VkRenderPassCreateInfo2 *p,
                                       const VkAllocationCallbacks *cb, VkRenderPass *out)
{
    assert(d && !cb);
    record_ops(p->pAttachments->loadOp, p->pAttachments->storeOp, p->pAttachments->stencilStoreOp, out);
    return VK_SUCCESS;
}

int main(void)
{
    fns.f[VKG_vkCreateRenderPass] = (void (*)(void))create_pass;
    fns.f[VKG_vkCreateRenderPass2] = (void (*)(void))create_pass2;
    for (unsigned subpasses = 1; subpasses <= 2; ++subpasses) {
        for (unsigned version = 1; version <= 2; ++version) {
            a = (VkAttachmentDescription){.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                          .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                          .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE};
            a2 = (VkAttachmentDescription2){.loadOp = a.loadOp, .storeOp = a.storeOp, .stencilStoreOp = a.stencilStoreOp};
            ci.pAttachments = &a;
            ci.subpassCount = ci2.subpassCount = subpasses;
            VkRenderPass mem[2] = {0};
            rl_ctx c = {0};
            c.x[0] = 1;
            c.x[3] = sizeof mem[0];
            calls = 0;
            if (version == 1)
                assert(vkh_vkCreateRenderPass(&c, (uint8_t *)mem) == VK_SUCCESS);
            else
                assert(vkh_vkCreateRenderPass2(&c, (uint8_t *)mem) == VK_SUCCESS);
            assert(calls == (subpasses == 1 ? 2 : 1));
            assert(loads[0] == VK_ATTACHMENT_LOAD_OP_CLEAR);
            VkAttachmentStoreOp want = subpasses == 1 ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
            assert(stores[0] == want && stencil_stores[0] == want);
            if (subpasses == 1) {
                assert(loads[1] == VK_ATTACHMENT_LOAD_OP_LOAD);
                assert(stores[1] == want && stencil_stores[1] == want);
            }
        }
    }
    return 0;
}
