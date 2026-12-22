void rl_log(int level, const char *tag, const char *fmt, ...) { (void)level; (void)tag; (void)fmt; }
bool rl_once(uint64_t key) { (void)key; return false; }
rl_config *rl_cfg(void) { static rl_config cfg; return &cfg; }
vkf_state vkf;
static vkf_fns table;
static vkf_dev device;
static vkf_obj obj = { .dev = &device };
void vkf_begin(vkf_call *k, rl_ctx *c, uint8_t *mem)
{
    *k = (vkf_call){ .c = c, .mem = mem, .fns = &table, .obj = &obj };
}
void *vkf_first(vkf_call *k, uint32_t kind, uint64_t g) { (void)k; (void)kind; return (void *)(uintptr_t)g; }
uint64_t vkf_end(vkf_call *k) { return k->c->x[0]; }
uint64_t vkf_bad_handle(vkf_call *k, int cmd, uint64_t g) { (void)k; (void)cmd; (void)g; abort(); }
uint64_t vkf_no_fn(vkf_call *k, int cmd) { (void)k; (void)cmd; abort(); }
VkResult vkf_result(vkf_call *k, int cmd, VkResult r) { (void)k; (void)cmd; return r; }
