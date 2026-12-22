/* One debug-report subscription per embedded DLL. The callback's userdata
 * is a non-recycled token, never a pointer into memory freed at close. */
static uintptr_t report_serial;

static VkBool32 report_message(VkDebugReportFlagsEXT flags, VkDebugReportObjectTypeEXT type, uint64_t object,
                               size_t location, int32_t code, const char *layer, const char *message, void *user)
{
    embed_host host = save_host();
    uint64_t result = VK_FALSE;
    pthread_mutex_lock(&registry);
    embed_owner *a = live;
    while (a && a->image.vk->report_token != (uintptr_t)user)
        a = a->next;
    int rc = a && user ? acquire_locked(a->handle, &a, CALL) : ARGUMENT;
    pthread_mutex_unlock(&registry);
    if (!rc) {
        embed_vk *vk = a->image.vk;
        unsigned depth = a->depth - 1;
        int fresh = a->fresh[a->slot];
        if (fresh) {
            a->fresh[a->slot] = 0;
            rc = notify(a, depth, EMBED_THREAD_ATTACH, host);
        }
        size_t prefix = layer ? strnlen(layer, SPACE) + 1 : 0;
        size_t text = message ? strnlen(message, SPACE) + 1 : 0;
        if (prefix + text > SPACE)
            rc = RESOURCE;
        if (!rc) {
            struct rl_thread t = activation(a, depth, prefix + text, host);
            if (layer)
                memcpy(a->image.mem + t.scratch, layer, prefix);
            if (message)
                memcpy(a->image.mem + t.scratch + prefix, message, text);
            uint64_t args[8] = {flags, type, object, location, (uint32_t)code,
                                layer ? t.scratch : 0, message ? t.scratch + prefix : 0, vk->report_user};
            fesetenv(FE_DFL_ENV);
            rc = enter(&t, vk->report_pc, args, &result);
            vk_publish(vk, a->image.mem);
        }
        if (fresh) {
            int status = notify(a, depth, EMBED_THREAD_DETACH, host);
            if (!rc)
                rc = status;
        }
        pthread_mutex_lock(&registry);
        if (fresh)
            a->attached[a->slot] = 0;
        --a->depth;
        pthread_mutex_unlock(&registry);
    }
    if (rc && rc != ARGUMENT)
        fprintf(stderr, "relift embed vk: debug report callback failed (bridge status %d)\n", rc);
    restore_host(&host);
    return rc ? VK_FALSE : (VkBool32)result;
}

/* A callback inside a pNext chain has a different lifetime (instance
 * creation/destruction); reject it rather than forwarding a guest PC. */
void vkh_in_VkDebugReportCallbackCreateInfoEXT(vkf_call *k, VkDebugReportCallbackCreateInfoEXT *h, uint64_t g)
{
    embed_fault(k->c, IMPORT);
}
void vkh_out_VkDebugReportCallbackCreateInfoEXT(vkf_call *k, uint64_t g, const VkDebugReportCallbackCreateInfoEXT *h)
{
    embed_fault(k->c, IMPORT);
}

uint64_t vkh_vkCreateDebugReportCallbackEXT(rl_ctx *restrict c, uint8_t *mem)
{
    vkf_call k;
    vkf_begin(&k, c, mem);
    VkInstance inst = vkf_first(&k, VKG_KIND_VkInstance, vkf_arg(&k, 0));
    uint64_t g = vkf_arg(&k, 1), out = vkf_arg(&k, 3);
    if (!inst || vkf_arg(&k, 2) || !embed_access(c, g, 40, 0, 8) || !embed_access(c, out, 8, 1, 8))
        return embed_fault(c, ARGUMENT);
    PFN_vkCreateDebugReportCallbackEXT fn = (PFN_vkCreateDebugReportCallbackEXT)k.fns->f[VKG_vkCreateDebugReportCallbackEXT];
    if (!fn || !k.fns->f[VKG_vkDestroyDebugReportCallbackEXT])
        return vkf_no_fn(&k, VKG_vkCreateDebugReportCallbackEXT);
    uint64_t pc = vkf_g64(&k, g + 24);
    if (vkf_g32(&k, g) != VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT || vkf_g64(&k, g + 8) ||
        pc < SPACE || pc >= c->thread->image->slots || !c->thread->image->table[pc])
        return embed_fault(c, ARGUMENT);
    embed_vk *vk = k.vk;
    pthread_mutex_lock(&registry);
    embed_owner *a = live;
    while (a && a->image.vk != vk)
        a = a->next;
    if (!a || vk->report_token || report_serial == UINTPTR_MAX) {
        pthread_mutex_unlock(&registry);
        return embed_fault(c, RESOURCE);
    }
    vk->report_pc = pc;
    vk->report_user = vkf_g64(&k, g + 32);
    vk->report_instance = inst;
    vk->report_token = ++report_serial;
    pthread_mutex_unlock(&registry);
    VkDebugReportCallbackCreateInfoEXT info = {VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT, NULL,
                                               vkf_g32(&k, g + 16), report_message, (void *)vk->report_token};
    VkResult r = fn(inst, &info, NULL, &vk->report);
    if (r == VK_SUCCESS)
        vkf_s64(&k, out, (uint64_t)vk->report);
    else {
        pthread_mutex_lock(&registry);
        vk->report_token = 0;
        pthread_mutex_unlock(&registry);
    }
    c->r[0] = vkf_result(&k, VKG_vkCreateDebugReportCallbackEXT, r);
    return vkf_end(&k);
}

uint64_t vkh_vkDestroyDebugReportCallbackEXT(rl_ctx *restrict c, uint8_t *mem)
{
    vkf_call k;
    vkf_begin(&k, c, mem);
    embed_vk *vk = k.vk;
    VkInstance inst = vkf_first(&k, VKG_KIND_VkInstance, vkf_arg(&k, 0));
    if (!inst || !vk->report_token || inst != vk->report_instance || !vk->report ||
        vkf_arg(&k, 1) != (uint64_t)vk->report || vkf_arg(&k, 2))
        return embed_fault(c, ARGUMENT);
    PFN_vkDestroyDebugReportCallbackEXT fn = (PFN_vkDestroyDebugReportCallbackEXT)k.fns->f[VKG_vkDestroyDebugReportCallbackEXT];
    VkDebugReportCallbackEXT report = vk->report;
    pthread_mutex_lock(&registry);
    vk->report_token = 0;
    vk->report = 0;
    pthread_mutex_unlock(&registry);
    fn(inst, report, NULL);
    return vkf_end(&k);
}
