static int imports, released, ordinary;
static bool completed, enabled = true;
static rlvk_result copy_done(rlvk_handle d, const void *info, uint64_t ns)
{
    assert(!ns);
    return completed ? RLVK_SUCCESS : RLVK_TIMEOUT;
}
static bool plain_slot(rl_present *p, image *im, uint32_t w, uint32_t h, int32_t format)
{
    *im = (image){ .image = 100 + ++ordinary, .w = w, .h = h, .format = format };
    return true;
}
#define image_make plain_slot
#define rl_capture_present_begin() ((void)0)
#define rl_capture_present_end() ((void)0)
#define rl_gpu_floor_frame() ((void)0)
#define rl_vkacct_present() ((void)0)
#define rl_fg_latest() 0
#define rl_setting_cached(...) 0
#define rl_setting_enum(key) (enabled ? (!strcmp(key, "video.frame_generation") ? RL_FG_AUTO : RL_FG_METHOD_ADRENO) : 0)
#ifdef RL_HAS_ADRENO_FG
bool rl_adreno_fg_available(char *why, size_t size) { return true; }
void rl_afme_image_free(const rlvk_dev *d, rl_afme_image *im)
{
    released += !!im->buffer;
    memset(im, 0, sizeof *im);
}
bool rl_afme_image_make(const rlvk_dev *d, rl_afme_image *im, uint32_t w, uint32_t h, int32_t format)
{
    static AHardwareBuffer buffers[8];
    if (!im->buffer) {
        im->buffer = &buffers[imports];
        im->image = ++imports;
    }
    return true;
}
#endif
static void check_slots(bool ready)
{
    rlvk_dev d = { .hardware_buffers = true, .checked_WaitSemaphores = copy_done };
    rl_present p = { .d = &d, .next_slot = -1, .cur_slot = -1, .prev_slot = -1,
                     .lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER };
    rl_present_slot slots[SLOTS] = {0}, next = {0};
    bool busy;
    for (unsigned i = 0; i < SLOTS; ++i)
        assert(rl_present_slot_try_begin(&p, 16, 16, &slots[i], &busy) && !busy);
    assert(imports == SLOTS && !ordinary);
    if (ready) {
        rl_present_slot_end_after(&p, &slots[0], 16, 16, 7, 1, false);
        assert(!rl_present_slot_try_begin(&p, 16, 16, &next, &busy) && busy);
        assert(p.next_slot == 0 && p.slots[0].state == SLOT_READY && !p.stats.replaced);
        rl_present_slot_end(&p, &slots[1], 16, 16);
        assert(p.next_slot == 1 && p.slots[0].state == SLOT_PENDING && p.stats.replaced == 1);
        assert(!rl_present_slot_try_begin(&p, 16, 16, &next, &busy) && busy);
        completed = true;
    } else {
        assert(!rl_present_slot_try_begin(&p, 16, 16, &next, &busy) && busy);
        rl_present_slot_abort(&p, &slots[0]);
    }
    assert(rl_present_slot_try_begin(&p, 16, 16, &next, &busy) && !busy);
    assert(next.image == slots[0].image && imports == SLOTS && !released);
    rl_present_slot_abort(&p, &next);
    enabled = false;
    assert(rl_present_slot_try_begin(&p, 16, 16, &next, &busy) && !busy);
    assert(released == 1 && ordinary == 1);
}
